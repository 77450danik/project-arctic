/*
 * Arctic Live Wallpaper Engine: GIF/WebP (WIC) & Video (FFmpeg) decoder
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arcticwall.h"

struct wall_decoder
{
    HANDLE thread;
    HANDLE stop_event;
    HANDLE child_proc;
    HANDLE pipe_read;
    volatile LONG running;

    WCHAR path[MAX_PATH];
    int width, height;
    struct wall_config cfg;
    wall_frame_cb cb;
    void *ctx;
};

static BOOL find_ffmpeg( WCHAR *out, DWORD count )
{
    WCHAR tmp[MAX_PATH];

    if (SearchPathW( NULL, L"ffmpeg.exe", NULL, count, out, NULL )) return TRUE;
    GetWindowsDirectoryW( tmp, ARRAY_SIZE(tmp) );
    swprintf( out, count, L"%s\\System32\\ffmpeg.exe", tmp );
    return GetFileAttributesW( out ) != INVALID_FILE_ATTRIBUTES;
}

static BOOL query_uint( IWICMetadataQueryReader *reader, const WCHAR *name, UINT *value )
{
    PROPVARIANT v;
    BOOL ok = FALSE;

    PropVariantInit( &v );
    if (reader && SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName( reader, name, &v )))
    {
        switch (v.vt)
        {
        case VT_UI1: *value = v.bVal; ok = TRUE; break;
        case VT_UI2: *value = v.uiVal; ok = TRUE; break;
        case VT_UI4: *value = v.ulVal; ok = TRUE; break;
        case VT_I2:  *value = v.iVal; ok = TRUE; break;
        case VT_I4:  *value = v.lVal; ok = TRUE; break;
        }
    }
    PropVariantClear( &v );
    return ok;
}

/* Colorref 0x00BBGGRR -> 0xFFRRGGBB */
static UINT32 colorref_to_xrgb( COLORREF c )
{
    return 0xff000000u | ((UINT32)GetRValue( c ) << 16) | ((UINT32)GetGValue( c ) << 8) | (UINT32)GetBValue( c );
}

/* Scale/place native BGRA image (sw x sh) onto screen buffer (dw x dh) */
static void compose_fit( const UINT32 *src, int sw, int sh, UINT32 *dst, int dw, int dh, int fit, UINT32 bg )
{
    int dx0 = 0, dy0 = 0, rw = dw, rh = dh;
    int sx0 = 0, sy0 = 0, rsw = sw, rsh = sh;

    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;

    if (fit == WFIT_TILE)
    {
        for (int y = 0; y < dh; y++)
        {
            const UINT32 *srow = src + (size_t)(y % sh) * sw;
            UINT32 *drow = dst + (size_t)y * dw;
            for (int x = 0; x < dw; x++) drow[x] = srow[x % sw] | 0xff000000u;
        }
        return;
    }

    if (fit == WFIT_FILL)
    {
        double s = max( (double)dw / sw, (double)dh / sh );
        rsw = max( 1, min( sw, (int)(dw / s + 0.5) ) );
        rsh = max( 1, min( sh, (int)(dh / s + 0.5) ) );
        sx0 = (sw - rsw) / 2;
        sy0 = (sh - rsh) / 2;
    }
    else if (fit == WFIT_FIT)
    {
        double s = min( (double)dw / sw, (double)dh / sh );
        rw = max( 1, min( dw, (int)(sw * s + 0.5) ) );
        rh = max( 1, min( dh, (int)(sh * s + 0.5) ) );
        dx0 = (dw - rw) / 2;
        dy0 = (dh - rh) / 2;
    }
    else if (fit == WFIT_CENTER)
    {
        if (sw <= dw) { rw = sw; dx0 = (dw - sw) / 2; }
        else { sx0 = (sw - dw) / 2; rsw = dw; }
        if (sh <= dh) { rh = sh; dy0 = (dh - sh) / 2; }
        else { sy0 = (sh - dh) / 2; rsh = dh; }
    }

    if (dx0 > 0 || dy0 > 0 || rw < dw || rh < dh)
    {
        size_t n = (size_t)dw * dh;
        for (size_t i = 0; i < n; i++) dst[i] = bg;
    }

    for (int y = 0; y < rh; y++)
    {
        int sy = sy0 + (int)((INT64)y * rsh / rh);
        const UINT32 *srow = src + (size_t)sy * sw + sx0;
        UINT32 *drow = dst + (size_t)(dy0 + y) * dw + dx0;

        if (rsw == rw)
        {
            for (int x = 0; x < rw; x++) drow[x] = srow[x] | 0xff000000u;
        }
        else
        {
            for (int x = 0; x < rw; x++)
            {
                int sx = (int)((INT64)x * rsw / rw);
                drow[x] = srow[sx] | 0xff000000u;
            }
        }
    }
}

static UINT32 *wic_copy_bgra( IWICBitmapSource *frame, UINT *w, UINT *h )
{
    IWICBitmapSource *src = NULL;
    UINT32 *bits = NULL;

    if (FAILED(WICConvertBitmapSource( &GUID_WICPixelFormat32bppBGRA, frame, &src ))) return NULL;
    if (SUCCEEDED(IWICBitmapSource_GetSize( src, w, h )) && *w && *h && (UINT64)*w * *h < 64000000ull)
    {
        bits = malloc( (size_t)*w * *h * 4 );
        if (bits && FAILED(IWICBitmapSource_CopyPixels( src, NULL, *w * 4, *w * *h * 4, (BYTE *)bits )))
        {
            free( bits );
            bits = NULL;
        }
    }
    IWICBitmapSource_Release( src );
    return bits;
}

static void run_wic_decoder( struct wall_decoder *d )
{
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICMetadataQueryReader *top = NULL;
    UINT count = 0, sw = 0, sh = 0;
    UINT32 **frames = NULL;
    UINT *delays = NULL;
    UINT32 *canvas = NULL, *before = NULL, *screen_buf = NULL;
    UINT decoded = 0;
    UINT32 bg = colorref_to_xrgb( d->cfg.bg_color );
    GUID fmt = { 0 };

    if (FAILED(CoCreateInstance( &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                 &IID_IWICImagingFactory, (void **)&factory )))
        return;

    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename( factory, d->path, NULL, GENERIC_READ,
                                                             WICDecodeMetadataCacheOnDemand, &decoder )))
        goto done;

    IWICBitmapDecoder_GetContainerFormat( decoder, &fmt );
    if (FAILED(IWICBitmapDecoder_GetFrameCount( decoder, &count )) || !count) goto done;

    if (SUCCEEDED(IWICBitmapDecoder_GetMetadataQueryReader( decoder, &top )))
    {
        query_uint( top, L"/logscrdesc/Width", &sw );
        query_uint( top, L"/logscrdesc/Height", &sh );
        IWICMetadataQueryReader_Release( top );
    }

    if (!sw || !sh)
    {
        IWICBitmapFrameDecode *f0 = NULL;
        if (SUCCEEDED(IWICBitmapDecoder_GetFrame( decoder, 0, &f0 )))
        {
            IWICBitmapFrameDecode_GetSize( f0, &sw, &sh );
            IWICBitmapFrameDecode_Release( f0 );
        }
    }
    if (!sw || !sh) goto done;

    if (count > 600) count = 600;
    size_t fbytes = (size_t)sw * sh * 4;
    if (fbytes * count > (384u << 20)) count = max( 1u, (UINT)((384u << 20) / fbytes) );

    frames = calloc( count, sizeof(UINT32 *) );
    delays = calloc( count, sizeof(UINT) );
    canvas = malloc( fbytes );
    screen_buf = malloc( (size_t)d->width * d->height * 4 );
    if (!frames || !delays || !canvas || !screen_buf) goto done;

    for (size_t i = 0; i < (size_t)sw * sh; i++) canvas[i] = bg;

    for (UINT i = 0; i < count && InterlockedCompareExchange( &d->running, 1, 1 ); i++)
    {
        IWICBitmapFrameDecode *frame = NULL;
        IWICMetadataQueryReader *reader = NULL;
        UINT left = 0, topy = 0, delay = 10, disposal = 0, w = 0, h = 0;
        UINT32 *bits;

        if (FAILED(IWICBitmapDecoder_GetFrame( decoder, i, &frame ))) break;
        if (SUCCEEDED(IWICBitmapFrameDecode_GetMetadataQueryReader( frame, &reader )))
        {
            query_uint( reader, L"/imgdesc/Left", &left );
            query_uint( reader, L"/imgdesc/Top", &topy );
            query_uint( reader, L"/grctlext/Delay", &delay );
            query_uint( reader, L"/grctlext/Disposal", &disposal );
            IWICMetadataQueryReader_Release( reader );
        }
        bits = wic_copy_bgra( (IWICBitmapSource *)frame, &w, &h );
        IWICBitmapFrameDecode_Release( frame );
        if (!bits) break;

        if (disposal == 3)
        {
            if (!before) before = malloc( fbytes );
            if (before) memcpy( before, canvas, fbytes );
        }

        for (UINT y = 0; y < h && y + topy < sh; y++)
        {
            for (UINT x = 0; x < w && x + left < sw; x++)
            {
                UINT32 px = bits[(size_t)y * w + x];
                UINT a = px >> 24;
                if (a == 255) canvas[(size_t)(y + topy) * sw + x + left] = px;
                else if (a > 0)
                {
                    UINT32 dst_px = canvas[(size_t)(y + topy) * sw + x + left];
                    UINT inv = 255 - a;
                    UINT r = (((px >> 16) & 0xff) * a + ((dst_px >> 16) & 0xff) * inv) / 255;
                    UINT g = (((px >> 8) & 0xff) * a + ((dst_px >> 8) & 0xff) * inv) / 255;
                    UINT b = ((px & 0xff) * a + (dst_px & 0xff) * inv) / 255;
                    canvas[(size_t)(y + topy) * sw + x + left] = 0xff000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
        free( bits );

        if (!(frames[i] = malloc( fbytes ))) break;
        memcpy( frames[i], canvas, fbytes );
        delays[i] = delay < 2 ? 100 : delay * 10;
        decoded = i + 1;

        if (disposal == 2)
        {
            for (UINT y = topy; y < min( sh, topy + h ); y++)
                for (UINT x = left; x < min( sw, left + w ); x++)
                    canvas[(size_t)y * sw + x] = bg;
        }
        else if (disposal == 3 && before)
        {
            memcpy( canvas, before, fbytes );
        }
    }

    if (!decoded) goto done;

    if (decoded == 1)
    {
        compose_fit( frames[0], sw, sh, screen_buf, d->width, d->height, d->cfg.fit, bg );
        d->cb( screen_buf, d->width, d->height, d->ctx );
        WaitForSingleObject( d->stop_event, INFINITE );
    }
    else
    {
        UINT idx = 0;
        int speed = max( 25, min( 200, d->cfg.speed_pct ) );
        UINT min_ms = d->cfg.max_fps > 0 ? (UINT)(1000 / d->cfg.max_fps) : 16;

        while (InterlockedCompareExchange( &d->running, 1, 1 ))
        {
            UINT wait_ms = max( min_ms, delays[idx] * 100u / (UINT)speed );

            compose_fit( frames[idx], sw, sh, screen_buf, d->width, d->height, d->cfg.fit, bg );
            d->cb( screen_buf, d->width, d->height, d->ctx );

            if (WaitForSingleObject( d->stop_event, wait_ms ) != WAIT_TIMEOUT) break;
            idx++;
            if (idx >= decoded)
            {
                if (!d->cfg.loop)
                {
                    WaitForSingleObject( d->stop_event, INFINITE );
                    break;
                }
                idx = 0;
            }
        }
    }

done:
    if (frames)
    {
        for (UINT i = 0; i < decoded; i++) free( frames[i] );
        free( frames );
    }
    free( delays );
    free( canvas );
    free( before );
    free( screen_buf );
    if (decoder) IWICBitmapDecoder_Release( decoder );
    if (factory) IWICImagingFactory_Release( factory );
}

static void run_ffmpeg_decoder( struct wall_decoder *d )
{
    WCHAR exe[MAX_PATH], vf[512], cmd[2048];
    WCHAR speed_str[64] = L"";
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rpipe = NULL, wpipe = NULL;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = { 0 };
    BYTE *frame_buf = NULL;
    size_t frame_bytes = (size_t)d->width * d->height * 4;
    int fps = max( 15, min( 60, d->cfg.max_fps ) );
    int speed = max( 25, min( 200, d->cfg.speed_pct ) );
    BYTE r = GetRValue( d->cfg.bg_color ), g = GetGValue( d->cfg.bg_color ), b = GetBValue( d->cfg.bg_color );

    if (!find_ffmpeg( exe, ARRAY_SIZE(exe) )) return;
    if (!(frame_buf = malloc( frame_bytes ))) return;

    if (speed != 100)
        swprintf( speed_str, ARRAY_SIZE(speed_str), L"setpts=%.4f*PTS,", 100.0 / speed );

    switch (d->cfg.fit)
    {
    case WFIT_FIT:
        swprintf( vf, ARRAY_SIZE(vf),
                  L"%sscale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2:color=0x%02x%02x%02x",
                  speed_str, d->width, d->height, d->width, d->height, r, g, b );
        break;
    case WFIT_STRETCH:
        swprintf( vf, ARRAY_SIZE(vf), L"%sscale=%d:%d", speed_str, d->width, d->height );
        break;
    case WFIT_TILE:
    case WFIT_CENTER:
        swprintf( vf, ARRAY_SIZE(vf),
                  L"%spad=max(iw\\,%d):max(ih\\,%d):(ow-iw)/2:(oh-ih)/2:color=0x%02x%02x%02x,crop=%d:%d",
                  speed_str, d->width, d->height, r, g, b, d->width, d->height );
        break;
    default: /* WFIT_FILL */
        swprintf( vf, ARRAY_SIZE(vf),
                  L"%sscale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d",
                  speed_str, d->width, d->height, d->width, d->height );
        break;
    }

    swprintf( cmd, ARRAY_SIZE(cmd),
              L"\"%s\" -nostdin -loglevel error -fflags +discardcorrupt -err_detect ignore_err -re %s-i \"%s\" -an -sn -dn -vf \"%s\" -r %d -pix_fmt bgra -f rawvideo -",
              exe, d->cfg.loop ? L"-stream_loop -1 " : L"", d->path, vf, fps );

    while (InterlockedCompareExchange( &d->running, 1, 1 ))
    {
        if (!CreatePipe( &rpipe, &wpipe, &sa, 0 )) break;
        SetHandleInformation( rpipe, HANDLE_FLAG_INHERIT, 0 );

        memset( &si, 0, sizeof(si) );
        si.cb = sizeof(si);
        memset( &pi, 0, sizeof(pi) );
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdOutput = wpipe;
        si.hStdError = GetStdHandle( STD_ERROR_HANDLE );
        si.hStdInput = NULL;

        if (!CreateProcessW( exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi ))
        {
            CloseHandle( rpipe );
            CloseHandle( wpipe );
            rpipe = NULL;
            break;
        }
        CloseHandle( wpipe );
        CloseHandle( pi.hThread );

        d->pipe_read = rpipe;
        d->child_proc = pi.hProcess;

        while (InterlockedCompareExchange( &d->running, 1, 1 ))
        {
            size_t got = 0;

            while (got < frame_bytes && InterlockedCompareExchange( &d->running, 1, 1 ))
            {
                DWORD chunk = 0;
                DWORD want = (DWORD)min( frame_bytes - got, (size_t)(1 << 20) );

                if (!ReadFile( rpipe, frame_buf + got, want, &chunk, NULL ) || !chunk)
                    goto pipe_done;
                got += chunk;
            }
            if (got == frame_bytes && InterlockedCompareExchange( &d->running, 1, 1 ))
                d->cb( (const UINT32 *)frame_buf, d->width, d->height, d->ctx );
        }

pipe_done:
        TerminateProcess( pi.hProcess, 0 );
        WaitForSingleObject( pi.hProcess, 1000 );
        CloseHandle( pi.hProcess );
        CloseHandle( rpipe );
        d->child_proc = NULL;
        d->pipe_read = NULL;
        rpipe = NULL;

        if (!d->cfg.loop)
        {
            if (InterlockedCompareExchange( &d->running, 1, 1 ))
                WaitForSingleObject( d->stop_event, INFINITE );
            break;
        }
        if (WaitForSingleObject( d->stop_event, 400 ) != WAIT_TIMEOUT)
            break;
    }

    free( frame_buf );
}

static DWORD WINAPI decoder_thread( void *arg )
{
    struct wall_decoder *d = arg;

    CoInitializeEx( NULL, COINIT_MULTITHREADED );
    if (wall_is_video_ext( d->path ))
        run_ffmpeg_decoder( d );
    else
        run_wic_decoder( d );
    CoUninitialize();
    return 0;
}

struct wall_decoder *decoder_start( const WCHAR *path, int width, int height,
                                    const struct wall_config *cfg, wall_frame_cb cb, void *ctx )
{
    struct wall_decoder *d;

    if (!path || !path[0] || width <= 0 || height <= 0 || !cb) return NULL;
    if (GetFileAttributesW( path ) == INVALID_FILE_ATTRIBUTES) return NULL;
    if (!(d = calloc( 1, sizeof(*d) ))) return NULL;
    lstrcpynW( d->path, path, ARRAY_SIZE(d->path) );
    d->width = width;
    d->height = height;
    d->cfg = *cfg;
    d->cb = cb;
    d->ctx = ctx;
    d->running = 1;
    d->stop_event = CreateEventW( NULL, TRUE, FALSE, NULL );
    d->thread = CreateThread( NULL, 0, decoder_thread, d, 0, NULL );
    if (!d->thread)
    {
        if (d->stop_event) CloseHandle( d->stop_event );
        free( d );
        return NULL;
    }
    return d;
}

void decoder_stop( struct wall_decoder *d )
{
    if (!d) return;
    InterlockedExchange( &d->running, 0 );
    if (d->stop_event) SetEvent( d->stop_event );
    if (d->child_proc) TerminateProcess( d->child_proc, 0 );
    if (d->thread)
    {
        WaitForSingleObject( d->thread, 3000 );
        CloseHandle( d->thread );
    }
    if (d->stop_event) CloseHandle( d->stop_event );
    free( d );
}


/*
 * Arctic Live Wallpaper Engine: headless background player & anti-blank guard
 *
 * Plays looped video/GIF directly behind desktop icons without creating a
 * separate app window or tray icon. Never paints or activates black key frames
 * until the first decoded frame is ready, and protects the wallpaper layer from
 * Explorer's Show Desktop / Minimize-All calls.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>

#include "arcticwall.h"

#ifndef PBT_POWERSETTINGCHANGE
#define PBT_POWERSETTINGCHANGE 0x8013
typedef struct {
    GUID PowerSetting;
    DWORD DataLength;
    UCHAR Data[1];
} WALL_POWERBROADCAST_SETTING;
#else
typedef POWERBROADCAST_SETTING WALL_POWERBROADCAST_SETTING;
#endif

#define TIMER_WATCH 1

struct wall_config g_cfg;

static HINSTANCE g_inst;
static HWND g_owner;
static HWND g_ctrl;
static HWND g_wall;
static struct wall_decoder *g_dec;

static HDC g_memdc;
static HBITMAP g_dib;
static HGDIOBJ g_oldbmp;
static UINT32 *g_bits;
static int g_w, g_h;
static CRITICAL_SECTION g_frame_cs;
static volatile LONG g_frame_pending;
static BOOL g_has_frame;

static BOOL g_auto_paused;
static BOOL g_monitor_off;
static BOOL g_refresh_progman;

static void virtual_screen_rect( int *vx, int *vy, int *vw, int *vh )
{
    *vx = GetSystemMetrics( SM_XVIRTUALSCREEN );
    *vy = GetSystemMetrics( SM_YVIRTUALSCREEN );
    *vw = GetSystemMetrics( SM_CXVIRTUALSCREEN );
    *vh = GetSystemMetrics( SM_CYVIRTUALSCREEN );
    if (*vw <= 0 || *vh <= 0)
    {
        *vx = *vy = 0;
        *vw = GetSystemMetrics( SM_CXSCREEN );
        *vh = GetSystemMetrics( SM_CYSCREEN );
    }
}

static void redraw_progman( void )
{
    HWND progman = FindWindowW( L"Progman", NULL );

    if (progman)
        RedrawWindow( progman, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN );
}

static void write_active_reg( BOOL active )
{
    HKEY key;
    DWORD val = active ? 1 : 0;

    if (!RegCreateKeyExW( HKEY_CURRENT_USER, WALL_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL ))
    {
        RegSetValueExW( key, L"Active", 0, REG_DWORD, (const BYTE *)&val, sizeof(val) );
        RegCloseKey( key );
    }
    SendNotifyMessageW( HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETDESKWALLPAPER, 0 );
}

static void ensure_wall_visible( void )
{
    int vx, vy, vw, vh;
    DWORD one = 1;
    RECT wr;
    BOOL dirty_rect = TRUE;

    if (!g_wall || !g_cfg.active || !g_has_frame) return;
    virtual_screen_rect( &vx, &vy, &vw, &vh );

    if (IsIconic( g_wall ))
    {
        WINDOWPLACEMENT wp = { sizeof(wp) };
        wp.showCmd = SW_SHOWNOACTIVATE;
        SetRect( &wp.rcNormalPosition, vx, vy, vx + vw, vy + vh );
        SetWindowPlacement( g_wall, &wp );
        LONG_PTR style = GetWindowLongPtrW( g_wall, GWL_STYLE );
        if (style & WS_MINIMIZE)
            SetWindowLongPtrW( g_wall, GWL_STYLE, style & ~WS_MINIMIZE );
    }

    if (GetWindowRect( g_wall, &wr ))
        dirty_rect = (wr.left != vx || wr.top != vy || (wr.right - wr.left) != vw || (wr.bottom - wr.top) != vh);

    if (!IsWindowVisible( g_wall ) || dirty_rect || IsIconic( g_wall ))
    {
        SetWindowPos( g_wall, HWND_BOTTOM, vx, vy, vw, vh, SWP_NOACTIVATE | SWP_SHOWWINDOW );
        DwmSetWindowAttribute( g_wall, DWMWA_ARCTIC_WALLPAPER, &one, sizeof(one) );
        InvalidateRect( g_wall, NULL, FALSE );
        redraw_progman();
    }
}

static void resize_canvas( int w, int h )
{
    BITMAPINFO info = { { sizeof(info.bmiHeader), w, -h, 1, 32, BI_RGB } };
    HBITMAP bmp;
    void *bits = NULL;

    if (w <= 0 || h <= 0) return;
    EnterCriticalSection( &g_frame_cs );
    if (g_w == w && g_h == h && g_dib) { LeaveCriticalSection( &g_frame_cs ); return; }
    if (!g_memdc) g_memdc = CreateCompatibleDC( NULL );
    bmp = CreateDIBSection( NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0 );
    if (bmp && g_memdc)
    {
        HGDIOBJ prev = SelectObject( g_memdc, bmp );
        if (g_dib) DeleteObject( g_dib );
        else g_oldbmp = prev;
        g_dib = bmp;
        g_bits = (UINT32 *)bits;
        g_w = w;
        g_h = h;
        g_has_frame = FALSE;
    }
    else if (bmp)
    {
        DeleteObject( bmp );
    }
    LeaveCriticalSection( &g_frame_cs );
}

static void on_frame_cb( const UINT32 *bgra, int width, int height, void *ctx )
{
    BOOL first;

    EnterCriticalSection( &g_frame_cs );
    if (g_bits && width == g_w && height == g_h)
    {
        memcpy( g_bits, bgra, (size_t)width * height * 4 );
        first = !g_has_frame;
        g_has_frame = TRUE;
    }
    else
    {
        first = FALSE;
    }
    LeaveCriticalSection( &g_frame_cs );

    if (first) g_refresh_progman = TRUE;
    if (g_wall && !InterlockedExchange( &g_frame_pending, 1 ))
        PostMessageW( g_wall, WM_WALL_FRAME, 0, 0 );
}

static void stop_decoder( void )
{
    if (g_dec)
    {
        decoder_stop( g_dec );
        g_dec = NULL;
    }
}

static void start_decoder( void )
{
    int vx, vy, vw, vh;

    stop_decoder();
    if (!g_cfg.active || !g_cfg.path[0] || g_auto_paused) return;
    if (GetFileAttributesW( g_cfg.path ) == INVALID_FILE_ATTRIBUTES) return;

    virtual_screen_rect( &vx, &vy, &vw, &vh );
    resize_canvas( vw, vh );
    if (g_has_frame)
        ensure_wall_visible();
    g_dec = decoder_start( g_cfg.path, vw, vh, &g_cfg, on_frame_cb, NULL );
}

/**********************************************************************
 *          Smart Auto-Pause detection
 */

struct cover_check
{
    RECT monitor;
    BOOL covered;
};

static BOOL CALLBACK enum_cover_proc( HWND hwnd, LPARAM lparam )
{
    struct cover_check *cc = (struct cover_check *)lparam;
    WCHAR cls[64];
    LONG style, ex;
    DWORD cloaked = 0;
    RECT wr, inter;

    if (!IsWindowVisible( hwnd ) || IsIconic( hwnd )) return TRUE;
    style = GetWindowLongW( hwnd, GWL_STYLE );
    ex = GetWindowLongW( hwnd, GWL_EXSTYLE );
    if ((style & WS_CHILD) || (ex & WS_EX_TOOLWINDOW)) return TRUE;
    if (SUCCEEDED(DwmGetWindowAttribute( hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked) )) && cloaked) return TRUE;
    if (!GetClassNameW( hwnd, cls, ARRAY_SIZE(cls) )) return TRUE;
    if (!wcscmp( cls, L"Progman" ) || !wcscmp( cls, L"WorkerW" ) || !wcscmp( cls, L"Shell_TrayWnd" ) ||
        !wcscmp( cls, WALL_CLASS ) || !wcscmp( cls, WALL_CTRL_CLASS ) || !wcscmp( cls, L"ArcticDesktopWidget" ))
        return TRUE;

    if (!GetWindowRect( hwnd, &wr )) return TRUE;
    if (!IntersectRect( &inter, &wr, &cc->monitor )) return TRUE;

    int mw = cc->monitor.right - cc->monitor.left, mh = cc->monitor.bottom - cc->monitor.top;
    int iw = inter.right - inter.left, ih = inter.bottom - inter.top;
    if (mw > 0 && mh > 0 && (INT64)iw * ih * 100 >= (INT64)mw * mh * 95)
    {
        cc->covered = TRUE;
        return FALSE;
    }
    return TRUE;
}

static BOOL should_auto_pause( void )
{
    BOOL saver = FALSE;

    if (g_monitor_off) return TRUE;
    if (SystemParametersInfoW( SPI_GETSCREENSAVERRUNNING, 0, &saver, 0 ) && saver) return TRUE;

    if (g_cfg.pause_battery)
    {
        SYSTEM_POWER_STATUS sps;
        if (GetSystemPowerStatus( &sps ) && sps.ACLineStatus == 0) return TRUE;
    }

    if (g_cfg.pause_fullscreen)
    {
        struct cover_check cc = { { 0, 0, GetSystemMetrics( SM_CXSCREEN ), GetSystemMetrics( SM_CYSCREEN ) }, FALSE };
        EnumWindows( enum_cover_proc, (LPARAM)&cc );
        if (cc.covered) return TRUE;
    }
    return FALSE;
}

/**********************************************************************
 *          Public player controls
 */

BOOL player_apply( const WCHAR *path, int fit )
{
    if (!path || !path[0] || GetFileAttributesW( path ) == INVALID_FILE_ATTRIBUTES) return FALSE;
    config_load( &g_cfg );
    lstrcpynW( g_cfg.path, path, ARRAY_SIZE(g_cfg.path) );
    if (fit >= 0 && fit < WFIT_COUNT) g_cfg.fit = fit;
    g_cfg.active = TRUE;
    g_cfg.autostart = TRUE;
    g_auto_paused = FALSE;
    config_save( &g_cfg );
    wall_refresh_autostart( TRUE );
    wall_history_add( g_cfg.path );

    start_decoder();
    g_auto_paused = should_auto_pause();
    if (g_auto_paused && !g_has_frame)
    {
        /* Still decode frame 1 once even if covered so returning to desktop is instant */
        g_auto_paused = FALSE;
    }
    write_active_reg( TRUE );
    return TRUE;
}

void player_stop( void )
{
    DWORD zero = 0;

    stop_decoder();
    g_cfg.active = FALSE;
    g_auto_paused = FALSE;
    g_has_frame = FALSE;
    config_save( &g_cfg );
    if (g_wall)
    {
        DwmSetWindowAttribute( g_wall, DWMWA_ARCTIC_WALLPAPER, &zero, sizeof(zero) );
        ShowWindow( g_wall, SW_HIDE );
    }
    write_active_reg( FALSE );
    redraw_progman();
}

static void set_auto_paused( BOOL paused )
{
    g_auto_paused = paused;
    if (!g_cfg.active) return;
    if (paused) stop_decoder();
    else if (!g_dec) start_decoder();
}

void player_apply_config( const struct wall_config *cfg )
{
    BOOL need_restart = (cfg->fit != g_cfg.fit || cfg->loop != g_cfg.loop ||
                         cfg->speed_pct != g_cfg.speed_pct || cfg->max_fps != g_cfg.max_fps ||
                         cfg->bg_color != g_cfg.bg_color ||
                         wcsicmp( cfg->path, g_cfg.path ) != 0);
    g_cfg = *cfg;
    config_save( &g_cfg );
    wall_refresh_autostart( g_cfg.autostart );
    if (g_cfg.active && need_restart && !g_auto_paused)
        start_decoder();
}

/**********************************************************************
 *          Window procedures (wallpaper & controller)
 */

static LRESULT CALLBACK wall_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch (msg)
    {
    case WM_SYSCOMMAND:
    {
        UINT cmd = (UINT)(wparam & 0xfff0u);
        if (cmd == SC_MINIMIZE || cmd == SC_MAXIMIZE || cmd == SC_CLOSE) return 0;
        break;
    }

    case WM_WINDOWPOSCHANGING:
    {
        WINDOWPOS *wp = (WINDOWPOS *)lparam;
        if (!(wp->flags & SWP_NOZORDER)) wp->hwndInsertAfter = HWND_BOTTOM;
        if (g_cfg.active && g_has_frame)
        {
            wp->flags &= ~SWP_HIDEWINDOW;
            if ((!(wp->flags & SWP_NOMOVE) && wp->x < -10000) ||
                (!(wp->flags & SWP_NOSIZE) && (wp->cx < 32 || wp->cy < 32)))
            {
                int vx, vy, vw, vh;
                virtual_screen_rect( &vx, &vy, &vw, &vh );
                wp->x = vx; wp->y = vy; wp->cx = vw; wp->cy = vh;
            }
        }
        return 0;
    }

    case WM_SIZE:
        if (wparam == SIZE_MINIMIZED && g_cfg.active && g_has_frame)
            PostMessageW( hwnd, WM_WALL_RESTORE, 0, 0 );
        return 0;

    case WM_WALL_RESTORE:
        ensure_wall_visible();
        return 0;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_SETCURSOR:
        SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_ARROW ) );
        return TRUE;

    case WM_NCHITTEST:
        return HTTRANSPARENT;

    case WM_WALL_FRAME:
        InterlockedExchange( &g_frame_pending, 0 );
        if (g_cfg.active && g_has_frame && !IsWindowVisible( hwnd ))
            ensure_wall_visible();
        InvalidateRect( hwnd, NULL, FALSE );
        UpdateWindow( hwnd );
        if (g_refresh_progman)
        {
            g_refresh_progman = FALSE;
            redraw_progman();
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint( hwnd, &ps );
        EnterCriticalSection( &g_frame_cs );
        if (g_has_frame && g_memdc && g_dib)
            BitBlt( hdc, 0, 0, g_w, g_h, g_memdc, 0, 0, SRCCOPY );
        LeaveCriticalSection( &g_frame_cs );
        EndPaint( hwnd, &ps );
        return 0;
    }
    }
    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

static LRESULT CALLBACK ctrl_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch (msg)
    {
    case WM_DISPLAYCHANGE:
        if (g_cfg.active) start_decoder();
        return 0;

    case WM_POWERBROADCAST:
        if (wparam == PBT_APMSUSPEND)
            g_monitor_off = TRUE;
        else if (wparam == PBT_APMRESUMESUSPEND || wparam == PBT_APMRESUMEAUTOMATIC)
            g_monitor_off = FALSE;
        else if (wparam == PBT_POWERSETTINGCHANGE && lparam)
        {
            const WALL_POWERBROADCAST_SETTING *ps = (const WALL_POWERBROADCAST_SETTING *)lparam;
            if (ps->DataLength >= sizeof(DWORD))
                g_monitor_off = (*(const DWORD *)ps->Data == 0);
        }
        return TRUE;

    case WM_TIMER:
        if (wparam == TIMER_WATCH && g_cfg.active)
        {
            ensure_wall_visible();
            if (g_has_frame)
            {
                BOOL ap = should_auto_pause();
                if (ap != g_auto_paused)
                    set_auto_paused( ap );
            }
        }
        return 0;

    case WM_COPYDATA:
    {
        const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *)lparam;
        if (cds && cds->cbData == sizeof(struct wall_ipc_msg))
        {
            const struct wall_ipc_msg *m = cds->lpData;
            switch (m->cmd)
            {
            case WCMD_APPLY:
                player_apply( m->path, m->fit );
                break;
            case WCMD_STOP:
                player_stop();
                break;
            case WCMD_RELOAD_CFG:
            {
                struct wall_config next;
                config_load( &next );
                if (!next.active) player_stop();
                else player_apply_config( &next );
                break;
            }
            }
        }
        return TRUE;
    }

    case WM_DESTROY:
        player_shutdown();
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

BOOL player_init( HINSTANCE inst )
{
    WNDCLASSW wc_wall = { 0 }, wc_ctrl = { 0 };

    g_inst = inst;
    InitializeCriticalSection( &g_frame_cs );
    config_load( &g_cfg );

    wc_wall.lpfnWndProc = wall_proc;
    wc_wall.hInstance = inst;
    wc_wall.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    wc_wall.lpszClassName = WALL_CLASS;
    RegisterClassW( &wc_wall );

    wc_ctrl.lpfnWndProc = ctrl_proc;
    wc_ctrl.hInstance = inst;
    wc_ctrl.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    wc_ctrl.lpszClassName = WALL_CTRL_CLASS;
    RegisterClassW( &wc_ctrl );

    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_ARROW ) );

    g_ctrl = CreateWindowExW( 0, WALL_CTRL_CLASS, L"ArcticWallpaperCtrl", 0, 0, 0, 0, 0,
                              HWND_MESSAGE, NULL, inst, NULL );
    if (!g_ctrl) return FALSE;

    /* Hidden unshown owner stops Explorer MinimizeAll / Win+D from targeting g_wall */
    g_owner = CreateWindowExW( WS_EX_TOOLWINDOW, L"Static", L"", WS_POPUP,
                               -32000, -32000, 1, 1, NULL, NULL, inst, NULL );

    g_wall = CreateWindowExW( WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED,
                              WALL_CLASS, L"", WS_POPUP, 0, 0, 1, 1,
                              g_owner, NULL, inst, NULL );
    if (g_wall)
        SetLayeredWindowAttributes( g_wall, 0, 255, LWA_ALPHA );

    SetTimer( g_ctrl, TIMER_WATCH, 500, NULL );

    if (g_cfg.active && g_cfg.path[0] && GetFileAttributesW( g_cfg.path ) != INVALID_FILE_ATTRIBUTES)
    {
        write_active_reg( TRUE );
        start_decoder();
    }
    else if (g_cfg.active)
    {
        g_cfg.active = FALSE;
        config_save( &g_cfg );
        write_active_reg( FALSE );
    }
    return TRUE;
}

void player_shutdown( void )
{
    stop_decoder();
    if (g_ctrl) KillTimer( g_ctrl, TIMER_WATCH );
    if (g_wall)
    {
        DestroyWindow( g_wall );
        g_wall = NULL;
    }
    if (g_owner)
    {
        DestroyWindow( g_owner );
        g_owner = NULL;
    }
    EnterCriticalSection( &g_frame_cs );
    if (g_memdc)
    {
        if (g_oldbmp) SelectObject( g_memdc, g_oldbmp );
        DeleteDC( g_memdc );
        g_memdc = NULL;
    }
    if (g_dib) { DeleteObject( g_dib ); g_dib = NULL; }
    g_bits = NULL;
    g_has_frame = FALSE;
    LeaveCriticalSection( &g_frame_cs );
}

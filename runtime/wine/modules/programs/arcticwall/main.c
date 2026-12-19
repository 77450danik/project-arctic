/*
 * Arctic Live Wallpaper Engine: entry point, configuration & IPC dispatch
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>

#include "arcticwall.h"

static BOOL has_ext( const WCHAR *path, const WCHAR *const *exts, int n )
{
    const WCHAR *dot = path ? wcsrchr( path, '.' ) : NULL;

    if (!dot || !dot[1]) return FALSE;
    for (int i = 0; i < n; i++)
        if (!wcsicmp( dot, exts[i] )) return TRUE;
    return FALSE;
}

BOOL wall_is_video_ext( const WCHAR *path )
{
    static const WCHAR *const exts[] = { L".mp4", L".m4v", L".mov", L".webm", L".mkv", L".avi", L".wmv", L".flv" };
    return has_ext( path, exts, ARRAY_SIZE(exts) );
}

BOOL wall_is_gif_ext( const WCHAR *path )
{
    static const WCHAR *const exts[] = { L".gif", L".webp" };
    return has_ext( path, exts, ARRAY_SIZE(exts) );
}

BOOL wall_is_animated_ext( const WCHAR *path )
{
    return wall_is_video_ext( path ) || wall_is_gif_ext( path );
}

BOOL wall_is_supported_ext( const WCHAR *path )
{
    static const WCHAR *const img_exts[] = { L".jpg", L".jpeg", L".png", L".bmp", L".tif", L".tiff", L".heic", L".heif", L".wdp", L".jxr" };
    return wall_is_animated_ext( path ) || has_ext( path, img_exts, ARRAY_SIZE(img_exts) );
}

void wall_history_add( const WCHAR *path )
{
    WCHAR list[6][MAX_PATH];
    UINT count = 0, out = 1;
    HKEY key;

    if (!path || !path[0]) return;
    lstrcpynW( list[0], path, MAX_PATH );
    for (UINT i = 0; i < 5; i++)
    {
        WCHAR name[32];
        DWORD sz = MAX_PATH * sizeof(WCHAR);

        swprintf( name, ARRAY_SIZE(name), L"BackgroundHistoryPath%u", i );
        if (!RegGetValueW( HKEY_CURRENT_USER, WALLPAPERS_KEY, name, RRF_RT_REG_SZ, NULL, list[1 + count], &sz ) &&
            list[1 + count][0] && GetFileAttributesW( list[1 + count] ) != INVALID_FILE_ATTRIBUTES)
            count++;
    }
    if (!RegCreateKeyExW( HKEY_CURRENT_USER, WALLPAPERS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL ))
    {
        DWORD bg_type = 0;
        for (UINT i = 1; i <= count && out < 5; i++)
            if (wcsicmp( list[i], path )) lstrcpynW( list[out++], list[i], MAX_PATH );
        for (UINT i = 0; i < 5; i++)
        {
            WCHAR name[32];
            swprintf( name, ARRAY_SIZE(name), L"BackgroundHistoryPath%u", i );
            if (i < out)
                RegSetValueExW( key, name, 0, REG_SZ, (const BYTE *)list[i], (lstrlenW( list[i] ) + 1) * sizeof(WCHAR) );
            else
                RegDeleteValueW( key, name );
        }
        RegSetValueExW( key, L"BackgroundType", 0, REG_DWORD, (const BYTE *)&bg_type, sizeof(bg_type) );
        RegCloseKey( key );
    }
}

static DWORD reg_dword( HKEY key, const WCHAR *name, DWORD def )
{
    DWORD val = def, sz = sizeof(val);
    if (RegQueryValueExW( key, name, NULL, NULL, (BYTE *)&val, &sz )) return def;
    return val;
}

void config_load( struct wall_config *cfg )
{
    HKEY key;
    DWORD sz;
    WCHAR color_str[32] = L"";

    memset( cfg, 0, sizeof(*cfg) );
    cfg->fit = WFIT_FILL;
    cfg->loop = TRUE;
    cfg->speed_pct = 100;
    cfg->max_fps = 30;
    cfg->pause_fullscreen = TRUE;
    cfg->autostart = TRUE;
    cfg->bg_color = GetSysColor( COLOR_BACKGROUND );

    sz = sizeof(color_str);
    if (!RegGetValueW( HKEY_CURRENT_USER, L"Control Panel\\Colors", L"Background", RRF_RT_REG_SZ, NULL, color_str, &sz ))
    {
        int r = 0, g = 0, b = 0;
        if (swscanf( color_str, L"%d %d %d", &r, &g, &b ) == 3)
            cfg->bg_color = RGB( max( 0, min( 255, r ) ), max( 0, min( 255, g ) ), max( 0, min( 255, b ) ) );
    }

    if (RegOpenKeyExW( HKEY_CURRENT_USER, WALL_KEY, 0, KEY_QUERY_VALUE, &key )) return;
    cfg->active = reg_dword( key, L"Active", 0 ) != 0;
    cfg->fit = min( (int)reg_dword( key, L"Fit", WFIT_FILL ), WFIT_COUNT - 1 );
    cfg->loop = reg_dword( key, L"Loop", 1 ) != 0;
    cfg->speed_pct = max( 25, min( 200, (int)reg_dword( key, L"Speed", 100 ) ) );
    cfg->max_fps = max( 15, min( 60, (int)reg_dword( key, L"MaxFps", 30 ) ) );
    cfg->pause_fullscreen = reg_dword( key, L"PauseFullscreen", 1 ) != 0;
    cfg->pause_battery = reg_dword( key, L"PauseBattery", 0 ) != 0;
    cfg->autostart = reg_dword( key, L"AutoStart", 1 ) != 0;

    sz = sizeof(cfg->path);
    if (RegQueryValueExW( key, L"Path", NULL, NULL, (BYTE *)cfg->path, &sz )) cfg->path[0] = 0;
    RegCloseKey( key );
}

void config_save( const struct wall_config *cfg )
{
    HKEY key;
    DWORD v;

    if (RegCreateKeyExW( HKEY_CURRENT_USER, WALL_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL )) return;
    v = cfg->active ? 1 : 0;           RegSetValueExW( key, L"Active", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = (DWORD)cfg->fit;               RegSetValueExW( key, L"Fit", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = cfg->loop ? 1 : 0;             RegSetValueExW( key, L"Loop", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = (DWORD)cfg->speed_pct;         RegSetValueExW( key, L"Speed", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = (DWORD)cfg->max_fps;           RegSetValueExW( key, L"MaxFps", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = cfg->pause_fullscreen ? 1 : 0; RegSetValueExW( key, L"PauseFullscreen", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = cfg->pause_battery ? 1 : 0;    RegSetValueExW( key, L"PauseBattery", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    v = cfg->autostart ? 1 : 0;        RegSetValueExW( key, L"AutoStart", 0, REG_DWORD, (BYTE *)&v, sizeof(v) );
    RegSetValueExW( key, L"Path", 0, REG_SZ, (BYTE *)cfg->path, (lstrlenW( cfg->path ) + 1) * sizeof(WCHAR) );
    RegCloseKey( key );
}

void wall_refresh_autostart( BOOL enabled )
{
    HKEY key;
    WCHAR exe[MAX_PATH], val[MAX_PATH + 16];

    if (RegCreateKeyExW( HKEY_CURRENT_USER, WALL_RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL )) return;
    if (enabled)
    {
        GetModuleFileNameW( NULL, exe, ARRAY_SIZE(exe) );
        swprintf( val, ARRAY_SIZE(val), L"\"%s\" --daemon", exe );
        RegSetValueExW( key, WALL_RUN_NAME, 0, REG_SZ, (BYTE *)val, (lstrlenW( val ) + 1) * sizeof(WCHAR) );
    }
    else
    {
        RegDeleteValueW( key, WALL_RUN_NAME );
    }
    RegCloseKey( key );
}

static BOOL send_ipc( DWORD cmd, const WCHAR *path, int fit )
{
    HWND target = FindWindowW( WALL_CTRL_CLASS, NULL );
    struct wall_ipc_msg msg = { cmd, fit };
    COPYDATASTRUCT cds = { 0, sizeof(msg), &msg };

    if (!target) return FALSE;
    if (path) lstrcpynW( msg.path, path, ARRAY_SIZE(msg.path) );
    SendMessageW( target, WM_COPYDATA, 0, (LPARAM)&cds );
    return TRUE;
}

static void stop_wallpaper_offline( void )
{
    struct wall_config cfg;
    HKEY key;

    config_load( &cfg );
    cfg.active = FALSE;
    config_save( &cfg );
    if (RegCreateKeyExW( HKEY_CURRENT_USER, WALL_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL ) == ERROR_SUCCESS)
    {
        DWORD zero = 0;
        RegSetValueExW( key, L"Active", 0, REG_DWORD, (BYTE *)&zero, sizeof(zero) );
        RegCloseKey( key );
    }
}

static BOOL set_static_wallpaper( const WCHAR *path )
{
    static const WCHAR fill_style[] = L"10", no_tile[] = L"0";
    WCHAR full[MAX_PATH];

    if (!path || !path[0] || GetFileAttributesW( path ) == INVALID_FILE_ATTRIBUTES) return FALSE;
    if (!GetFullPathNameW( path, ARRAY_SIZE(full), full, NULL )) lstrcpynW( full, path, ARRAY_SIZE(full) );
    if (!send_ipc( WCMD_STOP, NULL, -1 )) stop_wallpaper_offline();
    RegSetKeyValueW( HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallpaperStyle", REG_SZ, fill_style, sizeof(fill_style) );
    RegSetKeyValueW( HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"TileWallpaper", REG_SZ, no_tile, sizeof(no_tile) );
    wall_history_add( full );
    return SystemParametersInfoW( SPI_SETDESKWALLPAPER, 0, full, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE );
}

static void open_background_settings( void )
{
    ShellExecuteW( NULL, L"open", L"rundll32.exe", L"displaycpl.dll,ShowDisplay background", NULL, SW_SHOWNORMAL );
}

int WINAPI wWinMain( HINSTANCE instance, HINSTANCE prev, WCHAR *cmdline, int show )
{
    int argc = 0;
    WCHAR **argv = CommandLineToArgvW( GetCommandLineW(), &argc );
    BOOL opt_daemon = FALSE, opt_stop = FALSE, opt_reload = FALSE;
    const WCHAR *apply_path = NULL;
    HANDLE mutex;
    MSG msg;

    for (int i = 1; i < argc; i++)
    {
        if (!wcsicmp( argv[i], L"--daemon" )) opt_daemon = TRUE;
        else if (!wcsicmp( argv[i], L"--stop" )) opt_stop = TRUE;
        else if (!wcsicmp( argv[i], L"--reload" )) opt_reload = TRUE;
        else if (!wcsicmp( argv[i], L"--apply" ) && i + 1 < argc) apply_path = argv[++i];
        else if (argv[i][0] != '-' && GetFileAttributesW( argv[i] ) != INVALID_FILE_ATTRIBUTES)
            apply_path = argv[i];
    }

    if (!opt_daemon && !opt_stop && !opt_reload && !apply_path)
    {
        open_background_settings();
        LocalFree( argv );
        return 0;
    }

    if (opt_stop)
    {
        if (!send_ipc( WCMD_STOP, NULL, -1 ))
        {
            stop_wallpaper_offline();
            SystemParametersInfoW( SPI_SETDESKWALLPAPER, 0, NULL, SPIF_SENDCHANGE );
        }
        LocalFree( argv );
        return 0;
    }

    if (opt_reload)
    {
        send_ipc( WCMD_RELOAD_CFG, NULL, -1 );
        LocalFree( argv );
        return 0;
    }

    mutex = CreateMutexW( NULL, TRUE, WALL_MUTEX );
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (apply_path)
        {
            if (wall_is_animated_ext( apply_path )) send_ipc( WCMD_APPLY, apply_path, -1 );
            else set_static_wallpaper( apply_path );
        }
        CloseHandle( mutex );
        LocalFree( argv );
        return 0;
    }

    if (apply_path && !wall_is_animated_ext( apply_path ))
    {
        set_static_wallpaper( apply_path );
        if (mutex) CloseHandle( mutex );
        LocalFree( argv );
        return 0;
    }

    CoInitializeEx( NULL, COINIT_APARTMENTTHREADED );

    if (!player_init( instance ))
    {
        if (mutex) CloseHandle( mutex );
        LocalFree( argv );
        CoUninitialize();
        return 1;
    }

    if (apply_path)
    {
        player_apply( apply_path, -1 );
    }
    else if (opt_daemon && !g_cfg.active)
    {
        player_shutdown();
        if (mutex) CloseHandle( mutex );
        LocalFree( argv );
        CoUninitialize();
        return 0;
    }

    while (GetMessageW( &msg, NULL, 0, 0 ))
    {
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }

    player_shutdown();
    if (mutex) CloseHandle( mutex );
    LocalFree( argv );
    CoUninitialize();
    return 0;
}

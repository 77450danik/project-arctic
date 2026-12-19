/*
 * Arctic Live Wallpaper Engine
 *
 * System background service playing looped GIF/WebP (via WIC) and video
 * files (MP4/M4V/MOV/WebM/MKV/AVI/WMV via ffmpeg.exe) behind desktop icons
 * (DWMWA_ARCTIC_WALLPAPER), controlled through Settings (displaycpl) and
 * File Explorer's context menu.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __ARCTICWALL_H
#define __ARCTICWALL_H

#define IDI_ARCTICWALL 1

#ifndef RC_INVOKED

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include "wine/arctic_dwm.h"

#define WALL_KEY         L"Software\\Arctic\\Wallpaper"
#define WALL_RUN_KEY     L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define WALL_RUN_NAME    L"ArcticWallpaper"
#define WALLPAPERS_KEY   L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers"

#define WALL_CLASS       L"ArcticLiveWallpaper"
#define WALL_CTRL_CLASS  L"ArcticLiveWallpaperCtrl"
#define WALL_MUTEX       L"Local\\ArcticWallpaperDaemon"

/* Matches displaycpl's FIT_* enum 1:1 */
enum wall_fit
{
    WFIT_FILL = 0,
    WFIT_FIT,
    WFIT_STRETCH,
    WFIT_TILE,
    WFIT_CENTER,
    WFIT_COUNT
};

struct wall_config
{
    BOOL     active;
    WCHAR    path[MAX_PATH];
    int      fit;
    BOOL     loop;
    int      speed_pct;          /* 25..200, default 100 */
    int      max_fps;            /* 15..60, default 30 */
    BOOL     pause_fullscreen;
    BOOL     pause_battery;
    BOOL     autostart;
    COLORREF bg_color;
};

/* IPC commands over WM_COPYDATA to WALL_CTRL_CLASS */
enum wall_cmd
{
    WCMD_APPLY = 1,
    WCMD_STOP = 2,
    WCMD_RELOAD_CFG = 3,
};

struct wall_ipc_msg
{
    DWORD cmd;
    int   fit;
    WCHAR path[MAX_PATH];
};

/* Custom window messages */
#define WM_WALL_FRAME         (WM_APP + 1)
#define WM_WALL_RESTORE       (WM_APP + 2)

#ifndef IDI_ARCTICWALL
#define IDI_ARCTICWALL 1
#endif

/* Config & helpers (main.c) */
void config_load( struct wall_config *cfg );
void config_save( const struct wall_config *cfg );
BOOL wall_is_video_ext( const WCHAR *path );
BOOL wall_is_gif_ext( const WCHAR *path );
BOOL wall_is_animated_ext( const WCHAR *path );
BOOL wall_is_supported_ext( const WCHAR *path );
void wall_refresh_autostart( BOOL enabled );
void wall_history_add( const WCHAR *path );

/* Decoder (decoder.c) */
struct wall_decoder;
typedef void (*wall_frame_cb)( const UINT32 *bgra, int width, int height, void *ctx );

struct wall_decoder *decoder_start( const WCHAR *path, int width, int height,
                                    const struct wall_config *cfg, wall_frame_cb cb, void *ctx );
void decoder_stop( struct wall_decoder *dec );

/* Player daemon (player.c) */
extern struct wall_config g_cfg;
BOOL player_init( HINSTANCE inst );
void player_shutdown( void );
BOOL player_apply( const WCHAR *path, int fit );
void player_stop( void );
void player_apply_config( const struct wall_config *cfg );

#endif /* !RC_INVOKED */

#endif /* __ARCTICWALL_H */

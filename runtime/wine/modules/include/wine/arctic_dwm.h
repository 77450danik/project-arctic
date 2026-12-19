/*
 * What programs tell dwm.exe about their windows
 *
 * In Windows, dwmapi.dll talks to the Desktop Window Manager over ALPC. In
 * Arctic, dwm.exe keeps a table in a shared section instead: dwmapi.dll and
 * user32.dll write window attributes (DwmSetWindowAttribute,
 * SetWindowCompositionAttribute) and thumbnails (DwmRegisterThumbnail) into
 * it, and dwm.exe reads it whenever the serial moves. Rows of windows that
 * are gone are dropped by dwm.exe.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_ARCTIC_DWM_H
#define __WINE_ARCTIC_DWM_H

#define ARCTIC_DWM_SECTION     L"Global\\__arctic_dwm"
#define ARCTIC_DWM_VERSION     5

/* When the screen shows a new frame, as dwm.exe learns it from the display:
 * what DwmGetCompositionTimingInfo and DwmFlush give programs (Chrome paces
 * its frames by them, Task View its animation), in QueryPerformanceCounter
 * units. Written at every vertical blank of the primary monitor; seq is odd
 * while it is written. */
#define ARCTIC_DWM_TIMING_SECTION L"Global\\__arctic_dwm_timing"

struct arctic_dwm_timing
{
    volatile LONG  seq;
    UINT32         version;      /* 1 */
    volatile INT64 vblank;       /* QPC of the last vertical blank */
    volatile INT64 period;       /* QPC ticks one refresh takes */
    volatile UINT64 count;       /* vertical blanks so far */
};
#define ARCTIC_DWM_MAX_ENTRIES 512

/* how a window comes and goes, beyond what dwm.exe picks from its style */
#define ARCTIC_TRANSITION_DEFAULT  0
#define ARCTIC_TRANSITION_NONE     1
#define ARCTIC_TRANSITION_FADE     2  /* opacity only */
#define ARCTIC_TRANSITION_SLIDE_UP 3  /* from below, as the Start menu */
#define ARCTIC_TRANSITION_START10  4  /* further from below and quicker to slow, as Windows 10's Start menu */
#define ARCTIC_TRANSITION_START11  5  /* from below, slowing into place, as Windows 11's Start menu */
#define ARCTIC_TRANSITION_FROM_LEFT 6 /* from the left, slowing into place, as Windows 11's widgets */
#define ARCTIC_TRANSITION_FROM_RIGHT 7 /* ... from the right */

/* DWMWA_WINDOW_CORNER_PREFERENCE beyond DWMWCP_*: rounded by this many
 * pixels at 100% (Windows 11's Start menu: 8) */
#define ARCTIC_CORNER_RADIUS(px)   (0x100 | (px))
/* the taskbar's flyouts (sound, network, battery, notifications and the
 * calendar), rounded as Windows 11 rounds its quick settings */
#define ARCTIC_FLYOUT_CORNER       ARCTIC_CORNER_RADIUS(8)
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

/* the private DWMWINDOWATTRIBUTE that sets it */
#define DWMWA_ARCTIC_TRANSITION    0x1000
/* the private DWMWINDOWATTRIBUTE the taskbar sets on each window: the screen
 * rectangle of its button, where the window goes when it is minimized */
#define DWMWA_ARCTIC_MINIMIZE_RECT 0x1001
/* the private DWMWINDOWATTRIBUTE through which user32 hands over
 * SetWindowCompositionAttribute(WCA_ACCENT_POLICY): an ACCENT_POLICY */
#define DWMWA_ARCTIC_ACCENT        0x1002
/* the private DWMWINDOWATTRIBUTE of how strongly the backdrop blurs: a
 * DWORD 1-100, 0 for what dwm.exe does by default */
#define DWMWA_ARCTIC_BLUR          0x1003
/* the private DWMWINDOWATTRIBUTE of a window with a backdrop drawn dark on
 * white, as in the light theme: a DWORD, TRUE when white shows the backdrop
 * (LAYER_KEYED_LIGHT of dwm.exe), FALSE when black does (the default) */
#define DWMWA_ARCTIC_LIGHT         0x1004
/* the private DWMWINDOWATTRIBUTE uxtheme sets on a window whose title bar
 * it draws over a backdrop (desk.cpl, Personalization): a struct
 * arctic_caption, height 0 for none. Only those rows are keyed; the rest
 * of the window stays as it is drawn. */
#define DWMWA_ARCTIC_CAPTION       0x1005
/* the private DWMWINDOWATTRIBUTE of how far the window's backdrop (blur and
 * tint) has faded: a DWORD 0-255, 0 for none; what the window draws and its
 * thumbnails stay (Task View fades its backdrop as its pictures fly back) */
#define DWMWA_ARCTIC_BACKDROP_FADE 0x1006
/* the private DWMWINDOWATTRIBUTE of the line on the taskbar's edge that faces
 * the screen: a DWORD 0xAABBGGRR, 0 for Windows 11's own (#66757575); a
 * colour with alpha 0 draws none */
#define DWMWA_ARCTIC_EDGE          0x1007
/* live wallpaper support: 1 on the wallpaper player window (placed at the
 * bottom behind desktop icons); 2 on the desktop shell window (Progman) so
 * its RGB(1,2,3) background key becomes transparent over the live layer */
#define DWMWA_ARCTIC_WALLPAPER     0x1008

struct arctic_caption
{
    UINT32 height;           /* the window's rows from its top that are its title bar */
    UINT32 accent;           /* ARCTIC_ACCENT_*: what shows behind them */
    UINT32 color;            /* 0xAABBGGRR, the tint */
    UINT32 blur;             /* 1-100, as DWMWA_ARCTIC_BLUR */
    UINT32 light;            /* drawn dark on white: white shows the backdrop */
};

struct arctic_accent_policy
{
    UINT32 state;            /* ARCTIC_ACCENT_* */
    UINT32 flags;
    UINT32 gradient_color;   /* 0xAABBGGRR */
    UINT32 animation_id;
};

/* ACCENT_STATE of SetWindowCompositionAttribute(WCA_ACCENT_POLICY) */
#define ARCTIC_ACCENT_DISABLED                 0
#define ARCTIC_ACCENT_ENABLE_GRADIENT          1
#define ARCTIC_ACCENT_ENABLE_TRANSPARENTGRADIENT 2
#define ARCTIC_ACCENT_ENABLE_BLURBEHIND        3
#define ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND 4
#define ARCTIC_ACCENT_ENABLE_HOSTBACKDROP      5
/* Arctic's own: the acrylic materials of Windows 11 exactly, WinUI's
 * AcrylicInAppFillColorBase (the taskbar) and ...Default (Start, flyouts),
 * with their luminosity opacity. gradient_color is the tint, its alpha the
 * tint opacity: Base #202020 at 0.5 or #F3F3F3 at 0, Default #2C2C2C at 0.15
 * or #FCFCFC at 0; dark or light is told by the tint. */
#define ARCTIC_ACCENT_WIN11_ACRYLIC_BASE       0x101
#define ARCTIC_ACCENT_WIN11_ACRYLIC_DEFAULT    0x102

enum arctic_dwm_entry_type
{
    ARCTIC_DWM_FREE,
    ARCTIC_DWM_WINDOW,      /* attributes of one window */
    ARCTIC_DWM_THUMBNAIL,   /* a live picture of a window in another one */
};

struct arctic_dwm_window
{
    UINT32 accent;           /* ARCTIC_ACCENT_* */
    UINT32 accent_color;     /* 0xAABBGGRR, of the accent policy */
    UINT32 backdrop;         /* DWMSBT_*, DWMWA_SYSTEMBACKDROP_TYPE */
    UINT32 blur_behind;      /* DwmEnableBlurBehindWindow */
    UINT32 corner;           /* DWMWCP_*, DWMWA_WINDOW_CORNER_PREFERENCE */
    UINT32 transitions_off;  /* DWMWA_TRANSITIONS_FORCEDISABLED */
    UINT32 transition;       /* ARCTIC_TRANSITION_* */
    UINT32 cloaked;          /* DWMWA_CLOAK */
    INT32  minimize_left, minimize_top, minimize_right, minimize_bottom;  /* empty: none */
    UINT32 blur;             /* DWMWA_ARCTIC_BLUR */
    UINT32 light;            /* DWMWA_ARCTIC_LIGHT */
    struct arctic_caption caption;  /* DWMWA_ARCTIC_CAPTION */
    UINT32 backdrop_fade;    /* DWMWA_ARCTIC_BACKDROP_FADE */
    UINT32 edge;             /* DWMWA_ARCTIC_EDGE */
    UINT32 wallpaper;        /* DWMWA_ARCTIC_WALLPAPER */
};

struct arctic_dwm_thumbnail
{
    UINT32 source;
    INT32  dest_left, dest_top, dest_right, dest_bottom;          /* client coordinates of the destination */
    INT32  source_left, source_top, source_right, source_bottom;  /* of the source window; empty: all of it */
    UINT32 opacity;          /* 0-255 */
    UINT32 visible;
    UINT32 client_only;      /* the source's client area only */
};

struct arctic_dwm_entry
{
    UINT32 type;             /* enum arctic_dwm_entry_type */
    UINT32 hwnd;             /* the window; for a thumbnail, the one it is drawn in */
    UINT32 id;               /* HTHUMBNAIL of a thumbnail */
    UINT32 process;          /* who wrote it */
    union
    {
        struct arctic_dwm_window    window;
        struct arctic_dwm_thumbnail thumbnail;
    } u;
};

struct arctic_dwm_shared
{
    UINT32          version;
    volatile LONG   lock;    /* a spin lock around every change */
    volatile LONG   serial;  /* moves after every change */
    UINT32          next_id;
    struct arctic_dwm_entry entries[ARCTIC_DWM_MAX_ENTRIES];
};

/* Screenshots: the desktop as dwm.exe composes it (PrintScreen, BitBlt from
 * the screen), or one window alone, as it would be with nothing over it
 * (BitBlt from the DC of another program's window, PrintWindow). A client
 * takes the lock, creates the section with the request and room for the
 * pixels, sets the request event and waits for the done event; dwm.exe
 * fills the pixels and closes its view before it says so. dwm.exe owns the
 * events. */
#define ARCTIC_CAPTURE_LOCK    L"Global\\__arctic_dwm_capture_lock"
#define ARCTIC_CAPTURE_SECTION L"Global\\__arctic_dwm_capture"
#define ARCTIC_CAPTURE_REQUEST L"Global\\__arctic_dwm_capture_request"
#define ARCTIC_CAPTURE_DONE    L"Global\\__arctic_dwm_capture_done"

struct arctic_capture
{
    LONG   x, y, width, height;  /* in the virtual screen, in its pixels */
    LONG   status;               /* 0 once the pixels are there */
    UINT32 hwnd;                 /* 0: the screen; else only this window, where it stands */
    UINT32 pixels[1];            /* width * height, BGRA, top row first, opaque */
};

#endif  /* __WINE_ARCTIC_DWM_H */

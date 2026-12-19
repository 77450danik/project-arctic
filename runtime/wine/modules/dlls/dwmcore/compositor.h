/*
 * Arctic desktop composition engine: what the compositor and its GPU
 * renderer share
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_DWMCORE_COMPOSITOR_H
#define __WINE_DWMCORE_COMPOSITOR_H

#include <wayland-server.h>

#include "windef.h"
#include "winternl.h"
#include "dwmcore_private.h"
#include "unixlib.h"

struct surface
{
    struct wl_resource *resource;
    struct wl_list      all_link;            /* all_surfaces */

    /* pending state, applied on commit */
    struct wl_resource *pending_buffer;
    struct wl_listener  pending_buffer_destroy;
    bool                pending_attach;
    /* what the client says changed in its buffer (damage_buffer), buffer
     * pixels; whole when it cannot say (damage in surface coordinates of a
     * scaled surface) */
    int                 pending_damage[4];   /* left, top, right, bottom; right <= left: none */
    bool                pending_damage_all;
    struct wl_list      pending_frames;      /* wl_callback resources */
    struct wl_list      frames;

    /* committed content */
    uint32_t           *pixels;
    int                 width, height;
    struct dmabuf      *dmabuf;              /* a GPU buffer, kept while it is the content */
    bool                stale;               /* pixels are older than the dmabuf */
    bool                pixels_from_gpu;     /* pixels were read from a dmabuf: the next shm buffer is copied whole */
    bool                alpha;               /* premultiplied ARGB */
    int                 src_x, src_y, src_width, src_height; /* wp_viewport source, width 0 if unset */
    int                 dst_width, dst_height; /* wp_viewport destination, 0 if unset */
    struct wl_resource *viewport;

    /* a game that draws faster than the monitor shows (VSync off) */
    bool                outpaces;            /* composed, not shown directly: its buffers come back at once */
    uint32_t            early_commits;       /* frames that came while the last one still waited for a flip */
    uint32_t            commits;             /* frames since rate_since */
    uint32_t            slow_seconds;        /* seconds in a row below 60 % of the refresh */
    uint64_t            last_commit;         /* when its last GPU frame came */
    uint64_t            last_interval;       /* ... and how long after the one before */
    uint64_t            rate_since;

    /* on the GPU: the pixels as an image */
    void               *texture;             /* NULL if none */
    uint32_t            texture_generation;  /* of the device it was made on */
    bool                texture_stale;       /* the pixels changed since the upload */
    int                 stale_rect[4];       /* ... where: only that goes to the GPU, as Windows' DWM
                                              * updates a redirection surface by its dirty rectangles */

    /* subsurface role */
    struct wl_resource *subsurface;
    struct surface     *parent;
    struct wl_list      child_link;
    int                 sub_x, sub_y;
    struct wl_list      children;            /* bottom to top */

    /* the Win32 window it shows, 0 if none (arctic_shell_v1) */
    uint32_t            hwnd;
    struct wl_resource *arctic_window;

    /* toplevel role */
    struct wl_resource *xdg_surface, *xdg_toplevel;
    bool                configured, mapped;
    bool                maximized, fullscreen;
    int                 x, y;
    struct wl_list      stack_link;          /* toplevels, bottom to top */
};

struct gpu_output;

/* one monitor, as the clients see it */
struct output
{
    struct kms_output *kms;                  /* NULL once it is unplugged */
    struct wl_global  *global;
    struct wl_list     link;                 /* outputs, then parked_outputs or dying_outputs */
    struct wl_list     resources;            /* wl_output */
    struct wl_list     xdg_resources;        /* zxdg_output_v1 */
    uint32_t           expire;               /* when an unplugged monitor is let go */
    bool               needs_frame;          /* something it shows changed */
    uint64_t           not_before;           /* µs: flips that finish at once are paced */
    uint32_t           direct_hwnd;          /* the window it shows directly, not composed */
    /* frames of a window that fills it, for the log: how a game really runs */
    uint32_t           stat_direct, stat_composed;
    bool               stat_vrr;
    uint64_t           stat_since;           /* µs */
    struct gpu_output *gpu;                  /* its frames on the GPU */
};

/* a rectangle in screen coordinates, fractional while it moves */
struct frect
{
    float left, top, right, bottom;
};

/* p' = p * scale + offset: where a window is drawn while it moves or zooms */
struct xform
{
    float sx, sy, tx, ty;
};

/* what is drawn outside a rounded rectangle is cut off */
struct clip
{
    struct frect rect;
    float        radius;                     /* 0: square corners, and nothing cut */
};

enum layer_mode
{
    LAYER_OPAQUE,                            /* XRGB: alpha is ignored */
    LAYER_PREMULTIPLIED,                     /* ARGB */
    LAYER_KEYED,                             /* over a backdrop: GDI pixels with no alpha count by brightness */
    LAYER_KEYED_LIGHT,                       /* ... by darkness: drawn on white, white shows the backdrop */
    LAYER_WALLPAPER_KEY,                     /* desktop shell over live wallpaper: RGB(1,2,3) is transparent */
};

/* a picture of a window: what it showed before it went, or what it shows
 * now, drawn once to be faded or zoomed as a whole */
struct window_image
{
    void    *texture;                        /* on the GPU */
    uint32_t generation;                     /* of the device it was made on */
    int      width, height;
    uint32_t *pixels;                        /* on the CPU: width x height */
};

enum animation
{
    ANIM_NONE,
    ANIM_OPEN,                               /* a window with a caption appears */
    ANIM_CLOSE,                              /* ... and goes */
    ANIM_MINIMIZE,                           /* to its taskbar button */
    ANIM_RESTORE,                            /* back from it */
    ANIM_MORPH,                              /* maximized or restored: from one rectangle to another */
    ANIM_POPUP_IN,                           /* a menu, a tooltip, a flyout */
    ANIM_POPUP_OUT,
    ANIM_SLIDE_IN,                           /* up from below, the Start menu */
    ANIM_SLIDE_OUT,
    ANIM_FADE_IN,
    ANIM_FADE_OUT,
    ANIM_START10_IN,                         /* Windows 10's Start menu */
    ANIM_START10_OUT,
    ANIM_START11_IN,                         /* Windows 11's Start menu, and its widgets from the left */
    ANIM_START11_OUT,
};

/* what the compositor keeps of a Win32 window between lists */
struct window_state
{
    struct wl_list      link;
    uint32_t            hwnd;
    uint32_t            list_serial;         /* of the last list it was in */
    uint64_t            anim_created;        /* µs: an animation waits for the window's first frame */
    struct dwm_window   last;                /* as it was last listed */
    bool                listed;              /* in the list now */
    bool                shown;               /* visible and not minimized, last time */
    struct arctic_dwm_window attr;           /* from dwmapi */
    bool                has_attr;

    enum animation      anim;
    uint64_t            anim_start;          /* µs */
    uint32_t            anim_duration;       /* µs */
    struct frect        anim_from, anim_to;  /* the window rectangle, animated */
    float               alpha_from, alpha_to;
    bool                ghost;               /* drawn from the snapshot: the window itself is gone */
    uint64_t            maximize_time;       /* µs: WS_MAXIMIZE came or went; the new rectangle follows */
    struct frect        maximize_from;       /* the rectangle it had then */

    struct window_image snapshot;            /* the last thing it showed, at its size */
    RECT                snapshot_rect;       /* where it showed it */
    bool                snapshot_valid;
    uint64_t            snapshot_time;       /* µs: when a frame of another size last took it */
    struct window_image scratch;            /* what it shows now, while it animates */
};

/* compositor.c */
extern struct wl_list       all_surfaces;
extern struct dwm_window   *windows;         /* from wineserver, topmost first */
extern uint32_t             window_count;
extern uint32_t             background;      /* XRGB */
extern int                  cursor_x, cursor_y;
extern bool                 cursor_hidden;
/* the pointer at the scale of the monitor under it, premultiplied ARGB */
#define CURSOR_MAX_W 128
#define CURSOR_MAX_H 128
struct cursor_image
{
    uint32_t pixels[CURSOR_MAX_W * CURSOR_MAX_H];
    int      width, height;
    int      hot_x, hot_y;      /* the point of the image at the pointer's position */
    unsigned serial;            /* changes with the image */
};
extern struct cursor_image  cursor_image;
extern void update_cursor_image(void);

/* vk.c */
bool gpu_start(void);                        /* a Vulkan device for the card: composition on the GPU */
bool gpu_active(void);
void gpu_set_shadow_style( unsigned int style );  /* 0 Windows 10's shadows, 1 Windows 11's */
bool gpu_render( struct output *output, bool vrr );  /* composes and queues a flip; false if it could not */
void gpu_output_gone( struct output *output );
bool gpu_frame_released( void *buffer );     /* true if the buffer was one of our frames */
void gpu_frame_done(void);                   /* the frame the GPU drew is drawn: what it used goes */
void compositor_watch_gpu( int fd );         /* gpu_frame_done once fd signals; -1 stops watching */
void gpu_surface_gone( struct surface *s );
void gpu_dmabuf_gone( struct dmabuf *buffer );
void gpu_image_free( struct window_image *image );
bool gpu_snapshot( struct window_state *ws, const struct dwm_window *w );
bool gpu_capture( int x, int y, int width, int height, uint32_t *pixels );  /* a screenshot, without the pointer */

/* compositor.c, for vk.c: a frame was drawn where it shows, on a card that cannot flip */
void compositor_frame_in_place( struct output *output );

/* compositor.c, for vk.c: how each window is drawn this frame */
struct window_draw
{
    const struct dwm_window *w;
    struct window_state     *ws;             /* NULL for a window without effects */
    struct xform             xform;          /* from where wineserver has it to where it is drawn */
    struct frect             shown;          /* the window rectangle as drawn */
    float                    opacity;
    struct clip              clip;
    bool                     from_snapshot;  /* the window is gone: its snapshot stands in */
    bool                     as_image;       /* drawn once into an image, then faded or zoomed */
    bool                     decorated;      /* a shadow under it and a thin outline, as Windows 11 draws */
    bool                     preview;        /* not a window: where a dragged window would snap */
    float                    live_opacity;   /* drawn from its snapshot, the live window fades in over it */
    struct xform             live_xform;
    bool                     backdrop;       /* blurred or tinted behind it */
    bool                     blur;
    bool                     grain;          /* the acrylic's */
    float                    luminosity;     /* the acrylic's luminosity opacity as Windows 11's materials
                                                give it; 0: worked out from the tint, as AcrylicBrush does */
    uint32_t                 strength;       /* of the blur, 1-100; 0 for the default */
    uint32_t                 tint;           /* 0xAARRGGBB, straight alpha */
    float                    content_alpha;  /* of what the window draws, over its backdrop */
    float                    backdrop_fade;  /* how far the backdrop alone has faded, 0-1 (DWMWA_ARCTIC_BACKDROP_FADE) */
    uint32_t                 edge;           /* the taskbar's edge line, 0xAABBGGRR, 0 Windows 11's (DWMWA_ARCTIC_EDGE) */
    uint32_t                 caption;        /* the backdrop is behind these rows from the window's top alone,
                                                its title bar (DWMWA_ARCTIC_CAPTION); 0: behind all of it */
    uint32_t                 wallpaper;      /* DWMWA_ARCTIC_WALLPAPER */
    enum layer_mode          (*mode)( const struct surface *s, const struct window_draw *draw );
};

uint32_t scene_windows( struct window_draw *draws, uint32_t max );  /* bottom to top */
void     scene_static_draw( struct window_draw *draw, const struct dwm_window *w, struct window_state *ws );
void     scene_unowned_surfaces( void (*callback)( struct surface *s, int x, int y, void *ctx ), void *ctx );
void     scene_surfaces( const struct window_draw *draw,
                         void (*callback)( struct surface *s, int x, int y, void *ctx ), void *ctx );
struct surface *surface_for_window( uint32_t hwnd );
struct window_state *window_state( uint32_t hwnd );
bool     window_is_shown_directly( uint32_t hwnd );
uint32_t scene_cover_window( struct output *output );

/* thumbnails drawn in a window */
struct thumbnail_draw
{
    const struct dwm_window *source;
    struct window_state     *source_state;
    struct frect             dest;           /* screen coordinates */
    RECT                     source_rect;    /* of the source window, relative to its window rect */
    float                    opacity;
    float                    radius;         /* of its corners, in the shell's rounded flyouts */
    bool                     from_snapshot;  /* minimized or hidden: what it showed last */
};
uint32_t scene_thumbnails( const struct window_draw *draw, struct thumbnail_draw *thumbs, uint32_t max );

#endif

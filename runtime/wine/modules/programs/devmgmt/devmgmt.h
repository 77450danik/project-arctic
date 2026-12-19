/*
 * Device Manager, as Windows 11 would draw it
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __ARCTIC_DEVMGMT_H
#define __ARCTIC_DEVMGMT_H

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <setupapi.h>
#include <cfgmgr32.h>

#include "resource.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#define GET_X(lp) ((int)(short)LOWORD(lp))
#define GET_Y(lp) ((int)(short)HIWORD(lp))

extern HINSTANCE instance;
extern UINT dpi;

static inline int px( int n ) { return MulDiv( n, dpi, 96 ); }

const WCHAR *tr( const WCHAR *en, const WCHAR *uk );

/**********************************************************************
 *          draw.c (Photos' and Paint's)
 */

struct theme
{
    BOOL dark;
    COLORREF chrome, bar, bar_line;
    COLORREF text, dim, faint;
    COLORREF hover, pressed, checked, checked_line;
    COLORREF accent, on_accent;
    COLORREF field, field_line;
    COLORREF workspace;
    COLORREF popup, popup_line;
};

extern struct theme th;
void theme_load(void);

struct surface
{
    HDC      dc;
    HBITMAP  bitmap;
    HGDIOBJ  old;
    UINT32  *bits;
    int      width, height;
};

BOOL surface_size( struct surface *s, int width, int height );
void surface_free( struct surface *s );
void fill( struct surface *s, const RECT *rect, COLORREF color );
void fill_round( struct surface *s, const RECT *rect, float radius, COLORREF color, BYTE alpha );
void outline_round( struct surface *s, const RECT *rect, float radius, COLORREF color, BYTE alpha );
void fill_circle( struct surface *s, float cx, float cy, float r, COLORREF color, BYTE alpha );
void ring( struct surface *s, float cx, float cy, float r, float width, COLORREF color, BYTE alpha );
void shadow_rect( struct surface *s, const RECT *rect, int spread, BYTE alpha );

enum icon_state { IS_NORMAL, IS_DISABLED, IS_WHITE, IS_ACCENT };
BOOL icon_exists( const char *name );
void draw_icon( struct surface *s, const char *name, int x, int y, int size, enum icon_state state );
HBITMAP icon_bitmap( const char *name, int size );

enum glyph
{
    G_DOWN, G_UP, G_LEFT, G_RIGHT, G_CHECK, G_MIN, G_MAX, G_RESTORE, G_CLOSE, G_PLUS, G_MINUS, G_MORE,
    G_DOWN_SMALL,
};
void draw_glyph( struct surface *s, enum glyph glyph, int x, int y, int size, COLORREF color );

enum font_kind { F_UI, F_UI_SEMI, F_SMALL, F_TITLE, F_COUNT };
HFONT get_font( enum font_kind kind );
void fonts_reset(void);
const WCHAR *ui_face(void);
void draw_text( struct surface *s, const WCHAR *text, int len, const RECT *rect, HFONT font, COLORREF color, UINT format );
int text_width( HFONT font, const WCHAR *text, int len );
COLORREF mix( COLORREF a, COLORREF b, int alpha );

struct popup
{
    HWND hwnd;
    struct surface surf;
    int width, height;
    int hot, result;
    BOOL done;
    void (*paint)( struct popup *p );
    int (*hit)( struct popup *p, POINT pt );
    void *data;
};
int run_popup( HWND owner, const RECT *anchor, struct popup *p );

struct menu_item
{
    int id;
    const WCHAR *text;
    const char *icon;
    const WCHAR *keys;
    UINT flags;
    struct menu_item *sub;
    int sub_count;
};
int menu_run( HWND owner, const RECT *anchor, const struct menu_item *items, int count );

/**********************************************************************
 *          data.c: the devices, from the setup API and cfgmgr32
 */

struct dev_class
{
    GUID   guid;
    WCHAR  name[128];
    HICON  icon_small, icon_large;      /* at the sizes asked last */
    int    small_size, large_size;
};

struct device
{
    WCHAR *id;          /* the instance path, PCI\VEN_8086&DEV_A12F&...\3&11583659&0&A0 */
    WCHAR *name;
    WCHAR *parent;      /* its parent's instance path, NULL for the root's children */
    int    cls;         /* index into classes */
    ULONG  status, problem;
    BOOL   present;     /* not a phantom of a device seen once */
    BOOL   hidden;      /* not shown unless hidden devices are */
};

extern struct dev_class *classes;
extern int class_count;
extern struct device *devices;
extern int device_count;

void data_load(void);
int class_index( const GUID *guid );     /* found or added */
HICON class_icon( int cls, int size );
const WCHAR *computer_name(void);

/* what the pane shows of a device */
struct details
{
    WCHAR manufacturer[128];
    WCHAR location[128];
    WCHAR provider[128];
    WCHAR date[64];
    WCHAR version[64];
    WCHAR service[64];
    WCHAR hardware_id[256];
};
void device_details( const struct device *dev, struct details *d );

enum device_action { ACTION_ENABLE, ACTION_DISABLE, ACTION_REMOVE };
DWORD device_change( const WCHAR *id, enum device_action action );
DWORD device_update_driver( HWND owner, const struct device *dev, const WCHAR *inf );
void devices_rescan(void);

/* the device's state as a few words, and their colour: NULL when it works */
const WCHAR *device_state( const struct device *dev, COLORREF *color );
BOOL device_disabled( const struct device *dev );

#endif /* __ARCTIC_DEVMGMT_H */

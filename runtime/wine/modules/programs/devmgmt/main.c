/*
 * Device Manager, as Windows 11 would draw it
 *
 * One window: File Explorer's command bar over the devices, by type or by
 * connection, and what is known of the one selected beside them. Everything
 * is drawn into a surface of its own (draw.c); the only child is the search
 * field's edit.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "devmgmt.h"
#include <commdlg.h>
#include <devguid.h>

HINSTANCE instance;
UINT dpi = 96;

static HWND frame, search_edit;
static struct surface surf;
static HBRUSH field_brush;

const WCHAR *tr( const WCHAR *en, const WCHAR *uk )
{
    static int ukrainian = -1;

    if (ukrainian < 0) ukrainian = PRIMARYLANGID( GetUserDefaultUILanguage() ) == LANG_UKRAINIAN;
    return ukrainian ? uk : en;
}

/**********************************************************************
 *          Settings
 */

#define KEY L"Software\\Arctic\\Device Manager"

static DWORD setting( const WCHAR *name, DWORD def )
{
    DWORD value = def, size = sizeof(value);

    if (RegGetValueW( HKEY_CURRENT_USER, KEY, name, RRF_RT_REG_DWORD, NULL, &value, &size )) return def;
    return value;
}

static void set_setting( const WCHAR *name, DWORD value )
{
    RegSetKeyValueW( HKEY_CURRENT_USER, KEY, name, REG_DWORD, &value, sizeof(value) );
}

/**********************************************************************
 *          The tree: by type (the computer, its classes, their devices)
 *          or by connection (each device under its parent)
 */

enum node_kind { NODE_ROOT, NODE_CLASS, NODE_DEVICE };

struct node
{
    enum node_kind kind;
    int index;          /* class or device */
    int parent;         /* node, -1 for the root */
    int depth;
    BOOL has_children;
    BOOL match;         /* shown while searching: it or one under it matches */
};

enum view { VIEW_TYPE, VIEW_CONNECTION };

static enum view view;
static BOOL show_hidden;
static WCHAR query[128];

static struct node *nodes;
static int node_count;
static int *rows;       /* the nodes shown, top to bottom */
static int row_count;

/* what is open, by key: "" the root, "{guid}" a class, an instance path */
static WCHAR **open_keys;
static int open_count;
static WCHAR selected_key[MAX_DEVICE_ID_LEN + 1];

static void node_key( const struct node *n, WCHAR *key, int len )
{
    if (n->kind == NODE_ROOT) key[0] = 0;
    else if (n->kind == NODE_CLASS) StringFromGUID2( &classes[n->index].guid, key, len );
    else lstrcpynW( key, devices[n->index].id, len );
}

static BOOL is_open_key( const WCHAR *key )
{
    for (int i = 0; i < open_count; i++)
        if (!wcsicmp( open_keys[i], key )) return TRUE;
    return FALSE;
}

static void set_open_key( const WCHAR *key, BOOL open )
{
    for (int i = 0; i < open_count; i++)
        if (!wcsicmp( open_keys[i], key ))
        {
            if (open) return;
            free( open_keys[i] );
            open_keys[i] = open_keys[--open_count];
            return;
        }
    if (open)
    {
        WCHAR **grown = realloc( open_keys, (open_count + 1) * sizeof(*open_keys) );
        WCHAR *copy = malloc( (wcslen( key ) + 1) * sizeof(WCHAR) );

        if (!grown || !copy)
        {
            free( copy );
            if (grown) open_keys = grown;
            return;
        }
        open_keys = grown;
        wcscpy( copy, key );
        open_keys[open_count++] = copy;
    }
}

static BOOL node_open( int i )
{
    WCHAR key[MAX_DEVICE_ID_LEN + 1];

    if (query[0]) return TRUE;
    node_key( &nodes[i], key, ARRAY_SIZE(key) );
    return is_open_key( key );
}

static BOOL device_shown( const struct device *dev )
{
    return show_hidden || !dev->hidden;
}

static BOOL name_matches( const WCHAR *name )
{
    return !query[0] || StrStrIW( name, query ) != NULL;
}

static int add_node( enum node_kind kind, int index, int parent )
{
    struct node *grown = realloc( nodes, (node_count + 1) * sizeof(*nodes) );

    if (!grown) return -1;
    nodes = grown;
    nodes[node_count].kind = kind;
    nodes[node_count].index = index;
    nodes[node_count].parent = parent;
    nodes[node_count].depth = parent < 0 ? 0 : nodes[parent].depth + 1;
    nodes[node_count].has_children = FALSE;
    nodes[node_count].match = FALSE;
    if (parent >= 0) nodes[parent].has_children = TRUE;
    return node_count++;
}

static int device_node( const WCHAR *id )
{
    for (int i = 0; i < node_count; i++)
        if (nodes[i].kind == NODE_DEVICE && !wcsicmp( devices[nodes[i].index].id, id )) return i;
    return -1;
}

/* by connection, each device under its parent: parents first, so a node's
 * parent is made before it (the depth follows) */
static void add_connected( int dev, int *done )
{
    int parent = 0, node;

    if (done[dev]) return;
    done[dev] = 1;
    if (devices[dev].parent)
    {
        for (int i = 0; i < device_count; i++)
            if (!wcsicmp( devices[i].id, devices[dev].parent ) && device_shown( &devices[i] ))
            {
                add_connected( i, done );
                break;
            }
        if ((node = device_node( devices[dev].parent )) >= 0) parent = node;
    }
    add_node( NODE_DEVICE, dev, parent );
}

static void mark_match( int i )
{
    for (; i >= 0 && !nodes[i].match; i = nodes[i].parent) nodes[i].match = TRUE;
}

static void add_rows( int parent )
{
    for (int i = 0; i < node_count; i++)
    {
        int *grown;

        if (nodes[i].parent != parent || (query[0] && !nodes[i].match)) continue;
        if (!(grown = realloc( rows, (row_count + 1) * sizeof(*rows) ))) return;
        rows = grown;
        rows[row_count++] = i;
        if (nodes[i].has_children && node_open( i )) add_rows( i );
    }
}

static void build_rows(void)
{
    free( nodes );
    nodes = NULL;
    node_count = 0;
    free( rows );
    rows = NULL;
    row_count = 0;

    add_node( NODE_ROOT, 0, -1 );
    if (view == VIEW_TYPE)
    {
        for (int c = 0; c < class_count; c++)
        {
            int cn = -1;

            for (int d = 0; d < device_count; d++)
            {
                if (devices[d].cls != c || !device_shown( &devices[d] )) continue;
                if (cn < 0) cn = add_node( NODE_CLASS, c, 0 );
                add_node( NODE_DEVICE, d, cn );
            }
        }
    }
    else
    {
        int *done = calloc( max( device_count, 1 ), sizeof(int) );

        for (int d = 0; done && d < device_count; d++)
            if (device_shown( &devices[d] )) add_connected( d, done );
        free( done );
    }

    if (query[0])
        for (int i = 0; i < node_count; i++)
            if (nodes[i].kind == NODE_DEVICE && name_matches( devices[nodes[i].index].name )) mark_match( i );
    if (!query[0] || nodes[0].match)
    {
        rows = malloc( sizeof(*rows) );
        if (rows)
        {
            rows[0] = 0;
            row_count = 1;
            if (node_open( 0 )) add_rows( 0 );
        }
    }
}

/**********************************************************************
 *          Layout
 */

#define BAR_H       48
#define ROW_H       32
#define PANE_W      340
#define INDENT      20

enum command { CMD_NONE, CMD_SCAN, CMD_UPDATE, CMD_TOGGLE, CMD_REMOVE, CMD_VIEW, CMD_COUNT };

struct button
{
    enum command id;
    const char *icon;
    const WCHAR *text;
    BOOL enabled, menu;
    RECT rect;
};

static struct button buttons[CMD_COUNT];
static int button_count;
static RECT bar_rect, list_rect, pane_rect, field_rect;
static int scroll_y;
static int selected = -1;       /* row */

enum zone { Z_NONE, Z_BUTTON, Z_ROW, Z_CHEVRON, Z_SCROLL, Z_CONFIRM, Z_CANCEL, Z_FIELD };
static enum zone hot_zone, pressed_zone;
static int hot_index = -1, pressed_index = -1;
static BOOL dragging_thumb;
static int drag_offset;

/* what the pane shows */
static struct details details;
static BOOL details_for = FALSE;
static BOOL confirm_remove;
static WCHAR notice[256];
static BOOL notice_error;

#define MAX_FIELDS 8
static struct { RECT rect; const WCHAR *value; } fields[MAX_FIELDS];
static int field_count;
static RECT confirm_rect, cancel_rect;

static const struct device *selected_device(void)
{
    if (selected < 0 || selected >= row_count || nodes[rows[selected]].kind != NODE_DEVICE) return NULL;
    return &devices[nodes[rows[selected]].index];
}

static int list_height(void)
{
    return row_count * px( ROW_H ) + 2 * px( 4 );
}

static void clamp_scroll(void)
{
    int max_scroll = max( 0, list_height() - (list_rect.bottom - list_rect.top) );
    scroll_y = max( 0, min( scroll_y, max_scroll ) );
}

static void layout_buttons(void)
{
    const struct device *dev = selected_device();
    HFONT font = get_font( F_UI );
    int x = px( 8 ), right;

    button_count = 0;
    buttons[button_count++] = (struct button){ CMD_SCAN, "search", tr( L"Scan", L"Сканувати" ), TRUE };
    buttons[button_count++] = (struct button){ CMD_UPDATE, "update", tr( L"Update driver", L"Оновити драйвер" ),
                                               dev && dev->present };
    if (dev && device_disabled( dev ))
        buttons[button_count++] = (struct button){ CMD_TOGGLE, "enable", tr( L"Enable", L"Увімкнути" ), TRUE };
    else
        buttons[button_count++] = (struct button){ CMD_TOGGLE, "disable", tr( L"Disable", L"Вимкнути" ),
                                                   dev && dev->present && (dev->status & DN_DISABLEABLE) };
    buttons[button_count++] = (struct button){ CMD_REMOVE, "delete", tr( L"Uninstall", L"Видалити" ), dev != NULL };
    buttons[button_count++] = (struct button){ CMD_VIEW, "view", tr( L"View", L"Вигляд" ), TRUE, TRUE };

    for (int i = 0; i < button_count - 1; i++)
    {
        int w = px( 12 ) + px( 16 ) + px( 8 ) + text_width( font, buttons[i].text, -1 ) + px( 12 );

        SetRect( &buttons[i].rect, x, px( 8 ), x + w, px( 40 ) );
        x += w + px( 2 );
        if (buttons[i].id == CMD_SCAN) x += px( 13 );   /* the separator */
    }

    /* the search field at the right, View before it */
    right = bar_rect.right - px( 12 );
    SetRect( &field_rect, max( x + px( 120 ), right - px( 260 ) ), px( 8 ), right, px( 40 ) );
    {
        struct button *b = &buttons[button_count - 1];
        int w = px( 12 ) + px( 16 ) + px( 8 ) + text_width( font, b->text, -1 ) + px( 6 ) + px( 12 ) + px( 10 );

        SetRect( &b->rect, field_rect.left - px( 8 ) - w, px( 8 ), field_rect.left - px( 8 ), px( 40 ) );
    }
}

static void layout(void)
{
    RECT client;
    int pane_w;

    GetClientRect( frame, &client );
    SetRect( &bar_rect, 0, 0, client.right, px( BAR_H ) );
    pane_w = client.right >= px( 720 ) ? px( PANE_W ) : 0;
    SetRect( &list_rect, 0, px( BAR_H ), client.right - pane_w, client.bottom );
    SetRect( &pane_rect, client.right - pane_w, px( BAR_H ), client.right, client.bottom );
    layout_buttons();
    clamp_scroll();

    if (search_edit)
    {
        int h = px( 20 );
        MoveWindow( search_edit, field_rect.left + px( 36 ), field_rect.top + (field_rect.bottom - field_rect.top - h) / 2,
                    field_rect.right - field_rect.left - px( 36 ) - px( 10 ), h, TRUE );
    }
}

/**********************************************************************
 *          Painting
 */

static COLORREF list_back(void) { return th.dark ? RGB( 0x19, 0x19, 0x19 ) : RGB( 0xff, 0xff, 0xff ); }
static COLORREF separator(void) { return th.dark ? RGB( 0x2b, 0x2b, 0x2b ) : RGB( 0xe5, 0xe5, 0xe5 ); }
static COLORREF row_hover(void) { return th.dark ? RGB( 0x2a, 0x2a, 0x2a ) : RGB( 0xf2, 0xf2, 0xf2 ); }
static COLORREF row_selected(void) { return th.dark ? RGB( 0x33, 0x33, 0x33 ) : RGB( 0xe6, 0xe6, 0xe6 ); }

static void draw_hicon( HICON icon, int x, int y, int size )
{
    if (icon) DrawIconEx( surf.dc, x, y, icon, size, size, 0, NULL, DI_NORMAL );
}

static int computer_class(void)
{
    return class_index( &GUID_DEVCLASS_COMPUTER );
}

static HICON node_icon( const struct node *n, int size )
{
    int cls = n->kind == NODE_ROOT ? computer_class() : n->kind == NODE_CLASS ? n->index : devices[n->index].cls;
    return cls >= 0 ? class_icon( cls, size ) : NULL;
}

static const WCHAR *node_name( const struct node *n )
{
    if (n->kind == NODE_ROOT) return computer_name();
    if (n->kind == NODE_CLASS) return classes[n->index].name;
    return devices[n->index].name;
}

static void paint_button( const struct button *b, int index )
{
    BOOL hot = hot_zone == Z_BUTTON && hot_index == index;
    BOOL down = hot && pressed_zone == Z_BUTTON && pressed_index == index;
    COLORREF text = b->enabled ? th.text : th.faint;
    RECT r = b->rect;
    int x = r.left + px( 12 );

    if (b->enabled && (hot || down)) fill_round( &surf, &r, (float)px( 4 ), down ? th.pressed : th.hover, 255 );
    draw_icon( &surf, b->icon, x, r.top + (r.bottom - r.top - px( 16 )) / 2, px( 16 ), b->enabled ? IS_NORMAL : IS_DISABLED );
    x += px( 16 ) + px( 8 );
    r.left = x;
    draw_text( &surf, b->text, -1, &r, get_font( F_UI ), text, DT_LEFT );
    if (b->menu)
        draw_glyph( &surf, G_DOWN_SMALL, r.right - px( 12 ) - px( 10 ), r.top + (r.bottom - r.top - px( 10 )) / 2,
                    px( 10 ), b->enabled ? th.dim : th.faint );
}

static void paint_bar(void)
{
    fill( &surf, &bar_rect, th.chrome );
    for (int i = 0; i < button_count; i++)
    {
        paint_button( &buttons[i], i );
        if (buttons[i].id == CMD_SCAN)
        {
            RECT sep = { buttons[i].rect.right + px( 8 ), px( 16 ), buttons[i].rect.right + px( 9 ), px( 32 ) };
            fill( &surf, &sep, separator() );
        }
    }

    /* the search field: its own colour, a line round it, an accent line
     * under it while it is typed into, as Windows 11's text boxes */
    {
        BOOL focused = GetFocus() == search_edit;
        RECT r = field_rect, under = { r.left + px( 1 ), r.bottom - px( 2 ), r.right - px( 1 ), r.bottom };

        fill_round( &surf, &r, (float)px( 4 ), th.field, 255 );
        outline_round( &surf, &r, (float)px( 4 ), th.field_line, 255 );
        if (focused) fill_round( &surf, &under, (float)px( 1 ), th.accent, 255 );
        draw_icon( &surf, "search", r.left + px( 12 ), r.top + (r.bottom - r.top - px( 16 )) / 2, px( 16 ), IS_NORMAL );
    }
}

static void paint_scrollbar(void)
{
    int view_h = list_rect.bottom - list_rect.top, total = list_height();
    BOOL hot = hot_zone == Z_SCROLL || dragging_thumb;
    RECT thumb;
    int w, len, top;

    if (total <= view_h) return;
    w = hot ? px( 6 ) : px( 3 );
    len = max( px( 24 ), view_h * view_h / total );
    top = list_rect.top + (view_h - len) * scroll_y / max( 1, total - view_h );
    SetRect( &thumb, list_rect.right - px( 4 ) - w, top + px( 2 ), list_rect.right - px( 4 ), top + len - px( 2 ) );
    fill_round( &surf, &thumb, w / 2.0f, hot ? th.dim : th.faint, 255 );
}

static void paint_list(void)
{
    HRGN clip;

    fill( &surf, &list_rect, list_back() );
    clip = CreateRectRgnIndirect( &list_rect );
    SelectClipRgn( surf.dc, clip );

    for (int i = 0; i < row_count; i++)
    {
        const struct node *n = &nodes[rows[i]];
        int top = list_rect.top + px( 4 ) + i * px( ROW_H ) - scroll_y, x;
        RECT row = { list_rect.left + px( 4 ), top, list_rect.right - px( 12 ), top + px( ROW_H ) };
        RECT text;
        const WCHAR *state = NULL;
        COLORREF state_color = th.dim, name_color = th.text;

        if (row.bottom < list_rect.top || row.top > list_rect.bottom) continue;
        InflateRect( &row, 0, -px( 2 ) );
        if (i == selected) fill_round( &surf, &row, (float)px( 4 ), row_selected(), 255 );
        else if ((hot_zone == Z_ROW || hot_zone == Z_CHEVRON) && hot_index == i)
            fill_round( &surf, &row, (float)px( 4 ), row_hover(), 255 );
        InflateRect( &row, 0, px( 2 ) );

        x = list_rect.left + px( 8 ) + n->depth * px( INDENT );
        if (n->has_children)
        {
            BOOL hot = hot_zone == Z_CHEVRON && hot_index == i;
            draw_glyph( &surf, node_open( rows[i] ) ? G_DOWN : G_RIGHT, x + px( 4 ), top + (px( ROW_H ) - px( 12 )) / 2,
                        px( 12 ), hot ? th.text : th.dim );
        }
        x += px( 20 ) + px( 4 );
        draw_hicon( node_icon( n, px( 16 ) ), x, top + (px( ROW_H ) - px( 16 )) / 2, px( 16 ) );
        x += px( 16 ) + px( 10 );

        if (n->kind == NODE_DEVICE)
        {
            state = device_state( &devices[n->index], &state_color );
            if (!devices[n->index].present) name_color = th.dim;
        }
        SetRect( &text, x, top, row.right - px( 8 ), top + px( ROW_H ) );
        if (state)
        {
            int w = text_width( get_font( F_UI ), state, -1 );
            RECT sr = { text.right - w, top, text.right, top + px( ROW_H ) };

            draw_text( &surf, state, -1, &sr, get_font( F_UI ), state_color, DT_RIGHT );
            text.right = sr.left - px( 16 );
        }
        draw_text( &surf, node_name( n ), -1, &text, get_font( F_UI ), name_color, DT_LEFT );
    }
    SelectClipRgn( surf.dc, NULL );
    DeleteObject( clip );
    paint_scrollbar();
}

static int text_height( const WCHAR *text, HFONT font, int width )
{
    HGDIOBJ old = SelectObject( surf.dc, font );
    RECT r = { 0, 0, width, 0 };

    DrawTextW( surf.dc, text, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX );
    SelectObject( surf.dc, old );
    return r.bottom;
}

static const WCHAR *count_text( int n )
{
    static WCHAR text[64];
    int last = n % 10, tens = n % 100;
    const WCHAR *word;

    if (PRIMARYLANGID( GetUserDefaultUILanguage() ) != LANG_UKRAINIAN)
        word = n == 1 ? L"device" : L"devices";
    else if (last == 1 && tens != 11) word = L"пристрій";
    else if (last >= 2 && last <= 4 && (tens < 12 || tens > 14)) word = L"пристрої";
    else word = L"пристроїв";
    swprintf( text, ARRAY_SIZE(text), L"%d %s", n, word );
    return text;
}

static int pane_button( const WCHAR *text, int x, int y, BOOL accent, enum zone zone, RECT *rect )
{
    int w = text_width( get_font( F_UI ), text, -1 ) + 2 * px( 16 );
    BOOL hot = hot_zone == zone, down = hot && pressed_zone == zone;
    COLORREF back = accent ? (down ? mix( th.accent, th.chrome, 60 ) : hot ? mix( th.accent, th.chrome, 30 ) : th.accent)
                           : (down ? th.pressed : hot ? th.hover : th.field);

    SetRect( rect, x, y, x + w, y + px( 32 ) );
    fill_round( &surf, rect, (float)px( 4 ), back, 255 );
    if (!accent) outline_round( &surf, rect, (float)px( 4 ), th.field_line, 255 );
    draw_text( &surf, text, -1, rect, get_font( F_UI ), accent ? th.on_accent : th.text, DT_CENTER );
    return w;
}

/* a label over its value; a long value (a path, an ID) goes on over lines,
 * broken where it must be */
static void add_field( const WCHAR *label, const WCHAR *value, int x, int *y, int width )
{
    HGDIOBJ old;
    RECT r;

    if (!value || !value[0] || field_count >= MAX_FIELDS || *y > pane_rect.bottom) return;
    SetRect( &r, x, *y, x + width, *y + px( 18 ) );
    draw_text( &surf, label, -1, &r, get_font( F_SMALL ), th.dim, DT_LEFT );
    SetRect( &r, x, *y + px( 20 ), x + width, *y + px( 20 ) );
    old = SelectObject( surf.dc, get_font( F_UI ) );
    DrawTextW( surf.dc, value, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX );
    r.right = x + width;
    r.bottom = min( r.bottom, r.top + 3 * px( 20 ) );
    SetTextColor( surf.dc, th.text );
    SetBkMode( surf.dc, TRANSPARENT );
    DrawTextW( surf.dc, value, -1, &r, DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX | DT_END_ELLIPSIS );
    SelectObject( surf.dc, old );
    fields[field_count].rect = r;
    fields[field_count].value = value;
    field_count++;
    *y = r.bottom + px( 14 );
}

static void paint_pane(void)
{
    int x = pane_rect.left + px( 24 ), y = pane_rect.top + px( 24 ), width = pane_rect.right - x - px( 24 );
    const struct node *n;
    const struct device *dev;
    const WCHAR *state;
    COLORREF state_color = th.dim;
    RECT r, line = { pane_rect.left, pane_rect.top, pane_rect.left + px( 1 ), pane_rect.bottom };
    int h, count = 0;

    field_count = 0;
    SetRectEmpty( &confirm_rect );
    SetRectEmpty( &cancel_rect );
    if (pane_rect.right <= pane_rect.left) return;
    fill( &surf, &pane_rect, th.chrome );
    fill( &surf, &line, separator() );
    if (selected < 0 || selected >= row_count) return;
    n = &nodes[rows[selected]];
    dev = n->kind == NODE_DEVICE ? &devices[n->index] : NULL;

    /* the picture, the name, what it is */
    draw_hicon( node_icon( n, px( 32 ) ), x, y, px( 32 ) );
    y += px( 32 ) + px( 16 );
    h = min( text_height( node_name( n ), get_font( F_TITLE ), width ), 3 * px( 28 ) );
    SetRect( &r, x, y, x + width, y + h );
    draw_text( &surf, node_name( n ), -1, &r, get_font( F_TITLE ), th.text, DT_LEFT | DT_WORDBREAK );
    y += h + px( 4 );
    SetRect( &r, x, y, x + width, y + px( 20 ) );
    if (dev)
    {
        draw_text( &surf, classes[dev->cls].name, -1, &r, get_font( F_UI ), th.dim, DT_LEFT );
        y += px( 24 );
        state = device_state( dev, &state_color );
        if (!state)
        {
            state = tr( L"Working properly", L"Працює нормально" );
            state_color = th.dim;
        }
        SetRect( &r, x, y, x + width, y + px( 20 ) );
        draw_text( &surf, state, -1, &r, get_font( F_UI ), state_color, DT_LEFT );
        y += px( 24 );
    }
    else
    {
        for (int i = 0; i < node_count; i++)
            if (nodes[i].kind == NODE_DEVICE && (n->kind == NODE_ROOT || nodes[i].parent == rows[selected]))
                count++;
        draw_text( &surf, count_text( count ), -1, &r, get_font( F_UI ), th.dim, DT_LEFT );
        y += px( 24 );
    }

    if (notice[0])
    {
        h = text_height( notice, get_font( F_UI ), width );
        SetRect( &r, x, y + px( 8 ), x + width, y + px( 8 ) + h );
        draw_text( &surf, notice, -1, &r, get_font( F_UI ),
                   notice_error ? (th.dark ? RGB( 0xff, 0x99, 0xa4 ) : RGB( 0xc4, 0x2b, 0x1c )) : th.dim,
                   DT_LEFT | DT_WORDBREAK );
        y += px( 8 ) + h;
    }

    if (dev && confirm_remove)
    {
        y += px( 16 );
        SetRect( &r, x, y, x + width, y + px( 20 ) );
        draw_text( &surf, tr( L"Uninstall this device?", L"Видалити цей пристрій?" ), -1, &r, get_font( F_UI_SEMI ),
                   th.text, DT_LEFT );
        y += px( 28 );
        x += pane_button( tr( L"Uninstall", L"Видалити" ), x, y, TRUE, Z_CONFIRM, &confirm_rect ) + px( 8 );
        pane_button( tr( L"Cancel", L"Скасувати" ), x, y, FALSE, Z_CANCEL, &cancel_rect );
        x = pane_rect.left + px( 24 );
        y += px( 32 );
    }

    if (!dev) return;
    y += px( 16 );
    if (!details_for) return;
    add_field( tr( L"Manufacturer", L"Виробник" ), details.manufacturer, x, &y, width );
    add_field( tr( L"Location", L"Розташування" ), details.location, x, &y, width );
    add_field( tr( L"Driver provider", L"Постачальник драйвера" ), details.provider, x, &y, width );
    add_field( tr( L"Driver version", L"Версія драйвера" ), details.version, x, &y, width );
    add_field( tr( L"Driver date", L"Дата драйвера" ), details.date, x, &y, width );
    add_field( tr( L"Service", L"Служба" ), details.service, x, &y, width );
    add_field( tr( L"Hardware ID", L"ID обладнання" ), details.hardware_id, x, &y, width );
    add_field( tr( L"Device instance path", L"Шлях до екземпляра пристрою" ), dev->id, x, &y, width );
}

static void paint( HDC hdc )
{
    RECT client;

    GetClientRect( frame, &client );
    if (!surface_size( &surf, client.right, client.bottom )) return;
    paint_bar();
    paint_list();
    paint_pane();
    GdiFlush();
    BitBlt( hdc, 0, 0, client.right, client.bottom, surf.dc, 0, 0, SRCCOPY );
}

static void redraw(void)
{
    InvalidateRect( frame, NULL, FALSE );
}

/**********************************************************************
 *          Selection and the list
 */

static void load_details(void)
{
    const struct device *dev = selected_device();

    details_for = FALSE;
    if (dev)
    {
        device_details( dev, &details );
        details_for = TRUE;
    }
}

static void select_row( int row, BOOL keep_notice )
{
    row = row_count ? max( 0, min( row, row_count - 1 ) ) : -1;
    if (row != selected || !keep_notice)
    {
        if (!keep_notice) notice[0] = 0;
        confirm_remove = FALSE;
    }
    selected = row;
    if (row >= 0) node_key( &nodes[rows[row]], selected_key, ARRAY_SIZE(selected_key) );
    load_details();
    layout_buttons();

    /* in sight */
    if (row >= 0)
    {
        int top = px( 4 ) + row * px( ROW_H ), view_h = list_rect.bottom - list_rect.top;
        if (top < scroll_y) scroll_y = top;
        else if (top + px( ROW_H ) + px( 4 ) > scroll_y + view_h) scroll_y = top + px( ROW_H ) + px( 4 ) - view_h;
        clamp_scroll();
    }
    redraw();
}

/* the rows again, the selection kept by its key */
static void refresh_rows(void)
{
    WCHAR key[MAX_DEVICE_ID_LEN + 1];
    int row = 0;

    build_rows();
    for (int i = 0; i < row_count; i++)
    {
        node_key( &nodes[rows[i]], key, ARRAY_SIZE(key) );
        if (!wcsicmp( key, selected_key ) && (selected_key[0] || nodes[rows[i]].kind == NODE_ROOT))
        {
            row = i;
            break;
        }
    }
    selected = -1;
    select_row( row, TRUE );
    clamp_scroll();
}

static void reload(void)
{
    data_load();
    refresh_rows();
}

static void toggle_row( int row )
{
    WCHAR key[MAX_DEVICE_ID_LEN + 1];

    if (row < 0 || row >= row_count || !nodes[rows[row]].has_children || query[0]) return;
    node_key( &nodes[rows[row]], key, ARRAY_SIZE(key) );
    set_open_key( key, !is_open_key( key ) );
    refresh_rows();
}

static void set_row_open( int row, BOOL open )
{
    WCHAR key[MAX_DEVICE_ID_LEN + 1];

    if (row < 0 || row >= row_count || !nodes[rows[row]].has_children || query[0]) return;
    node_key( &nodes[rows[row]], key, ARRAY_SIZE(key) );
    if (is_open_key( key ) == open) return;
    set_open_key( key, open );
    refresh_rows();
}

static int row_at( POINT pt )
{
    int row;

    if (!PtInRect( &list_rect, pt )) return -1;
    row = (pt.y - list_rect.top - px( 4 ) + scroll_y) / px( ROW_H );
    if (pt.y - list_rect.top - px( 4 ) + scroll_y < 0 || row >= row_count) return -1;
    return row;
}

/**********************************************************************
 *          Commands
 */

/* the change, from an elevated copy of this program when it needs one */
static DWORD run_elevated( const WCHAR *args )
{
    SHELLEXECUTEINFOW info = { sizeof(info) };
    WCHAR path[MAX_PATH];
    DWORD code = ERROR_CANCELLED;

    GetModuleFileNameW( NULL, path, ARRAY_SIZE(path) );
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.hwnd = frame;
    info.lpVerb = L"runas";
    info.lpFile = path;
    info.lpParameters = args;
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW( &info ) || !info.hProcess) return GetLastError() ? GetLastError() : ERROR_CANCELLED;
    WaitForSingleObject( info.hProcess, INFINITE );
    GetExitCodeProcess( info.hProcess, &code );
    CloseHandle( info.hProcess );
    return code;
}

static void report( DWORD err, const WCHAR *done )
{
    notice_error = FALSE;
    if (err == ERROR_SUCCESS) lstrcpynW( notice, done, ARRAY_SIZE(notice) );
    else if (err == ERROR_SUCCESS_REBOOT_REQUIRED)
        lstrcpynW( notice, tr( L"The change takes effect after a restart.", L"Зміна набуде чинності після перезавантаження." ),
                   ARRAY_SIZE(notice) );
    else if (err == ERROR_CANCELLED) notice[0] = 0;
    else
    {
        WCHAR *text = NULL;

        notice_error = TRUE;
        FormatMessageW( FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
                        err, 0, (WCHAR *)&text, 0, NULL );
        swprintf( notice, ARRAY_SIZE(notice), L"%s %s", tr( L"Could not do it:", L"Не вдалося:" ),
                  text ? text : L"" );
        if (text) LocalFree( text );
        StrTrimW( notice, L" \r\n" );
    }
}

static void change_device( enum device_action action )
{
    const struct device *dev = selected_device();
    static const WCHAR *const switches[] = { L"/enable", L"/disable", L"/uninstall" };
    WCHAR args[MAX_DEVICE_ID_LEN + 32];
    DWORD err;

    if (!dev) return;
    err = device_change( dev->id, action );
    if (err == ERROR_ACCESS_DENIED)
    {
        swprintf( args, ARRAY_SIZE(args), L"%s \"%s\"", switches[action], dev->id );
        err = run_elevated( args );
    }
    report( err, action == ACTION_ENABLE ? tr( L"The device is enabled.", L"Пристрій увімкнено." ) :
                 action == ACTION_DISABLE ? tr( L"The device is disabled.", L"Пристрій вимкнено." ) :
                 tr( L"The device is uninstalled.", L"Пристрій видалено." ) );
    data_load();
    refresh_rows();
}

static void update_driver(void)
{
    const struct device *dev = selected_device();
    OPENFILENAMEW ofn = { sizeof(ofn) };
    WCHAR file[MAX_PATH] = { 0 }, filter[128], args[MAX_DEVICE_ID_LEN + MAX_PATH + 32];
    const WCHAR *name = tr( L"Driver setup information (*.inf)", L"Відомості для встановлення драйвера (*.inf)" );
    DWORD err;

    if (!dev) return;
    swprintf( filter, ARRAY_SIZE(filter) - 1, L"%s|*.inf|", name );
    for (WCHAR *p = filter; *p; p++) if (*p == '|') *p = 0;
    ofn.hwndOwner = frame;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = ARRAY_SIZE(file);
    ofn.lpstrTitle = tr( L"Update driver", L"Оновити драйвер" );
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW( &ofn )) return;

    err = device_update_driver( frame, dev, file );
    if (err == ERROR_ACCESS_DENIED)
    {
        swprintf( args, ARRAY_SIZE(args), L"/update \"%s\" \"%s\"", dev->id, file );
        err = run_elevated( args );
    }
    report( err, tr( L"The driver is installed.", L"Драйвер встановлено." ) );
    data_load();
    refresh_rows();
}

static void scan(void)
{
    HCURSOR old = SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_WAIT ) );

    devices_rescan();
    notice[0] = 0;
    reload();
    SetCursor( old );
}

static void view_menu( const RECT *anchor )
{
    struct menu_item items[] =
    {
        { 1, tr( L"Devices by type", L"Пристрої за типом" ), NULL, NULL, MFT_RADIOCHECK | (view == VIEW_TYPE ? MFS_CHECKED : 0) },
        { 2, tr( L"Devices by connection", L"Пристрої за підключенням" ), NULL, NULL,
          MFT_RADIOCHECK | (view == VIEW_CONNECTION ? MFS_CHECKED : 0) },
        { 0 },
        { 3, tr( L"Show hidden devices", L"Показати приховані пристрої" ), NULL, NULL, show_hidden ? MFS_CHECKED : 0 },
    };
    RECT r = *anchor;

    MapWindowPoints( frame, NULL, (POINT *)&r, 2 );
    switch (menu_run( frame, &r, items, ARRAY_SIZE(items) ))
    {
    case 1: view = VIEW_TYPE; break;
    case 2: view = VIEW_CONNECTION; break;
    case 3: show_hidden = !show_hidden; break;
    default: return;
    }
    set_setting( L"View", view );
    set_setting( L"ShowHidden", show_hidden );
    refresh_rows();
}

static void command( enum command cmd )
{
    const struct device *dev = selected_device();

    switch (cmd)
    {
    case CMD_SCAN: scan(); break;
    case CMD_UPDATE: update_driver(); break;
    case CMD_TOGGLE:
        if (dev && device_disabled( dev )) change_device( ACTION_ENABLE );
        else if (dev && (dev->status & DN_DISABLEABLE)) change_device( ACTION_DISABLE );
        break;
    case CMD_REMOVE:
        if (dev)
        {
            confirm_remove = TRUE;
            notice[0] = 0;
            redraw();
        }
        break;
    case CMD_VIEW:
        for (int i = 0; i < button_count; i++)
            if (buttons[i].id == CMD_VIEW) view_menu( &buttons[i].rect );
        break;
    default: break;
    }
}

static void copy_text( const WCHAR *text )
{
    size_t len = (wcslen( text ) + 1) * sizeof(WCHAR);
    HGLOBAL mem;

    if (!OpenClipboard( frame )) return;
    EmptyClipboard();
    if ((mem = GlobalAlloc( GMEM_MOVEABLE, len )))
    {
        memcpy( GlobalLock( mem ), text, len );
        GlobalUnlock( mem );
        SetClipboardData( CF_UNICODETEXT, mem );
    }
    CloseClipboard();
}

static void context_menu( POINT screen )
{
    const struct device *dev = selected_device();
    struct menu_item items[8];
    int count = 0;
    RECT r = { screen.x, screen.y, screen.x, screen.y };

    if (dev)
    {
        if (dev->present)
        {
            items[count++] = (struct menu_item){ CMD_UPDATE, tr( L"Update driver", L"Оновити драйвер" ), "update" };
            if (device_disabled( dev ))
                items[count++] = (struct menu_item){ CMD_TOGGLE, tr( L"Enable device", L"Увімкнути пристрій" ), "enable" };
            else if (dev->status & DN_DISABLEABLE)
                items[count++] = (struct menu_item){ CMD_TOGGLE, tr( L"Disable device", L"Вимкнути пристрій" ), "disable" };
        }
        items[count++] = (struct menu_item){ CMD_REMOVE, tr( L"Uninstall device", L"Видалити пристрій" ), "delete" };
        items[count++] = (struct menu_item){ 0 };
    }
    items[count++] = (struct menu_item){ CMD_SCAN, tr( L"Scan for hardware changes", L"Сканувати на наявність змін обладнання" ),
                                         "search" };
    if (dev)
    {
        items[count++] = (struct menu_item){ 0 };
        items[count++] = (struct menu_item){ 100, tr( L"Copy device instance path", L"Копіювати шлях до екземпляра" ), "copy" };
    }
    count = menu_run( frame, &r, items, count );
    if (count == 100) copy_text( dev->id );
    else if (count > CMD_NONE && count < CMD_COUNT) command( count );
}

/**********************************************************************
 *          Input
 */

static enum zone zone_at( POINT pt, int *index )
{
    RECT thumb_area = { list_rect.right - px( 14 ), list_rect.top, list_rect.right, list_rect.bottom };
    int row;

    *index = -1;
    for (int i = 0; i < button_count; i++)
        if (PtInRect( &buttons[i].rect, pt ))
        {
            *index = i;
            return Z_BUTTON;
        }
    if (PtInRect( &confirm_rect, pt )) return Z_CONFIRM;
    if (PtInRect( &cancel_rect, pt )) return Z_CANCEL;
    for (int i = 0; i < field_count; i++)
        if (PtInRect( &fields[i].rect, pt ))
        {
            *index = i;
            return Z_FIELD;
        }
    if (list_height() > list_rect.bottom - list_rect.top && PtInRect( &thumb_area, pt )) return Z_SCROLL;
    if ((row = row_at( pt )) >= 0)
    {
        const struct node *n = &nodes[rows[row]];
        int x = list_rect.left + px( 8 ) + n->depth * px( INDENT );

        *index = row;
        if (n->has_children && pt.x >= x && pt.x < x + px( 24 )) return Z_CHEVRON;
        return Z_ROW;
    }
    return Z_NONE;
}

static void scroll_to_thumb( int y )
{
    int view_h = list_rect.bottom - list_rect.top, total = list_height();
    int len = max( px( 24 ), view_h * view_h / max( total, 1 ) );

    scroll_y = (y - drag_offset - list_rect.top) * (total - view_h) / max( 1, view_h - len );
    clamp_scroll();
    redraw();
}

static void key_down( WPARAM key )
{
    int page = max( 1, (list_rect.bottom - list_rect.top) / px( ROW_H ) - 1 );
    BOOL ctrl = GetKeyState( VK_CONTROL ) < 0;

    switch (key)
    {
    case VK_UP: select_row( selected - 1, FALSE ); break;
    case VK_DOWN: select_row( selected + 1, FALSE ); break;
    case VK_PRIOR: select_row( selected - page, FALSE ); break;
    case VK_NEXT: select_row( selected + page, FALSE ); break;
    case VK_HOME: select_row( 0, FALSE ); break;
    case VK_END: select_row( row_count - 1, FALSE ); break;
    case VK_RIGHT:
        if (selected >= 0 && nodes[rows[selected]].has_children)
        {
            if (!node_open( rows[selected] )) set_row_open( selected, TRUE );
            else select_row( selected + 1, FALSE );
        }
        break;
    case VK_LEFT:
        if (selected >= 0)
        {
            if (nodes[rows[selected]].has_children && node_open( rows[selected] )) set_row_open( selected, FALSE );
            else
                for (int i = selected - 1; i >= 0; i--)
                    if (rows[i] == nodes[rows[selected]].parent)
                    {
                        select_row( i, FALSE );
                        break;
                    }
        }
        break;
    case VK_RETURN: toggle_row( selected ); break;
    case VK_DELETE: command( CMD_REMOVE ); break;
    case VK_F5: scan(); break;
    case 'F':
        if (ctrl) SetFocus( search_edit );
        break;
    case VK_APPS:
    {
        POINT pt = { list_rect.left + px( 40 ), list_rect.top + px( 4 ) + (selected + 1) * px( ROW_H ) - scroll_y };
        ClientToScreen( frame, &pt );
        context_menu( pt );
        break;
    }
    }
}

static WNDPROC edit_proc;

static LRESULT CALLBACK search_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_KEYDOWN && (wparam == VK_ESCAPE || wparam == VK_DOWN || wparam == VK_RETURN))
    {
        if (wparam == VK_ESCAPE) SetWindowTextW( hwnd, L"" );
        SetFocus( frame );
        return 0;
    }
    if (msg == WM_CHAR && (wparam == VK_ESCAPE || wparam == VK_RETURN)) return 0;
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) redraw();
    return CallWindowProcW( edit_proc, hwnd, msg, wparam, lparam );
}

/**********************************************************************
 *          The window
 */

static void menus_follow_theme(void)
{
    HMODULE uxtheme = GetModuleHandleW( L"uxtheme.dll" );
    int (WINAPI *set_mode)( int );
    void (WINAPI *flush)(void);

    if (!uxtheme && !(uxtheme = LoadLibraryW( L"uxtheme.dll" ))) return;
    set_mode = (void *)GetProcAddress( uxtheme, MAKEINTRESOURCEA( 135 ) );
    flush = (void *)GetProcAddress( uxtheme, MAKEINTRESOURCEA( 136 ) );
    if (set_mode) set_mode( th.dark ? 2 : 3 );
    if (flush) flush();
}

static void apply_theme(void)
{
    BOOL dark;

    theme_load();
    menus_follow_theme();
    dark = th.dark;
    DwmSetWindowAttribute( frame, 20, &dark, sizeof(dark) );
    if (field_brush) DeleteObject( field_brush );
    field_brush = CreateSolidBrush( th.field );
    fonts_reset();
    if (search_edit) SendMessageW( search_edit, WM_SETFONT, (WPARAM)get_font( F_UI ), TRUE );
    layout();
    redraw();
}

static void dpi_changed( UINT new_dpi, const RECT *suggested )
{
    dpi = new_dpi;
    for (int i = 0; i < class_count; i++)
    {
        if (classes[i].icon_small) DestroyIcon( classes[i].icon_small );
        if (classes[i].icon_large) DestroyIcon( classes[i].icon_large );
        classes[i].icon_small = classes[i].icon_large = NULL;
    }
    fonts_reset();
    if (search_edit) SendMessageW( search_edit, WM_SETFONT, (WPARAM)get_font( F_UI ), TRUE );
    if (suggested)
        SetWindowPos( frame, NULL, suggested->left, suggested->top, suggested->right - suggested->left,
                      suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE );
    layout();
    redraw();
}

static LRESULT CALLBACK frame_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    POINT pt = { GET_X( lparam ), GET_Y( lparam ) };
    int index;
    enum zone zone;

    switch (msg)
    {
    case WM_CREATE:
        frame = hwnd;
        search_edit = CreateWindowExW( 0, L"EDIT", NULL, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
                                       (HMENU)1, instance, NULL );
        SendMessageW( search_edit, EM_SETCUEBANNER, TRUE, (LPARAM)tr( L"Search devices", L"Пошук пристроїв" ) );
        SendMessageW( search_edit, EM_LIMITTEXT, ARRAY_SIZE(query) - 1, 0 );
        edit_proc = (WNDPROC)SetWindowLongPtrW( search_edit, GWLP_WNDPROC, (LONG_PTR)search_proc );
        return 0;

    case WM_SIZE:
        layout();
        redraw();
        return 0;

    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lparam)->ptMinTrackSize.x = px( 560 );
        ((MINMAXINFO *)lparam)->ptMinTrackSize.y = px( 360 );
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint( hwnd, &ps );
        paint( hdc );
        EndPaint( hwnd, &ps );
        return 0;
    }

    case WM_CTLCOLOREDIT:
        SetTextColor( (HDC)wparam, th.text );
        SetBkColor( (HDC)wparam, th.field );
        return (LRESULT)field_brush;

    case WM_COMMAND:
        if (LOWORD( wparam ) == 1 && HIWORD( wparam ) == EN_CHANGE)
        {
            GetWindowTextW( search_edit, query, ARRAY_SIZE(query) );
            StrTrimW( query, L" " );
            scroll_y = 0;
            refresh_rows();
        }
        return 0;

    case WM_MOUSEMOVE:
    {
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };

        TrackMouseEvent( &tme );
        if (dragging_thumb)
        {
            scroll_to_thumb( pt.y );
            return 0;
        }
        zone = zone_at( pt, &index );
        if (zone != hot_zone || index != hot_index)
        {
            hot_zone = zone;
            hot_index = index;
            redraw();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (hot_zone != Z_NONE)
        {
            hot_zone = Z_NONE;
            hot_index = -1;
            redraw();
        }
        return 0;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        SetFocus( hwnd );
        zone = zone_at( pt, &index );
        if (zone == Z_SCROLL)
        {
            int view_h = list_rect.bottom - list_rect.top, total = list_height();
            int len = max( px( 24 ), view_h * view_h / max( total, 1 ) );
            int top = list_rect.top + (view_h - len) * scroll_y / max( 1, total - view_h );

            drag_offset = (pt.y >= top && pt.y < top + len) ? pt.y - top : len / 2;
            dragging_thumb = TRUE;
            SetCapture( hwnd );
            scroll_to_thumb( pt.y );
            return 0;
        }
        if (zone == Z_ROW || zone == Z_CHEVRON)
        {
            if (index != selected) select_row( index, FALSE );
            if (zone == Z_CHEVRON || msg == WM_LBUTTONDBLCLK) toggle_row( index );
            return 0;
        }
        pressed_zone = zone;
        pressed_index = index;
        if (zone != Z_NONE) SetCapture( hwnd );
        redraw();
        return 0;

    case WM_LBUTTONUP:
    {
        enum zone was = pressed_zone;
        int was_index = pressed_index;

        if (dragging_thumb)
        {
            dragging_thumb = FALSE;
            ReleaseCapture();
            redraw();
            return 0;
        }
        pressed_zone = Z_NONE;
        pressed_index = -1;
        if (GetCapture() == hwnd) ReleaseCapture();
        zone = zone_at( pt, &index );
        redraw();
        if (zone != was || index != was_index) return 0;
        if (zone == Z_BUTTON && buttons[index].enabled) command( buttons[index].id );
        else if (zone == Z_CONFIRM) change_device( ACTION_REMOVE );
        else if (zone == Z_CANCEL)
        {
            confirm_remove = FALSE;
            redraw();
        }
        return 0;
    }

    case WM_RBUTTONUP:
        zone = zone_at( pt, &index );
        if (zone == Z_ROW || zone == Z_CHEVRON)
        {
            if (index != selected) select_row( index, FALSE );
            ClientToScreen( hwnd, &pt );
            context_menu( pt );
        }
        else if (zone == Z_FIELD)
        {
            struct menu_item copy[] = { { 1, tr( L"Copy", L"Копіювати" ), "copy" } };
            const WCHAR *value = fields[index].value;
            RECT r;

            ClientToScreen( hwnd, &pt );
            SetRect( &r, pt.x, pt.y, pt.x, pt.y );
            if (menu_run( hwnd, &r, copy, 1 ) == 1) copy_text( value );
        }
        return 0;

    case WM_MOUSEWHEEL:
        scroll_y -= GET_WHEEL_DELTA_WPARAM( wparam ) * 3 * px( ROW_H ) / WHEEL_DELTA;
        clamp_scroll();
        redraw();
        return 0;

    case WM_KEYDOWN:
        key_down( wparam );
        return 0;

    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        redraw();
        return 0;

    case WM_SETTINGCHANGE:
        if (lparam && !lstrcmpW( (const WCHAR *)lparam, L"ImmersiveColorSet" )) apply_theme();
        return 0;

    case WM_DEVICECHANGE:
        /* a device came or went: the list as it is now */
        if (wparam == 0x8000 /* DBT_DEVICEARRIVAL */ || wparam == 0x8004 /* DBT_DEVICEREMOVECOMPLETE */ ||
            wparam == 0x0007 /* DBT_DEVNODES_CHANGED */)
            SetTimer( hwnd, 1, 500, NULL );
        return TRUE;

    case WM_TIMER:
        KillTimer( hwnd, wparam );
        reload();
        return 0;

    case 0x02e0: /* WM_DPICHANGED */
        dpi_changed( HIWORD( wparam ), (const RECT *)lparam );
        return 0;

    case WM_DESTROY:
    {
        WINDOWPLACEMENT wp = { sizeof(wp) };

        if (GetWindowPlacement( hwnd, &wp ))
        {
            set_setting( L"Width", wp.rcNormalPosition.right - wp.rcNormalPosition.left );
            set_setting( L"Height", wp.rcNormalPosition.bottom - wp.rcNormalPosition.top );
            set_setting( L"Maximized", wp.showCmd == SW_SHOWMAXIMIZED );
        }
        PostQuitMessage( 0 );
        return 0;
    }
    }
    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

/* devmgmt /enable|/disable|/uninstall "instance", /update "instance" "inf":
 * a change made elevated for the window that asked for it */
static int run_switch( int argc, WCHAR **argv )
{
    static const struct { const WCHAR *name; enum device_action action; } switches[] =
    {
        { L"/enable", ACTION_ENABLE }, { L"/disable", ACTION_DISABLE }, { L"/uninstall", ACTION_REMOVE },
    };

    if (argc >= 4 && !wcsicmp( argv[1], L"/update" ))
    {
        struct device dev = { argv[2] };
        return device_update_driver( NULL, &dev, argv[3] );
    }
    for (int i = 0; argc >= 3 && i < ARRAY_SIZE(switches); i++)
        if (!wcsicmp( argv[1], switches[i].name )) return device_change( argv[2], switches[i].action );
    return -1;
}

int WINAPI wWinMain( HINSTANCE inst, HINSTANCE prev, WCHAR *cmdline, int show )
{
    INITCOMMONCONTROLSEX controls = { sizeof(controls), ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES };
    WNDCLASSEXW cls = { sizeof(cls) };
    WCHAR **argv;
    int argc, w, h, code;
    RECT work;
    MSG msg;
    HDC hdc;

    instance = inst;
    argv = CommandLineToArgvW( GetCommandLineW(), &argc );
    if (argv && argc > 1 && (code = run_switch( argc, argv )) >= 0) return code;

    SetProcessDPIAware();
    hdc = GetDC( 0 );
    dpi = GetDeviceCaps( hdc, LOGPIXELSY );
    ReleaseDC( 0, hdc );
    InitCommonControlsEx( &controls );
    theme_load();
    menus_follow_theme();
    view = setting( L"View", VIEW_TYPE ) == VIEW_CONNECTION ? VIEW_CONNECTION : VIEW_TYPE;
    show_hidden = setting( L"ShowHidden", 0 ) != 0;
    set_open_key( L"", TRUE );

    cls.style = CS_DBLCLKS;
    cls.lpfnWndProc = frame_proc;
    cls.hInstance = inst;
    cls.hIcon = LoadImageW( inst, MAKEINTRESOURCEW( IDI_DEVMGMT ), IMAGE_ICON, GetSystemMetrics( SM_CXICON ),
                            GetSystemMetrics( SM_CYICON ), 0 );
    cls.hIconSm = LoadImageW( inst, MAKEINTRESOURCEW( IDI_DEVMGMT ), IMAGE_ICON, px( 16 ), px( 16 ), 0 );
    cls.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    cls.lpszClassName = L"ArcticDeviceManager";
    RegisterClassExW( &cls );

    SystemParametersInfoW( SPI_GETWORKAREA, 0, &work, 0 );
    w = min( (int)setting( L"Width", px( 1000 ) ), work.right - work.left );
    h = min( (int)setting( L"Height", px( 680 ) ), work.bottom - work.top );
    if (!CreateWindowExW( 0, cls.lpszClassName, tr( L"Device Manager", L"Диспетчер пристроїв" ),
                          WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, work.left + (work.right - work.left - w) / 2,
                          work.top + (work.bottom - work.top - h) / 2, w, h, NULL, NULL, inst, NULL ))
        return 1;
    apply_theme();
    data_load();
    build_rows();
    selected = -1;
    select_row( 0, FALSE );
    ShowWindow( frame, setting( L"Maximized", 0 ) && show == SW_SHOWNORMAL ? SW_SHOWMAXIMIZED : show );
    UpdateWindow( frame );
    SetFocus( frame );

    while (GetMessageW( &msg, NULL, 0, 0 ) > 0)
    {
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }
    return msg.wParam;
}

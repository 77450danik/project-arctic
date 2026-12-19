/*
 * Internet Explorer
 *
 * The browser's frame: a 1-to-1 IE6-style ReBar shell (menu bar with the
 * IE throbber on the right, standard navigation toolbar with Windows 2000
 * icons, Address bar with ComboBoxEx and Go button, and segmented status
 * bar). The page itself belongs to our own engine, arctichtml.dll, which
 * makes its own window ("Internet Explorer_Server") inside this one.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <windows.h>
#include <commctrl.h>

#include "arctic_html.h"

#include "resource.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#ifndef TBSTYLE_EX_MIXEDBUTTONS
#define TBSTYLE_EX_MIXEDBUTTONS 0x00000008
#endif
#ifndef BTNS_SHOWTEXT
#define BTNS_SHOWTEXT 0x0040
#endif

/* toolbar strip indices (res/toolbar.bmp) */
enum
{
    IMG_BACK = 0,
    IMG_FORWARD,
    IMG_STOP,
    IMG_REFRESH,
    IMG_HOME,
    IMG_SEARCH,
    IMG_FAVORITES,
    IMG_HISTORY,
    IMG_PRINT,
    IMG_GO,
    IMG_COUNT,
};

static HINSTANCE instance;
static ARCTIC_HTML_VIEW view;
static HWND frame, rebar, menubar, toolbar, throbber, addr_wrap, address, addr_edit, go_bar, status, progress;
static HIMAGELIST iml_normal, iml_hot, iml_dis, iml_addr;
static HICON ie_small, ie_big, url_icon, zone_icon;
static HFONT shell_font;
static UINT dpi = 96;
static WCHAR status_text[2200];
static BOOL is_loading;
static BOOL show_addrbar = TRUE, show_statusbar = TRUE;
static int throbber_tick;

#define IDT_THROBBER 1

/* the travel log: where the page has been, and where in that it is now */
#define MAX_HISTORY 100

static WCHAR *history[MAX_HISTORY];
static int history_count, history_index = -1;

/* favorites: built-in defaults plus %LOCALAPPDATA%\Arctic\Internet Explorer\favorites.txt */
#define MAX_FAVORITES 64

struct favorite
{
    WCHAR title[128];
    WCHAR url[512];
};

static struct favorite favorites[MAX_FAVORITES];
static int fav_count;

static int scale( int value )
{
    return MulDiv( value, dpi, 96 );
}

static const WCHAR *load_string( UINT id )
{
    static WCHAR buffers[8][256];
    static unsigned int next;
    WCHAR *buffer = buffers[next++ % ARRAY_SIZE(buffers)];

    if (!LoadStringW( instance, id, buffer, 256 )) *buffer = 0;
    return buffer;
}

static void free_imagelists(void)
{
    if (iml_normal) { ImageList_Destroy( iml_normal ); iml_normal = NULL; }
    if (iml_hot)    { ImageList_Destroy( iml_hot );    iml_hot = NULL; }
    if (iml_dis)    { ImageList_Destroy( iml_dis );    iml_dis = NULL; }
    if (iml_addr)   { ImageList_Destroy( iml_addr );   iml_addr = NULL; }
}

static void free_icons(void)
{
    if (ie_small)  { DestroyIcon( ie_small );  ie_small = NULL; }
    if (ie_big)    { DestroyIcon( ie_big );    ie_big = NULL; }
    if (url_icon)  { DestroyIcon( url_icon );  url_icon = NULL; }
    if (zone_icon) { DestroyIcon( zone_icon ); zone_icon = NULL; }
}

static HIMAGELIST load_strip( UINT res_id, int sz )
{
    HBITMAP bmp = LoadImageW( instance, MAKEINTRESOURCEW(res_id), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION );
    HIMAGELIST iml = ImageList_Create( sz, sz, ILC_COLOR32 | ILC_MASK, IMG_COUNT, 0 );

    if (iml && bmp) ImageList_Add( iml, bmp, NULL );
    if (bmp) DeleteObject( bmp );
    return iml;
}

static void load_dpi_assets(void)
{
    BOOL hi = dpi >= 144;
    int tb_sz = hi ? 40 : 20;
    int sm_sz = scale( 16 );
    int lg_sz = scale( 32 );

    free_imagelists();
    free_icons();

    ie_small  = LoadImageW( instance, MAKEINTRESOURCEW(IDI_IEXPLORE), IMAGE_ICON, sm_sz, sm_sz, LR_DEFAULTCOLOR );
    ie_big    = LoadImageW( instance, MAKEINTRESOURCEW(IDI_IEXPLORE), IMAGE_ICON, lg_sz, lg_sz, LR_DEFAULTCOLOR );
    url_icon  = LoadImageW( instance, MAKEINTRESOURCEW(IDI_URL),      IMAGE_ICON, sm_sz, sm_sz, LR_DEFAULTCOLOR );
    zone_icon = LoadImageW( instance, MAKEINTRESOURCEW(IDI_ZONE),     IMAGE_ICON, sm_sz, sm_sz, LR_DEFAULTCOLOR );

    if (frame)
    {
        SendMessageW( frame, WM_SETICON, ICON_SMALL, (LPARAM)ie_small );
        SendMessageW( frame, WM_SETICON, ICON_BIG, (LPARAM)ie_big );
    }

    iml_normal = load_strip( hi ? IDB_TOOLBAR_2X : IDB_TOOLBAR, tb_sz );
    iml_hot    = load_strip( hi ? IDB_TOOLBAR_HOT_2X : IDB_TOOLBAR_HOT, tb_sz );
    iml_dis    = load_strip( hi ? IDB_TOOLBAR_DIS_2X : IDB_TOOLBAR_DIS, tb_sz );

    if (toolbar)
    {
        SendMessageW( toolbar, TB_SETBITMAPSIZE, 0, MAKELONG( tb_sz, tb_sz ) );
        SendMessageW( toolbar, TB_SETIMAGELIST, 0, (LPARAM)iml_normal );
        SendMessageW( toolbar, TB_SETHOTIMAGELIST, 0, (LPARAM)iml_hot );
        SendMessageW( toolbar, TB_SETDISABLEDIMAGELIST, 0, (LPARAM)iml_dis );
    }
    if (go_bar)
    {
        SendMessageW( go_bar, TB_SETBITMAPSIZE, 0, MAKELONG( tb_sz, tb_sz ) );
        SendMessageW( go_bar, TB_SETIMAGELIST, 0, (LPARAM)iml_normal );
        SendMessageW( go_bar, TB_SETHOTIMAGELIST, 0, (LPARAM)iml_hot );
    }

    iml_addr = ImageList_Create( sm_sz, sm_sz, ILC_COLOR32 | ILC_MASK, 1, 0 );
    if (iml_addr && url_icon) ImageList_AddIcon( iml_addr, url_icon );
    if (address) SendMessageW( address, CBEM_SETIMAGELIST, 0, (LPARAM)iml_addr );
}

static void set_shell_font(void)
{
    NONCLIENTMETRICSW metrics = { .cbSize = sizeof(metrics) };
    HFONT font;

    if (!SystemParametersInfoForDpi( SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi ))
        return;
    if (!(font = CreateFontIndirectW( &metrics.lfMenuFont ))) return;

    if (shell_font) DeleteObject( shell_font );
    shell_font = font;
    if (rebar)   SendMessageW( rebar, WM_SETFONT, (WPARAM)font, TRUE );
    if (menubar) SendMessageW( menubar, WM_SETFONT, (WPARAM)font, TRUE );
    if (toolbar) SendMessageW( toolbar, WM_SETFONT, (WPARAM)font, TRUE );
    if (address) SendMessageW( address, WM_SETFONT, (WPARAM)font, TRUE );
    if (go_bar)  SendMessageW( go_bar, WM_SETFONT, (WPARAM)font, TRUE );
    if (status)  SendMessageW( status, WM_SETFONT, (WPARAM)font, TRUE );
}

static BOOL is_internet_url( const WCHAR *url )
{
    return url && (!_wcsnicmp( url, L"http:", 5 ) || !_wcsnicmp( url, L"https:", 6 ));
}

static void show_status(void)
{
    int parts[4];
    RECT rect, prog_rect;
    const WCHAR *cur = history_index >= 0 ? history[history_index] : L"about:arctic";

    if (!status) return;
    GetClientRect( status, &rect );
    parts[3] = rect.right;
    parts[2] = max( scale( 260 ), rect.right - scale( 130 ) );
    parts[1] = max( scale( 150 ), parts[2] - scale( 125 ) );
    parts[0] = max( scale( 60 ),  parts[1] - scale( 105 ) );

    SendMessageW( status, SB_SETPARTS, ARRAY_SIZE(parts), (LPARAM)parts );
    SendMessageW( status, SB_SETTEXTW, 0, (LPARAM)(*status_text ? status_text : load_string( IDS_READY )) );
    SendMessageW( status, SB_SETICON, 0, (LPARAM)url_icon );
    SendMessageW( status, SB_SETTEXTW, 1, (LPARAM)L"" );
    SendMessageW( status, SB_SETTEXTW, 2,
                  (LPARAM)load_string( ArcticHtmlOnGpu( view ) ? IDS_ON_VULKAN : IDS_ON_GDI ) );
    SendMessageW( status, SB_SETTEXTW, 3,
                  (LPARAM)load_string( is_internet_url( cur ) ? IDS_ZONE_INTERNET : IDS_ZONE_LOCAL ) );
    SendMessageW( status, SB_SETICON, 3, (LPARAM)zone_icon );

    if (progress)
    {
        if (SendMessageW( status, SB_GETRECT, 1, (LPARAM)&prog_rect ))
        {
            InflateRect( &prog_rect, -scale( 3 ), -scale( 2 ) );
            SetWindowPos( progress, NULL, prog_rect.left, prog_rect.top,
                          max( 1, prog_rect.right - prog_rect.left ),
                          max( 1, prog_rect.bottom - prog_rect.top ),
                          SWP_NOZORDER | SWP_NOACTIVATE );
        }
        ShowWindow( progress, is_loading ? SW_SHOW : SW_HIDE );
    }
}

static void layout_addr_wrap(void)
{
    RECT rc;
    SIZE go_sz = { 0, 0 };
    int combo_h, go_w;

    if (!addr_wrap || !address || !go_bar) return;
    GetClientRect( addr_wrap, &rc );
    SendMessageW( go_bar, TB_GETMAXSIZE, 0, (LPARAM)&go_sz );
    go_w = max( go_sz.cx, scale( 56 ) );
    combo_h = scale( 22 );
    SetWindowPos( address, NULL, 0, max( 0, (rc.bottom - combo_h) / 2 ),
                  max( scale( 60 ), rc.right - go_w - scale( 2 ) ), scale( 220 ),
                  SWP_NOZORDER | SWP_NOACTIVATE );
    SetWindowPos( go_bar, NULL, max( scale( 60 ), rc.right - go_w ),
                  max( 0, (rc.bottom - max( (int)go_sz.cy, combo_h )) / 2 ),
                  go_w, max( (int)go_sz.cy, rc.bottom ),
                  SWP_NOZORDER | SWP_NOACTIVATE );
}

static void layout(void)
{
    RECT client, rb_rect = { 0 }, st_rect = { 0 }, content;
    int top = 0, bottom;
    REBARBANDINFOW rbi = { .cbSize = sizeof(rbi), .fMask = RBBIM_SIZE };

    GetClientRect( frame, &client );

    /* keep menu bar + throbber aligned across the top row */
    if (rebar)
    {
        rbi.cx = max( scale( 120 ), client.right - scale( 42 ) );
        SendMessageW( rebar, RB_SETBANDINFOW, 0, (LPARAM)&rbi );
        SendMessageW( rebar, WM_SIZE, 0, MAKELPARAM( client.right, client.bottom ) );
        GetWindowRect( rebar, &rb_rect );
        top = rb_rect.bottom - rb_rect.top;
    }

    if (status && show_statusbar)
    {
        ShowWindow( status, SW_SHOW );
        SendMessageW( status, WM_SIZE, 0, 0 );
        GetWindowRect( status, &st_rect );
        bottom = max( client.bottom - (st_rect.bottom - st_rect.top), top );
    }
    else
    {
        if (status) ShowWindow( status, SW_HIDE );
        bottom = client.bottom;
    }

    content.left = 0;
    content.top = top;
    content.right = client.right;
    content.bottom = max( bottom, top );
    if (view) ArcticHtmlSetRect( view, &content );

    show_status();
}

static void update_buttons(void)
{
    if (!toolbar) return;
    SendMessageW( toolbar, TB_ENABLEBUTTON, IDM_BACK,    MAKELONG( history_index > 0, 0 ) );
    SendMessageW( toolbar, TB_ENABLEBUTTON, IDM_FORWARD, MAKELONG( history_index + 1 < history_count, 0 ) );
    SendMessageW( toolbar, TB_ENABLEBUTTON, IDM_STOP,    MAKELONG( is_loading, 0 ) );
}

static void set_loading( BOOL loading )
{
    is_loading = loading;
    update_buttons();
    if (progress)
    {
        SendMessageW( progress, PBM_SETMARQUEE, loading, 40 );
        ShowWindow( progress, loading ? SW_SHOW : SW_HIDE );
    }
    if (loading) SetTimer( frame, IDT_THROBBER, 120, NULL );
    else
    {
        KillTimer( frame, IDT_THROBBER );
        throbber_tick = 0;
    }
    if (throbber) InvalidateRect( throbber, NULL, TRUE );
}

/* --- address box & travel log --- */

static void address_record( const WCHAR *url )
{
    COMBOBOXEXITEMW item = { .mask = CBEIF_TEXT | CBEIF_IMAGE | CBEIF_SELECTEDIMAGE,
                             .iImage = 0, .iSelectedImage = 0 };
    int count;

    if (!address || !url || !*url) return;
    count = (int)SendMessageW( address, CB_GETCOUNT, 0, 0 );
    for (int i = 0; i < count; i++)
    {
        WCHAR buf[2084];

        if (SendMessageW( address, CB_GETLBTEXTLEN, i, 0 ) < (LRESULT)ARRAY_SIZE(buf) &&
            SendMessageW( address, CB_GETLBTEXT, i, (LPARAM)buf ) != CB_ERR && !wcscmp( buf, url ))
        {
            SendMessageW( address, CBEM_DELETEITEM, i, 0 );
            break;
        }
    }
    item.iItem = 0;
    item.pszText = (WCHAR *)url;
    SendMessageW( address, CBEM_INSERTITEMW, 0, (LPARAM)&item );
    while (SendMessageW( address, CB_GETCOUNT, 0, 0 ) > 25)
        SendMessageW( address, CBEM_DELETEITEM, 25, 0 );
}

static void set_address_text( const WCHAR *url )
{
    if (address) SetWindowTextW( address, url );
    if (addr_edit) SetWindowTextW( addr_edit, url );
}

static BOOL has_scheme( const WCHAR *text )
{
    for (const WCHAR *p = text; *p; p++)
    {
        if (*p == ':') return TRUE;
        if (*p == '.' || *p == '/' || *p == ' ') break;
    }
    return FALSE;
}

static void go_to( const WCHAR *url, BOOL navigate )
{
    WCHAR *copy = _wcsdup( url );

    if (!copy) return;
    while (history_count > history_index + 1) free( history[--history_count] );
    if (history_count == MAX_HISTORY)
    {
        free( history[0] );
        memmove( history, history + 1, (MAX_HISTORY - 1) * sizeof(*history) );
        history_count--;
    }
    history[history_count++] = copy;
    history_index = history_count - 1;
    update_buttons();
    address_record( url );
    set_address_text( url );
    show_status();
    if (navigate) ArcticHtmlNavigate( view, url );
}

static void travel_to_index( int index )
{
    if (index < 0 || index >= history_count) return;
    history_index = index;
    update_buttons();
    set_address_text( history[index] );
    show_status();
    ArcticHtmlNavigate( view, history[index] );
}

static void travel( int step )
{
    travel_to_index( history_index + step );
}

static void reload(void)
{
    if (history_index >= 0) ArcticHtmlNavigate( view, history[history_index] );
}

static BOOL looks_like_host( const WCHAR *text )
{
    BOOL dot = FALSE;

    if (!_wcsnicmp( text, L"localhost", 9 )) return TRUE;
    for (const WCHAR *p = text; *p; p++)
    {
        if (*p == ' ') return FALSE;
        if (*p == '/') break;
        if (*p == '.' && p > text && p[1] && p[1] != '.') dot = TRUE;
    }
    return dot;
}

static void search_url( const WCHAR *words, WCHAR *url, size_t size )
{
    static const char hex[] = "0123456789ABCDEF";
    char utf8[2048];
    int len = WideCharToMultiByte( CP_UTF8, 0, words, -1, utf8, sizeof(utf8), NULL, NULL ), n;

    n = _snwprintf( url, size, L"https://www.bing.com/search?q=" );
    for (int i = 0; i < len - 1 && n + 4 < (int)size; i++)
    {
        unsigned char c = utf8[i];

        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
            c == '_' || c == '~')
            url[n++] = c;
        else if (c == ' ') url[n++] = '+';
        else
        {
            url[n++] = '%';
            url[n++] = hex[c >> 4];
            url[n++] = hex[c & 15];
        }
    }
    url[n] = 0;
}

static void navigate_to_text( const WCHAR *raw )
{
    WCHAR typed[2084], url[2084 * 3], *text = typed;

    if (!raw) return;
    lstrcpynW( typed, raw, ARRAY_SIZE(typed) );
    while (*text == ' ') text++;
    if (!*text) return;

    if (*text == '?') search_url( text + 1, url, ARRAY_SIZE(url) );
    else if (has_scheme( text ) && !wcschr( text, ' ' )) lstrcpynW( url, text, ARRAY_SIZE(url) );
    else if (text[0] && text[1] == ':' && (text[2] == '\\' || text[2] == '/')) lstrcpynW( url, text, ARRAY_SIZE(url) );
    else if (looks_like_host( text ))
    {
        lstrcpynW( url, L"https://", ARRAY_SIZE(url) );
        lstrcatW( url, text );
    }
    else search_url( text, url, ARRAY_SIZE(url) );
    go_to( url, TRUE );
    if (view) SetFocus( ArcticHtmlGetWindow( view ) );
}

static void navigate(void)
{
    WCHAR typed[2084];

    if (!addr_edit || !GetWindowTextW( addr_edit, typed, ARRAY_SIZE(typed) )) return;
    navigate_to_text( typed );
}

static void focus_address(void)
{
    if (!addr_edit) return;
    SetFocus( addr_edit );
    SendMessageW( addr_edit, EM_SETSEL, 0, -1 );
}

/* --- favorites --- */

static BOOL fav_path( WCHAR path[MAX_PATH], BOOL create )
{
    WCHAR base[MAX_PATH];
    DWORD len = GetEnvironmentVariableW( L"LOCALAPPDATA", base, ARRAY_SIZE(base) );

    if (!len || len + 48 >= MAX_PATH) return FALSE;
    if (create)
    {
        swprintf( path, MAX_PATH, L"%s\\Arctic", base );
        CreateDirectoryW( path, NULL );
        swprintf( path, MAX_PATH, L"%s\\Arctic\\Internet Explorer", base );
        CreateDirectoryW( path, NULL );
    }
    swprintf( path, MAX_PATH, L"%s\\Arctic\\Internet Explorer\\favorites.txt", base );
    return TRUE;
}

static void add_fav_entry( const WCHAR *title, const WCHAR *url )
{
    if (fav_count >= MAX_FAVORITES || !url || !*url) return;
    for (int i = 0; i < fav_count; i++)
        if (!wcscmp( favorites[i].url, url )) return;
    lstrcpynW( favorites[fav_count].title, title && *title ? title : url, ARRAY_SIZE(favorites[0].title) );
    lstrcpynW( favorites[fav_count].url, url, ARRAY_SIZE(favorites[0].url) );
    fav_count++;
}

static void load_favorites(void)
{
    WCHAR path[MAX_PATH];
    FILE *f;
    char line[1024];

    fav_count = 0;
    add_fav_entry( L"Google", L"https://www.google.com/" );
    add_fav_entry( L"Bing", L"https://www.bing.com/" );
    add_fav_entry( L"Wikipedia", L"https://uk.wikipedia.org/" );
    add_fav_entry( L"GitHub", L"https://github.com/" );
    add_fav_entry( L"Arctic Home", L"about:arctic" );

    if (!fav_path( path, FALSE ) || !(f = _wfopen( path, L"rb" ))) return;
    while (fgets( line, sizeof(line), f ) && fav_count < MAX_FAVORITES)
    {
        char *tab = strchr( line, '\t' ), *nl = strpbrk( line, "\r\n" );
        WCHAR wtitle[128], wurl[512];

        if (nl) *nl = 0;
        if (!tab) continue;
        *tab++ = 0;
        if (MultiByteToWideChar( CP_UTF8, 0, line, -1, wtitle, ARRAY_SIZE(wtitle) ) &&
            MultiByteToWideChar( CP_UTF8, 0, tab, -1, wurl, ARRAY_SIZE(wurl) ))
            add_fav_entry( wtitle, wurl );
    }
    fclose( f );
}

static void save_current_favorite(void)
{
    WCHAR title[256] = L"", path[MAX_PATH];
    const WCHAR *url = history_index >= 0 ? history[history_index] : L"about:arctic";
    FILE *f;

    if (view) ArcticHtmlGetTitle( view, title, ARRAY_SIZE(title) );
    add_fav_entry( *title ? title : url, url );
    if (!fav_path( path, TRUE ) || !(f = _wfopen( path, L"wb" ))) return;
    for (int i = 5; i < fav_count; i++)
    {
        char utf_t[384], utf_u[1536];

        WideCharToMultiByte( CP_UTF8, 0, favorites[i].title, -1, utf_t, sizeof(utf_t), NULL, NULL );
        WideCharToMultiByte( CP_UTF8, 0, favorites[i].url, -1, utf_u, sizeof(utf_u), NULL, NULL );
        fprintf( f, "%s\t%s\r\n", utf_t, utf_u );
    }
    fclose( f );
}

/* --- popup menus --- */

static void show_popup( HWND bar, UINT cmd_id, HMENU menu )
{
    RECT rc;
    int idx = (int)SendMessageW( bar, TB_COMMANDTOINDEX, cmd_id, 0 );

    if (idx >= 0 && SendMessageW( bar, TB_GETITEMRECT, idx, (LPARAM)&rc ))
    {
        MapWindowPoints( bar, NULL, (POINT *)&rc, 2 );
        TrackPopupMenuEx( menu, TPM_LEFTALIGN | TPM_TOPALIGN, rc.left, rc.bottom, frame, NULL );
    }
}

static void show_history_menu( HWND bar, UINT cmd_id, int dir )
{
    HMENU menu = CreatePopupMenu();

    if (!menu) return;
    if (dir < 0)
    {
        for (int i = history_index - 1, shown = 0; i >= 0 && shown < 15; i--, shown++)
            AppendMenuW( menu, MF_STRING, IDM_HIST_BASE + i, history[i] );
    }
    else if (dir > 0)
    {
        for (int i = history_index + 1, shown = 0; i < history_count && shown < 15; i++, shown++)
            AppendMenuW( menu, MF_STRING, IDM_HIST_BASE + i, history[i] );
    }
    else
    {
        for (int i = history_count - 1, shown = 0; i >= 0 && shown < 20; i--, shown++)
            AppendMenuW( menu, MF_STRING | (i == history_index ? MF_CHECKED : 0),
                         IDM_HIST_BASE + i, history[i] );
    }
    if (GetMenuItemCount( menu ) > 0) show_popup( bar, cmd_id, menu );
    DestroyMenu( menu );
}

static void show_favorites_menu( HWND bar, UINT cmd_id )
{
    HMENU menu = CreatePopupMenu();

    if (!menu) return;
    AppendMenuW( menu, MF_STRING, IDM_FAV_ADD, L"Додати до обраного..." );
    AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
    for (int i = 0; i < fav_count; i++)
        AppendMenuW( menu, MF_STRING, IDM_FAV_BASE + i, favorites[i].title );
    show_popup( bar, cmd_id, menu );
    DestroyMenu( menu );
}

static void show_bar_menu( UINT cmd_id )
{
    HMENU menu = CreatePopupMenu();

    if (!menu) return;
    switch (cmd_id)
    {
    case IDM_FILE_MENU:
        AppendMenuW( menu, MF_STRING, IDM_FILE_NEW,  L"Нове вікно\tCtrl+N" );
        AppendMenuW( menu, MF_STRING, IDM_FILE_OPEN, L"Відкрити адресу...\tCtrl+L" );
        AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
        AppendMenuW( menu, MF_STRING, IDM_PRINT,     L"Друк..." );
        AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
        AppendMenuW( menu, MF_STRING, IDM_FILE_EXIT, L"Вихід" );
        break;
    case IDM_EDIT_MENU:
        AppendMenuW( menu, MF_STRING, IDM_EDIT_CUT,    L"Вирізати\tCtrl+X" );
        AppendMenuW( menu, MF_STRING, IDM_EDIT_COPY,   L"Копіювати\tCtrl+C" );
        AppendMenuW( menu, MF_STRING, IDM_EDIT_PASTE,  L"Вставити\tCtrl+V" );
        AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
        AppendMenuW( menu, MF_STRING, IDM_EDIT_SELALL, L"Виділити все\tCtrl+A" );
        break;
    case IDM_VIEW_MENU:
        AppendMenuW( menu, MF_STRING | (show_addrbar ? MF_CHECKED : 0),   IDM_VIEW_ADDRBAR, L"Рядок адреси" );
        AppendMenuW( menu, MF_STRING | (show_statusbar ? MF_CHECKED : 0), IDM_VIEW_STATUS,  L"Рядок стану" );
        AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
        AppendMenuW( menu, MF_STRING | (history_index > 0 ? 0 : MF_GRAYED),                 IDM_BACK,    L"Назад\tAlt+Left" );
        AppendMenuW( menu, MF_STRING | (history_index + 1 < history_count ? 0 : MF_GRAYED), IDM_FORWARD, L"Вперед\tAlt+Right" );
        AppendMenuW( menu, MF_STRING, IDM_HOME, L"Домашня\tAlt+Home" );
        AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
        AppendMenuW( menu, MF_STRING | (is_loading ? 0 : MF_GRAYED), IDM_STOP,    L"Зупинити\tEsc" );
        AppendMenuW( menu, MF_STRING,                                IDM_REFRESH, L"Оновити\tF5" );
        break;
    case IDM_FAV_MENU:
        AppendMenuW( menu, MF_STRING, IDM_FAV_ADD, L"Додати до обраного..." );
        AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
        for (int i = 0; i < fav_count; i++)
            AppendMenuW( menu, MF_STRING, IDM_FAV_BASE + i, favorites[i].title );
        break;
    case IDM_TOOLS_MENU:
        AppendMenuW( menu, MF_STRING, IDM_SEARCH,  L"Пошук в інтернеті" );
        AppendMenuW( menu, MF_STRING, IDM_HISTORY, L"Журнал переглядів" );
        break;
    case IDM_HELP_MENU:
        AppendMenuW( menu, MF_STRING, IDM_HELP_ABOUT, L"Про Internet Explorer" );
        break;
    }
    show_popup( menubar, cmd_id, menu );
    DestroyMenu( menu );
}

/* --- child window procedures --- */

static LRESULT CALLBACK address_edit_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                           UINT_PTR id, DWORD_PTR data )
{
    if (msg == WM_KEYDOWN && wp == VK_RETURN)
    {
        navigate();
        return 0;
    }
    if (msg == WM_CHAR && wp == VK_RETURN) return 0;
    if (msg == WM_KEYDOWN && wp == 'A' && GetKeyState( VK_CONTROL ) < 0)
    {
        SendMessageW( hwnd, EM_SETSEL, 0, -1 );
        return 0;
    }
    return DefSubclassProc( hwnd, msg, wp, lp );
}

static LRESULT CALLBACK addr_wrap_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_SIZE:
        layout_addr_wrap();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_GO)
        {
            navigate();
            return 0;
        }
        if (LOWORD(wp) == IDC_ADDRESS && HIWORD(wp) == CBN_SELENDOK)
        {
            int sel = (int)SendMessageW( address, CB_GETCURSEL, 0, 0 );
            WCHAR buf[2084];

            if (sel != CB_ERR && SendMessageW( address, CB_GETLBTEXTLEN, sel, 0 ) < (LRESULT)ARRAY_SIZE(buf) &&
                SendMessageW( address, CB_GETLBTEXT, sel, (LPARAM)buf ) != CB_ERR)
                navigate_to_text( buf );
            return 0;
        }
        break;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

static LRESULT CALLBACK throbber_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint( hwnd, &ps );
        RECT rc;
        int sz = scale( 16 );
        int dx = is_loading && (throbber_tick & 1) ? 1 : 0;

        GetClientRect( hwnd, &rc );
        FillRect( dc, &rc, (HBRUSH)(COLOR_WINDOW + 1) );
        DrawEdge( dc, &rc, EDGE_SUNKEN, BF_RECT );
        if (ie_small)
            DrawIconEx( dc, (rc.right - sz) / 2 + dx, (rc.bottom - sz) / 2,
                        ie_small, sz, sz, 0, NULL, DI_NORMAL );
        EndPaint( hwnd, &ps );
        return 0;
    }
    case WM_LBUTTONUP:
        go_to( L"about:arctic", TRUE );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

/* --- construction --- */

static BOOL create_children( HWND hwnd )
{
    WNDCLASSW wrap_cls = { .lpfnWndProc = addr_wrap_proc, .hInstance = instance,
                           .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
                           .lpszClassName = L"ArcticIEAddrWrap" };
    WNDCLASSW throb_cls = { .lpfnWndProc = throbber_proc, .hInstance = instance,
                            .hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_HAND ),
                            .lpszClassName = L"ArcticIEThrobber" };
    REBARINFO rbi = { .cbSize = sizeof(rbi), .fMask = RBIM_IMAGELIST };
    REBARBANDINFOW band = { .cbSize = sizeof(band) };
    TBBUTTON menu_btns[] =
    {
        { I_IMAGENONE, IDM_FILE_MENU,  TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE, { 0 }, 0, (INT_PTR)load_string( IDS_MENU_FILE ) },
        { I_IMAGENONE, IDM_EDIT_MENU,  TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE, { 0 }, 0, (INT_PTR)load_string( IDS_MENU_EDIT ) },
        { I_IMAGENONE, IDM_VIEW_MENU,  TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE, { 0 }, 0, (INT_PTR)load_string( IDS_MENU_VIEW ) },
        { I_IMAGENONE, IDM_FAV_MENU,   TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE, { 0 }, 0, (INT_PTR)load_string( IDS_MENU_FAVORITES ) },
        { I_IMAGENONE, IDM_TOOLS_MENU, TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE, { 0 }, 0, (INT_PTR)load_string( IDS_MENU_TOOLS ) },
        { I_IMAGENONE, IDM_HELP_MENU,  TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE, { 0 }, 0, (INT_PTR)load_string( IDS_MENU_HELP ) },
    };
    TBBUTTON nav_btns[] =
    {
        { IMG_BACK,      IDM_BACK,      0,               BTNS_DROPDOWN | BTNS_AUTOSIZE | BTNS_SHOWTEXT, { 0 }, 0, (INT_PTR)load_string( IDS_BACK ) },
        { IMG_FORWARD,   IDM_FORWARD,   0,               BTNS_DROPDOWN | BTNS_AUTOSIZE,                 { 0 }, 0, (INT_PTR)load_string( IDS_FORWARD ) },
        { IMG_STOP,      IDM_STOP,      0,               BTNS_BUTTON | BTNS_AUTOSIZE,                   { 0 }, 0, (INT_PTR)load_string( IDS_STOP ) },
        { IMG_REFRESH,   IDM_REFRESH,   TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE,                   { 0 }, 0, (INT_PTR)load_string( IDS_REFRESH ) },
        { IMG_HOME,      IDM_HOME,      TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE,                   { 0 }, 0, (INT_PTR)load_string( IDS_HOME ) },
        { 0,             0,             TBSTATE_ENABLED, BTNS_SEP,                                      { 0 }, 0, 0 },
        { IMG_SEARCH,    IDM_SEARCH,    TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT,   { 0 }, 0, (INT_PTR)load_string( IDS_SEARCH ) },
        { IMG_FAVORITES, IDM_FAVORITES, TBSTATE_ENABLED, BTNS_WHOLEDROPDOWN | BTNS_AUTOSIZE | BTNS_SHOWTEXT, { 0 }, 0, (INT_PTR)load_string( IDS_FAVORITES ) },
        { IMG_HISTORY,   IDM_HISTORY,   TBSTATE_ENABLED, BTNS_WHOLEDROPDOWN | BTNS_AUTOSIZE,            { 0 }, 0, (INT_PTR)load_string( IDS_HISTORY ) },
        { 0,             0,             TBSTATE_ENABLED, BTNS_SEP,                                      { 0 }, 0, 0 },
        { IMG_PRINT,     IDM_PRINT,     TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE,                   { 0 }, 0, (INT_PTR)load_string( IDS_PRINT ) },
    };
    TBBUTTON go_btn[] =
    {
        { IMG_GO, IDC_GO, TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT, { 0 }, 0, (INT_PTR)load_string( IDS_GO ) },
    };
    RECT content = { 0, 0, 0, 0 };
    DWORD btn_sz;
    int menu_h, tb_h, addr_h;

    RegisterClassW( &wrap_cls );
    RegisterClassW( &throb_cls );

    rebar = CreateWindowExW( WS_EX_TOOLWINDOW, REBARCLASSNAMEW, NULL,
                             WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS |
                             RBS_VARHEIGHT | RBS_BANDBORDERS | RBS_DBLCLKTOGGLE | CCS_NODIVIDER,
                             0, 0, 0, 0, hwnd, (HMENU)IDC_REBAR, instance, NULL );
    status = CreateWindowExW( 0, STATUSCLASSNAMEW, NULL, WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                              0, 0, 0, 0, hwnd, (HMENU)IDC_STATUS, instance, NULL );
    if (!rebar || !status) return FALSE;
    SendMessageW( rebar, RB_SETBARINFO, 0, (LPARAM)&rbi );

    progress = CreateWindowExW( 0, PROGRESS_CLASSW, NULL, WS_CHILD | PBS_MARQUEE,
                                0, 0, 0, 0, status, (HMENU)IDC_PROGRESS, instance, NULL );

    /* band 0: menu bar */
    menubar = CreateWindowExW( 0, TOOLBARCLASSNAMEW, NULL,
                               WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TRANSPARENT |
                               CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
                               0, 0, 0, 0, rebar, (HMENU)IDC_MENUBAR, instance, NULL );
    /* band 1: IE throbber */
    throbber = CreateWindowExW( 0, L"ArcticIEThrobber", NULL, WS_CHILD | WS_VISIBLE,
                                0, 0, 0, 0, rebar, (HMENU)IDC_THROBBER, instance, NULL );
    /* band 2: standard buttons */
    toolbar = CreateWindowExW( 0, TOOLBARCLASSNAMEW, NULL,
                               WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TOOLTIPS |
                               TBSTYLE_TRANSPARENT | CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
                               0, 0, 0, 0, rebar, (HMENU)IDC_TOOLBAR, instance, NULL );
    /* band 3: address wrap (ComboBoxEx + Go toolbar) */
    addr_wrap = CreateWindowExW( 0, L"ArcticIEAddrWrap", NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                 0, 0, 0, 0, rebar, (HMENU)IDC_ADDR_WRAP, instance, NULL );
    address = CreateWindowExW( 0, WC_COMBOBOXEXW, NULL,
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL,
                               0, 0, 100, 200, addr_wrap, (HMENU)IDC_ADDRESS, instance, NULL );
    go_bar = CreateWindowExW( 0, TOOLBARCLASSNAMEW, NULL,
                              WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TRANSPARENT |
                              CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
                              0, 0, 0, 0, addr_wrap, (HMENU)IDC_GO_BAR, instance, NULL );
    if (!menubar || !throbber || !toolbar || !addr_wrap || !address || !go_bar) return FALSE;

    set_shell_font();
    load_dpi_assets();

    SendMessageW( menubar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0 );
    SendMessageW( menubar, TB_SETBITMAPSIZE, 0, MAKELONG( 0, 0 ) );
    SendMessageW( menubar, TB_ADDBUTTONSW, ARRAY_SIZE(menu_btns), (LPARAM)menu_btns );
    SendMessageW( menubar, TB_AUTOSIZE, 0, 0 );

    SendMessageW( toolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0 );
    SendMessageW( toolbar, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DRAWDDARROWS | TBSTYLE_EX_MIXEDBUTTONS );
    SendMessageW( toolbar, TB_SETMAXTEXTROWS, 1, 0 );
    SendMessageW( toolbar, TB_ADDBUTTONSW, ARRAY_SIZE(nav_btns), (LPARAM)nav_btns );
    SendMessageW( toolbar, TB_AUTOSIZE, 0, 0 );

    SendMessageW( go_bar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0 );
    SendMessageW( go_bar, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS );
    SendMessageW( go_bar, TB_SETMAXTEXTROWS, 1, 0 );
    SendMessageW( go_bar, TB_ADDBUTTONSW, ARRAY_SIZE(go_btn), (LPARAM)go_btn );
    SendMessageW( go_bar, TB_AUTOSIZE, 0, 0 );

    addr_edit = (HWND)SendMessageW( address, CBEM_GETEDITCONTROL, 0, 0 );
    if (addr_edit)
    {
        SetWindowSubclass( addr_edit, address_edit_proc, 0, 0 );
        SendMessageW( addr_edit, EM_SETLIMITTEXT, 2048, 0 );
    }

    btn_sz = (DWORD)SendMessageW( menubar, TB_GETBUTTONSIZE, 0, 0 );
    menu_h = max( HIWORD(btn_sz), scale( 22 ) );
    btn_sz = (DWORD)SendMessageW( toolbar, TB_GETBUTTONSIZE, 0, 0 );
    tb_h = max( HIWORD(btn_sz), scale( 28 ) );
    addr_h = scale( 24 );

    /* insert bands into rebar */
    band.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_SIZE;
    band.fStyle = RBBS_GRIPPERALWAYS | RBBS_CHILDEDGE;
    band.hwndChild = menubar;
    band.cxMinChild = scale( 200 );
    band.cyMinChild = menu_h;
    band.cx = scale( 900 );
    SendMessageW( rebar, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&band );

    band.fStyle = RBBS_NOGRIPPER | RBBS_FIXEDSIZE;
    band.hwndChild = throbber;
    band.cxMinChild = scale( 38 );
    band.cyMinChild = menu_h;
    band.cx = scale( 38 );
    SendMessageW( rebar, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&band );

    band.fStyle = RBBS_GRIPPERALWAYS | RBBS_BREAK | RBBS_CHILDEDGE | RBBS_USECHEVRON;
    band.hwndChild = toolbar;
    band.cxMinChild = scale( 200 );
    band.cyMinChild = tb_h;
    band.cx = scale( 1000 );
    SendMessageW( rebar, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&band );

    band.fMask = RBBIM_STYLE | RBBIM_TEXT | RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_SIZE;
    band.fStyle = RBBS_GRIPPERALWAYS | RBBS_BREAK | RBBS_CHILDEDGE;
    band.lpText = (WCHAR *)load_string( IDS_ADDRESS );
    band.hwndChild = addr_wrap;
    band.cxMinChild = scale( 160 );
    band.cyMinChild = addr_h;
    band.cx = scale( 1000 );
    SendMessageW( rebar, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&band );

    if (FAILED(ArcticHtmlCreateView( hwnd, &content, &view )))
    {
        OutputDebugStringA( "iexplore: the engine gives no view\n" );
        return FALSE;
    }
    /* classic IE6 sunken 3D border around the web page */
    {
        HWND vw = ArcticHtmlGetWindow( view );

        if (vw)
        {
            SetWindowLongPtrW( vw, GWL_EXSTYLE, GetWindowLongPtrW( vw, GWL_EXSTYLE ) | WS_EX_CLIENTEDGE );
            SetWindowPos( vw, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED );
        }
    }

    load_favorites();
    update_buttons();
    return TRUE;
}

static void handle_command( WORD id )
{
    if (id >= IDM_HIST_BASE && id < IDM_HIST_BASE + MAX_HISTORY)
    {
        travel_to_index( id - IDM_HIST_BASE );
        return;
    }
    if (id >= IDM_FAV_BASE && id < IDM_FAV_BASE + fav_count)
    {
        go_to( favorites[id - IDM_FAV_BASE].url, TRUE );
        return;
    }
    switch (id)
    {
    case IDC_GO:
    case IDOK:
        navigate();
        break;
    case IDM_BACK:      travel( -1 ); break;
    case IDM_FORWARD:   travel( 1 );  break;
    case IDM_STOP:      ArcticHtmlStop( view ); break;
    case IDM_REFRESH:   reload(); break;
    case IDM_HOME:      go_to( L"about:arctic", TRUE ); break;
    case IDM_SEARCH:    go_to( L"https://www.google.com/", TRUE ); break;
    case IDM_FAVORITES: show_favorites_menu( toolbar, IDM_FAVORITES ); break;
    case IDM_HISTORY:   show_history_menu( toolbar, IDM_HISTORY, 0 ); break;
    case IDM_PRINT:
        MessageBoxW( frame, L"Друк сторінки поки не підтримується.", load_string( IDS_TITLE ), MB_OK | MB_ICONINFORMATION );
        break;
    case IDM_FILE_MENU:
    case IDM_EDIT_MENU:
    case IDM_VIEW_MENU:
    case IDM_FAV_MENU:
    case IDM_TOOLS_MENU:
    case IDM_HELP_MENU:
        show_bar_menu( id );
        break;
    case IDM_FILE_NEW:
    {
        WCHAR exe[MAX_PATH];
        STARTUPINFOW si = { .cb = sizeof(si) };
        PROCESS_INFORMATION pi;

        if (GetModuleFileNameW( NULL, exe, ARRAY_SIZE(exe) ) &&
            CreateProcessW( exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi ))
        {
            CloseHandle( pi.hThread );
            CloseHandle( pi.hProcess );
        }
        break;
    }
    case IDM_FILE_OPEN: focus_address(); break;
    case IDM_FILE_EXIT: PostMessageW( frame, WM_CLOSE, 0, 0 ); break;
    case IDM_EDIT_CUT:    if (addr_edit) SendMessageW( addr_edit, WM_CUT, 0, 0 ); break;
    case IDM_EDIT_COPY:   if (addr_edit) SendMessageW( addr_edit, WM_COPY, 0, 0 ); break;
    case IDM_EDIT_PASTE:  if (addr_edit) SendMessageW( addr_edit, WM_PASTE, 0, 0 ); break;
    case IDM_EDIT_SELALL: focus_address(); break;
    case IDM_VIEW_ADDRBAR:
        show_addrbar = !show_addrbar;
        SendMessageW( rebar, RB_SHOWBAND, 3, show_addrbar );
        layout();
        break;
    case IDM_VIEW_STATUS:
        show_statusbar = !show_statusbar;
        layout();
        break;
    case IDM_FAV_ADD:
        save_current_favorite();
        break;
    case IDM_HELP_ABOUT:
        MessageBoxW( frame, load_string( IDS_ABOUT_TEXT ), load_string( IDS_TITLE ), MB_OK | MB_ICONINFORMATION );
        break;
    }
}

static LRESULT WINAPI frame_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_CREATE:
        frame = hwnd;
        dpi = GetDpiForWindow( hwnd );
        if (!create_children( hwnd )) return -1;
        return 0;

    case WM_SIZE:
        if (view) layout();
        return 0;

    case WM_DPICHANGED:
    {
        const RECT *where = (const RECT *)lp;

        dpi = LOWORD(wp);
        set_shell_font();
        load_dpi_assets();
        SetWindowPos( hwnd, 0, where->left, where->top, where->right - where->left,
                      where->bottom - where->top, SWP_NOZORDER | SWP_NOACTIVATE );
        if (view) layout();
        return 0;
    }
    case WM_SETFOCUS:
        focus_address();
        return 0;

    case WM_TIMER:
        if (wp == IDT_THROBBER && is_loading)
        {
            throbber_tick++;
            if (throbber) InvalidateRect( throbber, NULL, FALSE );
            return 0;
        }
        break;

    case WM_NOTIFY:
    {
        const NMHDR *hdr = (const NMHDR *)lp;

        if (hdr->hwndFrom == rebar && hdr->code == RBN_HEIGHTCHANGE)
        {
            if (view) layout();
            return 0;
        }
        if (hdr->hwndFrom == toolbar && hdr->code == TBN_DROPDOWN)
        {
            const NMTOOLBARW *tb = (const NMTOOLBARW *)lp;

            if (tb->iItem == IDM_BACK)           show_history_menu( toolbar, IDM_BACK, -1 );
            else if (tb->iItem == IDM_FORWARD)   show_history_menu( toolbar, IDM_FORWARD, 1 );
            else if (tb->iItem == IDM_FAVORITES) show_favorites_menu( toolbar, IDM_FAVORITES );
            else if (tb->iItem == IDM_HISTORY)   show_history_menu( toolbar, IDM_HISTORY, 0 );
            return TBDDRET_DEFAULT;
        }
        if (hdr->code == TTN_GETDISPINFOW)
        {
            NMTTDISPINFOW *tt = (NMTTDISPINFOW *)lp;
            UINT sid = 0;

            switch (tt->hdr.idFrom)
            {
            case IDM_BACK:      sid = IDS_BACK; break;
            case IDM_FORWARD:   sid = IDS_FORWARD; break;
            case IDM_STOP:      sid = IDS_STOP; break;
            case IDM_REFRESH:   sid = IDS_REFRESH; break;
            case IDM_HOME:      sid = IDS_HOME; break;
            case IDM_SEARCH:    sid = IDS_SEARCH; break;
            case IDM_FAVORITES: sid = IDS_FAVORITES; break;
            case IDM_HISTORY:   sid = IDS_HISTORY; break;
            case IDM_PRINT:     sid = IDS_PRINT; break;
            }
            if (sid) tt->lpszText = (WCHAR *)load_string( sid );
            return 0;
        }
        break;
    }
    case WM_COMMAND:
        handle_command( LOWORD(wp) );
        return 0;

    case WM_APPCOMMAND:     /* the side buttons of a mouse, the keys of a keyboard */
        switch (GET_APPCOMMAND_LPARAM( lp ))
        {
        case APPCOMMAND_BROWSER_BACKWARD: travel( -1 ); return TRUE;
        case APPCOMMAND_BROWSER_FORWARD:  travel( 1 );  return TRUE;
        case APPCOMMAND_BROWSER_REFRESH:  reload();     return TRUE;
        case APPCOMMAND_BROWSER_STOP:     ArcticHtmlStop( view ); return TRUE;
        case APPCOMMAND_BROWSER_HOME:     go_to( L"about:arctic", TRUE ); return TRUE;
        }
        break;

    case ARCTIC_HTML_WM_TITLE:
    {
        WCHAR caption[320];

        wsprintfW( caption, load_string( IDS_TITLE_FORMAT ), (const WCHAR *)lp );
        SetWindowTextW( hwnd, caption );
        return 0;
    }
    case ARCTIC_HTML_WM_NAVIGATE:   /* a link, a form: a new place in the travel log */
        go_to( (const WCHAR *)lp, wp != ARCTIC_HTML_NAVIGATE_RECORD );
        return TRUE;

    case ARCTIC_HTML_WM_STATUS:
        lstrcpynW( status_text, (const WCHAR *)lp, ARRAY_SIZE(status_text) );
        if (status) SendMessageW( status, SB_SETTEXTW, 0, (LPARAM)status_text );
        return 0;

    case ARCTIC_HTML_WM_LOCATION:
    {
        /* where the page ended up, after redirects: that is what the log keeps */
        WCHAR *copy;

        if (history_index >= 0 && wcscmp( history[history_index], (const WCHAR *)lp ) &&
            (copy = _wcsdup( (const WCHAR *)lp )))
        {
            free( history[history_index] );
            history[history_index] = copy;
        }
        address_record( (const WCHAR *)lp );
        if (GetFocus() != addr_edit) set_address_text( (const WCHAR *)lp );
        show_status();
        return 0;
    }
    case ARCTIC_HTML_WM_LOADING:
        set_loading( wp != 0 );
        return 0;

    case WM_DESTROY:
        KillTimer( hwnd, IDT_THROBBER );
        ArcticHtmlDestroyView( view );
        view = NULL;
        free_imagelists();
        free_icons();
        if (shell_font) DeleteObject( shell_font );
        while (history_count) free( history[--history_count] );
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

int WINAPI wWinMain( HINSTANCE instance_handle, HINSTANCE prev, WCHAR *cmdline, int show )
{
    INITCOMMONCONTROLSEX controls = { .dwSize = sizeof(controls),
                                      .dwICC = ICC_BAR_CLASSES | ICC_COOL_CLASSES | ICC_USEREX_CLASSES |
                                               ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };
    WNDCLASSEXW class = { .cbSize = sizeof(class), .lpfnWndProc = frame_proc, .hInstance = instance_handle,
                          .hCursor = LoadCursorW( 0, (LPCWSTR)IDC_ARROW ),
                          .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
                          .lpszClassName = L"IEFrame" };
    MSG msg;

    instance = instance_handle;
    InitCommonControlsEx( &controls );

    class.hIcon = LoadImageW( instance_handle, MAKEINTRESOURCEW(IDI_IEXPLORE), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR );
    class.hIconSm = LoadImageW( instance_handle, MAKEINTRESOURCEW(IDI_IEXPLORE), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR );

    if (!RegisterClassExW( &class )) return 1;
    if (!CreateWindowExW( 0, class.lpszClassName, load_string( IDS_TITLE ),
                          WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                          1080, 760, 0, 0, instance_handle, NULL ))
        return 1;

    while (*cmdline == ' ' || *cmdline == '\t') cmdline++;
    if (*cmdline)
    {
        set_address_text( cmdline );
        navigate_to_text( cmdline );
    }
    else
    {
        set_address_text( L"about:arctic" );
        navigate_to_text( L"about:arctic" );
        focus_address();
    }

    while (GetMessageW( &msg, 0, 0, 0 ) > 0)
    {
        if (msg.message == WM_KEYDOWN)
        {
            if (msg.wParam == VK_F5 || (msg.wParam == 'R' && GetKeyState( VK_CONTROL ) < 0))
            {
                reload();
                continue;
            }
            if (msg.wParam == VK_ESCAPE)
            {
                ArcticHtmlStop( view );
                continue;
            }
            if ((msg.wParam == 'L' && GetKeyState( VK_CONTROL ) < 0) ||
                (msg.wParam == 'D' && GetKeyState( VK_MENU ) < 0))
            {
                focus_address();
                continue;
            }
        }
        if (msg.message == WM_SYSKEYDOWN)
        {
            if (msg.wParam == VK_LEFT || msg.wParam == VK_RIGHT)
            {
                travel( msg.wParam == VK_LEFT ? -1 : 1 );
                continue;
            }
            if (msg.wParam == VK_HOME)
            {
                go_to( L"about:arctic", TRUE );
                continue;
            }
            if (msg.wParam == 'D')
            {
                focus_address();
                continue;
            }
        }
        if (IsDialogMessageW( frame, &msg )) continue;
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }
    return 0;
}

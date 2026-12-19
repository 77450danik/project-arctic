/*
 * The look of the taskbar and of the Start menus, and the taskbar's page
 * "Оформлення"
 *
 * What lies behind the taskbar shows through as dwm.exe composes it for
 * SetWindowCompositionAttribute(WCA_ACCENT_POLICY): acrylic (blurred,
 * tinted, grained), a blur without the grain, a see-through tint without
 * blur, or a solid colour. The presets are the taskbars of Windows 10 (the
 * default: acrylic, #101010 at 75%) and Windows 11 (#1C1C1C at 85%), the
 * accent colour, a clear blur, a glassy see-through and a solid one, and
 * Custom: any effect, colour, opacity and blur. They live in
 * HKCU\Software\Arctic\Taskbar (Preset, Effect, Color, Opacity, Blur, Text)
 * and the page "Оформлення" of the taskbar's properties chooses them.
 *
 * The text is white over a dark look and black over a light one, by itself
 * (Text 0), or as chosen (1 white, 2 black). A surface with black text is
 * drawn dark on white, and dwm.exe keys its white instead of its black
 * (DWMWA_ARCTIC_LIGHT).
 *
 * Each style of the Start menu takes the taskbar's look, or, with Inherit
 * off, its own: the standard menu its acrylic of #202020 at 80%, the
 * classic one none, the menus of Windows 10 and 11 what is chosen for them
 * in HKCU\Software\Arctic\StartMenu\Look\<style>.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "startui.h"
#include "winreg.h"
#include "commctrl.h"
#include "commdlg.h"
#include "dwmapi.h"
#include "wine/arctic_dwm.h"

#define REG_KEY       L"Software\\Arctic\\Taskbar"
#define START_KEY     L"Software\\Arctic\\StartMenu"

#define ID_PRESET     1200
#define ID_EFFECT     1201
#define ID_COLOR      1202
#define ID_OPACITY    1203
#define ID_PERCENT    1204
#define ID_BLUR       1205
#define ID_BLUR_VALUE 1206
#define ID_TEXT       1207

BOOL WINAPI SetWindowCompositionAttribute( HWND hwnd, void *data );

enum preset { PRESET_WIN10, PRESET_WIN11, PRESET_ACCENT, PRESET_BLUR, PRESET_CLEAR, PRESET_SOLID, PRESET_CUSTOM, PRESET_COUNT };

static const UINT preset_names[PRESET_COUNT] =
{
    IDS_LOOK_WIN10, IDS_LOOK_WIN11, IDS_LOOK_ACCENT, IDS_LOOK_BLUR, IDS_LOOK_CLEAR, IDS_LOOK_SOLID, IDS_LOOK_CUSTOM,
};

const struct look_effect look_effects[LOOK_EFFECT_COUNT] =
{
    { ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND,   IDS_EFFECT_ACRYLIC },
    { ARCTIC_ACCENT_ENABLE_BLURBEHIND,          IDS_EFFECT_BLUR },
    { ARCTIC_ACCENT_ENABLE_TRANSPARENTGRADIENT, IDS_EFFECT_CLEAR },
    { ARCTIC_ACCENT_ENABLE_GRADIENT,            IDS_EFFECT_SOLID },
};

const UINT look_text_names[TEXT_COUNT] = { IDS_TEXT_AUTO, IDS_TEXT_WHITE, IDS_TEXT_BLACK };

COLORREF accent_color(void)
{
    DWORD color;
    BOOL opaque;

    if (SUCCEEDED(DwmGetColorizationColor( &color, &opaque )) && (color & 0xffffff))
        return RGB( (color >> 16) & 0xff, (color >> 8) & 0xff, color & 0xff );
    return RGB( 0x00, 0x78, 0xd7 );
}

/* what a preset stands for */
static void preset_look( struct look *look )
{
    look->blur = LOOK_BLUR_DEFAULT;
    look->text = TEXT_AUTO;
    /* Windows 11's line on the taskbar's edge: SurfaceStrokeColorDefault */
    look->edge_color = RGB( 0x75, 0x75, 0x75 );
    look->edge_opacity = 40;
    switch (look->preset)
    {
    /* the looks of Windows 10 and 11 are light or dark with the mode of
     * Windows (desk.cpl, Personalization) */
    case PRESET_WIN10:
        look->effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
        look->color = system_mode_light() ? RGB( 0xee, 0xee, 0xee ) : RGB( 0x10, 0x10, 0x10 );
        look->opacity = 75;
        break;
    case PRESET_WIN11:
        /* Windows 11's taskbar exactly: its TaskbarBackground is
         * AcrylicInAppFillColorBaseBrush (WinUI): tint #202020 at 0.5, or
         * #F3F3F3 at 0 in light mode; dwm.exe adds the luminosity opacity */
        look->effect = ARCTIC_ACCENT_WIN11_ACRYLIC_BASE;
        look->color = system_mode_light() ? RGB( 0xf3, 0xf3, 0xf3 ) : RGB( 0x20, 0x20, 0x20 );
        look->opacity = system_mode_light() ? 0 : 50;
        break;
    case PRESET_ACCENT:
        look->effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
        look->color = accent_color();
        look->opacity = 80;
        break;
    case PRESET_BLUR:
        look->effect = ARCTIC_ACCENT_ENABLE_BLURBEHIND;
        look->color = system_mode_light() ? RGB( 0xff, 0xff, 0xff ) : RGB( 0, 0, 0 );
        look->opacity = 30;
        break;
    case PRESET_CLEAR:
        look->effect = ARCTIC_ACCENT_ENABLE_TRANSPARENTGRADIENT;
        look->color = system_mode_light() ? RGB( 0xff, 0xff, 0xff ) : RGB( 0, 0, 0 );
        look->opacity = 25;
        break;
    case PRESET_SOLID:
        look->effect = ARCTIC_ACCENT_ENABLE_GRADIENT;
        look->color = system_mode_light() ? RGB( 0xee, 0xee, 0xee ) : RGB( 0x10, 0x10, 0x10 );
        look->opacity = 100;
        break;
    }
}

static DWORD read_dword( HKEY key, const WCHAR *name, DWORD def )
{
    DWORD value, size = sizeof(value), type;

    if (key && !RegQueryValueExW( key, name, NULL, &type, (BYTE *)&value, &size ) && type == REG_DWORD) return value;
    return def;
}

static void write_dword( HKEY key, const WCHAR *name, DWORD value )
{
    RegSetValueExW( key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value) );
}

/* effect, colour, opacity, blur and text of a key, over what the look already has */
static void read_look_values( HKEY key, struct look *look )
{
    look->effect = read_dword( key, L"Effect", look->effect );
    if (look->effect < ARCTIC_ACCENT_ENABLE_GRADIENT || look->effect > ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND)
        look->effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
    look->color = read_dword( key, L"Color", look->color ) & 0xffffff;
    look->opacity = min( read_dword( key, L"Opacity", look->opacity ), 100 );
    look->blur = max( 1, min( read_dword( key, L"Blur", look->blur ), 100 ) );
    look->text = read_dword( key, L"Text", look->text );
    if (look->text >= TEXT_COUNT) look->text = TEXT_AUTO;
    look->edge_color = read_dword( key, L"EdgeColor", look->edge_color ) & 0xffffff;
    look->edge_opacity = min( read_dword( key, L"EdgeOpacity", look->edge_opacity ), 100 );
}

static void write_look_values( HKEY key, const struct look *look )
{
    write_dword( key, L"Effect", look->effect );
    write_dword( key, L"Color", look->color );
    write_dword( key, L"Opacity", look->opacity );
    write_dword( key, L"Blur", look->blur );
    write_dword( key, L"Text", look->text );
    write_dword( key, L"EdgeColor", look->edge_color );
    write_dword( key, L"EdgeOpacity", look->edge_opacity );
}

void look_load_taskbar( struct look *look )
{
    HKEY key = NULL;

    RegOpenKeyExW( HKEY_CURRENT_USER, REG_KEY, 0, KEY_READ, &key );
    look->preset = read_dword( key, L"Preset", PRESET_WIN11 );
    if (look->preset >= PRESET_COUNT) look->preset = PRESET_WIN11;
    preset_look( look );
    if (look->preset == PRESET_CUSTOM)
    {
        look->effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
        look->color = system_mode_light() ? RGB( 0xee, 0xee, 0xee ) : RGB( 0x10, 0x10, 0x10 );
        look->opacity = 75;
        read_look_values( key, look );
    }
    else
    {
        /* a preset keeps the text and the blur chosen with it */
        look->blur = max( 1, min( read_dword( key, L"Blur", look->blur ), 100 ) );
        look->text = read_dword( key, L"Text", look->text );
        if (look->text >= TEXT_COUNT) look->text = TEXT_AUTO;
    }
    if (key) RegCloseKey( key );
}

static void save_taskbar_look( const struct look *look )
{
    HKEY key;

    if (RegCreateKeyExW( HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &key, NULL )) return;
    write_dword( key, L"Preset", look->preset );
    write_look_values( key, look );
    RegCloseKey( key );
}

static BOOL look_is_win11_material( const struct look *look )
{
    return look->effect == ARCTIC_ACCENT_WIN11_ACRYLIC_BASE || look->effect == ARCTIC_ACCENT_WIN11_ACRYLIC_DEFAULT;
}

/* the tint's alpha 0-255: rounded as WinUI rounds a material's opacity */
static DWORD look_alpha( const struct look *look )
{
    if (look->effect == ARCTIC_ACCENT_ENABLE_GRADIENT) return 255;
    if (look_is_win11_material( look )) return (look->opacity * 255 + 50) / 100;
    return look->opacity * 255 / 100;
}

/* sRGB to the light it gives, 0-1 */
static float linear( BYTE c )
{
    float v = c / 255.0f;
    return v <= 0.04045f ? v / 12.92f : powf( (v + 0.055f) / 1.055f, 2.4f );
}

/* Black text where it reads better than white: over the tint as dwm.exe
 * lays it, with a dim backdrop showing through what is not tinted. Black
 * wins where the luminance is over 0.18, where the contrasts are equal. */
BOOL look_is_light( const struct look *look )
{
    float tint, alpha, behind = 0.08f;

    if (look->text == TEXT_WHITE) return FALSE;
    if (look->text == TEXT_BLACK) return TRUE;
    tint = 0.2126f * linear( GetRValue( look->color ) ) + 0.7152f * linear( GetGValue( look->color ) ) +
           0.0722f * linear( GetBValue( look->color ) );
    /* Windows 11's materials take their lightness from the tint whatever its
     * opacity (the luminosity layer): light #F3F3F3 at 0 is light */
    if (look_is_win11_material( look )) return tint > 0.18f;
    alpha = look->effect == ARCTIC_ACCENT_ENABLE_GRADIENT ? 1.0f : look->opacity / 100.0f;
    return alpha * tint + (1 - alpha) * behind > 0.18f;
}

/* the window takes the look; light: it draws dark on white */
static void apply_look( HWND hwnd, const struct look *look, BOOL light )
{
    DWORD alpha = look_alpha( look );
    struct arctic_accent_policy policy = { look->effect, 0, 0, 0 };
    struct { DWORD attrib; void *data; SIZE_T size; } attr = { 19 /* WCA_ACCENT_POLICY */, &policy, sizeof(policy) };
    DWORD blur = look->blur, keyed_light = light;

    /* 0xAABBGGRR */
    policy.gradient_color = (alpha << 24) | (GetBValue( look->color ) << 16) | (GetGValue( look->color ) << 8) |
                            GetRValue( look->color );
    DwmSetWindowAttribute( hwnd, DWMWA_ARCTIC_BLUR, &blur, sizeof(blur) );
    DwmSetWindowAttribute( hwnd, DWMWA_ARCTIC_LIGHT, &keyed_light, sizeof(keyed_light) );
    SetWindowCompositionAttribute( hwnd, &attr );
    RedrawWindow( hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN );
}

BOOL look_apply( HWND hwnd, const struct look *look )
{
    BOOL light = look_is_light( look );

    apply_look( hwnd, look, light );
    return light;
}

/* the taskbar takes the look chosen: when it is made, and when the page
 * applies. explorer draws it white on black, whatever the text. */
/* explorer's taskbar, with this library in its process: whether it draws
 * dark on white now, for its own parts and the icons of its notification
 * area; and whether it can (it calls ArcticApplyTaskbarLookEx) */
static BOOL taskbar_light, taskbar_can_be_light;

static void apply_taskbar( HWND tray, const struct look *look )
{
    /* the line on its edge, 0xAABBGGRR: 0 for Windows 11's own, a colour
     * with alpha 0 for none */
    DWORD edge = 0;

    if (look->preset == PRESET_CUSTOM)
    {
        edge = ((look->edge_opacity * 255 + 50) / 100) << 24 | (GetBValue( look->edge_color ) << 16) |
               (GetGValue( look->edge_color ) << 8) | GetRValue( look->edge_color );
        if (!(edge >> 24)) edge = 1;
    }
    DwmSetWindowAttribute( tray, DWMWA_ARCTIC_EDGE, &edge, sizeof(edge) );
    taskbar_light = taskbar_can_be_light && look_is_light( look );
    apply_look( tray, look, taskbar_light );
}

void WINAPI ArcticApplyTaskbarLook( HWND tray )
{
    struct look look;

    look_load_taskbar( &look );
    apply_taskbar( tray, &look );
}

/* ... and a taskbar that draws dark on white over a light look: says which */
BOOL WINAPI ArcticApplyTaskbarLookEx( HWND tray )
{
    /* the taskbar came: the programs' mode is set again after an update */
    personalize_sync();
    sendto_defaults();
    gadgets_start();
    taskbar_can_be_light = TRUE;
    ArcticApplyTaskbarLook( tray );
    return taskbar_light;
}

BOOL WINAPI ArcticTaskbarIsLight(void)
{
    return taskbar_light;
}

/* the same look on every surface of the shell, as Windows' transparency
 * setting reaches the Start menu, the flyouts and the toasts: each calls
 * this when it shows. This one keeps them white on black. */
void WINAPI ArcticApplyShellLook( HWND hwnd )
{
    ArcticApplyTaskbarLook( hwnd );
}

/* ... for the surfaces that draw dark on white over a light look: TRUE when
 * they have to */
BOOL WINAPI ArcticApplyShellLookEx( HWND hwnd )
{
    return ArcticApplyTaskbarLookEx( hwnd );
}

/* whether the shell's surfaces draw dark on white now */
BOOL WINAPI ArcticShellIsLight(void)
{
    struct look look;

    look_load_taskbar( &look );
    return look_is_light( &look );
}

/* for what draws its own backdrop (the toasts): the effect (ARCTIC_ACCENT_*),
 * the tint as RGB and its alpha 0-255 */
BOOL WINAPI ArcticGetShellLook( DWORD *effect, DWORD *rgb, DWORD *alpha )
{
    struct look look;

    look_load_taskbar( &look );
    if (look_is_win11_material( &look ))
    {
        /* what paints its own backdrop knows the acrylic of Windows 10: the
         * material's tint at its luminosity opacity comes closest */
        BOOL light = look_is_light( &look );
        if (effect) *effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
        if (rgb) *rgb = look.color & 0xffffff;
        if (alpha) *alpha = look.effect == ARCTIC_ACCENT_WIN11_ACRYLIC_BASE ? (light ? 230 : 245)
                                                                            : (light ? 217 : 245);
        return TRUE;
    }
    if (effect) *effect = look.effect;
    if (rgb) *rgb = look.color & 0xffffff;
    if (alpha) *alpha = look_alpha( &look );
    return TRUE;
}

/**********************************************************************
 *          The looks of the Start menus
 */

static const WCHAR *style_key_names[STYLE_COUNT] = { L"Standard", L"Classic", L"Windows10", L"Windows11" };

static HKEY open_style_key( int style, REGSAM access, BOOL create )
{
    WCHAR name[128];
    HKEY key = NULL;

    swprintf( name, ARRAY_SIZE(name), START_KEY L"\\Look\\%s", style_key_names[style] );
    if (create) RegCreateKeyExW( HKEY_CURRENT_USER, name, 0, NULL, 0, access, NULL, &key, NULL );
    else RegOpenKeyExW( HKEY_CURRENT_USER, name, 0, access, &key );
    return key;
}

/* what a style shows without the taskbar's look */
void start_look_defaults( int style, struct look *look )
{
    look->preset = PRESET_CUSTOM;
    look->effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
    look->blur = LOOK_BLUR_DEFAULT;
    look->text = TEXT_AUTO;
    switch (style)
    {
    case STYLE_WIN10:
        look->color = system_mode_light() ? RGB( 0xee, 0xee, 0xee ) : RGB( 0x1f, 0x1f, 0x1f );
        look->opacity = 80;
        break;
    case STYLE_WIN11:
        look->color = system_mode_light() ? RGB( 0xf3, 0xf3, 0xf3 ) : RGB( 0x20, 0x20, 0x20 );
        look->opacity = 85;
        break;
    default:
        /* the acrylic the standard menu had before it followed the taskbar */
        look->color = system_mode_light() ? RGB( 0xf3, 0xf3, 0xf3 ) : RGB( 0x20, 0x20, 0x20 );
        look->opacity = 80;
        break;
    }
}

BOOL start_look_inherits( int style )
{
    HKEY key = open_style_key( style, KEY_READ, FALSE );
    BOOL inherit = !!read_dword( key, L"Inherit", TRUE );

    if (key) RegCloseKey( key );
    return inherit;
}

/* the look a style has set for it, inherited or not */
void start_look_load_own( int style, struct look *look )
{
    HKEY key;

    start_look_defaults( style, look );
    if (style != STYLE_WIN10 && style != STYLE_WIN11) return;
    if (!(key = open_style_key( style, KEY_READ, FALSE ))) return;
    read_look_values( key, look );
    RegCloseKey( key );
}

/* the look a style shows: the taskbar's, or its own */
void start_look_load( int style, struct look *look )
{
    if (start_look_inherits( style )) look_load_taskbar( look );
    else start_look_load_own( style, look );
}

void start_look_save( int style, BOOL inherit, const struct look *own )
{
    HKEY key = open_style_key( style, KEY_WRITE, TRUE );

    if (!key) return;
    write_dword( key, L"Inherit", inherit );
    if (own && (style == STYLE_WIN10 || style == STYLE_WIN11)) write_look_values( key, own );
    RegCloseKey( key );
}

/* For the classic menu of explorer: TRUE when it takes the taskbar's look,
 * which it then has on the window; *light says it draws dark on white */
BOOL WINAPI ArcticApplyClassicMenuLook( HWND hwnd, BOOL *light )
{
    struct look look;

    if (!start_look_inherits( STYLE_CLASSIC )) return FALSE;
    look_load_taskbar( &look );
    if (light) *light = look_is_light( &look );
    else look.text = TEXT_WHITE;
    apply_look( hwnd, &look, light && *light );
    return TRUE;
}

/**********************************************************************
 *          The controls of a look, on this page and on the Start menu's
 */

HWND add_dialog_control( HWND dialog, const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int width,
                         int height, int id )
{
    RECT rect = { x, y, x + width, y + height };
    HWND hwnd;

    MapDialogRect( dialog, &rect );
    hwnd = CreateWindowExW( 0, cls, text, WS_CHILD | WS_VISIBLE | style, rect.left, rect.top,
                            rect.right - rect.left, rect.bottom - rect.top, dialog, (HMENU)(INT_PTR)id,
                            startui_instance, NULL );
    SendMessageW( hwnd, WM_SETFONT, SendMessageW( dialog, WM_GETFONT, 0, 0 ), FALSE );
    return hwnd;
}

/* the rows Effect, Colour, Opacity, Blur and Text from y down, the ids
 * from first (look_controls_*); returns the y under them */
int look_controls_create( HWND dialog, int y, int first )
{
    HWND combo;

    add_dialog_control( dialog, L"STATIC", load_string( IDS_LOOK_EFFECT ), SS_CENTERIMAGE, 7, y, 66, 14, first + LC_EFFECT_LABEL );
    combo = add_dialog_control( dialog, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 76, y, 169, 80,
                                first + LC_EFFECT );
    for (UINT i = 0; i < LOOK_EFFECT_COUNT; i++)
        SendMessageW( combo, CB_ADDSTRING, 0, (LPARAM)load_string( look_effects[i].name ) );
    y += 20;
    add_dialog_control( dialog, L"STATIC", load_string( IDS_LOOK_COLOR ), SS_CENTERIMAGE, 7, y, 66, 14, first + LC_COLOR_LABEL );
    add_dialog_control( dialog, L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP, 76, y, 50, 14, first + LC_COLOR );
    y += 20;
    add_dialog_control( dialog, L"STATIC", load_string( IDS_LOOK_OPACITY ), SS_CENTERIMAGE, 7, y, 66, 14, first + LC_OPACITY_LABEL );
    add_dialog_control( dialog, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 72, y, 140, 16, first + LC_OPACITY );
    SendDlgItemMessageW( dialog, first + LC_OPACITY, TBM_SETRANGE, FALSE, MAKELONG( 0, 100 ) );
    SendDlgItemMessageW( dialog, first + LC_OPACITY, TBM_SETPAGESIZE, 0, 10 );
    add_dialog_control( dialog, L"STATIC", L"", SS_CENTERIMAGE, 215, y, 30, 14, first + LC_OPACITY_VALUE );
    y += 20;
    add_dialog_control( dialog, L"STATIC", load_string( IDS_LOOK_BLUR_AMOUNT ), SS_CENTERIMAGE, 7, y, 66, 14, first + LC_BLUR_LABEL );
    add_dialog_control( dialog, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 72, y, 140, 16, first + LC_BLUR );
    SendDlgItemMessageW( dialog, first + LC_BLUR, TBM_SETRANGE, FALSE, MAKELONG( 1, 100 ) );
    SendDlgItemMessageW( dialog, first + LC_BLUR, TBM_SETPAGESIZE, 0, 10 );
    add_dialog_control( dialog, L"STATIC", L"", SS_CENTERIMAGE, 215, y, 30, 14, first + LC_BLUR_VALUE );
    y += 20;
    add_dialog_control( dialog, L"STATIC", load_string( IDS_LOOK_TEXT ), SS_CENTERIMAGE, 7, y, 66, 14, first + LC_TEXT_LABEL );
    combo = add_dialog_control( dialog, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 76, y, 169, 60,
                                first + LC_TEXT );
    for (UINT i = 0; i < TEXT_COUNT; i++) SendMessageW( combo, CB_ADDSTRING, 0, (LPARAM)load_string( look_text_names[i] ) );
    return y + 20;
}

void look_controls_show( HWND dialog, int first, const struct look *look, BOOL enabled )
{
    BOOL win11 = look_is_win11_material( look );
    BOOL blurs = win11 || look->effect == ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND || look->effect == ARCTIC_ACCENT_ENABLE_BLURBEHIND;
    DWORD shown = win11 ? ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND : look->effect;  /* Windows 11's materials are acrylic */
    WCHAR text[16];

    for (UINT i = 0; i < LOOK_EFFECT_COUNT; i++)
        if (look_effects[i].effect == shown) SendDlgItemMessageW( dialog, first + LC_EFFECT, CB_SETCURSEL, i, 0 );
    SendDlgItemMessageW( dialog, first + LC_OPACITY, TBM_SETPOS, TRUE, look->opacity );
    swprintf( text, ARRAY_SIZE(text), L"%lu%%", look->opacity );
    SetDlgItemTextW( dialog, first + LC_OPACITY_VALUE, text );
    SendDlgItemMessageW( dialog, first + LC_BLUR, TBM_SETPOS, TRUE, look->blur );
    swprintf( text, ARRAY_SIZE(text), L"%lu", look->blur );
    SetDlgItemTextW( dialog, first + LC_BLUR_VALUE, text );
    SendDlgItemMessageW( dialog, first + LC_TEXT, CB_SETCURSEL, look->text, 0 );
    for (int id = 0; id < LC_COUNT; id++) EnableWindow( GetDlgItem( dialog, first + id ), enabled );
    if (enabled)
    {
        EnableWindow( GetDlgItem( dialog, first + LC_OPACITY ), look->effect != ARCTIC_ACCENT_ENABLE_GRADIENT );
        EnableWindow( GetDlgItem( dialog, first + LC_OPACITY_VALUE ), look->effect != ARCTIC_ACCENT_ENABLE_GRADIENT );
        EnableWindow( GetDlgItem( dialog, first + LC_BLUR ), blurs );
        EnableWindow( GetDlgItem( dialog, first + LC_BLUR_VALUE ), blurs );
    }
    InvalidateRect( GetDlgItem( dialog, first + LC_COLOR ), NULL, TRUE );
}

/* a WM_COMMAND or WM_HSCROLL of the controls changed the look: TRUE */
BOOL look_controls_command( HWND dialog, int first, struct look *look, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (msg == WM_HSCROLL)
    {
        if ((HWND)lparam == GetDlgItem( dialog, first + LC_OPACITY ))
        {
            look->opacity = SendDlgItemMessageW( dialog, first + LC_OPACITY, TBM_GETPOS, 0, 0 );
            return TRUE;
        }
        if ((HWND)lparam == GetDlgItem( dialog, first + LC_BLUR ))
        {
            look->blur = SendDlgItemMessageW( dialog, first + LC_BLUR, TBM_GETPOS, 0, 0 );
            return TRUE;
        }
        return FALSE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD( wparam ) == first + LC_EFFECT && HIWORD( wparam ) == CBN_SELCHANGE)
    {
        LRESULT sel = SendDlgItemMessageW( dialog, first + LC_EFFECT, CB_GETCURSEL, 0, 0 );
        if (sel >= 0 && sel < LOOK_EFFECT_COUNT) look->effect = look_effects[sel].effect;
        return TRUE;
    }
    if (LOWORD( wparam ) == first + LC_TEXT && HIWORD( wparam ) == CBN_SELCHANGE)
    {
        LRESULT sel = SendDlgItemMessageW( dialog, first + LC_TEXT, CB_GETCURSEL, 0, 0 );
        if (sel >= 0 && sel < TEXT_COUNT) look->text = sel;
        return TRUE;
    }
    if (LOWORD( wparam ) == first + LC_COLOR)
    {
        static COLORREF custom[16];
        CHOOSECOLORW cc = { sizeof(cc) };

        cc.hwndOwner = dialog;
        cc.rgbResult = look->color;
        cc.lpCustColors = custom;
        cc.Flags = CC_RGBINIT | CC_FULLOPEN;
        if (!ChooseColorW( &cc )) return FALSE;
        look->color = cc.rgbResult;
        return TRUE;
    }
    return FALSE;
}

/* the colour button's swatch */
BOOL look_controls_draw( int first, const struct look *look, WPARAM wparam, LPARAM lparam )
{
    DRAWITEMSTRUCT *item = (DRAWITEMSTRUCT *)lparam;
    RECT rect;
    HBRUSH brush;

    if (wparam != (WPARAM)(first + LC_COLOR)) return FALSE;
    rect = item->rcItem;
    DrawEdge( item->hDC, &rect, (item->itemState & ODS_SELECTED) ? EDGE_SUNKEN : EDGE_RAISED, BF_RECT | BF_ADJUST );
    InflateRect( &rect, -2, -2 );
    brush = CreateSolidBrush( (item->itemState & ODS_DISABLED) ? GetSysColor( COLOR_BTNFACE ) : look->color );
    FillRect( item->hDC, &rect, brush );
    DeleteObject( brush );
    if (item->itemState & ODS_FOCUS)
    {
        InflateRect( &rect, 1, 1 );
        DrawFocusRect( item->hDC, &rect );
    }
    return TRUE;
}

/**********************************************************************
 *          For the Control Panel's pages of the taskbar (taskbarcpl.dll)
 *
 * A look as values: [0] the preset, [1] the effect (ARCTIC_ACCENT_*), [2]
 * the colour, [3] the opacity, [4] the blur, [5] the text, [6] whether a
 * style of Start takes the taskbar's, [7] and [8] the colour and opacity of
 * the line on the taskbar's edge. which: -1 the taskbar, else a style
 * of Start (enum start_style), its own look. Each change shows at once and
 * is kept, as Windows 11's Settings do.
 */

static void look_from_values( struct look *look, const DWORD *v )
{
    look->preset = v[0] < PRESET_COUNT ? v[0] : PRESET_CUSTOM;
    look->effect = v[1];
    if (look->effect < ARCTIC_ACCENT_ENABLE_GRADIENT || look->effect > ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND)
        look->effect = ARCTIC_ACCENT_ENABLE_ACRYLICBLURBEHIND;
    look->color = v[2] & 0xffffff;
    look->opacity = min( v[3], 100 );
    look->blur = max( 1, min( v[4], 100 ) );
    look->text = v[5] < TEXT_COUNT ? v[5] : TEXT_AUTO;
    look->edge_color = v[7] & 0xffffff;
    look->edge_opacity = min( v[8], 100 );
}

static void look_to_values( const struct look *look, DWORD *v )
{
    v[0] = look->preset;
    v[1] = look->effect;
    v[2] = look->color;
    v[3] = look->opacity;
    v[4] = look->blur;
    v[5] = look->text;
    v[7] = look->edge_color;
    v[8] = look->edge_opacity;
}

void WINAPI ArcticLookGet( int which, DWORD *values )
{
    struct look look;

    if (which < 0 || which >= STYLE_COUNT)
    {
        look_load_taskbar( &look );
        look_to_values( &look, values );
        values[6] = FALSE;
        return;
    }
    start_look_load_own( which, &look );
    look_to_values( &look, values );
    values[7] = values[8] = 0;  /* Start has no edge line */
    values[0] = PRESET_CUSTOM;
    values[6] = start_look_inherits( which );
}

/* what a preset stands for, the text kept */
void WINAPI ArcticLookPreset( DWORD *values )
{
    struct look look;
    DWORD text = values[5];

    look_from_values( &look, values );
    if (look.preset == PRESET_CUSTOM) return;
    preset_look( &look );
    look.text = text < TEXT_COUNT ? text : TEXT_AUTO;
    look_to_values( &look, values );
}

void WINAPI ArcticLookSet( HWND tray, int which, const DWORD *values )
{
    struct look look;

    look_from_values( &look, values );
    if (which < 0 || which >= STYLE_COUNT)
    {
        save_taskbar_look( &look );
        if (tray) ArcticApplyTaskbarLook( tray );
    }
    else start_look_save( which, values[6] != 0, &look );
    /* the flyouts, Start and the taskbar's text take it */
    PostMessageW( HWND_BROADCAST, RegisterWindowMessageW( L"ArcticShellLookChanged" ), 0, 0 );
}

/* the choices' names: kind 0 the presets, 1 the effects (value: ARCTIC_ACCENT_*), 2 the text */
BOOL WINAPI ArcticLookChoice( UINT kind, UINT index, DWORD *value, WCHAR *name, UINT count )
{
    UINT id;

    switch (kind)
    {
    case 0:
        if (index >= PRESET_COUNT) return FALSE;
        id = preset_names[index];
        *value = index;
        break;
    case 1:
        if (index >= LOOK_EFFECT_COUNT) return FALSE;
        id = look_effects[index].name;
        *value = look_effects[index].effect;
        break;
    case 2:
        if (index >= TEXT_COUNT) return FALSE;
        id = look_text_names[index];
        *value = index;
        break;
    default:
        return FALSE;
    }
    if (name && count) lstrcpynW( name, load_string( id ), count );
    return TRUE;
}

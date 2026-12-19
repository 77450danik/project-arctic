/*
 * The Start menu's style, for the Control Panel's page of the taskbar
 *
 * Which Start menu the Start button opens: the standard one of two columns
 * (menu.c), the menus of Windows 10 (menu10.c) and 11 (menu11.c), or
 * explorer's classic one; and what each has to set. The page itself is
 * taskbarcpl.dll's, in File Explorer, as Windows 11's Settings.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdlib.h>

#include "startui.h"
#include "commctrl.h"
#include "shlobj.h"

/* For the Control Panel's page (taskbarcpl.dll): the style Start opens */
int WINAPI ArcticStartStyleGet(void)
{
    return start_style_load();
}

void WINAPI ArcticStartStyleSet( int style )
{
    void (WINAPI *set_settings)( SHELLSTATE *, DWORD, BOOL );
    SHELLSTATE state = { 0 };

    if (style < 0 || style >= STYLE_COUNT) return;
    start_style_save( style );
    /* SHGetSetSettings, exported by ordinal only */
    set_settings = (void *)GetProcAddress( GetModuleHandleW( L"shell32.dll" ), (const char *)68 );
    state.fStartPanelOn = style != STYLE_CLASSIC;
    if (set_settings) set_settings( &state, 0x00400000 /* SSF_STARTPANELON */, TRUE );
    PostMessageW( HWND_BROADCAST, RegisterWindowMessageW( L"ArcticShellLookChanged" ), 0, 0 );
}

/* what a style shows, its own dialog; the classic menu's is explorer's */
void WINAPI ArcticStartCustomize( HWND owner, int style )
{
    switch (style)
    {
    case STYLE_STANDARD: customize_dialog( owner ); break;
    case STYLE_WIN10:
    case STYLE_WIN11: modern_customize_dialog( owner, style ); break;
    }
}

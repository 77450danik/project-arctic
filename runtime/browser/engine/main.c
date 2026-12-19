/*
 * Arctic web engine
 *
 * The engine of the system's Internet Explorer, and later of the WebBrowser
 * control: our own HTML engine, written here, with the plan, the stages and
 * the code it borrows from in docs/browser.md.
 *
 * It is a plain Windows DLL, not a module of Wine: the engine and the browser
 * run on any Windows 10 or 11 as they do in Arctic (runtime/browser/build.py).
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>

#include "arctichtml_private.h"

HINSTANCE arctichtml_instance;

BOOL WINAPI DllMain( HINSTANCE instance, DWORD reason, void *reserved )
{
    switch (reason)
    {
    case DLL_PROCESS_ATTACH:
        arctichtml_instance = instance;
        DisableThreadLibraryCalls( instance );
        break;
    }
    return TRUE;
}

HRESULT WINAPI ArcticHtmlCreateView( HWND parent, const RECT *rect, ARCTIC_HTML_VIEW *view )
{
    TRACE( "%p %s %p\n", parent, debugstr_rect(rect), view );

    if (!view) return E_POINTER;
    *view = view_create( parent, rect );
    return *view ? S_OK : E_FAIL;
}

void WINAPI ArcticHtmlDestroyView( ARCTIC_HTML_VIEW view )
{
    TRACE( "%p\n", view );
    view_destroy( view );
}

void WINAPI ArcticHtmlSetRect( ARCTIC_HTML_VIEW view, const RECT *rect )
{
    TRACE( "%p %s\n", view, debugstr_rect(rect) );
    view_set_rect( view, rect );
}

HWND WINAPI ArcticHtmlGetWindow( ARCTIC_HTML_VIEW view )
{
    return view_window( view );
}

HRESULT WINAPI ArcticHtmlNavigate( ARCTIC_HTML_VIEW view, const WCHAR *url )
{
    return view_navigate( view, url );
}

void WINAPI ArcticHtmlStop( ARCTIC_HTML_VIEW view )
{
    view_stop( view );
}

HRESULT WINAPI ArcticHtmlGetTitle( ARCTIC_HTML_VIEW view, WCHAR *buffer, UINT count )
{
    return view_title( view, buffer, count );
}

BOOL WINAPI ArcticHtmlOnGpu( ARCTIC_HTML_VIEW view )
{
    return view_on_gpu( view );
}

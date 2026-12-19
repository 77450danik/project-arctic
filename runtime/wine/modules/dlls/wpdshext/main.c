/*
 * Portable devices in File Explorer (wpdshext.dll)
 *
 * Windows shows phones and cameras under This PC through this module's
 * namespace, CLSID_PortableDevices. Here the devices are MTP's, reached over
 * WinUSB (mtp.c); each device, its storages and their folders are folders of
 * this namespace, and files are copied out as virtual files (FILEDESCRIPTOR
 * and FILECONTENTS) or opened from a copy in the temporary folder.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include "wpdshext.h"

/* the GUIDs of wpdshext.h and mtp.h are defined here */
#include <initguid.h>
DEFINE_GUID(CLSID_PortableDevices, 0x35786d3c, 0xb075, 0x49b9, 0x88, 0xdd, 0x02, 0x98, 0x76, 0xe1, 0x1c, 0x01);
DEFINE_GUID(GUID_DEVINTERFACE_ARCTIC_MTP, 0xaa352c4f, 0x82a7, 0x448d, 0x8e, 0xf7, 0xb1, 0x82, 0x9b, 0x67, 0x30, 0x64);

HINSTANCE wpd_instance;
LONG wpd_locks;

struct factory
{
    IClassFactory IClassFactory_iface;
};

static HRESULT WINAPI factory_QueryInterface(IClassFactory *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI factory_AddRef(IClassFactory *iface)
{
    InterlockedIncrement(&wpd_locks);
    return 2;
}

static ULONG WINAPI factory_Release(IClassFactory *iface)
{
    InterlockedDecrement(&wpd_locks);
    return 1;
}

static HRESULT WINAPI factory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out)
{
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    /* the root: its place comes with IPersistFolder::Initialize */
    return folder_create(NULL, NULL, 0, MTP_ROOT, 0, riid, out);
}

static HRESULT WINAPI factory_LockServer(IClassFactory *iface, BOOL lock)
{
    if (lock) InterlockedIncrement(&wpd_locks);
    else InterlockedDecrement(&wpd_locks);
    return S_OK;
}

static const IClassFactoryVtbl factory_vtbl =
{
    factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    factory_CreateInstance,
    factory_LockServer,
};

static struct factory folder_factory = {{&factory_vtbl}};

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    if (IsEqualCLSID(clsid, &CLSID_PortableDevices))
        return IClassFactory_QueryInterface(&folder_factory.IClassFactory_iface, riid, out);
    *out = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return wpd_locks ? S_FALSE : S_OK;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        wpd_instance = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

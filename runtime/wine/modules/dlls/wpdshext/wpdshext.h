/*
 * Portable devices in File Explorer
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WPDSHEXT_H
#define __WPDSHEXT_H

#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>

/* FILEDESCRIPTOR's flags, as the Windows SDK has them (Wine's headers do not) */
#ifndef FD_ATTRIBUTES
#define FD_CLSID       0x00000001
#define FD_SIZEPOINT   0x00000002
#define FD_ATTRIBUTES  0x00000004
#define FD_CREATETIME  0x00000008
#define FD_ACCESSTIME  0x00000010
#define FD_WRITESTIME  0x00000020
#define FD_FILESIZE    0x00000040
#define FD_PROGRESSUI  0x00004000
#define FD_LINKUI      0x00008000
#define FD_UNICODE     0x80000000
#endif

#include "mtp.h"

/* Windows' own: "Portable Devices", under This PC */
DEFINE_GUID(CLSID_PortableDevices, 0x35786d3c, 0xb075, 0x49b9, 0x88, 0xdd, 0x02, 0x98, 0x76, 0xe1, 0x1c, 0x01);

#include "resource.h"

extern HINSTANCE wpd_instance;
extern LONG wpd_locks;

enum item_kind { KIND_DEVICE = 1, KIND_STORAGE, KIND_OBJECT };

#define WPD_ITEM_MAGIC 0x41445057 /* "WPDA" */

#include <pshpack1.h>
struct wpd_item
{
    USHORT cb;
    BYTE type;                 /* 0x7a: none of the shell's own item types */
    BYTE kind;                 /* enum item_kind */
    DWORD magic;
    DWORD storage;
    DWORD handle;              /* an object; MTP_ROOT for a storage */
    WORD format;
    ULONGLONG size;            /* an object's; a storage's capacity */
    ULONGLONG free;            /* a storage's free space */
    FILETIME modified;
    WORD access;               /* a storage's: 0 read-write */
    WCHAR text[1];             /* the name; for a device its interface path after it */
};
#include <poppack.h>

/* item.c */
LPITEMIDLIST item_create(const struct wpd_item *fields, const WCHAR *name, const WCHAR *path);
LPITEMIDLIST item_from_object(const struct mtp_object *obj);
LPITEMIDLIST item_from_storage(const struct mtp_storage *storage);
LPITEMIDLIST item_from_device(const struct mtp_device_desc *desc);
const struct wpd_item *item_data(LPCITEMIDLIST pidl);
const WCHAR *item_path(const struct wpd_item *item);
BOOL item_is_folder(const struct wpd_item *item);
void item_type_name(const struct wpd_item *item, WCHAR *out, UINT size);

/* folder.c */
HRESULT folder_create(LPCITEMIDLIST pidl, const WCHAR *device, DWORD storage, DWORD handle, int level,
                      REFIID riid, void **out);
HRESULT enum_create(LPITEMIDLIST *items, UINT count, IEnumIDList **out);

/* objects.c */
HRESULT dataobject_create(LPCITEMIDLIST folder, const WCHAR *device, UINT count, LPCITEMIDLIST *items,
                          REFIID riid, void **out);
HRESULT contextmenu_create(IShellFolder *folder, LPCITEMIDLIST folder_pidl, const WCHAR *device, UINT count,
                           LPCITEMIDLIST *items, REFIID riid, void **out);
HRESULT extracticon_create(const struct wpd_item *item, REFIID riid, void **out);
HRESULT stream_create(const WCHAR *device, DWORD handle, ULONGLONG size, const WCHAR *name, IStream **out);

/* droptarget.c */
HRESULT droptarget_create(const WCHAR *device, DWORD storage, DWORD handle, LPCITEMIDLIST folder_pidl,
                          REFIID riid, void **out);
HRESULT send_dataobject(const WCHAR *device, DWORD storage, DWORD handle, LPCITEMIDLIST folder_pidl, IDataObject *data);

static inline WCHAR *wpd_strdup(const WCHAR *str)
{
    WCHAR *copy = CoTaskMemAlloc((lstrlenW(str) + 1) * sizeof(WCHAR));
    if (copy) lstrcpyW(copy, str);
    return copy;
}

#endif

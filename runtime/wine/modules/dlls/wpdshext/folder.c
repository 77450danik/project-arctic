/*
 * The folders of portable devices: the root (the devices), a device (its
 * storages), a storage or a folder on it (its objects)
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdlib.h>
#include "wpdshext.h"
#include <dbt.h>

/* FMTID_Storage and FMTID_Volume: the columns Explorer asks for by property */
static const GUID fmtid_storage = {0xb725f130, 0x47ef, 0x101a, {0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac}};
static const GUID fmtid_volume = {0x9b174b35, 0x40ff, 0x11d2, {0xa2, 0x7e, 0x00, 0xc0, 0x4f, 0xc3, 0x08, 0x71}};
#define PID_NAME      10
#define PID_SIZE      12
#define PID_WRITETIME 14
#define PID_TYPE       4
#define PID_FREE       2
#define PID_CAPACITY   3

/* IDelegateFolder: This PC shows the devices among its own items, wrapped by
 * the IMalloc it gives (MyComputer\NameSpace\DelegateFolders) */
static const IID iid_delegate_folder = {0xadd8ba80, 0x002b, 0x11d0, {0x8f, 0x0f, 0x00, 0xc0, 0x4f, 0xd7, 0xd0, 0x62}};

struct folder;
struct delegate_vtbl
{
    HRESULT (WINAPI *QueryInterface)(void *iface, REFIID riid, void **out);
    ULONG (WINAPI *AddRef)(void *iface);
    ULONG (WINAPI *Release)(void *iface);
    HRESULT (WINAPI *SetItemAlloc)(void *iface, IMalloc *malloc);
};

struct folder
{
    IShellFolder2 IShellFolder2_iface;
    IPersistFolder2 IPersistFolder2_iface;
    const struct delegate_vtbl *delegate_vtbl;  /* IDelegateFolder */
    IMalloc *malloc;           /* This PC's, when the devices are its items */
    LONG refs;
    LPITEMIDLIST pidl;         /* where it is, from the desktop */
    WCHAR device[MAX_PATH];    /* the device's interface, none for the root */
    DWORD storage;
    DWORD handle;              /* the folder object, MTP_ROOT at the top of a storage */
    int level;                 /* 0 the devices, 1 a device's storages, 2 objects */
};

static inline struct folder *impl_from_IShellFolder2(IShellFolder2 *iface)
{
    return CONTAINING_RECORD(iface, struct folder, IShellFolder2_iface);
}

static inline struct folder *impl_from_IPersistFolder2(IPersistFolder2 *iface)
{
    return CONTAINING_RECORD(iface, struct folder, IPersistFolder2_iface);
}

/* --- IEnumIDList --- */

struct enumerator
{
    IEnumIDList IEnumIDList_iface;
    LONG refs;
    LPITEMIDLIST *items;
    UINT count, pos;
};

static inline struct enumerator *impl_from_IEnumIDList(IEnumIDList *iface)
{
    return CONTAINING_RECORD(iface, struct enumerator, IEnumIDList_iface);
}

static HRESULT WINAPI enum_QueryInterface(IEnumIDList *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IEnumIDList))
    {
        *out = iface;
        IEnumIDList_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI enum_AddRef(IEnumIDList *iface)
{
    return InterlockedIncrement(&impl_from_IEnumIDList(iface)->refs);
}

static ULONG WINAPI enum_Release(IEnumIDList *iface)
{
    struct enumerator *e = impl_from_IEnumIDList(iface);
    ULONG refs = InterlockedDecrement(&e->refs);

    if (!refs)
    {
        for (UINT i = 0; i < e->count; i++) CoTaskMemFree(e->items[i]);
        free(e->items);
        free(e);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static HRESULT WINAPI enum_Next(IEnumIDList *iface, ULONG count, LPITEMIDLIST *out, ULONG *fetched)
{
    struct enumerator *e = impl_from_IEnumIDList(iface);
    ULONG n = 0;

    while (n < count && e->pos < e->count) out[n++] = ILClone(e->items[e->pos++]);
    if (fetched) *fetched = n;
    return n == count ? S_OK : S_FALSE;
}

static HRESULT WINAPI enum_Skip(IEnumIDList *iface, ULONG count)
{
    struct enumerator *e = impl_from_IEnumIDList(iface);

    e->pos = min(e->count, e->pos + count);
    return e->pos < e->count ? S_OK : S_FALSE;
}

static HRESULT WINAPI enum_Reset(IEnumIDList *iface)
{
    impl_from_IEnumIDList(iface)->pos = 0;
    return S_OK;
}

static HRESULT WINAPI enum_Clone(IEnumIDList *iface, IEnumIDList **out)
{
    *out = NULL;
    return E_NOTIMPL;
}

static const IEnumIDListVtbl enum_vtbl =
{
    enum_QueryInterface,
    enum_AddRef,
    enum_Release,
    enum_Next,
    enum_Skip,
    enum_Reset,
    enum_Clone,
};

/* takes items (an array from malloc of pidls from CoTaskMemAlloc) */
HRESULT enum_create(LPITEMIDLIST *items, UINT count, IEnumIDList **out)
{
    struct enumerator *e;

    if (!(e = calloc(1, sizeof(*e))))
    {
        for (UINT i = 0; i < count; i++) CoTaskMemFree(items[i]);
        free(items);
        return E_OUTOFMEMORY;
    }
    e->IEnumIDList_iface.lpVtbl = &enum_vtbl;
    e->refs = 1;
    e->items = items;
    e->count = count;
    InterlockedIncrement(&wpd_locks);
    *out = &e->IEnumIDList_iface;
    return S_OK;
}

/* --- the children --- */

/* the items in the folder, every one (folders and files); *count of them */
static LPITEMIDLIST *list_children(struct folder *folder, UINT *count)
{
    LPITEMIDLIST *items = NULL;
    UINT n = 0, k = 0;

    *count = 0;
    if (folder->level == 0)
    {
        struct mtp_device_desc *devs = mtp_enum_devices(&n);

        if (n && (items = calloc(n, sizeof(*items))))
            for (UINT i = 0; i < n; i++)
            {
                LPITEMIDLIST item = item_from_device(&devs[i]), wrapped;

                if (!item) continue;
                /* This PC's wrapping: its header, ours at rgb (offset 6), its CLSID after */
                if (folder->malloc)
                {
                    if ((wrapped = IMalloc_Alloc(folder->malloc, item->mkid.cb)))
                        memcpy((BYTE *)wrapped + 6, item, item->mkid.cb);
                    CoTaskMemFree(item);
                    if (!(item = wrapped)) continue;
                }
                items[k++] = item;
            }
        free(devs);
    }
    else
    {
        struct mtp_device *dev = mtp_open(folder->device);

        if (!dev) return NULL;
        if (folder->level == 1)
        {
            struct mtp_storage *storages = mtp_storages(dev, &n);

            if (n && (items = calloc(n, sizeof(*items))))
                for (UINT i = 0; i < n; i++)
                    if ((items[k] = item_from_storage(&storages[i]))) k++;
            free(storages);
        }
        else
        {
            struct mtp_object *objects = mtp_list(dev, folder->storage, folder->handle, &n);

            if (n && (items = calloc(n, sizeof(*items))))
                for (UINT i = 0; i < n; i++)
                    if ((items[k] = item_from_object(&objects[i]))) k++;
            free(objects);
        }
        mtp_release(dev);
    }
    *count = k;
    return items;
}

/* the folder an item of this one opens into */
static HRESULT bind_child(struct folder *folder, const struct wpd_item *item, LPCITEMIDLIST child,
                          REFIID riid, void **out)
{
    LPITEMIDLIST pidl;
    HRESULT hr;

    if (!item_is_folder(item)) return E_INVALIDARG;
    if (!(pidl = ILCombine(folder->pidl, child))) return E_OUTOFMEMORY;
    switch (item->kind)
    {
    case KIND_DEVICE:
        hr = folder_create(pidl, item_path(item), 0, MTP_ROOT, 1, riid, out);
        break;
    case KIND_STORAGE:
        hr = folder_create(pidl, folder->device, item->storage, MTP_ROOT, 2, riid, out);
        break;
    default:
        hr = folder_create(pidl, folder->device, item->storage, item->handle, 2, riid, out);
        break;
    }
    ILFree(pidl);
    return hr;
}

/* --- IShellFolder2 --- */

static HRESULT WINAPI folder_QueryInterface(IShellFolder2 *iface, REFIID riid, void **out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);

    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IShellFolder) ||
        IsEqualIID(riid, &IID_IShellFolder2))
        *out = &folder->IShellFolder2_iface;
    else if (IsEqualIID(riid, &IID_IPersist) || IsEqualIID(riid, &IID_IPersistFolder) ||
             IsEqualIID(riid, &IID_IPersistFolder2))
        *out = &folder->IPersistFolder2_iface;
    else if (IsEqualIID(riid, &iid_delegate_folder) && folder->level == 0)
        *out = &folder->delegate_vtbl;
    else
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    IUnknown_AddRef((IUnknown *)*out);
    return S_OK;
}

static ULONG WINAPI folder_AddRef(IShellFolder2 *iface)
{
    return InterlockedIncrement(&impl_from_IShellFolder2(iface)->refs);
}

static ULONG WINAPI folder_Release(IShellFolder2 *iface)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    ULONG refs = InterlockedDecrement(&folder->refs);

    if (!refs)
    {
        if (folder->malloc) IMalloc_Release(folder->malloc);
        ILFree(folder->pidl);
        free(folder);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static inline struct folder *impl_from_delegate(void *iface)
{
    return CONTAINING_RECORD(iface, struct folder, delegate_vtbl);
}

static HRESULT WINAPI delegate_QueryInterface(void *iface, REFIID riid, void **out)
{
    return folder_QueryInterface(&impl_from_delegate(iface)->IShellFolder2_iface, riid, out);
}

static ULONG WINAPI delegate_AddRef(void *iface)
{
    return folder_AddRef(&impl_from_delegate(iface)->IShellFolder2_iface);
}

static ULONG WINAPI delegate_Release(void *iface)
{
    return folder_Release(&impl_from_delegate(iface)->IShellFolder2_iface);
}

/* This PC is told when a phone comes or goes, as Windows tells it of drives:
 * a window of its own hears of the MTP interface (RegisterDeviceNotification) */
static LPITEMIDLIST watched_pidl;

static LRESULT CALLBACK watch_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_DEVICECHANGE && (wparam == DBT_DEVICEARRIVAL || wparam == DBT_DEVICEREMOVECOMPLETE))
    {
        const DEV_BROADCAST_HDR *hdr = (const DEV_BROADCAST_HDR *)lparam;

        if (hdr && hdr->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE)
            SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST, watched_pidl, NULL);
        return TRUE;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static DWORD WINAPI watch_thread(void *arg)
{
    DEV_BROADCAST_DEVICEINTERFACE_W filter = {sizeof(filter), DBT_DEVTYP_DEVICEINTERFACE};
    WNDCLASSW cls = {0};
    HWND hwnd;
    MSG msg;

    cls.lpfnWndProc = watch_proc;
    cls.hInstance = wpd_instance;
    cls.lpszClassName = L"ArcticPortableDevicesWatch";
    RegisterClassW(&cls);
    if (!(hwnd = CreateWindowExW(0, cls.lpszClassName, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wpd_instance, NULL)))
        return 0;
    filter.dbcc_classguid = GUID_DEVINTERFACE_ARCTIC_MTP;
    RegisterDeviceNotificationW(hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static void start_watch(LPCITEMIDLIST pidl)
{
    HANDLE thread;

    if (watched_pidl || !pidl || !(watched_pidl = ILClone(pidl))) return;
    /* the module stays as long as the process: the thread runs in it */
    InterlockedIncrement(&wpd_locks);
    if ((thread = CreateThread(NULL, 0, watch_thread, NULL, 0, NULL))) CloseHandle(thread);
}

static HRESULT WINAPI delegate_SetItemAlloc(void *iface, IMalloc *malloc)
{
    struct folder *folder = impl_from_delegate(iface);

    if (malloc) IMalloc_AddRef(malloc);
    if (folder->malloc) IMalloc_Release(folder->malloc);
    folder->malloc = malloc;
    /* the devices are This PC's items now: it hears when they change */
    if (malloc) start_watch(folder->pidl);
    return S_OK;
}

static const struct delegate_vtbl delegate_vtbl =
{
    delegate_QueryInterface,
    delegate_AddRef,
    delegate_Release,
    delegate_SetItemAlloc,
};

static HRESULT WINAPI folder_ParseDisplayName(IShellFolder2 *iface, HWND hwnd, IBindCtx *ctx, LPWSTR name,
                                              ULONG *eaten, LPITEMIDLIST *out, ULONG *attributes)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    WCHAR *rest = wcschr(name, '\\'), first[MAX_PATH];
    LPITEMIDLIST *items, found = NULL;
    UINT count, i;
    HRESULT hr = S_OK;

    *out = NULL;
    lstrcpynW(first, name, rest ? min((UINT)(rest - name + 1), ARRAY_SIZE(first)) : ARRAY_SIZE(first));
    items = list_children(folder, &count);
    for (i = 0; i < count; i++)
    {
        if (!found && !lstrcmpiW(item_data(items[i])->text, first)) found = items[i];
        else CoTaskMemFree(items[i]);
    }
    free(items);
    if (!found) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    if (rest && rest[1])
    {
        IShellFolder *child;
        LPITEMIDLIST tail;

        hr = IShellFolder2_BindToObject(iface, found, ctx, &IID_IShellFolder, (void **)&child);
        if (SUCCEEDED(hr))
        {
            hr = IShellFolder_ParseDisplayName(child, hwnd, ctx, rest + 1, NULL, &tail, attributes);
            IShellFolder_Release(child);
            if (SUCCEEDED(hr))
            {
                *out = ILCombine(found, tail);
                ILFree(tail);
            }
        }
        CoTaskMemFree(found);
    }
    else
    {
        *out = found;
        if (attributes) IShellFolder2_GetAttributesOf(iface, 1, (LPCITEMIDLIST *)out, attributes);
    }
    if (eaten && SUCCEEDED(hr)) *eaten = lstrlenW(name);
    return *out ? hr : (FAILED(hr) ? hr : E_FAIL);
}

static HRESULT WINAPI folder_EnumObjects(IShellFolder2 *iface, HWND hwnd, SHCONTF flags, IEnumIDList **out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    LPITEMIDLIST *items;
    UINT count, k = 0;

    *out = NULL;
    items = list_children(folder, &count);
    for (UINT i = 0; i < count; i++)
    {
        BOOL is_folder = item_is_folder(item_data(items[i]));

        if ((is_folder && (flags & SHCONTF_FOLDERS)) || (!is_folder && (flags & SHCONTF_NONFOLDERS)))
            items[k++] = items[i];
        else
            CoTaskMemFree(items[i]);
    }
    return enum_create(items, k, out);
}

static HRESULT WINAPI folder_BindToObject(IShellFolder2 *iface, LPCITEMIDLIST pidl, IBindCtx *ctx, REFIID riid, void **out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    const struct wpd_item *item = item_data(pidl);
    LPITEMIDLIST first;
    IShellFolder *child;
    HRESULT hr;

    *out = NULL;
    if (!item) return E_INVALIDARG;
    if (ILIsEmpty(ILGetNext(pidl))) return bind_child(folder, item, pidl, riid, out);
    /* deeper: one level at a time */
    if (!(first = ILCloneFirst(pidl))) return E_OUTOFMEMORY;
    hr = bind_child(folder, item, first, &IID_IShellFolder, (void **)&child);
    ILFree(first);
    if (FAILED(hr)) return hr;
    hr = IShellFolder_BindToObject(child, ILGetNext(pidl), ctx, riid, out);
    IShellFolder_Release(child);
    return hr;
}

static HRESULT WINAPI folder_BindToStorage(IShellFolder2 *iface, LPCITEMIDLIST pidl, IBindCtx *ctx, REFIID riid, void **out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    const struct wpd_item *item = item_data(pidl);
    IStream *stream;
    HRESULT hr;

    *out = NULL;
    if (!item || !ILIsEmpty(ILGetNext(pidl)) || item->kind != KIND_OBJECT || item_is_folder(item))
        return E_INVALIDARG;
    if (!IsEqualIID(riid, &IID_IStream) && !IsEqualIID(riid, &IID_ISequentialStream)) return E_NOINTERFACE;
    if (FAILED(hr = stream_create(folder->device, item->handle, item->size, item->text, &stream))) return hr;
    *out = stream;
    return S_OK;
}

static int compare_items(int column, const struct wpd_item *a, const struct wpd_item *b)
{
    BOOL fa = item_is_folder(a), fb = item_is_folder(b);
    WCHAR ta[80], tb[80];
    int r = 0;

    if (fa != fb) return fa ? -1 : 1; /* folders first */
    switch (column)
    {
    case 1: r = CompareFileTime(&a->modified, &b->modified); break;
    case 2:
        item_type_name(a, ta, ARRAY_SIZE(ta));
        item_type_name(b, tb, ARRAY_SIZE(tb));
        r = lstrcmpiW(ta, tb);
        break;
    case 3: r = a->size < b->size ? -1 : a->size > b->size; break;
    }
    return r ? r : StrCmpLogicalW(a->text, b->text);
}

static HRESULT WINAPI folder_CompareIDs(IShellFolder2 *iface, LPARAM lparam, LPCITEMIDLIST p1, LPCITEMIDLIST p2)
{
    const struct wpd_item *a = item_data(p1), *b = item_data(p2);
    int r;

    if (!a || !b) return E_INVALIDARG;
    r = compare_items(LOWORD(lparam), a, b);
    if (!r)
    {
        /* the same item: the rest of the paths decide */
        BOOL ea = ILIsEmpty(ILGetNext(p1)), eb = ILIsEmpty(ILGetNext(p2));

        if (a->handle != b->handle || a->storage != b->storage) r = a->handle < b->handle ? -1 : 1;
        else if (ea != eb) r = ea ? -1 : 1;
        else if (!ea)
        {
            IShellFolder *child;

            if (SUCCEEDED(IShellFolder2_BindToObject(iface, p1, NULL, &IID_IShellFolder, (void **)&child)))
            {
                HRESULT hr = IShellFolder_CompareIDs(child, lparam, ILGetNext(p1), ILGetNext(p2));
                IShellFolder_Release(child);
                return hr;
            }
        }
    }
    return MAKE_HRESULT(SEVERITY_SUCCESS, 0, (USHORT)(r < 0 ? -1 : r > 0));
}

static HRESULT WINAPI folder_CreateViewObject(IShellFolder2 *iface, HWND hwnd, REFIID riid, void **out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    SFV_CREATE create = {sizeof(create)};
    IShellView *view;
    HRESULT hr;

    *out = NULL;
    /* files of the PC dropped or pasted into a folder of a storage */
    if (IsEqualIID(riid, &IID_IDropTarget))
    {
        if (folder->level < 2) return E_NOINTERFACE;
        return droptarget_create(folder->device, folder->storage, folder->handle, folder->pidl, riid, out);
    }
    /* the background menu's own part: Paste goes to the drop target above */
    if (IsEqualIID(riid, &IID_IContextMenu))
        return CDefFolderMenu_Create2(folder->pidl, hwnd, 0, NULL, (IShellFolder *)&folder->IShellFolder2_iface,
                                      NULL, 0, NULL, (IContextMenu **)out);
    if (!IsEqualIID(riid, &IID_IShellView)) return E_NOINTERFACE;
    create.pshf = (IShellFolder *)&folder->IShellFolder2_iface;
    if (FAILED(hr = SHCreateShellFolderView(&create, &view))) return hr;
    *out = view;
    return S_OK;
}

static SFGAOF item_attributes(struct folder *folder, const struct wpd_item *item)
{
    SFGAOF attrs;

    if (item->kind == KIND_DEVICE || item->kind == KIND_STORAGE)
        return SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_STORAGEANCESTOR;
    attrs = item_is_folder(item) ? SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_STORAGEANCESTOR : SFGAO_STREAM;
    attrs |= SFGAO_CANCOPY | SFGAO_CANDELETE | SFGAO_CANRENAME;
    if (item->text[0] == '.') attrs |= SFGAO_HIDDEN;
    return attrs;
}

static HRESULT WINAPI folder_GetAttributesOf(IShellFolder2 *iface, UINT count, LPCITEMIDLIST *items, SFGAOF *inout)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    SFGAOF attrs = ~0u;

    if (!count)
    {
        *inout &= SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_STORAGEANCESTOR;
        return S_OK;
    }
    for (UINT i = 0; i < count; i++)
    {
        const struct wpd_item *item = item_data(items[i]);

        if (!item) return E_INVALIDARG;
        attrs &= item_attributes(folder, item);
    }
    *inout &= attrs;
    return S_OK;
}

static HRESULT WINAPI folder_GetUIObjectOf(IShellFolder2 *iface, HWND hwnd, UINT count, LPCITEMIDLIST *items,
                                           REFIID riid, UINT *reserved, void **out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);

    *out = NULL;
    if (!count || !items || !item_data(items[0])) return E_INVALIDARG;
    if (IsEqualIID(riid, &IID_IExtractIconW))
        return count == 1 ? extracticon_create(item_data(items[0]), riid, out) : E_INVALIDARG;
    if (IsEqualIID(riid, &IID_IDataObject))
    {
        /* copies go out of a device's folders, not the devices or storages themselves */
        if (item_data(items[0])->kind != KIND_OBJECT) return E_NOINTERFACE;
        return dataobject_create(folder->pidl, folder->device, count, items, riid, out);
    }
    if (IsEqualIID(riid, &IID_IContextMenu) || IsEqualIID(riid, &IID_IContextMenu2) ||
        IsEqualIID(riid, &IID_IContextMenu3))
        return contextmenu_create((IShellFolder *)iface, folder->pidl, folder->device, count, items, riid, out);
    if (IsEqualIID(riid, &IID_IDropTarget))
    {
        /* files dropped on a storage or a folder of it */
        const struct wpd_item *item = item_data(items[0]);
        LPITEMIDLIST abs;
        HRESULT hr;

        if (count != 1 || item->kind == KIND_DEVICE || !item_is_folder(item)) return E_NOINTERFACE;
        if (!(abs = ILCombine(folder->pidl, items[0]))) return E_OUTOFMEMORY;
        hr = droptarget_create(folder->device, item->storage, item->handle, abs, riid, out);
        ILFree(abs);
        return hr;
    }
    return E_NOINTERFACE;
}

/* the address of the folder in names: "::{This PC}\::{Portable Devices}\Pixel 6\..." */
static HRESULT parse_name(struct folder *folder, LPCITEMIDLIST pidl, SHGDNF flags, WCHAR *out, UINT size)
{
    IShellFolder *desktop;
    STRRET ret;
    HRESULT hr;

    if (FAILED(hr = SHGetDesktopFolder(&desktop))) return hr;
    hr = IShellFolder_GetDisplayNameOf(desktop, folder->pidl, flags & ~SHGDN_INFOLDER, &ret);
    IShellFolder_Release(desktop);
    if (FAILED(hr) || FAILED(hr = StrRetToBufW(&ret, folder->pidl, out, size))) return hr;
    if (lstrlenW(out) + 1 + lstrlenW(item_data(pidl)->text) >= size) return E_FAIL;
    lstrcatW(out, L"\\");
    lstrcatW(out, item_data(pidl)->text);
    return S_OK;
}

static HRESULT WINAPI folder_GetDisplayNameOf(IShellFolder2 *iface, LPCITEMIDLIST pidl, SHGDNF flags, STRRET *ret)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    const struct wpd_item *item = item_data(pidl);
    WCHAR buffer[MAX_PATH * 2];

    if (!item) return E_INVALIDARG;
    if (!ILIsEmpty(ILGetNext(pidl)))
    {
        IShellFolder *child;
        LPITEMIDLIST first = ILCloneFirst(pidl);
        HRESULT hr = first ? bind_child(folder, item, first, &IID_IShellFolder, (void **)&child) : E_OUTOFMEMORY;

        ILFree(first);
        if (FAILED(hr)) return hr;
        hr = IShellFolder_GetDisplayNameOf(child, ILGetNext(pidl), flags, ret);
        IShellFolder_Release(child);
        return hr;
    }
    ret->uType = STRRET_WSTR;
    if ((flags & (SHGDN_FORPARSING | SHGDN_INFOLDER)) == SHGDN_FORPARSING && folder->pidl &&
        SUCCEEDED(parse_name(folder, pidl, flags, buffer, ARRAY_SIZE(buffer))))
        ret->pOleStr = wpd_strdup(buffer);
    else
        ret->pOleStr = wpd_strdup(item->text);
    return ret->pOleStr ? S_OK : E_OUTOFMEMORY;
}

static HRESULT WINAPI folder_SetNameOf(IShellFolder2 *iface, HWND hwnd, LPCITEMIDLIST pidl, LPCWSTR name,
                                       SHGDNF flags, LPITEMIDLIST *out)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    const struct wpd_item *item = item_data(pidl);
    struct wpd_item fields;
    struct mtp_device *dev;
    BOOL ok;

    if (out) *out = NULL;
    if (!item || item->kind != KIND_OBJECT || !name || !name[0]) return E_INVALIDARG;
    if (!(dev = mtp_open(folder->device))) return HRESULT_FROM_WIN32(ERROR_DEV_NOT_EXIST);
    ok = mtp_rename(dev, item->handle, name);
    mtp_release(dev);
    if (!ok) return E_FAIL;
    fields = *item;
    if (out) *out = item_create(&fields, name, NULL);
    {
        LPITEMIDLIST old_abs = ILCombine(folder->pidl, pidl), new_abs = out && *out ? ILCombine(folder->pidl, *out) : NULL;

        SHChangeNotify(item_is_folder(item) ? SHCNE_RENAMEFOLDER : SHCNE_RENAMEITEM, SHCNF_IDLIST, old_abs, new_abs);
        ILFree(old_abs);
        ILFree(new_abs);
    }
    return S_OK;
}

static HRESULT WINAPI folder_GetDefaultSearchGUID(IShellFolder2 *iface, GUID *guid)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI folder_EnumSearches(IShellFolder2 *iface, IEnumExtraSearch **out)
{
    *out = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI folder_GetDefaultColumn(IShellFolder2 *iface, DWORD reserved, ULONG *sort, ULONG *display)
{
    if (sort) *sort = 0;
    if (display) *display = 0;
    return S_OK;
}

/* the columns: name, modified, type, size; devices and storages: name, type, total, free */
static UINT column_count(struct folder *folder)
{
    return 4;
}

static HRESULT WINAPI folder_GetDefaultColumnState(IShellFolder2 *iface, UINT column, SHCOLSTATEF *flags)
{
    struct folder *folder = impl_from_IShellFolder2(iface);

    if (column >= column_count(folder)) return E_INVALIDARG;
    *flags = SHCOLSTATE_ONBYDEFAULT | (column == 0 || column == 2 ? SHCOLSTATE_TYPE_STR :
             folder->level < 2 || column == 3 ? SHCOLSTATE_TYPE_INT : SHCOLSTATE_TYPE_DATE);
    return S_OK;
}

static HRESULT WINAPI folder_MapColumnToSCID(IShellFolder2 *iface, UINT column, SHCOLUMNID *scid)
{
    struct folder *folder = impl_from_IShellFolder2(iface);

    if (column >= column_count(folder)) return E_INVALIDARG;
    if (folder->level < 2)
    {
        static const struct { const GUID *fmtid; DWORD pid; } map[] =
            {{&fmtid_storage, PID_NAME}, {&fmtid_storage, PID_TYPE}, {&fmtid_volume, PID_CAPACITY}, {&fmtid_volume, PID_FREE}};
        scid->fmtid = *map[column].fmtid;
        scid->pid = map[column].pid;
    }
    else
    {
        static const DWORD pids[] = {PID_NAME, PID_WRITETIME, PID_TYPE, PID_SIZE};
        scid->fmtid = fmtid_storage;
        scid->pid = pids[column];
    }
    return S_OK;
}

static HRESULT WINAPI folder_GetDetailsEx(IShellFolder2 *iface, LPCITEMIDLIST pidl, const SHCOLUMNID *scid, VARIANT *v)
{
    const struct wpd_item *item = item_data(pidl);
    WCHAR type[80];

    if (!item) return E_INVALIDARG;
    VariantInit(v);
    if (IsEqualGUID(&scid->fmtid, &fmtid_storage))
    {
        switch (scid->pid)
        {
        case PID_NAME:
            V_VT(v) = VT_BSTR;
            V_BSTR(v) = SysAllocString(item->text);
            return S_OK;
        case PID_TYPE:
            item_type_name(item, type, ARRAY_SIZE(type));
            V_VT(v) = VT_BSTR;
            V_BSTR(v) = SysAllocString(type);
            return S_OK;
        case PID_SIZE:
            if (item_is_folder(item)) return E_FAIL;
            V_VT(v) = VT_UI8;
            V_UI8(v) = item->size;
            return S_OK;
        case PID_WRITETIME:
        {
            SYSTEMTIME st;

            if (!item->modified.dwHighDateTime || !FileTimeToSystemTime(&item->modified, &st)) return E_FAIL;
            V_VT(v) = VT_DATE;
            SystemTimeToVariantTime(&st, &V_DATE(v));
            return S_OK;
        }
        }
    }
    else if (IsEqualGUID(&scid->fmtid, &fmtid_volume) && item->kind == KIND_STORAGE)
    {
        V_VT(v) = VT_UI8;
        V_UI8(v) = scid->pid == PID_CAPACITY ? item->size : item->free;
        return scid->pid == PID_CAPACITY || scid->pid == PID_FREE ? S_OK : E_FAIL;
    }
    return E_FAIL;
}

static void set_detail(SHELLDETAILS *details, const WCHAR *text)
{
    details->str.uType = STRRET_WSTR;
    details->str.pOleStr = wpd_strdup(text);
}

static HRESULT WINAPI folder_GetDetailsOf(IShellFolder2 *iface, LPCITEMIDLIST pidl, UINT column, SHELLDETAILS *details)
{
    struct folder *folder = impl_from_IShellFolder2(iface);
    const struct wpd_item *item;
    WCHAR text[128] = L"";

    if (column >= column_count(folder)) return E_INVALIDARG;
    if (!pidl)
    {
        static const UINT names[] = {IDS_COL_NAME, IDS_COL_MODIFIED, IDS_COL_TYPE, IDS_COL_SIZE};
        static const UINT device_names[] = {IDS_COL_NAME, IDS_COL_TYPE, IDS_COL_TOTAL, IDS_COL_FREE};
        static const int widths[] = {30, 18, 18, 10};

        LoadStringW(wpd_instance, folder->level < 2 ? device_names[column] : names[column], text, ARRAY_SIZE(text));
        details->fmt = (folder->level < 2 ? column >= 2 : column == 3) ? LVCFMT_RIGHT : LVCFMT_LEFT;
        details->cxChar = widths[column];
        set_detail(details, text);
        return S_OK;
    }
    if (!(item = item_data(pidl))) return E_INVALIDARG;
    details->fmt = LVCFMT_LEFT;
    details->cxChar = 0;
    if (folder->level < 2)
    {
        switch (column)
        {
        case 0: lstrcpynW(text, item->text, ARRAY_SIZE(text)); break;
        case 1: item_type_name(item, text, ARRAY_SIZE(text)); break;
        case 2: if (item->kind == KIND_STORAGE) StrFormatByteSizeW(item->size, text, ARRAY_SIZE(text)); break;
        case 3: if (item->kind == KIND_STORAGE) StrFormatByteSizeW(item->free, text, ARRAY_SIZE(text)); break;
        }
    }
    else
    {
        switch (column)
        {
        case 0: lstrcpynW(text, item->text, ARRAY_SIZE(text)); break;
        case 1:
            if (item->modified.dwHighDateTime)
            {
                FILETIME local;
                SYSTEMTIME st;
                WCHAR date[64], time[32];

                FileTimeToLocalFileTime(&item->modified, &local);
                FileTimeToSystemTime(&local, &st);
                GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, date, ARRAY_SIZE(date));
                GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, NULL, time, ARRAY_SIZE(time));
                wsprintfW(text, L"%s %s", date, time);
            }
            break;
        case 2: item_type_name(item, text, ARRAY_SIZE(text)); break;
        case 3:
            if (!item_is_folder(item)) StrFormatKBSizeW(item->size, text, ARRAY_SIZE(text));
            details->fmt = LVCFMT_RIGHT;
            break;
        }
    }
    set_detail(details, text);
    return S_OK;
}

static const IShellFolder2Vtbl folder_vtbl =
{
    folder_QueryInterface,
    folder_AddRef,
    folder_Release,
    folder_ParseDisplayName,
    folder_EnumObjects,
    folder_BindToObject,
    folder_BindToStorage,
    folder_CompareIDs,
    folder_CreateViewObject,
    folder_GetAttributesOf,
    folder_GetUIObjectOf,
    folder_GetDisplayNameOf,
    folder_SetNameOf,
    folder_GetDefaultSearchGUID,
    folder_EnumSearches,
    folder_GetDefaultColumn,
    folder_GetDefaultColumnState,
    folder_GetDetailsEx,
    folder_GetDetailsOf,
    folder_MapColumnToSCID,
};

/* --- IPersistFolder2 --- */

static HRESULT WINAPI persist_QueryInterface(IPersistFolder2 *iface, REFIID riid, void **out)
{
    return folder_QueryInterface(&impl_from_IPersistFolder2(iface)->IShellFolder2_iface, riid, out);
}

static ULONG WINAPI persist_AddRef(IPersistFolder2 *iface)
{
    return folder_AddRef(&impl_from_IPersistFolder2(iface)->IShellFolder2_iface);
}

static ULONG WINAPI persist_Release(IPersistFolder2 *iface)
{
    return folder_Release(&impl_from_IPersistFolder2(iface)->IShellFolder2_iface);
}

static HRESULT WINAPI persist_GetClassID(IPersistFolder2 *iface, CLSID *clsid)
{
    *clsid = CLSID_PortableDevices;
    return S_OK;
}

static HRESULT WINAPI persist_Initialize(IPersistFolder2 *iface, LPCITEMIDLIST pidl)
{
    struct folder *folder = impl_from_IPersistFolder2(iface);

    ILFree(folder->pidl);
    folder->pidl = ILClone(pidl);
    return folder->pidl || !pidl ? S_OK : E_OUTOFMEMORY;
}

static HRESULT WINAPI persist_GetCurFolder(IPersistFolder2 *iface, LPITEMIDLIST *pidl)
{
    struct folder *folder = impl_from_IPersistFolder2(iface);

    *pidl = ILClone(folder->pidl);
    return *pidl ? S_OK : S_FALSE;
}

static const IPersistFolder2Vtbl persist_vtbl =
{
    persist_QueryInterface,
    persist_AddRef,
    persist_Release,
    persist_GetClassID,
    persist_Initialize,
    persist_GetCurFolder,
};

HRESULT folder_create(LPCITEMIDLIST pidl, const WCHAR *device, DWORD storage, DWORD handle, int level,
                      REFIID riid, void **out)
{
    struct folder *folder;
    HRESULT hr;

    *out = NULL;
    if (!(folder = calloc(1, sizeof(*folder)))) return E_OUTOFMEMORY;
    folder->IShellFolder2_iface.lpVtbl = &folder_vtbl;
    folder->IPersistFolder2_iface.lpVtbl = &persist_vtbl;
    folder->delegate_vtbl = &delegate_vtbl;
    folder->refs = 1;
    folder->pidl = pidl ? ILClone(pidl) : NULL;
    if (device) lstrcpynW(folder->device, device, ARRAY_SIZE(folder->device));
    folder->storage = storage;
    folder->handle = handle;
    folder->level = level;
    InterlockedIncrement(&wpd_locks);
    hr = IShellFolder2_QueryInterface(&folder->IShellFolder2_iface, riid, out);
    IShellFolder2_Release(&folder->IShellFolder2_iface);
    return hr;
}

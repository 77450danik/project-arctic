/*
 * What Explorer asks the items of portable devices for: icons, streams of
 * their content, data objects to copy them out, context menus
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdlib.h>
#include "wpdshext.h"
#include <shellapi.h>

/* --- IExtractIconW --- */

/* the methods of IExtractIconW, laid out as COM has them: not every set of
 * headers declares the interface with IUnknown's methods in C */
struct icon;
struct icon_vtbl
{
    HRESULT (WINAPI *QueryInterface)(struct icon *icon, REFIID riid, void **out);
    ULONG (WINAPI *AddRef)(struct icon *icon);
    ULONG (WINAPI *Release)(struct icon *icon);
    HRESULT (WINAPI *GetIconLocation)(struct icon *icon, UINT flags, WCHAR *file, UINT size, int *index, UINT *out_flags);
    HRESULT (WINAPI *Extract)(struct icon *icon, LPCWSTR file, UINT index, HICON *large_icon, HICON *small_icon, UINT sizes);
};

struct icon
{
    const struct icon_vtbl *vtbl;   /* IExtractIconW */
    LONG refs;
    enum item_kind kind;
    BOOL folder;
    WCHAR name[MAX_PATH];
};

static HRESULT WINAPI icon_QueryInterface(struct icon *icon, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IExtractIconW))
    {
        *out = icon;
        InterlockedIncrement(&icon->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI icon_AddRef(struct icon *icon)
{
    return InterlockedIncrement(&icon->refs);
}

static ULONG WINAPI icon_Release(struct icon *icon)
{
    ULONG refs = InterlockedDecrement(&icon->refs);

    if (!refs)
    {
        free(icon);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static HRESULT WINAPI icon_GetIconLocation(struct icon *icon, UINT flags, WCHAR *file, UINT size, int *index, UINT *out_flags)
{
    SHFILEINFOW info;

    *out_flags = 0;
    switch (icon->kind)
    {
    case KIND_DEVICE:
        GetModuleFileNameW(wpd_instance, file, size);
        *index = -IDI_PHONE;
        return S_OK;
    case KIND_STORAGE:
        lstrcpynW(file, L"shell32.dll", size);
        *index = -9; /* a hard disk */
        return S_OK;
    default:
        break;
    }
    if (icon->folder)
    {
        lstrcpynW(file, L"shell32.dll", size);
        *index = (flags & GIL_OPENICON) ? -5 : -4;
        return S_OK;
    }
    /* a file: its extension's icon, as on a disk */
    if (SHGetFileInfoW(icon->name, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                       SHGFI_USEFILEATTRIBUTES | SHGFI_ICONLOCATION) && info.szDisplayName[0] &&
        lstrcmpW(info.szDisplayName, L"%1"))
    {
        lstrcpynW(file, info.szDisplayName, size);
        *index = info.iIcon;
        return S_OK;
    }
    /* one the type draws itself: Extract asks the shell for it by the name */
    {
        const WCHAR *ext = PathFindExtensionW(icon->name);

        wsprintfW(file, L"*%.*s", (int)min(lstrlenW(ext), (int)size - 2), ext);
    }
    *index = 0;
    *out_flags = GIL_NOTFILENAME;
    return S_OK;
}

static HRESULT WINAPI icon_Extract(struct icon *icon, LPCWSTR file, UINT index, HICON *large_icon, HICON *small_icon, UINT sizes)
{
    SHFILEINFOW info;

    if (file[0] != '*') return S_FALSE; /* a file and an index: the caller extracts them */
    if (large_icon && SHGetFileInfoW(icon->name, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                                SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_LARGEICON))
        *large_icon = info.hIcon;
    if (small_icon && SHGetFileInfoW(icon->name, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                                SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON))
        *small_icon = info.hIcon;
    return S_OK;
}

static const struct icon_vtbl icon_vtbl =
{
    icon_QueryInterface,
    icon_AddRef,
    icon_Release,
    icon_GetIconLocation,
    icon_Extract,
};

HRESULT extracticon_create(const struct wpd_item *item, REFIID riid, void **out)
{
    struct icon *icon;
    HRESULT hr;

    if (!(icon = calloc(1, sizeof(*icon)))) return E_OUTOFMEMORY;
    icon->vtbl = &icon_vtbl;
    icon->refs = 1;
    icon->kind = item->kind;
    icon->folder = item_is_folder(item);
    lstrcpynW(icon->name, item->text, ARRAY_SIZE(icon->name));
    InterlockedIncrement(&wpd_locks);
    hr = icon_QueryInterface(icon, riid, out);
    icon_Release(icon);
    return hr;
}

/* --- IStream: an object's content, read ahead a piece at a time --- */

#define READ_AHEAD (1024 * 1024)

struct stream
{
    IStream IStream_iface;
    LONG refs;
    struct mtp_device *dev;
    DWORD handle;
    ULONGLONG size, pos;
    WCHAR name[MAX_PATH];
    BYTE *buffer;
    ULONGLONG buffer_pos;      /* where the buffer's bytes are in the object */
    DWORD buffer_len;
};

static inline struct stream *impl_from_IStream(IStream *iface)
{
    return CONTAINING_RECORD(iface, struct stream, IStream_iface);
}

static HRESULT WINAPI stream_QueryInterface(IStream *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_ISequentialStream) || IsEqualIID(riid, &IID_IStream))
    {
        *out = iface;
        IStream_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI stream_AddRef(IStream *iface)
{
    return InterlockedIncrement(&impl_from_IStream(iface)->refs);
}

static ULONG WINAPI stream_Release(IStream *iface)
{
    struct stream *stream = impl_from_IStream(iface);
    ULONG refs = InterlockedDecrement(&stream->refs);

    if (!refs)
    {
        mtp_release(stream->dev);
        free(stream->buffer);
        free(stream);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static HRESULT WINAPI stream_Read(IStream *iface, void *out, ULONG size, ULONG *read)
{
    struct stream *stream = impl_from_IStream(iface);
    BYTE *dst = out;
    ULONG done = 0;

    while (done < size && stream->pos < stream->size)
    {
        ULONGLONG left = stream->size - stream->pos;
        DWORD n;

        if (stream->pos >= stream->buffer_pos && stream->pos < stream->buffer_pos + stream->buffer_len)
        {
            DWORD at = (DWORD)(stream->pos - stream->buffer_pos);

            n = min(size - done, stream->buffer_len - at);
            memcpy(dst + done, stream->buffer + at, n);
        }
        else if (size - done >= READ_AHEAD)
        {
            /* a big read goes straight in */
            if (!mtp_read(stream->dev, stream->handle, stream->pos, dst + done,
                          (DWORD)min((ULONGLONG)(size - done), left), &n) || !n)
                break;
        }
        else
        {
            if (!mtp_read(stream->dev, stream->handle, stream->pos, stream->buffer,
                          (DWORD)min((ULONGLONG)READ_AHEAD, left), &stream->buffer_len) || !stream->buffer_len)
            {
                stream->buffer_len = 0;
                break;
            }
            stream->buffer_pos = stream->pos;
            continue;
        }
        done += n;
        stream->pos += n;
    }
    if (read) *read = done;
    if (done < size && stream->pos < stream->size) return STG_E_READFAULT;
    return done == size ? S_OK : S_FALSE;
}

static HRESULT WINAPI stream_Write(IStream *iface, const void *data, ULONG size, ULONG *written)
{
    if (written) *written = 0;
    return STG_E_ACCESSDENIED;
}

static HRESULT WINAPI stream_Seek(IStream *iface, LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *pos)
{
    struct stream *stream = impl_from_IStream(iface);
    LONGLONG base = origin == STREAM_SEEK_CUR ? (LONGLONG)stream->pos :
                    origin == STREAM_SEEK_END ? (LONGLONG)stream->size : 0;

    if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
    if (base + move.QuadPart < 0) return STG_E_INVALIDFUNCTION;
    stream->pos = base + move.QuadPart;
    if (pos) pos->QuadPart = stream->pos;
    return S_OK;
}

static HRESULT WINAPI stream_SetSize(IStream *iface, ULARGE_INTEGER size)
{
    return STG_E_ACCESSDENIED;
}

static HRESULT WINAPI stream_CopyTo(IStream *iface, IStream *dest, ULARGE_INTEGER size, ULARGE_INTEGER *read,
                                    ULARGE_INTEGER *written)
{
    BYTE *buffer = malloc(READ_AHEAD);
    ULONGLONG left = size.QuadPart, in = 0, out = 0;
    HRESULT hr = S_OK;

    if (!buffer) return E_OUTOFMEMORY;
    while (left && hr == S_OK)
    {
        ULONG n = 0, w = 0;

        hr = stream_Read(iface, buffer, (ULONG)min(left, (ULONGLONG)READ_AHEAD), &n);
        if (FAILED(hr) || !n) break;
        in += n;
        if (FAILED(hr = IStream_Write(dest, buffer, n, &w))) break;
        out += w;
        left -= n;
        if (hr == S_FALSE) break;
    }
    free(buffer);
    if (read) read->QuadPart = in;
    if (written) written->QuadPart = out;
    return FAILED(hr) ? hr : S_OK;
}

static HRESULT WINAPI stream_Commit(IStream *iface, DWORD flags)
{
    return S_OK;
}

static HRESULT WINAPI stream_Revert(IStream *iface)
{
    return S_OK;
}

static HRESULT WINAPI stream_LockRegion(IStream *iface, ULARGE_INTEGER offset, ULARGE_INTEGER size, DWORD type)
{
    return STG_E_INVALIDFUNCTION;
}

static HRESULT WINAPI stream_UnlockRegion(IStream *iface, ULARGE_INTEGER offset, ULARGE_INTEGER size, DWORD type)
{
    return STG_E_INVALIDFUNCTION;
}

static HRESULT WINAPI stream_Stat(IStream *iface, STATSTG *stat, DWORD flags)
{
    struct stream *stream = impl_from_IStream(iface);

    memset(stat, 0, sizeof(*stat));
    stat->type = STGTY_STREAM;
    stat->cbSize.QuadPart = stream->size;
    stat->grfMode = STGM_READ;
    if (!(flags & STATFLAG_NONAME)) stat->pwcsName = wpd_strdup(stream->name);
    return S_OK;
}

static HRESULT WINAPI stream_Clone(IStream *iface, IStream **out)
{
    *out = NULL;
    return E_NOTIMPL;
}

static const IStreamVtbl stream_vtbl =
{
    stream_QueryInterface,
    stream_AddRef,
    stream_Release,
    stream_Read,
    stream_Write,
    stream_Seek,
    stream_SetSize,
    stream_CopyTo,
    stream_Commit,
    stream_Revert,
    stream_LockRegion,
    stream_UnlockRegion,
    stream_Stat,
    stream_Clone,
};

HRESULT stream_create(const WCHAR *device, DWORD handle, ULONGLONG size, const WCHAR *name, IStream **out)
{
    struct stream *stream;

    *out = NULL;
    if (!(stream = calloc(1, sizeof(*stream)))) return E_OUTOFMEMORY;
    if (!(stream->buffer = malloc(READ_AHEAD)) || !(stream->dev = mtp_open(device)))
    {
        free(stream->buffer);
        free(stream);
        return HRESULT_FROM_WIN32(ERROR_DEV_NOT_EXIST);
    }
    stream->IStream_iface.lpVtbl = &stream_vtbl;
    stream->refs = 1;
    stream->handle = handle;
    stream->size = size;
    lstrcpynW(stream->name, name, ARRAY_SIZE(stream->name));
    InterlockedIncrement(&wpd_locks);
    *out = &stream->IStream_iface;
    return S_OK;
}

/* --- IDataObject: the items as virtual files --- */

struct entry
{
    WCHAR path[MAX_PATH];      /* relative to the folder copied from */
    DWORD handle;
    ULONGLONG size;
    FILETIME modified;
    BOOL folder;
};

struct dataobject
{
    IDataObject IDataObject_iface;
    LONG refs;
    LPITEMIDLIST folder;
    WCHAR device[MAX_PATH];
    LPITEMIDLIST *items;
    UINT count;
    struct entry *entries;     /* the items and what is in their folders, made the first time asked */
    UINT entry_count;
    BOOL expanded;
};

static UINT cf_idlist, cf_descriptor, cf_contents, cf_effect;

static void register_formats(void)
{
    if (cf_idlist) return;
    cf_idlist = RegisterClipboardFormatW(L"Shell IDList Array");
    cf_descriptor = RegisterClipboardFormatW(L"FileGroupDescriptorW");
    cf_contents = RegisterClipboardFormatW(L"FileContents");
    cf_effect = RegisterClipboardFormatW(L"Preferred DropEffect");
}

static inline struct dataobject *impl_from_IDataObject(IDataObject *iface)
{
    return CONTAINING_RECORD(iface, struct dataobject, IDataObject_iface);
}

static BOOL add_entry(struct dataobject *obj, const WCHAR *path, DWORD handle, ULONGLONG size,
                      const FILETIME *modified, BOOL folder)
{
    struct entry *grown;

    if (!(obj->entry_count & 63))
    {
        if (!(grown = realloc(obj->entries, (obj->entry_count + 64) * sizeof(*grown)))) return FALSE;
        obj->entries = grown;
    }
    lstrcpynW(obj->entries[obj->entry_count].path, path, MAX_PATH);
    obj->entries[obj->entry_count].handle = handle;
    obj->entries[obj->entry_count].size = size;
    obj->entries[obj->entry_count].modified = *modified;
    obj->entries[obj->entry_count].folder = folder;
    obj->entry_count++;
    return TRUE;
}

static void expand_folder(struct dataobject *obj, struct mtp_device *dev, DWORD storage, DWORD handle, const WCHAR *prefix)
{
    struct mtp_object *list;
    UINT n;

    if (!(list = mtp_list(dev, storage, handle, &n))) return;
    for (UINT i = 0; i < n; i++)
    {
        WCHAR path[MAX_PATH];
        BOOL folder = list[i].format == MTP_FORMAT_FOLDER;

        if (lstrlenW(prefix) + 1 + lstrlenW(list[i].name) >= MAX_PATH) continue;
        wsprintfW(path, L"%s\\%s", prefix, list[i].name);
        if (!add_entry(obj, path, list[i].handle, list[i].size, &list[i].modified, folder)) break;
        if (folder) expand_folder(obj, dev, storage, list[i].handle, path);
    }
    free(list);
}

static void expand(struct dataobject *obj)
{
    struct mtp_device *dev;

    if (obj->expanded) return;
    obj->expanded = TRUE;
    if (!(dev = mtp_open(obj->device))) return;
    for (UINT i = 0; i < obj->count; i++)
    {
        const struct wpd_item *item = item_data(obj->items[i]);
        BOOL folder = item_is_folder(item);

        add_entry(obj, item->text, item->handle, item->size, &item->modified, folder);
        if (folder) expand_folder(obj, dev, item->storage, item->handle, item->text);
    }
    mtp_release(dev);
}

static HRESULT WINAPI dataobject_QueryInterface(IDataObject *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDataObject))
    {
        *out = iface;
        IDataObject_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI dataobject_AddRef(IDataObject *iface)
{
    return InterlockedIncrement(&impl_from_IDataObject(iface)->refs);
}

static ULONG WINAPI dataobject_Release(IDataObject *iface)
{
    struct dataobject *obj = impl_from_IDataObject(iface);
    ULONG refs = InterlockedDecrement(&obj->refs);

    if (!refs)
    {
        for (UINT i = 0; i < obj->count; i++) ILFree(obj->items[i]);
        free(obj->items);
        free(obj->entries);
        ILFree(obj->folder);
        free(obj);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static HGLOBAL make_idlist(struct dataobject *obj)
{
    UINT size = sizeof(UINT) * (obj->count + 2) + ILGetSize(obj->folder), offset, i;
    HGLOBAL global;
    CIDA *cida;

    for (i = 0; i < obj->count; i++) size += ILGetSize(obj->items[i]);
    if (!(global = GlobalAlloc(GHND, size))) return NULL;
    cida = GlobalLock(global);
    cida->cidl = obj->count;
    offset = sizeof(UINT) * (obj->count + 2);
    cida->aoffset[0] = offset;
    memcpy((BYTE *)cida + offset, obj->folder, ILGetSize(obj->folder));
    offset += ILGetSize(obj->folder);
    for (i = 0; i < obj->count; i++)
    {
        cida->aoffset[i + 1] = offset;
        memcpy((BYTE *)cida + offset, obj->items[i], ILGetSize(obj->items[i]));
        offset += ILGetSize(obj->items[i]);
    }
    GlobalUnlock(global);
    return global;
}

static HGLOBAL make_descriptor(struct dataobject *obj)
{
    FILEGROUPDESCRIPTORW *group;
    HGLOBAL global;

    expand(obj);
    if (!(global = GlobalAlloc(GHND, sizeof(*group) + obj->entry_count * sizeof(FILEDESCRIPTORW)))) return NULL;
    group = GlobalLock(global);
    group->cItems = obj->entry_count;
    for (UINT i = 0; i < obj->entry_count; i++)
    {
        FILEDESCRIPTORW *fd = &group->fgd[i];
        const struct entry *e = &obj->entries[i];

        fd->dwFlags = FD_ATTRIBUTES | FD_PROGRESSUI | FD_UNICODE;
        fd->dwFileAttributes = e->folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (!e->folder)
        {
            fd->dwFlags |= FD_FILESIZE;
            fd->nFileSizeLow = (DWORD)e->size;
            fd->nFileSizeHigh = (DWORD)(e->size >> 32);
        }
        if (e->modified.dwHighDateTime)
        {
            fd->dwFlags |= FD_WRITESTIME;
            fd->ftLastWriteTime = e->modified;
        }
        lstrcpynW(fd->cFileName, e->path, MAX_PATH);
    }
    GlobalUnlock(global);
    return global;
}

static HRESULT WINAPI dataobject_GetData(IDataObject *iface, FORMATETC *format, STGMEDIUM *medium)
{
    struct dataobject *obj = impl_from_IDataObject(iface);

    memset(medium, 0, sizeof(*medium));
    if (format->cfFormat == cf_contents)
    {
        IStream *stream;
        HRESULT hr;

        if (!(format->tymed & TYMED_ISTREAM)) return DV_E_TYMED;
        expand(obj);
        if (format->lindex < 0 || (UINT)format->lindex >= obj->entry_count || obj->entries[format->lindex].folder)
            return DV_E_LINDEX;
        hr = stream_create(obj->device, obj->entries[format->lindex].handle, obj->entries[format->lindex].size,
                           PathFindFileNameW(obj->entries[format->lindex].path), &stream);
        if (FAILED(hr)) return hr;
        medium->tymed = TYMED_ISTREAM;
        medium->pstm = stream;
        return S_OK;
    }
    if (!(format->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
    if (format->cfFormat == cf_idlist) medium->hGlobal = make_idlist(obj);
    else if (format->cfFormat == cf_descriptor) medium->hGlobal = make_descriptor(obj);
    else if (format->cfFormat == cf_effect)
    {
        if ((medium->hGlobal = GlobalAlloc(GHND, sizeof(DWORD))))
        {
            *(DWORD *)GlobalLock(medium->hGlobal) = DROPEFFECT_COPY;
            GlobalUnlock(medium->hGlobal);
        }
    }
    else return DV_E_FORMATETC;
    if (!medium->hGlobal) return E_OUTOFMEMORY;
    medium->tymed = TYMED_HGLOBAL;
    return S_OK;
}

static HRESULT WINAPI dataobject_GetDataHere(IDataObject *iface, FORMATETC *format, STGMEDIUM *medium)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI dataobject_QueryGetData(IDataObject *iface, FORMATETC *format)
{
    if (format->cfFormat == cf_contents) return format->tymed & TYMED_ISTREAM ? S_OK : DV_E_TYMED;
    if (format->cfFormat == cf_idlist || format->cfFormat == cf_descriptor || format->cfFormat == cf_effect)
        return format->tymed & TYMED_HGLOBAL ? S_OK : DV_E_TYMED;
    return DV_E_FORMATETC;
}

static HRESULT WINAPI dataobject_GetCanonicalFormatEtc(IDataObject *iface, FORMATETC *in, FORMATETC *out)
{
    *out = *in;
    out->ptd = NULL;
    return DATA_S_SAMEFORMATETC;
}

static HRESULT WINAPI dataobject_SetData(IDataObject *iface, FORMATETC *format, STGMEDIUM *medium, BOOL release)
{
    /* what the target says it did (Performed DropEffect and the like) */
    if (release) ReleaseStgMedium(medium);
    return S_OK;
}

static HRESULT WINAPI dataobject_EnumFormatEtc(IDataObject *iface, DWORD direction, IEnumFORMATETC **out)
{
    FORMATETC formats[4] =
    {
        {cf_descriptor, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {cf_contents, NULL, DVASPECT_CONTENT, -1, TYMED_ISTREAM},
        {cf_idlist, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {cf_effect, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
    };

    *out = NULL;
    if (direction != DATADIR_GET) return E_NOTIMPL;
    return SHCreateStdEnumFmtEtc(ARRAY_SIZE(formats), formats, out);
}

static HRESULT WINAPI dataobject_DAdvise(IDataObject *iface, FORMATETC *format, DWORD flags, IAdviseSink *sink, DWORD *conn)
{
    return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT WINAPI dataobject_DUnadvise(IDataObject *iface, DWORD conn)
{
    return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT WINAPI dataobject_EnumDAdvise(IDataObject *iface, IEnumSTATDATA **out)
{
    return OLE_E_ADVISENOTSUPPORTED;
}

static const IDataObjectVtbl dataobject_vtbl =
{
    dataobject_QueryInterface,
    dataobject_AddRef,
    dataobject_Release,
    dataobject_GetData,
    dataobject_GetDataHere,
    dataobject_QueryGetData,
    dataobject_GetCanonicalFormatEtc,
    dataobject_SetData,
    dataobject_EnumFormatEtc,
    dataobject_DAdvise,
    dataobject_DUnadvise,
    dataobject_EnumDAdvise,
};

HRESULT dataobject_create(LPCITEMIDLIST folder, const WCHAR *device, UINT count, LPCITEMIDLIST *items,
                          REFIID riid, void **out)
{
    struct dataobject *obj;
    HRESULT hr;

    register_formats();
    if (!(obj = calloc(1, sizeof(*obj))) || !(obj->items = calloc(count, sizeof(*obj->items))))
    {
        free(obj);
        return E_OUTOFMEMORY;
    }
    obj->IDataObject_iface.lpVtbl = &dataobject_vtbl;
    obj->refs = 1;
    obj->folder = ILClone(folder);
    lstrcpynW(obj->device, device, ARRAY_SIZE(obj->device));
    for (UINT i = 0; i < count; i++)
        if ((obj->items[obj->count] = ILClone(items[i]))) obj->count++;
    InterlockedIncrement(&wpd_locks);
    hr = IDataObject_QueryInterface(&obj->IDataObject_iface, riid, out);
    IDataObject_Release(&obj->IDataObject_iface);
    return hr;
}

/* --- IContextMenu --- */

enum { CMD_OPEN, CMD_COPY, CMD_DELETE, CMD_RENAME, CMD_COUNT };
static const WCHAR *const verbs[CMD_COUNT] = {L"open", L"copy", L"delete", L"rename"};

struct menu
{
    IContextMenu3 IContextMenu3_iface;
    IObjectWithSite IObjectWithSite_iface;
    LONG refs;
    IShellFolder *folder;
    LPITEMIDLIST folder_pidl;
    WCHAR device[MAX_PATH];
    LPITEMIDLIST *items;
    UINT count;
    IUnknown *site;
};

static inline struct menu *impl_from_IContextMenu3(IContextMenu3 *iface)
{
    return CONTAINING_RECORD(iface, struct menu, IContextMenu3_iface);
}

static inline struct menu *impl_from_IObjectWithSite(IObjectWithSite *iface)
{
    return CONTAINING_RECORD(iface, struct menu, IObjectWithSite_iface);
}

static HRESULT WINAPI menu_QueryInterface(IContextMenu3 *iface, REFIID riid, void **out)
{
    struct menu *menu = impl_from_IContextMenu3(iface);

    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IContextMenu) ||
        IsEqualIID(riid, &IID_IContextMenu2) || IsEqualIID(riid, &IID_IContextMenu3))
        *out = &menu->IContextMenu3_iface;
    else if (IsEqualIID(riid, &IID_IObjectWithSite))
        *out = &menu->IObjectWithSite_iface;
    else
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    IUnknown_AddRef((IUnknown *)*out);
    return S_OK;
}

static ULONG WINAPI menu_AddRef(IContextMenu3 *iface)
{
    return InterlockedIncrement(&impl_from_IContextMenu3(iface)->refs);
}

static ULONG WINAPI menu_Release(IContextMenu3 *iface)
{
    struct menu *menu = impl_from_IContextMenu3(iface);
    ULONG refs = InterlockedDecrement(&menu->refs);

    if (!refs)
    {
        for (UINT i = 0; i < menu->count; i++) ILFree(menu->items[i]);
        free(menu->items);
        ILFree(menu->folder_pidl);
        if (menu->folder) IShellFolder_Release(menu->folder);
        if (menu->site) IUnknown_Release(menu->site);
        free(menu);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static BOOL menu_objects(struct menu *menu)
{
    return item_data(menu->items[0])->kind == KIND_OBJECT;
}

static void add_item(HMENU hmenu, UINT *pos, UINT id, UINT string, BOOL is_default)
{
    WCHAR text[64];
    MENUITEMINFOW mii = {sizeof(mii)};

    LoadStringW(wpd_instance, string, text, ARRAY_SIZE(text));
    mii.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE;
    mii.wID = id;
    mii.dwTypeData = text;
    mii.fState = is_default ? MFS_DEFAULT : 0;
    InsertMenuItemW(hmenu, (*pos)++, TRUE, &mii);
}

static void add_separator(HMENU hmenu, UINT *pos)
{
    MENUITEMINFOW mii = {sizeof(mii)};

    mii.fMask = MIIM_FTYPE;
    mii.fType = MFT_SEPARATOR;
    InsertMenuItemW(hmenu, (*pos)++, TRUE, &mii);
}

static HRESULT WINAPI menu_QueryContextMenu(IContextMenu3 *iface, HMENU hmenu, UINT index, UINT first, UINT last, UINT flags)
{
    struct menu *menu = impl_from_IContextMenu3(iface);
    UINT pos = index;

    if (first + CMD_COUNT - 1 > last) return E_FAIL;
    add_item(hmenu, &pos, first + CMD_OPEN, IDS_MENU_OPEN, TRUE);
    if (!(flags & CMF_DEFAULTONLY) && menu_objects(menu))
    {
        add_separator(hmenu, &pos);
        add_item(hmenu, &pos, first + CMD_COPY, IDS_MENU_COPY, FALSE);
        add_separator(hmenu, &pos);
        add_item(hmenu, &pos, first + CMD_DELETE, IDS_MENU_DELETE, FALSE);
        if (menu->count == 1 && (flags & CMF_CANRENAME)) add_item(hmenu, &pos, first + CMD_RENAME, IDS_MENU_RENAME, FALSE);
    }
    return MAKE_HRESULT(SEVERITY_SUCCESS, 0, CMD_COUNT);
}

struct open_job
{
    WCHAR device[MAX_PATH];
    DWORD handle;
    ULONGLONG size;
    WCHAR name[MAX_PATH];
};

/* a file is opened from a copy in the temporary folder, as Windows does it */
static DWORD WINAPI open_thread(void *arg)
{
    struct open_job *job = arg;
    WCHAR path[MAX_PATH * 2];
    struct mtp_device *dev;
    HANDLE file;
    BYTE *buffer;
    BOOL ok = FALSE;

    GetTempPathW(MAX_PATH, path);
    lstrcatW(path, L"Portable Devices");
    CreateDirectoryW(path, NULL);
    lstrcatW(path, L"\\");
    lstrcatW(path, job->name);
    if ((buffer = malloc(READ_AHEAD)) && (dev = mtp_open(job->device)))
    {
        file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE)
        {
            ULONGLONG pos = 0;
            DWORD got, written;

            ok = TRUE;
            while (ok && pos < job->size)
            {
                ok = mtp_read(dev, job->handle, pos, buffer, (DWORD)min((ULONGLONG)READ_AHEAD, job->size - pos), &got) &&
                     got && WriteFile(file, buffer, got, &written, NULL) && written == got;
                pos += got;
            }
            CloseHandle(file);
            if (!ok) DeleteFileW(path);
        }
        mtp_release(dev);
    }
    free(buffer);
    if (ok)
    {
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        ShellExecuteW(NULL, NULL, path, NULL, NULL, SW_SHOWNORMAL);
        CoUninitialize();
    }
    else
    {
        WCHAR text[256];

        LoadStringW(wpd_instance, IDS_FAILED, text, ARRAY_SIZE(text));
        MessageBoxW(NULL, text, job->name, MB_ICONERROR);
    }
    free(job);
    InterlockedDecrement(&wpd_locks);
    return 0;
}

static void open_items(struct menu *menu, HWND hwnd)
{
    for (UINT i = 0; i < menu->count; i++)
    {
        const struct wpd_item *item = item_data(menu->items[i]);
        LPITEMIDLIST abs = ILCombine(menu->folder_pidl, menu->items[i]);

        if (item_is_folder(item))
        {
            IShellBrowser *browser = NULL;

            /* in the window it was chosen in, as Explorer opens folders */
            if (menu->site && SUCCEEDED(IUnknown_QueryService(menu->site, &SID_SShellBrowser, &IID_IShellBrowser,
                                                              (void **)&browser)))
            {
                IShellBrowser_BrowseObject(browser, abs, SBSP_SAMEBROWSER | SBSP_ABSOLUTE);
                IShellBrowser_Release(browser);
            }
            else
            {
                SHELLEXECUTEINFOW sei = {sizeof(sei)};

                sei.fMask = SEE_MASK_IDLIST;
                sei.lpIDList = abs;
                sei.hwnd = hwnd;
                sei.nShow = SW_SHOWNORMAL;
                ShellExecuteExW(&sei);
            }
            ILFree(abs);
            break; /* one folder opens in the window */
        }
        ILFree(abs);
        {
            struct open_job *job = calloc(1, sizeof(*job));
            HANDLE thread;

            if (!job) continue;
            lstrcpynW(job->device, menu->device, MAX_PATH);
            job->handle = item->handle;
            job->size = item->size;
            lstrcpynW(job->name, item->text, MAX_PATH);
            InterlockedIncrement(&wpd_locks);
            if ((thread = CreateThread(NULL, 0, open_thread, job, 0, NULL))) CloseHandle(thread);
            else
            {
                free(job);
                InterlockedDecrement(&wpd_locks);
            }
        }
    }
}

static void delete_items(struct menu *menu, HWND hwnd)
{
    WCHAR format[256], text[512], title[64];
    struct mtp_device *dev;

    if (menu->count == 1)
    {
        LoadStringW(wpd_instance, IDS_DELETE_ONE, format, ARRAY_SIZE(format));
        wsprintfW(text, format, item_data(menu->items[0])->text);
    }
    else
    {
        LoadStringW(wpd_instance, IDS_DELETE_MANY, format, ARRAY_SIZE(format));
        wsprintfW(text, format, menu->count);
    }
    LoadStringW(wpd_instance, IDS_DELETE_TITLE, title, ARRAY_SIZE(title));
    if (MessageBoxW(hwnd, text, title, MB_YESNO | MB_ICONWARNING) != IDYES) return;
    if (!(dev = mtp_open(menu->device))) return;
    for (UINT i = 0; i < menu->count; i++)
    {
        const struct wpd_item *item = item_data(menu->items[i]);

        if (mtp_delete(dev, item->handle))
        {
            LPITEMIDLIST abs = ILCombine(menu->folder_pidl, menu->items[i]);

            SHChangeNotify(item_is_folder(item) ? SHCNE_RMDIR : SHCNE_DELETE, SHCNF_IDLIST, abs, NULL);
            ILFree(abs);
        }
    }
    mtp_release(dev);
}

static void rename_item(struct menu *menu)
{
    IShellBrowser *browser;
    IShellView *view;

    if (!menu->site || FAILED(IUnknown_QueryService(menu->site, &SID_SShellBrowser, &IID_IShellBrowser, (void **)&browser)))
        return;
    if (SUCCEEDED(IShellBrowser_QueryActiveShellView(browser, &view)))
    {
        IShellView_SelectItem(view, menu->items[0], SVSI_DESELECTOTHERS | SVSI_EDIT | SVSI_ENSUREVISIBLE);
        IShellView_Release(view);
    }
    IShellBrowser_Release(browser);
}

static HRESULT WINAPI menu_InvokeCommand(IContextMenu3 *iface, CMINVOKECOMMANDINFO *info)
{
    struct menu *menu = impl_from_IContextMenu3(iface);
    UINT cmd = CMD_COUNT;

    if (IS_INTRESOURCE(info->lpVerb)) cmd = LOWORD(info->lpVerb);
    else
    {
        WCHAR verb[32];

        MultiByteToWideChar(CP_ACP, 0, info->lpVerb, -1, verb, ARRAY_SIZE(verb));
        for (UINT i = 0; i < CMD_COUNT; i++)
            if (!lstrcmpiW(verb, verbs[i])) cmd = i;
    }
    switch (cmd)
    {
    case CMD_OPEN:
        open_items(menu, info->hwnd);
        return S_OK;
    case CMD_COPY:
    {
        IDataObject *data;

        if (!menu_objects(menu)) return E_INVALIDARG;
        if (SUCCEEDED(dataobject_create(menu->folder_pidl, menu->device, menu->count, (LPCITEMIDLIST *)menu->items,
                                        &IID_IDataObject, (void **)&data)))
        {
            OleSetClipboard(data);
            IDataObject_Release(data);
        }
        return S_OK;
    }
    case CMD_DELETE:
        if (!menu_objects(menu)) return E_INVALIDARG;
        delete_items(menu, info->hwnd);
        return S_OK;
    case CMD_RENAME:
        if (!menu_objects(menu)) return E_INVALIDARG;
        rename_item(menu);
        return S_OK;
    }
    return E_INVALIDARG;
}

static HRESULT WINAPI menu_GetCommandString(IContextMenu3 *iface, UINT_PTR cmd, UINT type, UINT *reserved, LPSTR name, UINT size)
{
    if (cmd >= CMD_COUNT) return E_INVALIDARG;
    switch (type)
    {
    case GCS_VERBW:
        lstrcpynW((WCHAR *)name, verbs[cmd], size);
        return S_OK;
    case GCS_VERBA:
        WideCharToMultiByte(CP_ACP, 0, verbs[cmd], -1, name, size, NULL, NULL);
        return S_OK;
    case GCS_VALIDATEA:
    case GCS_VALIDATEW:
        return S_OK;
    }
    return E_NOTIMPL;
}

static HRESULT WINAPI menu_HandleMenuMsg(IContextMenu3 *iface, UINT msg, WPARAM wparam, LPARAM lparam)
{
    return S_OK;
}

static HRESULT WINAPI menu_HandleMenuMsg2(IContextMenu3 *iface, UINT msg, WPARAM wparam, LPARAM lparam, LRESULT *result)
{
    if (result) *result = 0;
    return S_OK;
}

static const IContextMenu3Vtbl menu_vtbl =
{
    menu_QueryInterface,
    menu_AddRef,
    menu_Release,
    menu_QueryContextMenu,
    menu_InvokeCommand,
    menu_GetCommandString,
    menu_HandleMenuMsg,
    menu_HandleMenuMsg2,
};

static HRESULT WINAPI site_QueryInterface(IObjectWithSite *iface, REFIID riid, void **out)
{
    return menu_QueryInterface(&impl_from_IObjectWithSite(iface)->IContextMenu3_iface, riid, out);
}

static ULONG WINAPI site_AddRef(IObjectWithSite *iface)
{
    return menu_AddRef(&impl_from_IObjectWithSite(iface)->IContextMenu3_iface);
}

static ULONG WINAPI site_Release(IObjectWithSite *iface)
{
    return menu_Release(&impl_from_IObjectWithSite(iface)->IContextMenu3_iface);
}

static HRESULT WINAPI site_SetSite(IObjectWithSite *iface, IUnknown *site)
{
    struct menu *menu = impl_from_IObjectWithSite(iface);

    if (site) IUnknown_AddRef(site);
    if (menu->site) IUnknown_Release(menu->site);
    menu->site = site;
    return S_OK;
}

static HRESULT WINAPI site_GetSite(IObjectWithSite *iface, REFIID riid, void **out)
{
    struct menu *menu = impl_from_IObjectWithSite(iface);

    *out = NULL;
    return menu->site ? IUnknown_QueryInterface(menu->site, riid, out) : E_FAIL;
}

static const IObjectWithSiteVtbl site_vtbl =
{
    site_QueryInterface,
    site_AddRef,
    site_Release,
    site_SetSite,
    site_GetSite,
};

HRESULT contextmenu_create(IShellFolder *folder, LPCITEMIDLIST folder_pidl, const WCHAR *device, UINT count,
                           LPCITEMIDLIST *items, REFIID riid, void **out)
{
    struct menu *menu;
    HRESULT hr;

    if (!(menu = calloc(1, sizeof(*menu))) || !(menu->items = calloc(count, sizeof(*menu->items))))
    {
        free(menu);
        return E_OUTOFMEMORY;
    }
    menu->IContextMenu3_iface.lpVtbl = &menu_vtbl;
    menu->IObjectWithSite_iface.lpVtbl = &site_vtbl;
    menu->refs = 1;
    menu->folder = folder;
    IShellFolder_AddRef(folder);
    menu->folder_pidl = ILClone(folder_pidl);
    lstrcpynW(menu->device, device, ARRAY_SIZE(menu->device));
    for (UINT i = 0; i < count; i++)
        if ((menu->items[menu->count] = ILClone(items[i]))) menu->count++;
    InterlockedIncrement(&wpd_locks);
    hr = IContextMenu3_QueryInterface(&menu->IContextMenu3_iface, riid, out);
    IContextMenu3_Release(&menu->IContextMenu3_iface);
    return hr;
}

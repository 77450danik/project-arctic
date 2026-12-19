/*
 * Copies to a portable device: files and folders of the PC dropped on (or
 * pasted into) a folder of a device's storage
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdlib.h>
#include "wpdshext.h"
#include <shellapi.h>

/* IProgressDialog's methods, laid out as COM has them: not every set of
 * headers has the interface's C macros */
struct progress;
struct progress_vtbl
{
    HRESULT (WINAPI *QueryInterface)(struct progress *p, REFIID riid, void **out);
    ULONG (WINAPI *AddRef)(struct progress *p);
    ULONG (WINAPI *Release)(struct progress *p);
    HRESULT (WINAPI *StartProgressDialog)(struct progress *p, HWND parent, IUnknown *modeless, DWORD flags, void *reserved);
    HRESULT (WINAPI *StopProgressDialog)(struct progress *p);
    HRESULT (WINAPI *SetTitle)(struct progress *p, const WCHAR *title);
    HRESULT (WINAPI *SetAnimation)(struct progress *p, HINSTANCE instance, UINT id);
    BOOL (WINAPI *HasUserCancelled)(struct progress *p);
    HRESULT (WINAPI *SetProgress)(struct progress *p, DWORD done, DWORD total);
    HRESULT (WINAPI *SetProgress64)(struct progress *p, ULONGLONG done, ULONGLONG total);
    HRESULT (WINAPI *SetLine)(struct progress *p, DWORD line, const WCHAR *text, BOOL compact, void *reserved);
};
struct progress { const struct progress_vtbl *vtbl; };
struct droptarget
{
    IDropTarget IDropTarget_iface;
    LONG refs;
    WCHAR device[MAX_PATH];
    DWORD storage, handle;
    LPITEMIDLIST folder_pidl;
    BOOL accept;
};

static inline struct droptarget *impl_from_IDropTarget(IDropTarget *iface)
{
    return CONTAINING_RECORD(iface, struct droptarget, IDropTarget_iface);
}

struct send_job
{
    WCHAR device[MAX_PATH];
    DWORD storage, handle;
    LPITEMIDLIST folder_pidl;
    WCHAR *paths;              /* one after another, an empty one last */
    struct progress *progress;   /* IProgressDialog */
    ULONGLONG total, done;
    BOOL failed;
};

struct send_source
{
    HANDLE file;
    struct send_job *job;
};

/* the content of a file, piece by piece, for mtp_send */
static BOOL read_source(void *context, void *buffer, DWORD size, DWORD *got)
{
    struct send_source *source = context;

    if (!ReadFile(source->file, buffer, size, got, NULL)) return FALSE;
    source->job->done += *got;
    if (source->job->progress)
        source->job->progress->vtbl->SetProgress64(source->job->progress, source->job->done, source->job->total);
    return TRUE;
}

static ULONGLONG path_size(const WCHAR *path)
{
    WIN32_FILE_ATTRIBUTE_DATA data;
    ULONGLONG size = 0;

    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return 0;
    if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return (ULONGLONG)data.nFileSizeHigh << 32 | data.nFileSizeLow;
    {
        WCHAR pattern[MAX_PATH];
        WIN32_FIND_DATAW fd;
        HANDLE find;

        if (lstrlenW(path) + 3 >= MAX_PATH) return 0;
        wsprintfW(pattern, L"%s\\*", path);
        if ((find = FindFirstFileW(pattern, &fd)) == INVALID_HANDLE_VALUE) return 0;
        do
        {
            WCHAR child[MAX_PATH];

            if (!lstrcmpW(fd.cFileName, L".") || !lstrcmpW(fd.cFileName, L"..")) continue;
            if (lstrlenW(path) + 1 + lstrlenW(fd.cFileName) >= MAX_PATH) continue;
            wsprintfW(child, L"%s\\%s", path, fd.cFileName);
            size += path_size(child);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return size;
}

/* a file or a folder (with all in it) of the PC into a folder of the device */
static void send_path(struct mtp_device *dev, struct send_job *job, DWORD parent, const WCHAR *path)
{
    const WCHAR *name = PathFindFileNameW(path);
    DWORD attrs = GetFileAttributesW(path), handle;

    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (job->progress)
    {
        if (job->progress->vtbl->HasUserCancelled(job->progress)) return;
        job->progress->vtbl->SetLine(job->progress, 1, name, TRUE, NULL);
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY)
    {
        WCHAR pattern[MAX_PATH];
        WIN32_FIND_DATAW fd;
        HANDLE find;

        if (!mtp_send(dev, job->storage, parent, name, MTP_FORMAT_FOLDER, 0, NULL, NULL, &handle))
        {
            job->failed = TRUE;
            return;
        }
        if (lstrlenW(path) + 3 >= MAX_PATH) return;
        wsprintfW(pattern, L"%s\\*", path);
        if ((find = FindFirstFileW(pattern, &fd)) == INVALID_HANDLE_VALUE) return;
        do
        {
            WCHAR child[MAX_PATH];

            if (!lstrcmpW(fd.cFileName, L".") || !lstrcmpW(fd.cFileName, L"..")) continue;
            if (lstrlenW(path) + 1 + lstrlenW(fd.cFileName) >= MAX_PATH) continue;
            wsprintfW(child, L"%s\\%s", path, fd.cFileName);
            send_path(dev, job, handle, child);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    else
    {
        struct send_source source = {INVALID_HANDLE_VALUE, job};
        LARGE_INTEGER size;

        source.file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (source.file == INVALID_HANDLE_VALUE || !GetFileSizeEx(source.file, &size) ||
            !mtp_send(dev, job->storage, parent, name, MTP_FORMAT_UNDEFINED, size.QuadPart, read_source, &source, NULL))
            job->failed = TRUE;
        if (source.file != INVALID_HANDLE_VALUE) CloseHandle(source.file);
    }
}

static DWORD WINAPI send_thread(void *arg)
{
    struct send_job *job = arg;
    struct mtp_device *dev;
    const WCHAR *path;

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    for (path = job->paths; *path; path += lstrlenW(path) + 1) job->total += path_size(path);
    if (SUCCEEDED(CoCreateInstance(&CLSID_ProgressDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IProgressDialog,
                                   (void **)&job->progress)))
    {
        WCHAR title[64];

        LoadStringW(wpd_instance, IDS_COPYING, title, ARRAY_SIZE(title));
        job->progress->vtbl->SetTitle(job->progress, title);
        job->progress->vtbl->StartProgressDialog(job->progress, NULL, NULL, PROGDLG_AUTOTIME, NULL);
    }
    if ((dev = mtp_open(job->device)))
    {
        /* one file at a time to the end: a transfer cut short would leave
         * the device waiting for the rest; Cancel stops between files */
        for (path = job->paths; *path; path += lstrlenW(path) + 1) send_path(dev, job, job->handle, path);
        mtp_release(dev);
    }
    else job->failed = TRUE;
    if (job->progress)
    {
        job->progress->vtbl->StopProgressDialog(job->progress);
        job->progress->vtbl->Release(job->progress);
    }
    SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST, job->folder_pidl, NULL);
    if (job->failed)
    {
        WCHAR text[256];

        LoadStringW(wpd_instance, IDS_SEND_FAILED, text, ARRAY_SIZE(text));
        MessageBoxW(NULL, text, NULL, MB_ICONERROR);
    }
    ILFree(job->folder_pidl);
    free(job->paths);
    free(job);
    CoUninitialize();
    InterlockedDecrement(&wpd_locks);
    return 0;
}

/* starts copying what the data object's CF_HDROP names */
HRESULT send_dataobject(const WCHAR *device, DWORD storage, DWORD handle, LPCITEMIDLIST folder_pidl, IDataObject *data)
{
    FORMATETC format = {CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    struct send_job *job;
    STGMEDIUM medium;
    UINT count, len = 0, pos = 0;
    HANDLE thread;
    HRESULT hr;

    if (FAILED(hr = IDataObject_GetData(data, &format, &medium))) return hr;
    count = DragQueryFileW(medium.hGlobal, ~0u, NULL, 0);
    for (UINT i = 0; i < count; i++) len += DragQueryFileW(medium.hGlobal, i, NULL, 0) + 1;
    if (!count || !(job = calloc(1, sizeof(*job))) || !(job->paths = calloc(len + 1, sizeof(WCHAR))))
    {
        if (count) free(job);
        ReleaseStgMedium(&medium);
        return count ? E_OUTOFMEMORY : S_FALSE;
    }
    for (UINT i = 0; i < count; i++)
        pos += DragQueryFileW(medium.hGlobal, i, job->paths + pos, len - pos + 1) + 1;
    ReleaseStgMedium(&medium);
    lstrcpynW(job->device, device, MAX_PATH);
    job->storage = storage;
    job->handle = handle;
    job->folder_pidl = ILClone(folder_pidl);
    InterlockedIncrement(&wpd_locks);
    if (!(thread = CreateThread(NULL, 0, send_thread, job, 0, NULL)))
    {
        InterlockedDecrement(&wpd_locks);
        ILFree(job->folder_pidl);
        free(job->paths);
        free(job);
        return E_FAIL;
    }
    CloseHandle(thread);
    return S_OK;
}

static BOOL has_files(IDataObject *data)
{
    FORMATETC format = {CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};

    return SUCCEEDED(IDataObject_QueryGetData(data, &format));
}

static HRESULT WINAPI droptarget_QueryInterface(IDropTarget *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDropTarget))
    {
        *out = iface;
        IDropTarget_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI droptarget_AddRef(IDropTarget *iface)
{
    return InterlockedIncrement(&impl_from_IDropTarget(iface)->refs);
}

static ULONG WINAPI droptarget_Release(IDropTarget *iface)
{
    struct droptarget *target = impl_from_IDropTarget(iface);
    ULONG refs = InterlockedDecrement(&target->refs);

    if (!refs)
    {
        ILFree(target->folder_pidl);
        free(target);
        InterlockedDecrement(&wpd_locks);
    }
    return refs;
}

static HRESULT WINAPI droptarget_DragEnter(IDropTarget *iface, IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    struct droptarget *target = impl_from_IDropTarget(iface);

    target->accept = has_files(data);
    *effect = target->accept ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

static HRESULT WINAPI droptarget_DragOver(IDropTarget *iface, DWORD keys, POINTL pt, DWORD *effect)
{
    struct droptarget *target = impl_from_IDropTarget(iface);

    *effect = target->accept ? *effect & DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

static HRESULT WINAPI droptarget_DragLeave(IDropTarget *iface)
{
    impl_from_IDropTarget(iface)->accept = FALSE;
    return S_OK;
}

static HRESULT WINAPI droptarget_Drop(IDropTarget *iface, IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
    struct droptarget *target = impl_from_IDropTarget(iface);

    if (!has_files(data) || !(*effect & DROPEFFECT_COPY))
    {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    *effect = DROPEFFECT_COPY;
    return send_dataobject(target->device, target->storage, target->handle, target->folder_pidl, data);
}

static const IDropTargetVtbl droptarget_vtbl =
{
    droptarget_QueryInterface,
    droptarget_AddRef,
    droptarget_Release,
    droptarget_DragEnter,
    droptarget_DragOver,
    droptarget_DragLeave,
    droptarget_Drop,
};

HRESULT droptarget_create(const WCHAR *device, DWORD storage, DWORD handle, LPCITEMIDLIST folder_pidl,
                          REFIID riid, void **out)
{
    struct droptarget *target;
    HRESULT hr;

    if (!(target = calloc(1, sizeof(*target)))) return E_OUTOFMEMORY;
    target->IDropTarget_iface.lpVtbl = &droptarget_vtbl;
    target->refs = 1;
    lstrcpynW(target->device, device, MAX_PATH);
    target->storage = storage;
    target->handle = handle;
    target->folder_pidl = ILClone(folder_pidl);
    InterlockedIncrement(&wpd_locks);
    hr = IDropTarget_QueryInterface(&target->IDropTarget_iface, riid, out);
    IDropTarget_Release(&target->IDropTarget_iface);
    return hr;
}

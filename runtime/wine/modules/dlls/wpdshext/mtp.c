/*
 * MTP (and PTP) over WinUSB
 *
 * One session a device, shared by the whole process and kept a while after
 * its last user lets it go (opening a session costs a round trip or two).
 * Each transaction holds the device's lock: a command container, a data
 * phase in either direction, a response.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <setupapi.h>
#include <winusb.h>

#include "mtp.h"

#define BOUNCE_SIZE (1024 * 1024 + 4096) /* a whole number of packets, high and full speed */
#define CHUNK       (1024 * 1024)        /* the most one partial read asks for */
#define IDLE_MS     15000                /* a device nobody uses closes after this */

enum
{
    OP_GET_DEVICE_INFO      = 0x1001,
    OP_OPEN_SESSION         = 0x1002,
    OP_CLOSE_SESSION        = 0x1003,
    OP_GET_STORAGE_IDS      = 0x1004,
    OP_GET_STORAGE_INFO     = 0x1005,
    OP_GET_OBJECT_HANDLES   = 0x1007,
    OP_GET_OBJECT_INFO      = 0x1008,
    OP_DELETE_OBJECT        = 0x100b,
    OP_SEND_OBJECT_INFO     = 0x100c,
    OP_SEND_OBJECT          = 0x100d,
    OP_GET_PARTIAL_OBJECT   = 0x101b,
    OP_SET_OBJECT_PROP      = 0x9804,
    OP_GET_OBJECT_PROP_LIST = 0x9805,
    OP_GET_PARTIAL_OBJECT64 = 0x95c1, /* Android's extension */
};

#define RC_SESSION_ALREADY_OPEN 0x201e
#define PROP_OBJECT_FILE_NAME   0xdc07

struct mtp_device
{
    struct mtp_device *next;
    LONG refs;                 /* users; the list's own reference is not counted */
    CRITICAL_SECTION cs;
    struct mtp_device_desc desc;
    HANDLE file;
    WINUSB_INTERFACE_HANDLE usb;
    UCHAR pipe_in, pipe_out;
    USHORT packet;
    DWORD tid;
    BOOL broken;               /* a transfer failed: open again before the next use */
    BOOL partial64, partial32, proplist;
    DWORD released;            /* tick of the last release, for the idle close */
    BYTE *bounce;
};

static SRWLOCK list_lock = SRWLOCK_INIT;
static struct mtp_device *devices;
static HANDLE idle_timer;

static WORD get16(const BYTE *p) { return p[0] | p[1] << 8; }
static DWORD get32(const BYTE *p) { return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24; }
static ULONGLONG get64(const BYTE *p) { return get32(p) | (ULONGLONG)get32(p + 4) << 32; }
static void put16(BYTE *p, WORD v) { p[0] = v; p[1] = v >> 8; }
static void put32(BYTE *p, DWORD v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* a PTP string: a count of UTF-16 units with the terminator, then the units */
static const BYTE *get_string(const BYTE *p, const BYTE *end, WCHAR *out, UINT size)
{
    UINT n, i;

    out[0] = 0;
    if (p >= end) return end;
    n = *p++;
    if (p + 2 * n > end) return end;
    for (i = 0; i < n && i + 1 < size; i++) out[i] = get16(p + 2 * i);
    out[min(i, size - 1)] = 0;
    if (i && !out[i - 1]) out[i - 1] = 0;
    return p + 2 * n;
}

static BYTE *put_string(BYTE *p, const WCHAR *str)
{
    UINT n = str ? lstrlenW(str) : 0, i;

    if (n > 254) n = 254;
    if (!n)
    {
        *p++ = 0;
        return p;
    }
    *p++ = n + 1;
    for (i = 0; i < n; i++, p += 2) put16(p, str[i]);
    put16(p, 0);
    return p + 2;
}

/* "YYYYMMDDThhmmss" in the device's local time */
static void parse_date(const WCHAR *str, FILETIME *ft)
{
    SYSTEMTIME st = {0};
    FILETIME local;

    memset(ft, 0, sizeof(*ft));
    if (lstrlenW(str) < 15 || str[8] != 'T') return;
    st.wYear = (str[0] - '0') * 1000 + (str[1] - '0') * 100 + (str[2] - '0') * 10 + (str[3] - '0');
    st.wMonth = (str[4] - '0') * 10 + (str[5] - '0');
    st.wDay = (str[6] - '0') * 10 + (str[7] - '0');
    st.wHour = (str[9] - '0') * 10 + (str[10] - '0');
    st.wMinute = (str[11] - '0') * 10 + (str[12] - '0');
    st.wSecond = (str[13] - '0') * 10 + (str[14] - '0');
    if (SystemTimeToFileTime(&st, &local)) LocalFileTimeToFileTime(&local, ft);
}

static void reset_pipes(struct mtp_device *dev)
{
    WinUsb_AbortPipe(dev->usb, dev->pipe_in);
    WinUsb_AbortPipe(dev->usb, dev->pipe_out);
    WinUsb_ResetPipe(dev->usb, dev->pipe_in);
    WinUsb_ResetPipe(dev->usb, dev->pipe_out);
    dev->broken = TRUE;
}

static BOOL usb_write(struct mtp_device *dev, const void *data, DWORD len)
{
    ULONG done = 0;

    if (WinUsb_WritePipe(dev->usb, dev->pipe_out, (BYTE *)data, len, &done, NULL) && done == len) return TRUE;
    reset_pipes(dev);
    return FALSE;
}

/* reads one transfer of at most size; zero-length packets (the end of a data
 * phase of whole packets) are skipped */
static BOOL usb_read(struct mtp_device *dev, BYTE *buffer, DWORD size, DWORD *got)
{
    for (int tries = 0; tries < 4; tries++)
    {
        ULONG done = 0;

        if (!WinUsb_ReadPipe(dev->usb, dev->pipe_in, buffer, size, &done, NULL))
        {
            reset_pipes(dev);
            return FALSE;
        }
        if (done)
        {
            *got = done;
            return TRUE;
        }
    }
    reset_pipes(dev);
    return FALSE;
}

struct data_out
{
    const BYTE *data;          /* all of it at once, or */
    ULONGLONG size;
    mtp_source source;         /* piece by piece */
    void *context;
};

/* One transaction. Data coming in is returned in *in (malloc'd, without its
 * header) and *in_len; data going out comes from out. Returns the response
 * code, 0 when the transfer itself failed. */
static WORD transact(struct mtp_device *dev, WORD code, const DWORD *params, UINT nparams,
                     const struct data_out *out, BYTE **in, DWORD *in_len, DWORD *resp)
{
    BYTE cmd[32], *payload = NULL;
    DWORD len = 12 + 4 * nparams, got, total = 0, have = 0, tid = ++dev->tid;
    UINT i;

    if (in) *in = NULL;
    if (in_len) *in_len = 0;
    put32(cmd, len);
    put16(cmd + 4, 1);
    put16(cmd + 6, code);
    put32(cmd + 8, tid);
    for (i = 0; i < nparams; i++) put32(cmd + 12 + 4 * i, params[i]);
    if (!usb_write(dev, cmd, len)) return 0;

    if (out)
    {
        ULONGLONG left = out->size, whole = 12 + out->size;
        BYTE *buf = dev->bounce;
        DWORD n;

        put32(buf, whole > 0xffffffff ? 0xffffffff : (DWORD)whole);
        put16(buf + 4, 2);
        put16(buf + 6, code);
        put32(buf + 8, tid);
        n = 12;
        /* the header and the first piece in one transfer, as devices expect */
        do
        {
            DWORD want = (DWORD)min(left, (ULONGLONG)(CHUNK - n)), piece = 0;

            if (want)
            {
                if (out->data)
                {
                    memcpy(buf + n, out->data + (out->size - left), want);
                    piece = want;
                }
                else if (!out->source(out->context, buf + n, want, &piece) || piece != want)
                {
                    /* the source failed: the device still waits for the rest, so
                     * the pipes are reset and the session opened again */
                    reset_pipes(dev);
                    return 0;
                }
            }
            if (!usb_write(dev, buf, n + piece)) return 0;
            left -= piece;
            n = 0;
        } while (left);
        if (!(whole % dev->packet) && !usb_write(dev, buf, 0)) return 0;
    }

    for (;;)
    {
        if (!usb_read(dev, dev->bounce, BOUNCE_SIZE, &got)) goto failed;
        if (got < 12) goto failed;
        if (get16(dev->bounce + 4) == 3) break; /* the response */
        if (get16(dev->bounce + 4) != 2 || payload) goto failed;
        total = get32(dev->bounce);
        if (total < 12 || total == 0xffffffff) goto failed;
        if (!(payload = malloc(total - 12 + 1))) goto failed;
        have = min(got, total) - 12;
        memcpy(payload, dev->bounce + 12, have);
        while (have < total - 12)
        {
            if (!usb_read(dev, dev->bounce, BOUNCE_SIZE, &got)) goto failed;
            memcpy(payload + have, dev->bounce, min(got, total - 12 - have));
            have += min(got, total - 12 - have);
        }
    }
    if (resp)
        for (i = 0; i < 5; i++) resp[i] = 12 + 4 * i + 4 <= got ? get32(dev->bounce + 12 + 4 * i) : 0;
    if (in) *in = payload;
    else free(payload);
    if (in_len) *in_len = have;
    return get16(dev->bounce + 6);

failed:
    free(payload);
    reset_pipes(dev);
    return 0;
}

static void close_device(struct mtp_device *dev)
{
    if (dev->usb)
    {
        if (!dev->broken) transact(dev, OP_CLOSE_SESSION, NULL, 0, NULL, NULL, NULL, NULL);
        WinUsb_Free(dev->usb);
        dev->usb = NULL;
    }
    if (dev->file != INVALID_HANDLE_VALUE) CloseHandle(dev->file);
    dev->file = INVALID_HANDLE_VALUE;
}

static void parse_device_info(struct mtp_device *dev, const BYTE *p, const BYTE *end)
{
    WCHAR skip[256];
    UINT arr;

    p += 8;                                      /* standard version, vendor extension id and version */
    p = get_string(p, end, skip, ARRAY_SIZE(skip));
    p += 2;                                      /* functional mode */
    if (p + 4 > end) return;
    for (arr = get32(p), p += 4; arr-- && p + 2 <= end; p += 2) /* operations */
    {
        if (get16(p) == OP_GET_PARTIAL_OBJECT64) dev->partial64 = TRUE;
        if (get16(p) == OP_GET_PARTIAL_OBJECT) dev->partial32 = TRUE;
        if (get16(p) == OP_GET_OBJECT_PROP_LIST) dev->proplist = TRUE;
    }
    for (int i = 0; i < 4 && p + 4 <= end; i++) p += 4 + 2 * get32(p); /* events, properties, formats */
    p = get_string(p, end, dev->desc.manufacturer, ARRAY_SIZE(dev->desc.manufacturer));
    p = get_string(p, end, dev->desc.model, ARRAY_SIZE(dev->desc.model));
    p = get_string(p, end, skip, ARRAY_SIZE(skip));
    get_string(p, end, dev->desc.serial, ARRAY_SIZE(dev->desc.serial));
}

/* what a transfer left behind (a reader that went away in the middle of a
 * data phase): read and dropped */
static void drain(struct mtp_device *dev)
{
    ULONG timeout = 100, done, normal = 20000;

    WinUsb_SetPipePolicy(dev->usb, dev->pipe_in, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
    for (int i = 0; i < 4096; i++)
        if (!WinUsb_ReadPipe(dev->usb, dev->pipe_in, dev->bounce, BOUNCE_SIZE, &done, NULL)) break;
    WinUsb_SetPipePolicy(dev->usb, dev->pipe_in, PIPE_TRANSFER_TIMEOUT, sizeof(normal), &normal);
}

/* the class request Device Reset of PTP over USB: the device drops whatever
 * transaction it was in, and its session */
static void device_reset(struct mtp_device *dev, UCHAR number)
{
    WINUSB_SETUP_PACKET setup = {0x21, 0x66, 0, number, 0};
    ULONG done;

    WinUsb_ControlTransfer(dev->usb, setup, NULL, 0, &done, NULL);
    WinUsb_ResetPipe(dev->usb, dev->pipe_in);
    WinUsb_ResetPipe(dev->usb, dev->pipe_out);
    drain(dev);
}

static BOOL open_device(struct mtp_device *dev)
{
    USB_INTERFACE_DESCRIPTOR iface = {0};
    ULONG timeout = 20000;
    DWORD param = 1;
    BYTE *info;
    DWORD len;
    WORD rc;

    close_device(dev);
    dev->broken = FALSE;
    dev->pipe_in = dev->pipe_out = 0;
    dev->file = CreateFileW(dev->desc.path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (dev->file == INVALID_HANDLE_VALUE) return FALSE;
    if (!WinUsb_Initialize(dev->file, &dev->usb))
    {
        dev->usb = NULL;
        close_device(dev);
        return FALSE;
    }
    if (WinUsb_QueryInterfaceSettings(dev->usb, 0, &iface))
    {
        for (UCHAR i = 0; i < iface.bNumEndpoints; i++)
        {
            WINUSB_PIPE_INFORMATION pipe;

            if (!WinUsb_QueryPipe(dev->usb, 0, i, &pipe) || pipe.PipeType != UsbdPipeTypeBulk) continue;
            if (pipe.PipeId & 0x80)
            {
                dev->pipe_in = pipe.PipeId;
                dev->packet = pipe.MaximumPacketSize ? pipe.MaximumPacketSize : 512;
            }
            else dev->pipe_out = pipe.PipeId;
        }
    }
    if (!dev->pipe_in || !dev->pipe_out)
    {
        close_device(dev);
        return FALSE;
    }
    WinUsb_SetPipePolicy(dev->usb, dev->pipe_in, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
    WinUsb_SetPipePolicy(dev->usb, dev->pipe_out, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);

    dev->tid = 0;
    drain(dev);
    rc = transact(dev, OP_OPEN_SESSION, &param, 1, NULL, NULL, NULL, NULL);
    if (rc != MTP_OK && rc != RC_SESSION_ALREADY_OPEN)
    {
        /* the device is stuck in a transaction of someone gone */
        device_reset(dev, iface.bInterfaceNumber);
        dev->broken = FALSE;
        dev->tid = 0;
        rc = transact(dev, OP_OPEN_SESSION, &param, 1, NULL, NULL, NULL, NULL);
    }
    if (rc != MTP_OK && rc != RC_SESSION_ALREADY_OPEN)
    {
        dev->broken = TRUE;
        close_device(dev);
        return FALSE;
    }
    if (transact(dev, OP_GET_DEVICE_INFO, NULL, 0, NULL, &info, &len, NULL) == MTP_OK && info)
    {
        parse_device_info(dev, info, info + len);
        free(info);
    }
    dev->broken = FALSE;
    return TRUE;
}

/* closes the devices nobody has used for a while */
static void CALLBACK idle_check(void *context, BOOLEAN fired)
{
    struct mtp_device *dev;

    AcquireSRWLockExclusive(&list_lock);
    for (dev = devices; dev; dev = dev->next)
    {
        if (dev->refs || dev->usb == NULL || GetTickCount() - dev->released < IDLE_MS) continue;
        /* one in a transfer is in use after all */
        if (!TryEnterCriticalSection(&dev->cs)) continue;
        close_device(dev);
        LeaveCriticalSection(&dev->cs);
    }
    ReleaseSRWLockExclusive(&list_lock);
}

struct mtp_device *mtp_open(const WCHAR *path)
{
    struct mtp_device *dev;

    AcquireSRWLockExclusive(&list_lock);
    for (dev = devices; dev; dev = dev->next)
        if (!lstrcmpiW(dev->desc.path, path)) break;
    if (!dev && (dev = calloc(1, sizeof(*dev))))
    {
        if (!(dev->bounce = VirtualAlloc(NULL, BOUNCE_SIZE, MEM_COMMIT, PAGE_READWRITE)))
        {
            free(dev);
            ReleaseSRWLockExclusive(&list_lock);
            return NULL;
        }
        InitializeCriticalSection(&dev->cs);
        lstrcpynW(dev->desc.path, path, ARRAY_SIZE(dev->desc.path));
        dev->file = INVALID_HANDLE_VALUE;
        dev->next = devices;
        devices = dev;
    }
    if (dev) dev->refs++;
    if (!idle_timer) CreateTimerQueueTimer(&idle_timer, NULL, idle_check, NULL, IDLE_MS, IDLE_MS, WT_EXECUTEDEFAULT);
    ReleaseSRWLockExclusive(&list_lock);
    if (!dev) return NULL;

    EnterCriticalSection(&dev->cs);
    if ((!dev->usb || dev->broken) && !open_device(dev))
    {
        LeaveCriticalSection(&dev->cs);
        mtp_release(dev);
        return NULL;
    }
    LeaveCriticalSection(&dev->cs);
    return dev;
}

void mtp_release(struct mtp_device *dev)
{
    if (!dev) return;
    AcquireSRWLockExclusive(&list_lock);
    dev->refs--;
    dev->released = GetTickCount();
    ReleaseSRWLockExclusive(&list_lock);
}

const struct mtp_device_desc *mtp_desc(struct mtp_device *dev)
{
    return &dev->desc;
}

/* a transaction with the device's lock, opening it again once if it broke */
static WORD call(struct mtp_device *dev, WORD code, const DWORD *params, UINT nparams,
                 const struct data_out *out, BYTE **in, DWORD *in_len, DWORD *resp)
{
    WORD rc = 0;

    EnterCriticalSection(&dev->cs);
    if ((dev->usb && !dev->broken) || open_device(dev))
        rc = transact(dev, code, params, nparams, out, in, in_len, resp);
    /* a failed transfer: the device again, the request again (not for data
     * going out, whose source cannot go back) */
    if (!rc && !out && open_device(dev))
        rc = transact(dev, code, params, nparams, out, in, in_len, resp);
    LeaveCriticalSection(&dev->cs);
    return rc;
}

struct mtp_device_desc *mtp_enum_devices(UINT *count)
{
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_ARCTIC_MTP, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA iface = {sizeof(iface)};
    struct mtp_device_desc *list = NULL;
    UINT n = 0;

    *count = 0;
    if (set == INVALID_HANDLE_VALUE) return NULL;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &GUID_DEVINTERFACE_ARCTIC_MTP, i, &iface); i++)
    {
        BYTE detail_buf[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + MAX_PATH * sizeof(WCHAR)];
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = (void *)detail_buf;
        struct mtp_device_desc *grown;
        struct mtp_device *dev;

        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, sizeof(detail_buf), NULL, NULL)) continue;
        if (!(dev = mtp_open(detail->DevicePath))) continue;
        if ((grown = realloc(list, (n + 1) * sizeof(*list))))
        {
            list = grown;
            list[n++] = dev->desc;
        }
        mtp_release(dev);
    }
    SetupDiDestroyDeviceInfoList(set);
    *count = n;
    return list;
}

static void parse_storage_info(DWORD id, const BYTE *p, const BYTE *end, struct mtp_storage *info)
{
    memset(info, 0, sizeof(*info));
    info->id = id;
    if (p + 26 > end) return;
    info->type = get16(p);
    info->access = get16(p + 4);
    info->capacity = get64(p + 6);
    info->free = get64(p + 14);
    p = get_string(p + 26, end, info->description, ARRAY_SIZE(info->description));
    get_string(p, end, info->label, ARRAY_SIZE(info->label));
}

BOOL mtp_storage_info(struct mtp_device *dev, DWORD storage, struct mtp_storage *info)
{
    BYTE *data;
    DWORD len;

    if (call(dev, OP_GET_STORAGE_INFO, &storage, 1, NULL, &data, &len, NULL) != MTP_OK || !data)
        return FALSE;
    parse_storage_info(storage, data, data + len, info);
    free(data);
    return TRUE;
}

struct mtp_storage *mtp_storages(struct mtp_device *dev, UINT *count)
{
    struct mtp_storage *list = NULL;
    BYTE *data;
    DWORD len, n = 0;

    *count = 0;
    if (call(dev, OP_GET_STORAGE_IDS, NULL, 0, NULL, &data, &len, NULL) != MTP_OK || !data) return NULL;
    if (len >= 4) n = min(get32(data), (len - 4) / 4);
    if (n && (list = calloc(n, sizeof(*list))))
    {
        UINT k = 0;

        for (DWORD i = 0; i < n; i++)
        {
            DWORD id = get32(data + 4 + 4 * i);

            /* a storage whose medium is gone (an empty card slot) has no info */
            if ((id & 0xffff) && mtp_storage_info(dev, id, &list[k])) k++;
        }
        *count = k;
    }
    free(data);
    return list;
}

static void parse_object_info(DWORD handle, const BYTE *p, const BYTE *end, struct mtp_object *info)
{
    WCHAR date[32];

    memset(info, 0, sizeof(*info));
    info->handle = handle;
    if (p + 53 > end) return;
    info->storage = get32(p);
    info->format = get16(p + 4);
    info->size = get32(p + 8);  /* 0xffffffff past 4 GB: read again below */
    info->parent = get32(p + 38);
    if (!info->parent) info->parent = MTP_ROOT;
    p = get_string(p + 52, end, info->name, ARRAY_SIZE(info->name));
    p = get_string(p, end, date, ARRAY_SIZE(date)); /* capture date */
    get_string(p, end, date, ARRAY_SIZE(date));     /* modification date */
    parse_date(date, &info->modified);
}

BOOL mtp_object_info(struct mtp_device *dev, DWORD handle, struct mtp_object *info)
{
    BYTE *data;
    DWORD len;

    if (call(dev, OP_GET_OBJECT_INFO, &handle, 1, NULL, &data, &len, NULL) != MTP_OK || !data) return FALSE;
    parse_object_info(handle, data, data + len, info);
    free(data);
    if (info->size == 0xffffffff)
    {
        /* Object Size, a 64-bit property */
        DWORD params[2] = {handle, 0xdc04};

        if (call(dev, 0x9803, params, 2, NULL, &data, &len, NULL) == MTP_OK && data && len >= 8)
            info->size = get64(data);
        free(data);
    }
    return TRUE;
}

/* the size of a property value of a type, 0 for a string, -1 unknown */
static int value_size(WORD type)
{
    switch (type & 0xfff)
    {
    case 0x1: case 0x2: return 1;
    case 0x3: case 0x4: return 2;
    case 0x5: case 0x6: return 4;
    case 0x7: case 0x8: return 8;
    case 0x9: case 0xa: return 16;
    }
    return -1;
}

/* the elements of an ObjectPropList dataset into list (at most n, *k filled) */
static void parse_prop_list(const BYTE *p, const BYTE *end, DWORD storage, DWORD parent,
                            struct mtp_object *list, UINT n, UINT *k)
{
    struct mtp_object *obj = NULL;
    DWORD elements, i;

    if (p + 4 > end) return;
    elements = get32(p);
    p += 4;
    for (i = 0; i < elements && p + 8 <= end; i++)
    {
        DWORD handle = get32(p);
        WORD prop = get16(p + 4), type = get16(p + 6);
        WCHAR str[MAX_PATH];
        int size;

        p += 8;
        /* an object's properties come one after another: find its place, or
         * give it the next one */
        if (!obj || obj->handle != handle)
        {
            UINT j;

            obj = NULL;
            for (j = *k; j-- > 0;)
                if (list[j].handle == handle)
                {
                    obj = &list[j];
                    break;
                }
            if (!obj && *k < n)
            {
                obj = &list[(*k)++];
                obj->handle = handle;
                obj->parent = parent;
                obj->storage = storage;
            }
        }
        if (type == 0xffff) /* a string */
        {
            p = get_string(p, end, str, ARRAY_SIZE(str));
            if (!obj) continue;
            if (prop == PROP_OBJECT_FILE_NAME) lstrcpyW(obj->name, str);
            else if (prop == 0xdc09) parse_date(str, &obj->modified);
            continue;
        }
        if ((size = value_size(type)) < 0) return;
        if (type & 0x4000) /* an array: a count, then the elements */
        {
            if (p + 4 > end) return;
            p += 4 + size * get32(p);
            continue;
        }
        if (p + size > end) return;
        if (obj)
        {
            switch (prop)
            {
            case 0xdc01: obj->storage = get32(p); break;
            case 0xdc02: obj->format = get16(p); break;
            case 0xdc04: obj->size = size == 8 ? get64(p) : get32(p); break;
            }
        }
        p += size;
    }
}

/* The objects of a folder by GetObjectPropList, depth 1: a folder of
 * thousands of photos is a request or four instead of one each. Every
 * property at once when the device gives them so, else the four that are
 * needed one by one (Android refuses all of them for a big folder). NULL
 * when the answers do not hold all of handles. */
static struct mtp_object *list_by_props(struct mtp_device *dev, DWORD storage, DWORD parent,
                                        const BYTE *handles, DWORD n, UINT *count)
{
    static const DWORD props[] = {PROP_OBJECT_FILE_NAME, 0xdc02 /* format */, 0xdc04 /* size */,
                                  0xdc09 /* date modified */};
    DWORD params[5] = {parent == MTP_ROOT ? 0 : parent, 0, 0xffffffff, 0, 1}, len, i;
    struct mtp_object *list;
    BYTE *data;
    UINT k = 0;
    WORD rc;

    if (!(list = calloc(n, sizeof(*list)))) return NULL;
    rc = call(dev, OP_GET_OBJECT_PROP_LIST, params, 5, NULL, &data, &len, NULL);
    if (rc == MTP_OK && data) parse_prop_list(data, data + len, storage, parent, list, n, &k);
    free(data);
    if (rc != MTP_OK)
    {
        for (i = 0; i < ARRAY_SIZE(props); i++)
        {
            params[2] = props[i];
            if (call(dev, OP_GET_OBJECT_PROP_LIST, params, 5, NULL, &data, &len, NULL) != MTP_OK || !data)
            {
                free(data);
                free(list);
                return NULL;
            }
            parse_prop_list(data, data + len, storage, parent, list, n, &k);
            free(data);
        }
    }
    /* each of the folder's handles must have come, with a name */
    for (i = 0; i < n; i++)
    {
        DWORD handle = get32(handles + 4 * i);
        UINT j;

        for (j = 0; j < k; j++) if (list[j].handle == handle && list[j].name[0]) break;
        if (j == k)
        {
            free(list);
            return NULL;
        }
    }
    *count = k;
    return list;
}

struct mtp_object *mtp_list(struct mtp_device *dev, DWORD storage, DWORD parent, UINT *count)
{
    DWORD params[3] = {storage, 0, parent}, len, n = 0;
    struct mtp_object *list = NULL;
    BYTE *data;

    *count = 0;
    if (call(dev, OP_GET_OBJECT_HANDLES, params, 3, NULL, &data, &len, NULL) != MTP_OK || !data) return NULL;
    if (len >= 4) n = min(get32(data), (len - 4) / 4);
    if (n && dev->proplist && (list = list_by_props(dev, storage, parent, data + 4, n, count)))
    {
        free(data);
        return list;
    }
    if (n && (list = calloc(n, sizeof(*list))))
    {
        UINT k = 0;

        for (DWORD i = 0; i < n; i++)
            if (mtp_object_info(dev, get32(data + 4 + 4 * i), &list[k])) k++;
        *count = k;
    }
    free(data);
    return list;
}

BOOL mtp_read(struct mtp_device *dev, DWORD handle, ULONGLONG offset, void *buffer, DWORD size, DWORD *read)
{
    BYTE *out = buffer;

    *read = 0;
    while (size)
    {
        DWORD want = min(size, CHUNK), len = 0, params[4];
        BYTE *data;
        WORD rc;

        if (dev->partial64)
        {
            params[0] = handle;
            params[1] = (DWORD)offset;
            params[2] = (DWORD)(offset >> 32);
            params[3] = want;
            rc = call(dev, OP_GET_PARTIAL_OBJECT64, params, 4, NULL, &data, &len, NULL);
        }
        else if (dev->partial32 && offset + want <= 0xffffffff)
        {
            params[0] = handle;
            params[1] = (DWORD)offset;
            params[2] = want;
            rc = call(dev, OP_GET_PARTIAL_OBJECT, params, 3, NULL, &data, &len, NULL);
        }
        else return FALSE;
        if (rc != MTP_OK)
        {
            free(data);
            return *read != 0;
        }
        len = min(len, want);
        memcpy(out, data, len);
        free(data);
        out += len;
        *read += len;
        offset += len;
        size -= len;
        if (len < want) break; /* the end of the object */
    }
    return TRUE;
}

BOOL mtp_send(struct mtp_device *dev, DWORD storage, DWORD parent, const WCHAR *name, WORD format,
              ULONGLONG size, mtp_source source, void *context, DWORD *handle)
{
    BYTE info[64 + 2 * 256], *p = info;
    DWORD params[2] = {storage, parent}, resp[5];
    struct data_out out = {info};
    WORD rc;

    memset(info, 0, 52);
    put32(p, storage);
    put16(p + 4, format);
    put32(p + 8, size > 0xffffffff ? 0xffffffff : (DWORD)size);
    put32(p + 38, parent == MTP_ROOT ? 0 : parent);
    if (format == MTP_FORMAT_FOLDER) put16(p + 42, 1); /* a generic folder */
    p = put_string(p + 52, name);
    p = put_string(p, NULL); /* capture date */
    p = put_string(p, NULL); /* modification date */
    p = put_string(p, NULL); /* keywords */
    out.size = p - info;

    rc = call(dev, OP_SEND_OBJECT_INFO, params, 2, &out, NULL, NULL, resp);
    if (rc != MTP_OK) return FALSE;
    if (handle) *handle = resp[2];
    if (format == MTP_FORMAT_FOLDER) return TRUE;

    out.data = NULL;
    out.size = size;
    out.source = source;
    out.context = context;
    return call(dev, OP_SEND_OBJECT, NULL, 0, &out, NULL, NULL, NULL) == MTP_OK;
}

BOOL mtp_delete(struct mtp_device *dev, DWORD handle)
{
    DWORD params[2] = {handle, 0};

    return call(dev, OP_DELETE_OBJECT, params, 2, NULL, NULL, NULL, NULL) == MTP_OK;
}

BOOL mtp_rename(struct mtp_device *dev, DWORD handle, const WCHAR *name)
{
    DWORD params[2] = {handle, PROP_OBJECT_FILE_NAME};
    BYTE value[2 + 2 * 256];
    struct data_out out = {value};

    out.size = put_string(value, name) - value;
    return call(dev, OP_SET_OBJECT_PROP, params, 2, &out, NULL, NULL, NULL) == MTP_OK;
}

/*
 * MTP (and PTP) over WinUSB
 *
 * Phones and cameras until a WPD driver: winusb.inf puts winusb.sys on their
 * MTP interface under Arctic's own interface GUID, and this talks the
 * protocol over the bulk pipes (MTP 1.1, USB transport: PTP containers).
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WPDSHEXT_MTP_H
#define __WPDSHEXT_MTP_H

#include <windows.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

/* winusb.inf: the interface winusb.sys gives an MTP interface */
DEFINE_GUID(GUID_DEVINTERFACE_ARCTIC_MTP, 0xaa352c4f, 0x82a7, 0x448d, 0x8e, 0xf7, 0xb1, 0x82, 0x9b, 0x67, 0x30, 0x64);

#define MTP_ROOT              0xffffffff /* the parent of a storage's top objects */
#define MTP_FORMAT_FOLDER     0x3001     /* Association */
#define MTP_FORMAT_UNDEFINED  0x3000

#define MTP_OK                0x2001

struct mtp_device;

struct mtp_device_desc
{
    WCHAR path[MAX_PATH];      /* the device interface */
    WCHAR manufacturer[64];
    WCHAR model[64];
    WCHAR serial[128];
};

struct mtp_storage
{
    DWORD id;
    WORD type;                 /* 3 fixed RAM, 4 removable RAM */
    WORD access;               /* 0 read-write, 1 read-only, 2 read-only with delete */
    ULONGLONG capacity, free;
    WCHAR description[128];
    WCHAR label[128];
};

struct mtp_object
{
    DWORD handle;
    DWORD storage;
    DWORD parent;              /* MTP_ROOT at the top of its storage */
    WORD format;
    ULONGLONG size;
    FILETIME modified;
    WCHAR name[MAX_PATH];
};

/* every MTP device now present; *count of them, the array freed with free() */
struct mtp_device_desc *mtp_enum_devices(UINT *count);

/* a device by its interface path, opened (a session) once and shared; NULL when gone */
struct mtp_device *mtp_open(const WCHAR *path);
void mtp_release(struct mtp_device *dev);
const struct mtp_device_desc *mtp_desc(struct mtp_device *dev);

/* storages: an array of *count, freed with free() */
struct mtp_storage *mtp_storages(struct mtp_device *dev, UINT *count);
BOOL mtp_storage_info(struct mtp_device *dev, DWORD storage, struct mtp_storage *info);

/* the objects in a folder (parent MTP_ROOT for the top): an array of *count, freed with free() */
struct mtp_object *mtp_list(struct mtp_device *dev, DWORD storage, DWORD parent, UINT *count);
BOOL mtp_object_info(struct mtp_device *dev, DWORD handle, struct mtp_object *info);

/* a piece of an object's content; *read gets what came */
BOOL mtp_read(struct mtp_device *dev, DWORD handle, ULONGLONG offset, void *buffer, DWORD size, DWORD *read);

/* a new object in a folder: its content is given by the callback, piece by piece */
typedef BOOL (*mtp_source)(void *context, void *buffer, DWORD size, DWORD *got);
BOOL mtp_send(struct mtp_device *dev, DWORD storage, DWORD parent, const WCHAR *name, WORD format,
              ULONGLONG size, mtp_source source, void *context, DWORD *handle);
BOOL mtp_delete(struct mtp_device *dev, DWORD handle);
BOOL mtp_rename(struct mtp_device *dev, DWORD handle, const WCHAR *name);

#endif

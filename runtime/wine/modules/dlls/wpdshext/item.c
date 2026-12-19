/*
 * The items of portable devices: a device, its storages, their objects
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stddef.h>
#include "wpdshext.h"

LPITEMIDLIST item_create(const struct wpd_item *fields, const WCHAR *name, const WCHAR *path)
{
    UINT name_len = lstrlenW(name) + 1, path_len = path ? lstrlenW(path) + 1 : 0;
    UINT size = offsetof(struct wpd_item, text) + (name_len + path_len) * sizeof(WCHAR);
    struct wpd_item *item;
    LPITEMIDLIST pidl;

    /* the item and the terminating empty one */
    if (!(pidl = CoTaskMemAlloc(size + sizeof(USHORT)))) return NULL;
    item = (struct wpd_item *)pidl;
    *item = *fields;
    item->cb = size;
    item->type = 0x7a;
    item->magic = WPD_ITEM_MAGIC;
    memcpy(item->text, name, name_len * sizeof(WCHAR));
    if (path) memcpy(item->text + name_len, path, path_len * sizeof(WCHAR));
    *(USHORT *)((BYTE *)pidl + size) = 0;
    return pidl;
}

LPITEMIDLIST item_from_object(const struct mtp_object *obj)
{
    struct wpd_item fields = {0};

    fields.kind = KIND_OBJECT;
    fields.storage = obj->storage;
    fields.handle = obj->handle;
    fields.format = obj->format;
    fields.size = obj->size;
    fields.modified = obj->modified;
    return item_create(&fields, obj->name, NULL);
}

LPITEMIDLIST item_from_storage(const struct mtp_storage *storage)
{
    struct wpd_item fields = {0};

    fields.kind = KIND_STORAGE;
    fields.storage = storage->id;
    fields.handle = MTP_ROOT;
    fields.format = MTP_FORMAT_FOLDER;
    fields.size = storage->capacity;
    fields.free = storage->free;
    fields.access = storage->access;
    return item_create(&fields, storage->description[0] ? storage->description : storage->label, NULL);
}

LPITEMIDLIST item_from_device(const struct mtp_device_desc *desc)
{
    struct wpd_item fields = {0};

    fields.kind = KIND_DEVICE;
    fields.format = MTP_FORMAT_FOLDER;
    return item_create(&fields, desc->model[0] ? desc->model : desc->manufacturer, desc->path);
}

/* our data, in an item of ours or in one a delegating folder wrapped
 * (DELEGATEITEMID: size, outer, inner size, then ours) */
const struct wpd_item *item_data(LPCITEMIDLIST pidl)
{
    const struct wpd_item *item;

    if (!pidl || pidl->mkid.cb < offsetof(struct wpd_item, text)) return NULL;
    item = (const struct wpd_item *)pidl;
    if (item->magic == WPD_ITEM_MAGIC) return item;
    if (pidl->mkid.cb >= 6 + offsetof(struct wpd_item, text))
    {
        item = (const struct wpd_item *)((const BYTE *)pidl + 6);
        if (item->magic == WPD_ITEM_MAGIC) return item;
    }
    return NULL;
}

const WCHAR *item_path(const struct wpd_item *item)
{
    return item->text + lstrlenW(item->text) + 1;
}

BOOL item_is_folder(const struct wpd_item *item)
{
    return item->kind != KIND_OBJECT || item->format == MTP_FORMAT_FOLDER;
}

void item_type_name(const struct wpd_item *item, WCHAR *out, UINT size)
{
    SHFILEINFOW info;

    out[0] = 0;
    switch (item->kind)
    {
    case KIND_DEVICE:
        LoadStringW(wpd_instance, IDS_TYPE_PHONE, out, size);
        return;
    case KIND_STORAGE:
        LoadStringW(wpd_instance, IDS_TYPE_STORAGE, out, size);
        return;
    }
    if (item->format == MTP_FORMAT_FOLDER)
    {
        LoadStringW(wpd_instance, IDS_TYPE_FOLDER, out, size);
        return;
    }
    /* a file's type is its extension's, as on a disk */
    if (SHGetFileInfoW(item->text, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info), SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME))
        lstrcpynW(out, info.szTypeName, size);
}

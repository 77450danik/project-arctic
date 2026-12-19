/*
 * Device Manager: the devices
 *
 * Everything comes from the setup API and cfgmgr32, as Windows' own Device
 * Manager reads it: whichever PnP manager and drivers stand behind them (the
 * user-mode one of now, a kernel one later), the program needs nothing else.
 * Changes go the same way, through the class installer (DIF_PROPERTYCHANGE,
 * DIF_REMOVE) and newdev, so any device under any driver can be handled.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <initguid.h>
#include "devmgmt.h"
#include <devguid.h>
#include <devpkey.h>
#include <newdev.h>

/* cfgmgr32.h's, past Wine's copy of it */
#ifndef CM_LOCATE_DEVNODE_NORMAL
#define CM_LOCATE_DEVNODE_NORMAL    0x00000000
#endif
#ifndef CM_LOCATE_DEVNODE_PHANTOM
#define CM_LOCATE_DEVNODE_PHANTOM   0x00000001
#endif
#ifndef CM_REENUMERATE_SYNCHRONOUS
#define CM_REENUMERATE_SYNCHRONOUS  0x00000001
#endif

static const GUID no_class;

struct dev_class *classes;
int class_count;
struct device *devices;
int device_count;

static WCHAR *dup_str( const WCHAR *s )
{
    WCHAR *r = malloc( (wcslen( s ) + 1) * sizeof(WCHAR) );
    if (r) wcscpy( r, s );
    return r;
}

static void data_free(void)
{
    for (int i = 0; i < device_count; i++)
    {
        free( devices[i].id );
        free( devices[i].name );
        free( devices[i].parent );
    }
    free( devices );
    devices = NULL;
    device_count = 0;
    for (int i = 0; i < class_count; i++)
    {
        if (classes[i].icon_small) DestroyIcon( classes[i].icon_small );
        if (classes[i].icon_large) DestroyIcon( classes[i].icon_large );
    }
    free( classes );
    classes = NULL;
    class_count = 0;
}

static BOOL string_property( HDEVINFO set, SP_DEVINFO_DATA *data, DWORD prop, WCHAR *buf, DWORD size )
{
    DWORD type;

    buf[0] = 0;
    if (!SetupDiGetDeviceRegistryPropertyW( set, data, prop, &type, (BYTE *)buf, size - sizeof(WCHAR), NULL ))
        return FALSE;
    buf[size / sizeof(WCHAR) - 1] = 0;
    return buf[0] != 0;
}

static BOOL devpkey_string( HDEVINFO set, SP_DEVINFO_DATA *data, const DEVPROPKEY *key, WCHAR *buf, DWORD size )
{
    DEVPROPTYPE type;

    buf[0] = 0;
    if (!SetupDiGetDevicePropertyW( set, data, key, &type, (BYTE *)buf, size - sizeof(WCHAR), NULL, 0 ) ||
        type != DEVPROP_TYPE_STRING)
    {
        buf[0] = 0;
        return FALSE;
    }
    buf[size / sizeof(WCHAR) - 1] = 0;
    return buf[0] != 0;
}

/* "@oem3.inf,%desc%;Realtek Audio": the name after the semicolon */
static void plain_name( WCHAR *name )
{
    WCHAR *semi;

    if (name[0] == '@' && (semi = wcsrchr( name, ';' ))) memmove( name, semi + 1, (wcslen( semi + 1 ) + 1) * sizeof(WCHAR) );
}

int class_index( const GUID *guid )
{
    struct dev_class *grown;
    WCHAR name[128];
    DEVPROPTYPE type;
    ULONG size = sizeof(name) - sizeof(WCHAR);

    for (int i = 0; i < class_count; i++)
        if (IsEqualGUID( &classes[i].guid, guid )) return i;
    if (!(grown = realloc( classes, (class_count + 1) * sizeof(*classes) ))) return -1;
    classes = grown;
    memset( &classes[class_count], 0, sizeof(*classes) );
    classes[class_count].guid = *guid;

    /* the class's name in the user's language (DEVPKEY_DeviceClass_Name is
     * its ClassDesc), else its description, else its name */
    name[0] = 0;
    if (CM_Get_Class_PropertyW( guid, &DEVPKEY_DeviceClass_Name, &type, (BYTE *)name, &size, 0 ) != CR_SUCCESS ||
        type != DEVPROP_TYPE_STRING)
        name[0] = 0;
    if (!name[0]) SetupDiGetClassDescriptionW( guid, name, ARRAY_SIZE(name), NULL );
    if (!name[0] || IsEqualGUID( guid, &GUID_DEVCLASS_UNKNOWN ))
        if (IsEqualGUID( guid, &GUID_DEVCLASS_UNKNOWN ) || !SetupDiClassNameFromGuidW( guid, name, ARRAY_SIZE(name), NULL ))
            lstrcpynW( name, tr( L"Other devices", L"Інші пристрої" ), ARRAY_SIZE(name) );
    lstrcpynW( classes[class_count].name, name, ARRAY_SIZE(classes[class_count].name) );
    return class_count++;
}

static int compare_devices( const void *a, const void *b )
{
    const struct device *x = a, *y = b;
    int c = lstrcmpiW( classes[x->cls].name, classes[y->cls].name );

    return c ? c : lstrcmpiW( x->name, y->name );
}

static int compare_classes( const void *a, const void *b )
{
    return lstrcmpiW( ((const struct dev_class *)a)->name, ((const struct dev_class *)b)->name );
}

void data_load(void)
{
    SP_DEVINFO_DATA data = { sizeof(data) };
    WCHAR id[MAX_DEVICE_ID_LEN], name[512], parent[MAX_DEVICE_ID_LEN];
    struct device *grown;
    HDEVINFO set;
    int *order;

    data_free();
    set = SetupDiGetClassDevsW( NULL, NULL, NULL, DIGCF_ALLCLASSES );
    if (set == INVALID_HANDLE_VALUE) return;

    for (DWORD i = 0; SetupDiEnumDeviceInfo( set, i, &data ); i++)
    {
        struct device dev = { 0 };
        DEVINST inst;
        GUID guid = data.ClassGuid;

        if (!SetupDiGetDeviceInstanceIdW( set, &data, id, ARRAY_SIZE(id), NULL )) continue;
        if (!wcsicmp( id, L"HTREE\\ROOT\\0" )) continue;

        if (!string_property( set, &data, SPDRP_FRIENDLYNAME, name, sizeof(name) ) &&
            !string_property( set, &data, SPDRP_DEVICEDESC, name, sizeof(name) ) &&
            !devpkey_string( set, &data, &DEVPKEY_Device_BusReportedDeviceDesc, name, sizeof(name) ))
            lstrcpynW( name, tr( L"Unknown device", L"Невідомий пристрій" ), ARRAY_SIZE(name) );
        plain_name( name );

        /* a phantom is a device seen once, not here now */
        if (CM_Locate_DevNodeW( &inst, id, CM_LOCATE_DEVNODE_PHANTOM ) == CR_SUCCESS &&
            CM_Get_DevNode_Status( &dev.status, &dev.problem, inst, 0 ) == CR_SUCCESS)
            dev.present = TRUE;

        /* no class, or one the system does not know: Other devices, as
         * Windows puts them */
        if (IsEqualGUID( &guid, &no_class ) || !SetupDiClassNameFromGuidW( &guid, parent, ARRAY_SIZE(parent), NULL ))
            guid = GUID_DEVCLASS_UNKNOWN;
        if ((dev.cls = class_index( &guid )) < 0) continue;

        if (devpkey_string( set, &data, &DEVPKEY_Device_Parent, parent, sizeof(parent) ) &&
            wcsicmp( parent, L"HTREE\\ROOT\\0" ))
            dev.parent = dup_str( parent );

        dev.hidden = !dev.present || (dev.status & DN_NO_SHOW_IN_DM) ||
                     IsEqualGUID( &guid, &GUID_DEVCLASS_LEGACYDRIVER ) || IsEqualGUID( &guid, &GUID_DEVCLASS_VOLUME );
        dev.id = dup_str( id );
        dev.name = dup_str( name );
        if (!dev.id || !dev.name || !(grown = realloc( devices, (device_count + 1) * sizeof(*devices) )))
        {
            free( dev.id );
            free( dev.name );
            free( dev.parent );
            continue;
        }
        devices = grown;
        devices[device_count++] = dev;
    }
    SetupDiDestroyDeviceInfoList( set );

    /* the classes by name, the devices by class and name */
    if (class_count && (order = malloc( class_count * sizeof(int) )))
    {
        struct dev_class *sorted = malloc( class_count * sizeof(*sorted) );

        if (sorted)
        {
            memcpy( sorted, classes, class_count * sizeof(*sorted) );
            qsort( sorted, class_count, sizeof(*sorted), compare_classes );
            for (int i = 0; i < class_count; i++)
                for (int j = 0; j < class_count; j++)
                    if (IsEqualGUID( &classes[i].guid, &sorted[j].guid )) order[i] = j;
            for (int i = 0; i < device_count; i++) devices[i].cls = order[devices[i].cls];
            free( classes );
            classes = sorted;
        }
        free( order );
    }
    qsort( devices, device_count, sizeof(*devices), compare_devices );
}

/* the class's picture: the setup API's small one, or its large one */
HICON class_icon( int cls, int size )
{
    static SP_CLASSIMAGELIST_DATA list = { sizeof(list) };
    static BOOL have_list;
    struct dev_class *c = &classes[cls];

    if (size <= px( 24 ))
    {
        int index;

        if (c->icon_small) return c->icon_small;
        if (!have_list) have_list = SetupDiGetClassImageList( &list );
        if (have_list && SetupDiGetClassImageIndex( &list, &c->guid, &index ))
            c->icon_small = ImageList_GetIcon( list.ImageList, index, ILD_NORMAL );
        return c->icon_small;
    }
    if (!c->icon_large) SetupDiLoadClassIcon( &c->guid, &c->icon_large, NULL );
    return c->icon_large;
}

const WCHAR *computer_name(void)
{
    static WCHAR name[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD size = ARRAY_SIZE(name);

    if (!name[0] && !GetComputerNameW( name, &size )) lstrcpyW( name, L"PC" );
    return name;
}

static HDEVINFO open_device( const WCHAR *id, SP_DEVINFO_DATA *data )
{
    HDEVINFO set = SetupDiCreateDeviceInfoList( NULL, NULL );

    if (set == INVALID_HANDLE_VALUE) return set;
    data->cbSize = sizeof(*data);
    if (!SetupDiOpenDeviceInfoW( set, id, NULL, 0, data ))
    {
        DWORD err = GetLastError();
        SetupDiDestroyDeviceInfoList( set );
        SetLastError( err );
        return INVALID_HANDLE_VALUE;
    }
    return set;
}

static void driver_value( HKEY key, const WCHAR *name, WCHAR *buf, DWORD size )
{
    DWORD len = size - sizeof(WCHAR);

    if (!buf[0] && key != INVALID_HANDLE_VALUE &&
        !RegGetValueW( key, NULL, name, RRF_RT_REG_SZ, NULL, buf, &len ))
        buf[size / sizeof(WCHAR) - 1] = 0;
}

void device_details( const struct device *dev, struct details *d )
{
    SP_DEVINFO_DATA data;
    HDEVINFO set;
    DEVPROPTYPE type;
    FILETIME date;
    HKEY key;

    memset( d, 0, sizeof(*d) );
    if ((set = open_device( dev->id, &data )) == INVALID_HANDLE_VALUE) return;

    string_property( set, &data, SPDRP_MFG, d->manufacturer, sizeof(d->manufacturer) );
    plain_name( d->manufacturer );
    string_property( set, &data, SPDRP_LOCATION_INFORMATION, d->location, sizeof(d->location) );
    string_property( set, &data, SPDRP_SERVICE, d->service, sizeof(d->service) );
    string_property( set, &data, SPDRP_HARDWAREID, d->hardware_id, sizeof(d->hardware_id) );

    devpkey_string( set, &data, &DEVPKEY_Device_DriverProvider, d->provider, sizeof(d->provider) );
    devpkey_string( set, &data, &DEVPKEY_Device_DriverVersion, d->version, sizeof(d->version) );
    if (SetupDiGetDevicePropertyW( set, &data, &DEVPKEY_Device_DriverDate, &type, (BYTE *)&date, sizeof(date), NULL, 0 ) &&
        type == DEVPROP_TYPE_FILETIME)
    {
        SYSTEMTIME st;
        FileTimeToSystemTime( &date, &st );
        GetDateFormatW( LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, d->date, ARRAY_SIZE(d->date) );
    }

    /* what the driver's key has where the properties are not kept */
    key = SetupDiOpenDevRegKey( set, &data, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ );
    driver_value( key, L"ProviderName", d->provider, sizeof(d->provider) );
    driver_value( key, L"DriverVersion", d->version, sizeof(d->version) );
    driver_value( key, L"DriverDate", d->date, sizeof(d->date) );
    if (key != INVALID_HANDLE_VALUE) RegCloseKey( key );

    SetupDiDestroyDeviceInfoList( set );
}

/* as Windows' Device Manager does it: the class installer's property change
 * or removal, for the device everywhere (global, not one profile) */
DWORD device_change( const WCHAR *id, enum device_action action )
{
    SP_DEVINSTALL_PARAMS_W params = { sizeof(params) };
    SP_DEVINFO_DATA data;
    HDEVINFO set;
    DWORD err = ERROR_SUCCESS;
    BOOL ok;

    if ((set = open_device( id, &data )) == INVALID_HANDLE_VALUE) return GetLastError();

    if (action == ACTION_REMOVE)
    {
        SP_REMOVEDEVICE_PARAMS remove = { { sizeof(SP_CLASSINSTALL_HEADER), DIF_REMOVE }, DI_REMOVEDEVICE_GLOBAL, 0 };

        ok = SetupDiSetClassInstallParamsW( set, &data, &remove.ClassInstallHeader, sizeof(remove) ) &&
             SetupDiCallClassInstaller( DIF_REMOVE, set, &data );
    }
    else
    {
        SP_PROPCHANGE_PARAMS change = { { sizeof(SP_CLASSINSTALL_HEADER), DIF_PROPERTYCHANGE },
                                        action == ACTION_ENABLE ? DICS_ENABLE : DICS_DISABLE, DICS_FLAG_GLOBAL, 0 };

        ok = SetupDiSetClassInstallParamsW( set, &data, &change.ClassInstallHeader, sizeof(change) ) &&
             SetupDiCallClassInstaller( DIF_PROPERTYCHANGE, set, &data );
    }
    if (!ok) err = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    else if (SetupDiGetDeviceInstallParamsW( set, &data, &params ) && (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)))
        err = ERROR_SUCCESS_REBOOT_REQUIRED;
    SetupDiDestroyDeviceInfoList( set );
    return err;
}

/* the driver of an .inf for this device: newdev's update, by the device's
 * first hardware ID, as "Browse my computer for drivers" does */
DWORD device_update_driver( HWND owner, const struct device *dev, const WCHAR *inf )
{
    struct details d;
    BOOL reboot = FALSE;

    device_details( dev, &d );
    if (!d.hardware_id[0]) return ERROR_NOT_FOUND;
    if (!UpdateDriverForPlugAndPlayDevicesW( owner, d.hardware_id, inf, INSTALLFLAG_FORCE, &reboot ))
        return GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    return reboot ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
}

/* scan for hardware changes: the PnP manager enumerates the tree again */
void devices_rescan(void)
{
    DEVINST root;

    if (CM_Locate_DevNodeW( &root, NULL, CM_LOCATE_DEVNODE_NORMAL ) == CR_SUCCESS)
        CM_Reenumerate_DevNode( root, CM_REENUMERATE_SYNCHRONOUS );
}

BOOL device_disabled( const struct device *dev )
{
    return dev->present && (dev->status & DN_HAS_PROBLEM) && dev->problem == CM_PROB_DISABLED;
}

const WCHAR *device_state( const struct device *dev, COLORREF *color )
{
    static WCHAR code[64];
    COLORREF warning = th.dark ? RGB( 0xfc, 0xe1, 0x00 ) : RGB( 0x9d, 0x5d, 0x00 );

    if (!dev->present)
    {
        *color = th.dim;
        return tr( L"Not connected", L"Не підключено" );
    }
    if (!(dev->status & DN_HAS_PROBLEM)) return NULL;
    if (dev->problem == CM_PROB_DISABLED || dev->problem == CM_PROB_HARDWARE_DISABLED)
    {
        *color = th.dim;
        return tr( L"Disabled", L"Вимкнено" );
    }
    *color = warning;
    if (dev->problem == CM_PROB_FAILED_INSTALL || dev->problem == CM_PROB_NOT_CONFIGURED)
        return tr( L"No driver", L"Немає драйвера" );
    swprintf( code, ARRAY_SIZE(code), tr( L"Error (code %lu)", L"Помилка (код %lu)" ), dev->problem );
    return code;
}

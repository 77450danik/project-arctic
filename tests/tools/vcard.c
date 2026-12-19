/*
 * vcard: a software sound card as FxSound uses it (Wine patch 0168), checked
 * in a VM: a root-enumerated MEDIA device gives "Speakers (<its name>)",
 * IPolicyConfig makes it the default, what is played to it is recorded by a
 * loopback capture of it. Writes D:\vcard.txt.
 *
 *   x86_64-w64-mingw32-gcc -O2 -o vcard.exe vcard.c -lole32 -luuid -ladvapi32
 */

#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <stdio.h>
#include <math.h>

static FILE *out;
static int failures;

static void check( BOOL ok, const char *what, long value )
{
    fprintf( out, "%s %s: %#lx\n", ok ? "ok  " : "FAIL", what, value );
    fflush( out );
    if (!ok) failures++;
}

/* IPolicyConfigVista, as FxSound calls it */
DEFINE_GUID( CLSID_PolicyConfigVistaClient, 0x294935ce, 0xf637, 0x4e7c, 0xa4, 0x1b, 0xab, 0x25, 0x54, 0x60, 0xb8, 0x62 );
DEFINE_GUID( IID_IPolicyConfigVista, 0x568b9108, 0x44bf, 0x40b4, 0x90, 0x06, 0x86, 0xaf, 0xe5, 0xb5, 0xa6, 0x20 );
typedef struct IPolicyConfigVista { struct IPolicyConfigVistaVtbl *lpVtbl; } IPolicyConfigVista;
struct IPolicyConfigVistaVtbl
{
    HRESULT (WINAPI *QueryInterface)( IPolicyConfigVista *, REFIID, void ** );
    ULONG (WINAPI *AddRef)( IPolicyConfigVista * );
    ULONG (WINAPI *Release)( IPolicyConfigVista * );
    HRESULT (WINAPI *GetMixFormat)( IPolicyConfigVista *, const WCHAR *, WAVEFORMATEX ** );
    HRESULT (WINAPI *GetDeviceFormat)( IPolicyConfigVista *, const WCHAR *, INT, WAVEFORMATEX ** );
    HRESULT (WINAPI *SetDeviceFormat)( IPolicyConfigVista *, const WCHAR *, WAVEFORMATEX *, WAVEFORMATEX * );
    void *GetProcessingPeriod, *SetProcessingPeriod, *GetShareMode, *SetShareMode, *GetPropertyValue, *SetPropertyValue;
    HRESULT (WINAPI *SetDefaultEndpoint)( IPolicyConfigVista *, const WCHAR *, ERole );
    void *SetEndpointVisibility;
};

#define CARD_KEY L"System\\CurrentControlSet\\Enum\\ROOT\\MEDIA\\9999"
#define CARD_NAME L"Arctic Test Audio Enhancer"

static IMMDevice *find_card( IMMDeviceEnumerator *enumerator )
{
    IMMDeviceCollection *list;
    IMMDevice *found = NULL;
    UINT count = 0;

    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints( enumerator, eRender, DEVICE_STATE_ACTIVE, &list ))) return NULL;
    IMMDeviceCollection_GetCount( list, &count );
    for (UINT i = 0; i < count && !found; i++)
    {
        IMMDevice *dev;
        IPropertyStore *store;
        PROPVARIANT pv;

        if (FAILED(IMMDeviceCollection_Item( list, i, &dev ))) continue;
        PropVariantInit( &pv );
        if (SUCCEEDED(IMMDevice_OpenPropertyStore( dev, STGM_READ, &store )))
        {
            if (SUCCEEDED(IPropertyStore_GetValue( store, &PKEY_Device_FriendlyName, &pv )) && pv.vt == VT_LPWSTR)
            {
                fprintf( out, "     output: %ls\n", pv.pwszVal );
                if (wcsstr( pv.pwszVal, CARD_NAME )) { found = dev; IMMDevice_AddRef( dev ); }
            }
            PropVariantClear( &pv );
            IPropertyStore_Release( store );
        }
        IMMDevice_Release( dev );
    }
    IMMDeviceCollection_Release( list );
    return found;
}

int main(void)
{
    IMMDeviceEnumerator *enumerator = NULL;
    IAudioClient *render = NULL, *capture = NULL;
    IAudioRenderClient *render_client;
    IAudioCaptureClient *capture_client;
    IPolicyConfigVista *policy = NULL;
    WAVEFORMATEX *fmt = NULL;
    IMMDevice *card, *def;
    WCHAR *id = NULL, *def_id = NULL;
    HKEY key;
    HRESULT hr;
    DWORD disp;
    float peak = 0;

    if (!(out = fopen( "D:\\vcard.txt", "w" ))) out = stdout;
    CoInitializeEx( NULL, COINIT_MULTITHREADED );

    /* the card as FxSound's installer leaves it: ROOT\MEDIA, its driver not running */
    hr = RegCreateKeyExW( HKEY_LOCAL_MACHINE, CARD_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, &disp );
    check( hr == 0, "ROOT\\MEDIA\\9999 made", hr );
    if (!hr)
    {
        RegSetValueExW( key, L"FriendlyName", 0, REG_SZ, (BYTE *)CARD_NAME, sizeof(CARD_NAME) );
        RegCloseKey( key );
    }

    hr = CoCreateInstance( &CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&enumerator );
    check( SUCCEEDED(hr), "MMDeviceEnumerator", hr );
    if (FAILED(hr)) goto done;
    Sleep( 2500 ); /* the endpoints are asked for again at most every 2 s */
    card = find_card( enumerator );
    check( card != NULL, "\"Speakers (" "Arctic Test Audio Enhancer" ")\" listed", 0 );
    if (!card) goto done;
    IMMDevice_GetId( card, &id );

    /* IPolicyConfigVista: the default, as FxSound sets it */
    hr = CoCreateInstance( &CLSID_PolicyConfigVistaClient, NULL, CLSCTX_ALL, &IID_IPolicyConfigVista, (void **)&policy );
    check( SUCCEEDED(hr), "CPolicyConfigVistaClient", hr );
    if (policy)
    {
        WAVEFORMATEX *mix = NULL;
        hr = policy->lpVtbl->GetDeviceFormat( policy, id, FALSE, &mix );
        check( SUCCEEDED(hr) && mix, "GetDeviceFormat", hr );
        if (mix) CoTaskMemFree( mix );
        hr = policy->lpVtbl->SetDefaultEndpoint( policy, id, eConsole );
        check( SUCCEEDED(hr), "SetDefaultEndpoint", hr );
        if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint( enumerator, eRender, eConsole, &def )))
        {
            IMMDevice_GetId( def, &def_id );
            check( def_id && !wcscmp( def_id, id ), "the card is the default", 0 );
            IMMDevice_Release( def );
        }
    }

    /* a loopback capture of the card, and a tone played to it */
    hr = IMMDevice_Activate( card, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&capture );
    if (SUCCEEDED(hr)) hr = IAudioClient_GetMixFormat( capture, &fmt );
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize( capture, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                                     2000000, 0, fmt, NULL );
    check( SUCCEEDED(hr), "loopback capture of the card", hr );
    if (FAILED(hr)) goto done;
    hr = IMMDevice_Activate( card, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&render );
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize( render, AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, fmt, NULL );
    check( SUCCEEDED(hr), "render to the card", hr );
    if (FAILED(hr)) goto done;
    IAudioClient_GetService( render, &IID_IAudioRenderClient, (void **)&render_client );
    IAudioClient_GetService( capture, &IID_IAudioCaptureClient, (void **)&capture_client );
    IAudioClient_Start( capture );
    IAudioClient_Start( render );
    for (int t = 0, phase = 0; t < 100; t++)   /* 1 s */
    {
        UINT32 size, pad, packet;
        BYTE *buf;
        DWORD flags;

        IAudioClient_GetBufferSize( render, &size );
        IAudioClient_GetCurrentPadding( render, &pad );
        if (size > pad && SUCCEEDED(IAudioRenderClient_GetBuffer( render_client, size - pad, &buf )))
        {
            float *f = (float *)buf;   /* the mix format is 32-bit float */
            for (UINT32 i = 0; i < (size - pad) * fmt->nChannels; i++, phase++)
                f[i] = 0.5f * sinf( (phase / fmt->nChannels) * 2 * 3.14159f * 440 / fmt->nSamplesPerSec );
            IAudioRenderClient_ReleaseBuffer( render_client, size - pad, 0 );
        }
        while (SUCCEEDED(IAudioCaptureClient_GetNextPacketSize( capture_client, &packet )) && packet)
        {
            UINT32 frames;
            if (FAILED(IAudioCaptureClient_GetBuffer( capture_client, &buf, &frames, &flags, NULL, NULL ))) break;
            for (UINT32 i = 0; !(flags & AUDCLNT_BUFFERFLAGS_SILENT) && i < frames * fmt->nChannels; i++)
                if (fabsf( ((float *)buf)[i] ) > peak) peak = fabsf( ((float *)buf)[i] );
            IAudioCaptureClient_ReleaseBuffer( capture_client, frames );
        }
        Sleep( 10 );
    }
    check( peak > 0.1f, "the tone recorded back (peak x1000)", (long)(peak * 1000) );

done:
    RegDeleteKeyW( HKEY_LOCAL_MACHINE, CARD_KEY );
    fprintf( out, "%s, %d failures\n", failures ? "FAILED" : "PASSED", failures );
    fclose( out );
    ExitProcess( failures );
}

/*
 * alpctest: ALPC as WinUI 3's CoreMessaging uses it (Wine patch 0169, ntos
 * lpc/alpc.c), checked in a VM: a named connection port, a connection
 * accepted with a context, a synchronous request and its reply, a datagram,
 * the port closed told to the server, and the server's port signaled for a
 * wait completion packet when a message comes. Writes D:\alpctest.txt.
 *
 *   x86_64-w64-mingw32-gcc -O2 -o alpctest.exe alpctest.c -lntdll
 */

#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <string.h>

typedef struct
{
    USHORT DataLength, TotalLength;
    USHORT Type, DataInfoOffset;
    CLIENT_ID ClientId;
    ULONG MessageId;
    union { SIZE_T ClientViewSize; ULONG CallbackId; };
} PORT_MESSAGE64;

typedef struct { ULONG Allocated, Valid; } MSG_ATTRS;
typedef struct { void *PortContext, *MessageContext; ULONG Sequence, MessageId, CallbackId; } CONTEXT_ATTR;
typedef struct
{
    ULONG Flags;
    SECURITY_QUALITY_OF_SERVICE SecurityQos;
    SIZE_T MaxMessageLength, MemoryBandwidth, MaxPoolUsage, MaxSectionSize, MaxViewSize, MaxTotalSectionSize;
    ULONG DupObjectTypes, Reserved;
} PORT_ATTRS;

#define CONTEXT_ATTRIBUTE 0x20000000
#define MSGFLG_RELEASE    0x00010000  /* a reply is known by its message id */
#define MSGFLG_SYNC       0x00020000

typedef NTSTATUS (NTAPI *fn_create)( HANDLE *, OBJECT_ATTRIBUTES *, PORT_ATTRS * );
typedef NTSTATUS (NTAPI *fn_connect)( HANDLE *, UNICODE_STRING *, OBJECT_ATTRIBUTES *, PORT_ATTRS *, ULONG, void *,
                                      PORT_MESSAGE64 *, SIZE_T *, void *, void *, LARGE_INTEGER * );
typedef NTSTATUS (NTAPI *fn_accept)( HANDLE *, HANDLE, ULONG, OBJECT_ATTRIBUTES *, PORT_ATTRS *, void *,
                                     PORT_MESSAGE64 *, void *, BOOLEAN );
typedef NTSTATUS (NTAPI *fn_swr)( HANDLE, ULONG, PORT_MESSAGE64 *, void *, PORT_MESSAGE64 *, SIZE_T *, void *,
                                  LARGE_INTEGER * );
typedef NTSTATUS (NTAPI *fn_packet_create)( HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES * );
typedef NTSTATUS (NTAPI *fn_packet_associate)( HANDLE, HANDLE, HANDLE, void *, void *, NTSTATUS, ULONG_PTR, BOOLEAN * );

static fn_create p_create;
static fn_connect p_connect;
static fn_accept p_accept;
static fn_swr p_swr;
static FILE *out;
static int failures;
static HANDLE server_port;
static volatile LONG server_requests, server_datagrams, server_closed, server_context_ok;

struct message { PORT_MESSAGE64 h; char data[256]; };
struct attrs { MSG_ATTRS a; CONTEXT_ATTR ctx; };

static void check( BOOL ok, const char *what, long value )
{
    fprintf( out, "%s %s: %#lx\n", ok ? "ok  " : "FAIL", what, value );
    fflush( out );
    if (!ok) failures++;
}

static DWORD WINAPI server_proc( void *arg )
{
    HANDLE comm[8];
    int comms = 0;

    for (;;)
    {
        struct message msg = { 0 };
        struct attrs at = { { CONTEXT_ATTRIBUTE, 0 } };
        SIZE_T size = sizeof(msg);
        NTSTATUS status = p_swr( server_port, 0, NULL, NULL, &msg.h, &size, &at, NULL );

        if (status) { fprintf( out, "     server receive: %#lx\n", status ); break; }
        switch (msg.h.Type & 0xff)
        {
        case 10: /* LPC_CONNECTION_REQUEST */
        {
            HANDLE h = NULL;
            strcpy( msg.data, "welcome" );
            msg.h.DataLength = 8;
            msg.h.TotalLength = sizeof(msg.h) + 8;
            status = p_accept( &h, server_port, 0, NULL, NULL, (void *)0x1234, &msg.h, NULL, TRUE );
            if (!status && comms < 8) comm[comms++] = h;
            fprintf( out, "     server accepted: %#lx\n", status );
            break;
        }
        case 1: /* LPC_REQUEST */
            InterlockedIncrement( &server_requests );
            if ((at.a.Valid & CONTEXT_ATTRIBUTE) && at.ctx.PortContext == (void *)0x1234)
                InterlockedIncrement( &server_context_ok );
            strcpy( msg.data, "pong" );
            msg.h.DataLength = 5;
            msg.h.TotalLength = sizeof(msg.h) + 5;
            status = p_swr( server_port, MSGFLG_RELEASE, &msg.h, NULL, NULL, NULL, NULL, NULL );
            if (status) fprintf( out, "     server reply: %#lx\n", status );
            break;
        case 3: /* LPC_DATAGRAM */
            InterlockedIncrement( &server_datagrams );
            break;
        case 5: /* LPC_PORT_CLOSED */
            InterlockedIncrement( &server_closed );
            return 0;
        default:
            fprintf( out, "     server got type %u\n", msg.h.Type );
        }
    }
    return 0;
}

int main(void)
{
    HMODULE ntdll = GetModuleHandleW( L"ntdll.dll" );
    fn_packet_create packet_create = (void *)GetProcAddress( ntdll, "NtCreateWaitCompletionPacket" );
    fn_packet_associate packet_associate = (void *)GetProcAddress( ntdll, "NtAssociateWaitCompletionPacket" );
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    PORT_ATTRS pa = { 0 };
    HANDLE client = NULL, thread, iocp = NULL, packet = NULL;
    struct message msg = { 0 }, reply = { 0 };
    SIZE_T size;
    NTSTATUS status;
    BOOLEAN signaled;

    if (!(out = fopen( "D:\\alpctest.txt", "w" ))) out = stdout;
    p_create = (void *)GetProcAddress( ntdll, "NtAlpcCreatePort" );
    p_connect = (void *)GetProcAddress( ntdll, "NtAlpcConnectPort" );
    p_accept = (void *)GetProcAddress( ntdll, "NtAlpcAcceptConnectPort" );
    p_swr = (void *)GetProcAddress( ntdll, "NtAlpcSendWaitReceivePort" );

    RtlInitUnicodeString( &name, L"\\BaseNamedObjects\\ArcticAlpcTest" );
    InitializeObjectAttributes( &oa, &name, 0, NULL, NULL );
    pa.MaxMessageLength = sizeof(msg);
    status = p_create( &server_port, &oa, &pa );
    check( !status, "NtAlpcCreatePort (named)", status );
    if (status) goto done;

    /* the server's port signaled when a message comes: a wait completion packet on it */
    if (packet_create && packet_associate)
    {
        iocp = CreateIoCompletionPort( INVALID_HANDLE_VALUE, NULL, 0, 1 );
        packet_create( &packet, GENERIC_ALL, NULL );
        status = packet_associate( packet, iocp, server_port, (void *)0x77, NULL, 0, 0, &signaled );
        check( !status && !signaled, "a wait completion packet on the empty port", status );
    }

    strcpy( msg.data, "hello" );
    msg.h.DataLength = 6;
    msg.h.TotalLength = sizeof(msg.h) + 6;
    size = sizeof(msg);
    {
        /* the connection: the request queued in the server's port signals
         * the packet, the server's thread accepts it */
        DWORD bytes; ULONG_PTR key = 0; OVERLAPPED *ov;
        LARGE_INTEGER timeout = { .QuadPart = -10000000LL * 5 };

        thread = CreateThread( NULL, 0, server_proc, NULL, 0, NULL );
        status = p_connect( &client, &name, NULL, &pa, 0, NULL, &msg.h, &size, NULL, NULL, &timeout );
        check( !status && client, "NtAlpcConnectPort, accepted", status );
        check( !strcmp( msg.data, "welcome" ), "the server's answer in the connection message", msg.h.DataLength );
        if (iocp)
            check( GetQueuedCompletionStatus( iocp, &bytes, &key, &ov, 1000 ) && key == 0x77,
                   "the packet queued when the request came", (long)key );
    }
    if (status) goto done;

    /* a synchronous request and its reply */
    memset( &msg, 0, sizeof(msg) );
    strcpy( msg.data, "ping" );
    msg.h.DataLength = 5;
    msg.h.TotalLength = sizeof(msg.h) + 5;
    size = sizeof(reply);
    status = p_swr( client, MSGFLG_SYNC, &msg.h, NULL, &reply.h, &size, NULL, NULL );
    check( !status, "synchronous request", status );
    check( !status && !strcmp( reply.data, "pong" ), "its reply", reply.h.DataLength );
    check( server_context_ok == 1, "the server saw its context of the connection", server_context_ok );

    /* a datagram, received with nothing waited for */
    memset( &msg, 0, sizeof(msg) );
    msg.h.DataLength = 4;
    msg.h.TotalLength = sizeof(msg.h) + 4;
    status = p_swr( client, 0, &msg.h, NULL, NULL, NULL, NULL, NULL );
    check( !status, "datagram sent", status );
    Sleep( 300 );
    check( server_datagrams == 1, "datagram received", server_datagrams );

    /* the server's own connection port: a message to itself wakes its receiving thread */
    memset( &msg, 0, sizeof(msg) );
    msg.h.DataLength = 4;
    msg.h.TotalLength = sizeof(msg.h) + 4;
    status = p_swr( server_port, 0x10000 /* release message */, &msg.h, NULL, NULL, NULL, NULL, NULL );
    check( !status, "a message to the server's own connection port", status );
    Sleep( 300 );
    check( server_datagrams == 2, "its receiving thread got it", server_datagrams );

    /* the client's port closed: the server hears of it */
    CloseHandle( client );
    WaitForSingleObject( thread, 3000 );
    check( server_closed == 1, "the server heard of the client's port closed", server_closed );

done:
    fprintf( out, "%s, %d failures\n", failures ? "FAILED" : "PASSED", failures );
    fclose( out );
    return failures;
}

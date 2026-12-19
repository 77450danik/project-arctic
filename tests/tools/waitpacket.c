/*
 * waitpacket: what took Arctic down on 2026-11-29, checked in a VM before an
 * update. G HUB's tray (CoreMessaging) waits for an ALPC port through a wait
 * completion packet; ntos had no "signaled" for ALPC ports and the wait
 * oopsed the kernel with its locks held. Writes D:\waitpacket.txt.
 *
 *   x86_64-w64-mingw32-gcc -O2 -o waitpacket.exe waitpacket.c -lntdll
 */

#include <windows.h>
#include <winternl.h>
#include <stdio.h>

typedef NTSTATUS (NTAPI *pNtAlpcCreatePort)( HANDLE *, OBJECT_ATTRIBUTES *, void * );
typedef NTSTATUS (NTAPI *pNtCreateWaitCompletionPacket)( HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES * );
typedef NTSTATUS (NTAPI *pNtAssociateWaitCompletionPacket)( HANDLE, HANDLE, HANDLE, void *, void *, NTSTATUS,
                                                             ULONG_PTR, BOOLEAN * );
typedef NTSTATUS (NTAPI *pNtCancelWaitCompletionPacket)( HANDLE, BOOLEAN );

static FILE *out;
static int failures;

static void check( BOOL ok, const char *what, long value )
{
    fprintf( out, "%s %s: %#lx\n", ok ? "ok  " : "FAIL", what, value );
    fflush( out );
    if (!ok) failures++;
}

int main(void)
{
    HMODULE ntdll = GetModuleHandleW( L"ntdll.dll" );
    pNtAlpcCreatePort create_port = (void *)GetProcAddress( ntdll, "NtAlpcCreatePort" );
    pNtCreateWaitCompletionPacket create_packet = (void *)GetProcAddress( ntdll, "NtCreateWaitCompletionPacket" );
    pNtAssociateWaitCompletionPacket associate = (void *)GetProcAddress( ntdll, "NtAssociateWaitCompletionPacket" );
    pNtCancelWaitCompletionPacket cancel = (void *)GetProcAddress( ntdll, "NtCancelWaitCompletionPacket" );
    HANDLE port = NULL, iocp, event, packet;
    BOOLEAN signaled;
    DWORD bytes;
    ULONG_PTR key;
    OVERLAPPED *ov;
    NTSTATUS status;
    DWORD wait;

    if (!(out = fopen( "D:\\waitpacket.txt", "w" ))) out = stdout;

    /* 1. waiting for an ALPC port: a timeout, not an oops */
    if (create_port)
    {
        status = create_port( &port, NULL, NULL );
        check( status == 0, "NtAlpcCreatePort", status );
        if (!status)
        {
            wait = WaitForSingleObject( port, 500 );
            check( wait == WAIT_TIMEOUT || wait == WAIT_FAILED, "wait for the ALPC port (timeout or refused)", wait );
        }
    }
    else check( FALSE, "NtAlpcCreatePort exported", 0 );

    if (!create_packet || !associate || !cancel)
    {
        check( FALSE, "wait completion packet functions exported", 0 );
        goto done;
    }

    /* 2. an event signaled later: its completion in the port */
    iocp = CreateIoCompletionPort( INVALID_HANDLE_VALUE, NULL, 0, 1 );
    event = CreateEventW( NULL, FALSE, FALSE, NULL );
    status = create_packet( &packet, GENERIC_ALL, NULL );
    check( status == 0, "NtCreateWaitCompletionPacket", status );
    status = associate( packet, iocp, event, (void *)0x1234, (void *)0x5678, 0, 42, &signaled );
    check( status == 0 && !signaled, "associate with an event not yet signaled", status );
    check( !GetQueuedCompletionStatus( iocp, &bytes, &key, &ov, 100 ), "nothing queued before the event", 0 );
    SetEvent( event );
    check( GetQueuedCompletionStatus( iocp, &bytes, &key, &ov, 2000 ) && key == 0x1234 &&
           ov == (OVERLAPPED *)0x5678 && bytes == 42, "the completion once the event is set", (long)key );

    /* 3. signaled already: queued at once */
    SetEvent( event );
    status = associate( packet, iocp, event, (void *)0x1, (void *)0x2, 0, 7, &signaled );
    check( status == 0 && signaled, "associate with a signaled event", status );
    check( GetQueuedCompletionStatus( iocp, &bytes, &key, &ov, 500 ) && key == 1, "queued at once", (long)key );

    /* 4. cancelled before the event: nothing comes */
    status = associate( packet, iocp, event, (void *)0x3, NULL, 0, 0, &signaled );
    check( status == 0, "associate again", status );
    status = cancel( packet, FALSE );
    check( status == 0, "cancel the wait", status );
    SetEvent( event );
    check( !GetQueuedCompletionStatus( iocp, &bytes, &key, &ov, 300 ), "nothing queued after the cancel", 0 );

    /* 5. a packet for the ALPC port, as CoreMessaging makes it: no oops */
    if (port)
    {
        status = associate( packet, iocp, port, (void *)0x9, NULL, 0, 0, &signaled );
        check( TRUE, "associate with the ALPC port (status)", status );
        Sleep( 500 );
        check( !GetQueuedCompletionStatus( iocp, &bytes, &key, &ov, 200 ), "the port never signaled", 0 );
        cancel( packet, TRUE );
    }
    CloseHandle( packet );
    CloseHandle( event );
    CloseHandle( iocp );

done:
    fprintf( out, "%s, %d failures\n", failures ? "FAILED" : "PASSED", failures );
    fclose( out );
    return failures;
}

/*
 * traytest: G HUB's tray (WinUI 3, CoreMessaging on ALPC) started from D:\tray
 * as its Run key starts it; it has to be alive 20 s later, not gone with
 * 0xc0000602 (fail fast). Writes D:\traytest.txt.
 *
 *   x86_64-w64-mingw32-gcc -O2 -o traytest.exe traytest.c
 */

#include <windows.h>
#include <stdio.h>

int main(void)
{
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    WCHAR cmd[] = L"\"D:\\tray\\lghub_system_tray.exe\" --minimized";
    FILE *out = fopen( "D:\\traytest.txt", "w" );
    DWORD code = 0, wait;

    if (!out) out = stdout;
    if (!CreateProcessW( NULL, cmd, NULL, NULL, FALSE, 0, NULL, L"D:\\tray", &si, &pi ))
    {
        fprintf( out, "FAIL start: %lu\nFAILED\n", GetLastError() );
        fclose( out );
        return 1;
    }
    wait = WaitForSingleObject( pi.hProcess, 20000 );
    if (wait == WAIT_TIMEOUT)
    {
        fprintf( out, "ok   the tray runs after 20 s\nPASSED\n" );
        TerminateProcess( pi.hProcess, 0 );
    }
    else
    {
        GetExitCodeProcess( pi.hProcess, &code );
        fprintf( out, "FAIL the tray ended: %#lx\nFAILED\n", code );
    }
    fclose( out );
    return wait == WAIT_TIMEOUT ? 0 : 1;
}

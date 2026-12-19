/* taskkill /T and a process ID given again (Wine patch 0182, docs/disks.md).
 *   x86_64-w64-mingw32-gcc -O1 -s -o out/tests/pidreuse.exe tests/tools/pidreuse.c
 *   pidreuse.exe [path of taskkill.exe]
 * 1. P starts C and ends; another process Q gets P's ID; taskkill /T /F of Q
 *    must leave C alive.
 * 2. a real tree, P with its child C, must go whole.
 * Nothing is killed if a process that is not the test's own is in the tree. */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>

static WCHAR self[MAX_PATH];

static BOOL start(const WCHAR *exe, const WCHAR *args, DWORD flags, PROCESS_INFORMATION *pi)
{
    STARTUPINFOW si = { sizeof(si) };
    WCHAR cmd[1024];

    swprintf(cmd, 1024, L"\"%ls\" %ls", exe, args);
    return CreateProcessW(NULL, cmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, pi);
}

/* the processes that name pid as their parent; *child gets the last one */
static int children(DWORD pid, DWORD *child)
{
    PROCESSENTRY32W e = { sizeof(e) };
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    int n = 0;

    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        if (e.th32ParentProcessID == pid && e.th32ProcessID != pid)
        {
            *child = e.th32ProcessID;
            n++;
        }
    CloseHandle(snap);
    return n;
}

static BOOL alive(HANDLE process)
{
    return WaitForSingleObject(process, 1500) == WAIT_TIMEOUT;
}

static void kill_tree(const WCHAR *taskkill, DWORD pid)
{
    PROCESS_INFORMATION pi;
    WCHAR args[64];

    swprintf(args, 64, L"/T /F /PID %lu", pid);
    if (!start(taskkill, args, 0, &pi)) { printf("no taskkill: error %lu\n", GetLastError()); exit(2); }
    WaitForSingleObject(pi.hProcess, 20000);
}

int wmain(int argc, WCHAR **argv)
{
    const WCHAR *taskkill = argc > 1 ? argv[1] : L"C:\\windows\\system32\\taskkill.exe";
    PROCESS_INFORMATION p, q, c;
    DWORD child = 0, grandchild = 0;
    HANDLE hc;
    int tries, bad = 0;

    GetModuleFileNameW(NULL, self, MAX_PATH);
    if (argc > 1 && !wcscmp(argv[1], L"sleep")) { Sleep(300000); return 0; }
    if (argc > 1 && (!wcscmp(argv[1], L"parent") || !wcscmp(argv[1], L"family")))
    {
        if (!start(self, L"sleep", DETACHED_PROCESS, &c)) return 1;
        if (!wcscmp(argv[1], L"family")) Sleep(300000);
        return 0;
    }

    /* 1 */
    if (!start(self, L"parent", DETACHED_PROCESS, &p)) return 2;
    WaitForSingleObject(p.hProcess, INFINITE);
    if (children(p.dwProcessId, &child) != 1) { printf("someone else's child of %lu: not run\n", p.dwProcessId); return 2; }
    hc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, child);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    for (tries = 1; tries < 20000; tries++)
    {
        if (!start(self, L"sleep", CREATE_SUSPENDED | DETACHED_PROCESS, &q)) return 2;
        if (q.dwProcessId == p.dwProcessId) break;
        TerminateProcess(q.hProcess, 0);
        CloseHandle(q.hThread);
        CloseHandle(q.hProcess);
    }
    if (tries == 20000) { printf("the ID did not come back\n"); TerminateProcess(hc, 0); return 2; }
    ResumeThread(q.hThread);
    printf("ID %lu given again after %d processes\n", p.dwProcessId, tries);
    if (children(q.dwProcessId, &child) != 1 || children(child, &grandchild))
    {
        printf("the tree is not the test's own: not run\n");
        TerminateProcess(q.hProcess, 0);
        TerminateProcess(hc, 0);
        return 2;
    }
    fflush(stdout);
    kill_tree(taskkill, q.dwProcessId);
    printf("the process itself: %s\n", alive(q.hProcess) ? "ALIVE, wrong" : "killed, right");
    if (alive(hc)) printf("another's child: alive, right\n");
    else { printf("another's child: KILLED, wrong\n"); bad = 1; }
    TerminateProcess(hc, 0);

    /* 2 */
    if (!start(self, L"family", DETACHED_PROCESS, &p)) return 2;
    for (tries = 0; tries < 50 && children(p.dwProcessId, &child) != 1; tries++) Sleep(100);
    if (tries == 50 || children(child, &grandchild)) { printf("no tree of its own: not run\n"); TerminateProcess(p.hProcess, 0); return 2; }
    hc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, child);
    fflush(stdout);
    kill_tree(taskkill, p.dwProcessId);
    if (alive(p.hProcess) || alive(hc)) { printf("a real tree: LEFT, wrong\n"); bad = 1; }
    else printf("a real tree: killed whole, right\n");
    TerminateProcess(hc, 0);
    TerminateProcess(p.hProcess, 0);
    return bad;
}

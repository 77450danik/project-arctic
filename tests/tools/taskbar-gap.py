"""The pinned buttons must start where Task View ends (explorer's
ArcticPlaceGroup): opens and closes windows and measures after each step.

usage: python taskbar-gap.py [ROUNDS] [--watch SECONDS]
"""
import ctypes as c
import subprocess
import sys
import time
from ctypes import wintypes as w

u, k = c.WinDLL("user32"), c.WinDLL("kernel32", use_last_error=True)
P = c.c_void_p
for f, res, args in ((u.FindWindowW, P, [w.LPCWSTR, w.LPCWSTR]), (u.FindWindowExW, P, [P, P, w.LPCWSTR, w.LPCWSTR]),
                     (u.SendMessageW, c.c_ssize_t, [P, w.UINT, P, P]), (u.GetWindowRect, w.BOOL, [P, P]),
                     (u.MapWindowPoints, c.c_int, [P, P, P, w.UINT]), (u.IsWindowVisible, w.BOOL, [P]),
                     (u.GetWindowThreadProcessId, w.DWORD, [P, P]), (k.OpenProcess, P, [w.DWORD, w.BOOL, w.DWORD]),
                     (k.VirtualAllocEx, P, [P, P, c.c_size_t, w.DWORD, w.DWORD]),
                     (k.VirtualFreeEx, w.BOOL, [P, P, c.c_size_t, w.DWORD]), (k.CloseHandle, w.BOOL, [P]),
                     (k.ReadProcessMemory, w.BOOL, [P, P, P, c.c_size_t, P])):
    f.restype, f.argtypes = res, args
ENUM = c.WINFUNCTYPE(w.BOOL, P, w.LPARAM)


def child(parent, name):
    found = []

    def each(hwnd, _):
        text = c.create_unicode_buffer(64)
        u.GetClassNameW(P(hwnd), text, 64)
        if text.value == name:
            found.append(hwnd)
        return True
    u.EnumChildWindows(P(parent), ENUM(each), 0)
    return found[0] if found else None


def rect(hwnd):
    r = w.RECT()
    u.GetWindowRect(hwnd, c.byref(r))
    return r


def measure():
    """(where the extras end, where the first button starts, how many buttons), in screen pixels"""
    tray = u.FindWindowW("Shell_TrayWnd", None)
    if not tray:
        return None
    ends = [rect(h).right for h in (child(tray, "ArcticSearchButton"), child(tray, "ArcticTaskViewButton"))
            if h and u.IsWindowVisible(h)]
    tasks = child(tray, "MSTaskSwWClass")
    bar = child(tasks, "ToolbarWindow32") if tasks else None
    if not bar or not ends:
        return None
    pid, item = w.DWORD(), w.RECT()
    u.GetWindowThreadProcessId(bar, c.byref(pid))
    process = k.OpenProcess(0x0418, False, pid.value)
    far = k.VirtualAllocEx(process, None, 64, 0x1000, 4)
    ok = u.SendMessageW(bar, 0x41D, 0, far)  # TB_GETITEMRECT
    k.ReadProcessMemory(process, far, c.byref(item), c.sizeof(item), None)
    count = u.SendMessageW(bar, 0x418, None, None)  # TB_BUTTONCOUNT
    k.VirtualFreeEx(process, far, 0, 0x8000)
    k.CloseHandle(process)
    if not ok:
        return None
    u.MapWindowPoints(bar, None, c.byref(item), 2)
    return max(ends), item.left, count


bad = 0


def check(what):
    """settled, a button that stands elsewhere stays there until something else moves it"""
    global bad
    now = measure()
    if not now:
        print(what, "no taskbar")
        return
    off = now[1] - now[0]
    if not 0 <= off <= 4:
        bad += 1
    print("%-28s Task View ends %d, first button %d (%+d), %d buttons%s" %
          (what, *now[:2], off, now[2], "" if 0 <= off <= 4 else "   <-- WRONG"), flush=True)


u.SetProcessDPIAware()
if "--watch" in sys.argv:
    last, end = None, time.time() + float(sys.argv[sys.argv.index("--watch") + 1])
    while time.time() < end:
        if (now := measure()) != last:
            last = now
            check("%.1f" % (time.time() % 1000))
        time.sleep(0.05)
else:
    check("at first")
    for i in range(int(sys.argv[1]) if len(sys.argv) > 1 else 5):
        windows = []
        for name in ("notepad.exe", "regedit.exe", "wordpad.exe")[:1 + i % 3]:
            windows.append(subprocess.Popen(name, shell=False) if name != "wordpad.exe" else subprocess.Popen(
                r"C:\Program Files\Windows NT\Accessories\wordpad.exe"))
        time.sleep(1.5)
        check("round %d, %d opened" % (i, len(windows)))
        for p in windows:
            p.kill()
        time.sleep(1)
        check("round %d, closed" % i)
print("taskbar-gap: %s" % ("%d WRONG" % bad if bad else "all ok"))
sys.exit(bad != 0)
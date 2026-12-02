# Project Arctic — Architecture & Engineering Overview

> Summarized and translated from [`docs/PLAN.md`](../PLAN.md) and [`docs/win32k.md`](../win32k.md).

## Core Design Invariants

1. **One NT World:** One `wineserver` (`ntexec`), one `win32k`, one `C:` drive (NTFS), one Registry, and one `CreateProcess` path. There are no per-app prefixes, no launchers, and no "Proton mode".
2. **Linux Is Invisible:** No `Z:` drive, no default Linux shell in release images, and no VT console. Linux CLI/tools run inside isolated **WSL containers** (`arctic-lxss`), just like on Windows.
3. **Policy Lives on the Windows Side:** Linux executes hardware I/O (KMS displays, ALSA plays, `iwd` associates Wi-Fi), while Windows-side processes (`dwm.exe`, `csrss.exe`, `winlogon.exe`, `services.exe`) control policy.
4. **Single Source of Truth for Windows:** `win32k` in the Linux kernel (or `wineserver` when `arctic.win32k=0` is passed on the kernel command line) owns all window geometry and state; `dwm.exe` reads it from shared memory and composites.
5. **Standard Windows APIs Only:** Unmodified Windows binaries run as-is; fixes go into Arctic, never app-specific Linux bridges.

---

## Boot Chain & System Processes

```text
UEFI (Secure Boot via shimx64.efi + ARCTIC.cer) / BIOS CSM
└─ Limine → Linux 7.2.6 + initrd (~1.4 MB)
   └─ /init: bootanim (ACPI BGRT vendor logo + Win11 spinner), locates C: (NTFS) & host.sqfs (EROFS) → switch_root
   └─ arctic-init (PID 1): udevd, zram/pagefile tuning, iwd, D-Bus, wineserver/ntexec → wininit.exe
      ├─ csrss.exe     input (libinput → USER), desktop, game display modes
      ├─ dwm.exe       DRM/KMS master, Vulkan compositor, hardware cursor, blur/thumbnails
      ├─ services.exe → svchost, windevice (mountmgr, winbus, winbth, winhid...)
      ├─ lsass.exe
      └─ winlogon.exe → userinit → explorer.exe (desktop, taskbar, startui)
```

- Boot to desktop in QEMU takes **~17 seconds** (and ~14 seconds on tested laptop hardware).
- Fatal kernel/critical process errors display a **Windows 10/11-style BSOD** (`host/init/stop.c`).
- Logs are written to `C:\Windows\Logs\Arctic\` (`kernel.log`, `host.log`, `nt.log`, plus `hang-*.txt` snapshots).

---

## In-Kernel NT Subsystems (`win32k`, `ntimage`, `ntsync`)

### Why Move `USER` (`win32k`) Into the Linux Kernel?
In standard Wine, every window operation goes over a Unix socket to a single-threaded `wineserver` process (~6.6 µs per request measured in `ntbench`, of which ~5.3 µs is context-switch/wakeup; `CreateWindow` takes ~335 requests).

In Project Arctic:
- **`kernel/drivers/win32k/`** implements 111 USER handlers (`window.c`, `queue.c`, `winstation.c`, `clipboard.c`, `atom.c`, `hook.c`, `class.c`, `user.c`, `region.c`) directly inside the Linux kernel via dedicated syscalls **`0x1000–0x1003`** (mirroring Windows' second service table `win32k.sys`, with no `/dev/...` device node).
- **`ntdll`** routes USER requests to the kernel (`arctic.win32k=0` cleanly switches back to `wineserver`).
- Queue waits use **`ntsync`** events set directly from kernel space (`ntsync_event_set_kernel`), so `MsgWaitForMultipleObjects` works unchanged.
- **`ntimage` (`fs/ntimage.c`, `/dev/ntimage`)** maps PE executables/DLLs whose sections are not page-aligned in the file (such as 288 MB `chrome.dll` or Electron apps) once in the kernel page cache across all processes, preventing multi-gigabyte RAM duplication.

### Measured `ntbench` Latency (2026-11-18, VM 4 vCPU, median µs)

| Operation | `win32k` (Kernel) | `wineserver` (Userspace) |
|---|---|---|
| `CreateWindowEx` + `DestroyWindow` | **609 µs** | 1311 µs |
| `SetWindowPos` (p99) | **58 µs** (149 µs) | 85 µs (2090 µs) |
| `PostMessage` + `PeekMessage` | **8.0 µs** | 9.2 µs |

---

## Windows API → Linux Subsystem Bridge

| Windows API / Component | Arctic Implementation | Underlying Linux Mechanism |
|---|---|---|
| `ChangeDisplaySettingsEx`, `EnumDisplayDevices` | `win32u` → Arctic driver → `dwm.exe` | Atomic DRM/KMS, EDID |
| `USER` (windows, messages, hooks, clipboard) | `win32u` → **`win32k` (kernel)** | Kernel syscalls `0x1000–0x1003` |
| `GDI` | `win32u` → `dwm.exe` | Vulkan / KMS |
| `D3D8–12`, `DXGI` | DXVK, vkd3d-proton (with custom patches) | Vulkan (`anv`, `radv`, NVIDIA) |
| `SendInput`, `Raw Input` | `csrss.exe` → `USER` | `libinput`, `evdev` |
| `XInput`, `DirectInput`, `HID` | `winbus.sys`, `winhid.sys`, `winxinput.sys` | `hidraw`, `evdev` |
| `WASAPI`, `DirectSound`, `XAudio2` | `mmdevapi` | ALSA |
| `WLAN API` | `wlanapi` | `iwd` → `nl80211` |
| `Bluetooth API` | `winbth.sys`, `bluetoothapis` | Kernel HCI sockets |
| `WinHvPlatform` | `winhvplatform.dll` | `/dev/kvm` |
| Power, Battery, CPU/GPU Tuning | `winlogon`, `powrprof`, `powercpl.dll` | `/sys/power`, `power_supply`, RAPL |
| SMB Client & Server | `ntlanman`, `ntshrui`, `arctic-smbd` | CIFS / Arctic SMB2 daemon |

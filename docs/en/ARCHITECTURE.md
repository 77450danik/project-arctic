# Project Arctic — Architecture & In-Kernel NT Executive

> Summarized and translated from [`docs/ntos.md`](../ntos.md), [`docs/win32k.md`](../win32k.md), and [`docs/PLAN.md`](../PLAN.md).

## Core Design Invariants

1. **Zero `wineserver` — Full NT Executive in the OS Kernel:** Unlike Wine/Proton, Arctic does **not** run a user-space `wineserver` daemon. All Windows NT kernel APIs (`ntos`: Object Manager, Synchronization, I/O, Registry, Processes/Threads, Security, Memory Sections, `dxgkrnl`, Sockets, Debugging, LPC/ALPC) and windowing (`win32k`) live **inside the OS kernel** and execute directly in the calling thread via dedicated syscalls.
2. **Native Windows PE Execution in One World:** Windows `.exe`/`.dll` binaries run natively as PE binaries on one `C:` drive (**NTFS**), one Registry, and one `CreateProcess` path — no per-app prefixes, no launchers, no translation containers.
3. **Linux Is Invisible:** Linux (`7.2.6`) is strictly the hardware driver and kernel substrate (DRM/KMS, ALSA, `iwd`, KVM, NTFS, USB/PCI). There is no `Z:` drive, no X11, no Wayland desktop, and no default Linux shell. Linux CLI tools live inside isolated **WSL containers** (`arctic-lxss`).
4. **Standard Windows APIs Only:** Unmodified Windows binaries run as-is; fixes go into Arctic, never app-specific Linux bridges.

---

## Boot Chain & System Processes

```text
UEFI (Secure Boot via shimx64.efi + ARCTIC.cer) / BIOS CSM
└─ Limine → Linux 7.2.6 (with ntos, win32k, ntimage, ntsync) + initrd (~1.4 MB)
   └─ /init: bootanim (ACPI BGRT vendor logo + Win11 spinner), locates C: (NTFS) & host.sqfs (EROFS) → switch_root
   └─ arctic-init (PID 1): udevd, zram/pagefile tuning, iwd, D-Bus, nt_boot syscall → wininit.exe
      ├─ csrss.exe     input (libinput → win32k), desktop, game display modes
      ├─ dwm.exe       DRM/KMS master, Vulkan compositor, hardware cursor, blur/thumbnails
      ├─ services.exe → svchost, windevice (mountmgr, winbus, winbth, winhid...)
      ├─ lsass.exe
      └─ winlogon.exe → userinit → explorer.exe (desktop, taskbar, startui)
```

- Boot to desktop takes **~14 seconds on laptop hardware** and **~17 seconds in QEMU**.
- Fatal errors render a **Windows 10/11-style BSOD** (`host/init/stop.c`).
- Diagnostics are written to `C:\Windows\Logs\Arctic\` (`kernel.log`, `host.log`, `nt.log`, `hang-*.txt`).

---

## In-Kernel Windows NT Executive (`ntos`, `win32k`, `ntimage`, `ntsync`)

### 1. `ntos`: The NT Executive Inside the Linux Kernel (`kernel/drivers/ntos/`)
Every `wineserver` responsibility (255 handlers across ~60k LOC) is implemented directly inside the kernel organized by `ntoskrnl` components:

| Subsystem | Kernel Dir | What It Handles |
|---|---|---|
| `Ob` | `ob/` | Objects, per-process handle tables (`ExHandleTable`/RCU), object namespaces, directories, symlinks |
| `Ke` | `ke/` | Dispatcher synchronization (events, mutexes, semaphores, timers, completion ports, `ntsync`) |
| `Io` / `afd` | `io/`, `afd/` | Files, async I/O (`fsnotify`, VFS), named pipes, mailslots, serial, IRP queues to `windevice`, kernel sockets |
| `Cm` | `cm/` | Registry tree, keys/values, atomic snapshot saves (`ntos-save`) |
| `Ps` / `Se` | `ps/`, `se/` | Processes, threads, APCs, security tokens, ACLs (`access_process_vm`, `do_exit` cleanup) |
| `Mm` | `mm/` | Memory sections + `ntimage` (`fs/ntimage.c`) for shared PE mappings |
| `dxg` / `Dbgk` / `Lpc` | `dxg/`, `dbgk/`, `lpc/` | `d3dkmt`, Windows debugging registers, console/ALPC |

- **Dedicated Syscall Table (`0x0F00–0x0F05`, kernel patch `0008`):**
  - `0x0F00` (`3840`): `nt_hello` — binds a task/thread as an NT thread (verified in root namespaces so WSL containers cannot escape into NT)
  - `0x0F01` (`3841`): `nt_call` — executes the NT executive request directly in the calling thread
  - `0x0F02` (`3842`): `nt_send_fd` — passes file descriptors to kernel (`fget`)
  - `0x0F03` (`3843`): `nt_receive_fd` — installs file descriptors directly (`fd_install`)
  - `0x0F04` (`3844`): `nt_boot` — starts the in-kernel NT executive from `arctic-init`
  - `0x0F05` (`3845`): `nt_admin` — registry flush, process tree, lock contention stats, shutdown
- **Direct Kernel Mechanisms:** Replaces user-space `epoll` with `vfs_poll` + `hrtimer`, `sendmsg`/`recvmsg` SCM_RIGHTS with direct `fget`/`fd_install`, `ptrace` with `access_process_vm`, `inotify` with `fsnotify`, and child-process registry writes with atomic `ntos-save` kernel workqueues.

### 2. `win32k`: Windows USER Inside the Kernel (`kernel/drivers/win32k/`)
- Syscall table **`0x1000–0x1003` (`4096–4099`, kernel patch `0007`)** mirrors Windows' `win32k.sys` second service table (`win32k_hello`, `win32k_call`, etc.).
- Handles all 111 `USER` handlers (`window.c`, `queue.c`, `winstation.c`, `clipboard.c`, `atom.c`, `hook.c`, `class.c`), sharing `desktop_shm` and `queue_shm` pages read-only with user processes and `dwm.exe`.
- Measured `ntbench` latency (`win32k` vs old `wineserver`, VM 4 vCPU, median µs):
  - `CreateWindowEx + DestroyWindow`: **609 µs** vs 1311 µs
  - `SetWindowPos` (p99): **58 µs (149 µs)** vs 85 µs (2090 µs)
  - `PostMessage + PeekMessage`: **8.0 µs** vs 9.2 µs

### 3. `ntimage` & Case-Insensitive NTFS `dcache`
- **`ntimage` (`0006`, `fs/ntimage.c`):** Maps unaligned PE executables/DLLs (e.g., 288 MB `chrome.dll` or Electron apps) once in the kernel page cache across all processes.
- **NTFS `ci_dcache` (`0009`):** Case-insensitive dentry hashing and lookup in the Linux NTFS driver using the volume upcase table, bringing mismatched-case `GetFileAttributes` latency in VM from ~36.9 µs down to ~14.6 µs without user-space directory scans.

---

## Windows API → Kernel / Driver Bridge

| Windows API / Component | Arctic Implementation | Underlying Mechanism |
|---|---|---|
| NT Executive (`Ob/Ke/Io/Cm/Ps/Se/Mm`) | **`ntos` in kernel** | Syscalls `0x0F00–0x0F05`, VFS, `ntsync`, `ntimage` |
| `USER` (windows, messages, hooks, clipboard) | **`win32k` in kernel** | Syscalls `0x1000–0x1003`, `desktop_shm`, `ntsync` |
| `ChangeDisplaySettingsEx`, `GDI` | `win32u` → `dwm.exe` (PE) | Atomic DRM/KMS, Vulkan |
| `D3D8–12`, `DXGI` | DXVK, vkd3d-proton (custom patches) | Vulkan (`anv`, `radv`, NVIDIA) |
| `SendInput`, `Raw Input` | `csrss.exe` → `win32k` | `libinput`, `evdev` |
| `XInput`, `DirectInput`, `HID` | `winbus.sys`, `winhid.sys`, `winxinput.sys` | `hidraw`, `evdev` |
| `WASAPI`, `DirectSound`, `XAudio2` | `mmdevapi` | ALSA |
| `WLAN API` / `Bluetooth API` | `wlanapi` / `winbth.sys` | `iwd` (`nl80211`) / kernel HCI sockets |
| `WinHvPlatform` | `winhvplatform.dll` | `/dev/kvm` |

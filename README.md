<div align="center">
  <img src="site/assets/arctic-logo.png" alt="Project Arctic Logo" width="96" />
  <h1>Project Arctic</h1>
  <p><strong>No <code>wineserver</code>. Native Windows PE Execution. Full Windows NT Executive (<code>ntos</code> + <code>win32k</code>) Inside the OS Kernel.</strong></p>

  <p>
    <a href="https://77450danik.github.io/project-arctic/"><img src="https://img.shields.io/badge/Website-77450danik.github.io-0078d4?style=flat-square" alt="Website" /></a>
    <a href="https://github.com/77450danik/project-arctic/releases/tag/dev"><img src="https://img.shields.io/github/v/release/77450danik/project-arctic?include_prereleases&label=Dev%20Build&style=flat-square" alt="Dev Build" /></a>
    <a href="https://huggingface.co/blastforce/arctic"><img src="https://img.shields.io/badge/ISO-Hugging%20Face-ffd21e?style=flat-square" alt="ISO on Hugging Face" /></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-LGPL--2.1%2B%20%2F%20GPL--2.0-blue?style=flat-square" alt="License" /></a>
    <img src="https://img.shields.io/badge/Arch-x86__64%20(UEFI%20%26%20BIOS)-informational?style=flat-square" alt="Architecture" />
    <img src="https://img.shields.io/badge/Status-Pre--Alpha-orange?style=flat-square" alt="Pre-Alpha" />
  </p>

  <p>
    <a href="#the-breakthrough-zero-wineserver">Why It's Unique</a> ·
    <a href="#system-architecture">Architecture</a> ·
    <a href="#screenshots">Screenshots</a> ·
    <a href="#try-arctic-live-usb--iso--qemu">Try Arctic</a> ·
    <a href="docs/en/README.md">English Docs</a> ·
    <a href="docs/ntos.md">ntos (UA)</a>
  </p>
</div>

---

> **Pre-Alpha Notice:** Project Arctic is in active **pre-alpha** development (first alpha releases planned after March 2027). Many apps and games already run on real hardware and QEMU, while other areas are still under active development.

**Project Arctic** is a next-generation hybrid PC operating system where **there is no `wineserver` daemon at all**. Every Windows `.exe` / `.dll` runs **natively as a PE binary**, and **every Windows NT kernel API and executive subsystem (`ntos` + `win32k` + `ntimage` + `ntsync`) executes directly inside the OS kernel** via dedicated NT system call tables (`0x0F00` and `0x1000`), paired with a PE-native **`dwm.exe` compositor on DRM/KMS + Vulkan**, an **NTFS `C:` drive**, and **no X11 or Wayland desktop**.

<div align="center">
  <img src="site/assets/hero-start-dark.webp" alt="Project Arctic Desktop and Start Menu (Dark Mode)" width="880" />
</div>

---

## The Breakthrough: Zero `wineserver`

Traditional compatibility layers run a single-threaded user-space daemon (`wineserver`) over Unix sockets, turning every Windows kernel/windowing operation into IPC round-trips and process wakeups.

**Project Arctic eliminates `wineserver` completely:**

| Concept | Linux + Wine / Proton | Project Arctic |
|---|---|---|
| **NT Kernel / Executive** | User-space `wineserver` process over sockets | **No `wineserver`.** Full NT executive (`ntos`: `Ob`, `Ke`, `Io`, `Cm`, `Ps`, `Se`, `Mm`, `Dbgk`, `Lpc`, `dxg`, `afd`) + `win32k` run **inside the OS kernel** (`kernel/drivers/ntos`, `kernel/drivers/win32k`) |
| **Syscall Execution** | Socket IPC + wakeup to another process | Native kernel syscalls **`0x0F00–0x0F05` (`ntos`)** and **`0x1000–0x1003` (`win32k`)** executed directly in the calling thread |
| **Windows Apps** | Translated through external server + prefixes | **All Windows PE apps run natively** in one NT world: one `C:` (**NTFS**), one Registry, one `CreateProcess` path |
| **Display & Compositor** | X11 or Wayland desktop compositor → Wine | **No X11/Wayland desktop.** PE-native `dwm.exe` owns DRM/KMS directly and composites via **Vulkan** |
| **Executable Sections** | Per-process duplicate mappings for unaligned DLLs | **`ntimage`** in kernel maps PE sections once across processes |
| **Case-Insensitive NTFS** | User-space directory scans on case mismatch | **In-kernel NTFS upcase `dcache`** (`0009`), just like Windows |
| **Linux Visibility** | Full Linux desktop/shell visible | **Linux is invisible** (drivers/hardware layer only). Linux CLI tools live inside isolated **WSL containers** |

---

## System Architecture

```text
┌─────────────────────────────────────────────────────────────────────────┐
│ NATIVE PE APPS    Chrome · Electron IDEs (VS Code) · Discord · Spotify  │
│                   Games (DXVK / vkd3d-proton) · PowerShell 7 · Git      │
├─────────────────────────────────────────────────────────────────────────┤
│ WINDOWS SHELL     startui (Win11 taskbar, Start, search, widgets) +     │
│                   ReactOS shell components (explorer, Control Panel)    │
│                   taskmgr · WordPad (DOCX) · Paint · Photos · Snipping  │
├─────────────────────────────────────────────────────────────────────────┤
│ SYSTEM PROCESSES  wininit · csrss (libinput → win32k) · dwm (KMS/Vulkan)│
│ (Native PE)       services · svchost · lsass · winlogon · windevice     │
├─────────────────────────────────────────────────────────────────────────┤
│ USER-MODE NT API  ntdll · kernel32 · user32 · win32u · gdi32 · DXVK ·   │
│                   vkd3d-proton · direct syscalls into ntos & win32k     │
├─────────────────────────────────────────────────────────────────────────┤
│ IN-KERNEL NT      ntos (0x0F00..0x0F05): Ob · Ke · Io · Cm · Ps · Se ·  │
│ (NO WINESERVER)   Mm · Dbgk · Lpc · dxg · afd                           │
│                   win32k (0x1000..0x1003): USER windows, queues, hooks  │
│                   ntimage (PE section cache) · ntsync · NTFS ci_dcache  │
├─────────────────────────────────────────────────────────────────────────┤
│ LINUX KERNEL      Mainline 7.2.6 hardware/driver layer: DRM/KMS · ALSA ·│
│ & INVISIBLE HOST  nl80211 · KVM · USB/PCI · arctic-init · iwd · WSL     │
└─────────────────────────────────────────────────────────────────────────┘
```

### Core Kernel & System Innovations
- **Full `ntos` Executive in the Kernel (`kernel/drivers/ntos`):** Mirrors `ntoskrnl` subsystems (`ob/`, `ke/`, `io/`, `cm/`, `ps/`, `se/`, `mm/`, `dbgk/`, `lpc/`, `dxg/`, `ex/`, `afd/`). Processes call directly into syscalls `0x0F00–0x0F05` (`nt_hello`, `nt_call`, `nt_send_fd`, `nt_receive_fd`, `nt_boot`, `nt_admin`) in their own kernel thread context (`struct ntos_ctx`), with atomic refcounts, lock stats, and snapshot-based atomic registry saves (`ntos-save`). *(Fallback switch `arctic.ntos=0` exists solely for A/B debugging.)*
- **In-Kernel `win32k` (`kernel/drivers/win32k`):** Implements all 111 `USER` handlers (`window.c`, `queue.c`, `winstation.c`, `clipboard.c`, `atom.c`, `hook.c`, `class.c`) on syscall table `0x1000–0x1003`, sharing `desktop_shm` and `queue_shm` read-only with user apps and `dwm.exe`, with kernel-triggered `ntsync` queue wakeups.
- **Direct KMS + Vulkan `dwm.exe`:** Atomic KMS modesetting, Independent Flip for fullscreen games, VRR, hardware cursor, acrylic window blur/shadows, taskbar thumbnails, and GPU-scaled non-native resolutions.
- **Windows-Grade Memory & Storage:** `ntimage` shared PE image mapping in kernel, `zram` + `C:\pagefile.sys`, KSM deduplication (`SCHED_IDLE` so games never lose CPU), `win32u` VRAM eviction (`VidMm`) for discrete GPUs, and in-kernel case-insensitive NTFS `dcache` (`0009`).
- **Windows Boot & Rollback:** `shim` (Secure Boot with `ARCTIC.cer`) → `Limine` → `bootanim` (seamless ACPI BGRT vendor logo + Win11 spinner) → `arctic-init`, plus atomic updates with `Arctic, undo the last update`.

---

## Screenshots

| File Explorer (Tabs & NTFS `C:`) | Snap & Vulkan `dwm.exe` |
|---|---|
| ![File Explorer](site/assets/explorer-tabs.webp) | ![Snap Multitasking](site/assets/multitask-dark.webp) |

| Light Mode & Personalization | PowerShell 7 & `winver` |
|---|---|
| ![Personalization Light](site/assets/personalize-light.webp) | ![PowerShell and Winver](site/assets/pwsh-winver.webp) |

| Task Manager (~0.8 GB Idle in VM) | Chrome Default Browser |
|---|---|
| ![Task Manager](site/assets/taskmgr-perf.webp) | ![Chrome](site/assets/chrome-browser.webp) |

---

## Tested Software & Games

Verified on real hardware (i7-7700HQ, Intel HD 630 + GTX 1050, 16 GB RAM) and/or QEMU:
- **Games & Graphics:** Steam, Counter-Strike 2 (DXVK), WebGPU in Chrome (vkd3d-proton), built-in `gameosd` FPS/telemetry overlay & CPU/GPU tuning panel.
- **Apps & Dev Tools:** Google Chrome (default), VS Code, Discord, Spotify, Logitech G HUB, PowerShell 7, Git, Rufus (raw USB flashing works from inside Arctic VM), built-in WordPad (`DOCX`/`RTF`/`ODT`/`TXT`), Paint, Photos, Snipping Tool.

---

## Try Arctic (Live USB / ISO / QEMU)

### 1. Download Images
- **Website (latest build + SHA-256):** [77450danik.github.io/project-arctic](https://77450danik.github.io/project-arctic/)
- **Direct ISO (`arctic.iso`):** [Hugging Face (`blastforce/arctic`)](https://huggingface.co/blastforce/arctic)
- **GitHub Releases (`arctic-usb.img.xz` & split `arctic.iso`):** [Releases (`dev`)](https://github.com/77450danik/project-arctic/releases/tag/dev)
- **Windows USB Tool:** [Arctic USB Creator (`ArcticUsbCreator.exe`)](https://github.com/77450danik/project-arctic/releases/tag/usb-creator-1.0)

### 2. Boot on Real Hardware (Live USB with Persistence)
Write `arctic-usb.img.xz` directly to a USB stick using **Arctic USB Creator**, **Rufus**, **balenaEtcher**, or `xzcat arctic-usb.img.xz | dd of=/dev/sdX bs=4M status=progress`.
- Supports **UEFI** (including Secure Boot — enroll `ARCTIC.cer` via MokManager on first boot) and **BIOS/CSM**.
- Your `C:` NTFS partition persists changes across reboots and automatically expands to fill the USB stick on first boot.
- Hold a key during the first second of boot to open Limine (`Arctic, undo the last update` / `Arctic, nothing saved`).

### 3. Boot in QEMU (from Windows or Linux)
Download the latest CI ISO into `out/arctic.iso` on Windows with [`tools/get-iso.ps1`](tools/get-iso.ps1) and launch via [`tools/vm-test.py`](tools/vm-test.py):
```powershell
python tools/vm-test.py out/arctic.iso --uefi --keep
```

---

## Repository Layout

| Directory | Contents |
|---|---|
| [`kernel/`](kernel) | Linux `7.2.6` config, 10 kernel patches (`kernel/patches/`), and in-kernel NT drivers: **`ntos/`** (`ob`, `ke`, `io`, `cm`, `ps`, `se`, `mm`, `dbgk`, `lpc`, `dxg`, `afd`) and **`win32k/`** |
| [`runtime/`](runtime) | User-mode NT DLLs/subsystems (based on Wine 11.18 + 144 patches + 60 custom Arctic modules), ReactOS shell patches (123), default Windows 11 registry |
| [`host/`](host) | `/init`, `arctic-init` (PID 1), `bootanim`, `arctic-lxss` (WSL), `arctic-volume`, `arctic-smbd`, BSOD screen |
| [`image/`](image) | Bootloader configs (`Limine`), EFI signing, image layout |
| [`ci/`](ci) | Automated Arch Linux container build scripts for kernel, runtime, ReactOS, DXVK, vkd3d-proton, and ISO/USB images |
| [`tests/`](tests) | Automated QEMU VM test scenarios (`tests/vm/`) and `ntbench` microbenchmarks (`tests/tools/`) |
| [`docs/`](docs) | Architecture & engineering logs ([English Docs](docs/en/README.md) · [`ntos.md` (UA)](docs/ntos.md) · [`PLAN.md` (UA)](docs/PLAN.md)) |
| [`site/`](site) | GitHub Pages static website |

---

## Licensing & Open Source Policy

**All original Project Arctic code, in-kernel `ntos`/`win32k` drivers, kernel/runtime/ReactOS patches, host daemons, and build infrastructure are 100% open source** under [**LGPL-2.1+**](LICENSE) (and **GPL-2.0** for Linux kernel modules/patches).

Like mainstream Linux distributions (Ubuntu, Fedora/Nobara, Pop!_OS, SteamOS), **prebuilt `arctic.iso` / `arctic-usb.img` images** bundle certain third-party proprietary or vendor-licensed binaries (such as NVIDIA GPU drivers/firmware, hardware microcode, Google Chrome, and Windows-redistributable components) solely so hardware and apps work out of the box — **they are closed-source only because Project Arctic is not their author**, not because Arctic itself is closed. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the full component breakdown.

---

## Contributing & Community

Contributions, hardware boot reports, app/game compatibility reports, and kernel/NT PRs are very welcome!
- Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a PR.
- Open a [Compatibility / Hardware Report](https://github.com/77450danik/project-arctic/issues/new/choose) or join [GitHub Discussions](https://github.com/77450danik/project-arctic/discussions).

> *Project Arctic is an independent open-source project and is not affiliated with Microsoft Corporation.*

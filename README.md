<div align="center">
  <img src="site/assets/arctic-logo.png" alt="Project Arctic Logo" width="96" />
  <h1>Project Arctic</h1>
  <p><strong>A Hybrid Windows-Compatible Operating System Built on an NT Core Inside the Linux Kernel</strong></p>

  <p>
    <a href="https://77450danik.github.io/project-arctic/"><img src="https://img.shields.io/badge/Website-77450danik.github.io-0078d4?style=flat-square" alt="Website" /></a>
    <a href="https://github.com/77450danik/project-arctic/releases/tag/dev"><img src="https://img.shields.io/github/v/release/77450danik/project-arctic?include_prereleases&label=Dev%20Build&style=flat-square" alt="Dev Build" /></a>
    <a href="https://huggingface.co/blastforce/arctic"><img src="https://img.shields.io/badge/ISO-Hugging%20Face-ffd21e?style=flat-square" alt="ISO on Hugging Face" /></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-LGPL--2.1%2B%20%2F%20GPL--2.0-blue?style=flat-square" alt="License" /></a>
    <img src="https://img.shields.io/badge/Arch-x86__64%20(UEFI%20%26%20BIOS)-informational?style=flat-square" alt="Architecture" />
    <img src="https://img.shields.io/badge/Status-Pre--Alpha-orange?style=flat-square" alt="Pre-Alpha" />
  </p>

  <p>
    <a href="#why-arctic-is-different">Architecture</a> ·
    <a href="#screenshots">Screenshots</a> ·
    <a href="#try-arctic-live-usb--iso--qemu">Try Arctic</a> ·
    <a href="#tested-software--games">Compatibility</a> ·
    <a href="docs/en/README.md">English Docs</a> ·
    <a href="docs/PLAN.md">Документація (UA)</a>
  </p>
</div>

---

> **Pre-Alpha Notice:** Project Arctic is in active **pre-alpha** development (first alpha releases planned after March 2027). Many features and apps already run on real hardware and QEMU, while others are still under development or may be unstable.

**Project Arctic** is a next-generation hybrid PC operating system where **Linux provides the hardware drivers and kernel foundation**, while **everything the user and applications see is a single unified Windows NT environment** — including **in-kernel NT subsystems (`win32k`, `ntimage`, `ntsync`)**, a PE-native **`dwm.exe` compositor running directly on DRM/KMS + Vulkan**, an **NTFS `C:` drive**, and a **Windows 11-style shell** — with **no X11, no Wayland desktop, no Wine prefixes, and ~0.8–1.0 GB real RAM usage after boot**.

<div align="center">
  <img src="site/assets/hero-start-dark.webp" alt="Project Arctic Desktop and Start Menu (Dark Mode)" width="880" />
</div>

---

## Why Arctic Is Different

Arctic is **not** a Linux distribution with a desktop environment and a Wine launcher on top.

| Concept | Typical Linux + Wine / Proton | Project Arctic |
|---|---|---|
| **Display stack** | X11 or Wayland desktop compositor → Wine | **No X11/Wayland desktop.** `dwm.exe` (PE) owns DRM/KMS directly and composites via **Vulkan** |
| **Windowing (`USER`)** | Every window call crosses a socket to single-threaded `wineserver` | **`win32k` runs inside the Linux kernel** via syscalls `0x1000–0x1003` (`kernel/drivers/win32k`) |
| **Executable sections** | Per-process duplicate mappings for unaligned DLLs (e.g. `chrome.dll`) | **`ntimage`** in the Linux kernel maps PE image sections once across processes |
| **Environment** | Separate Wine prefixes per app/game + `Z:` Linux drive exposed | **One unified NT world**: one `C:` drive (**NTFS**), one Registry, one `CreateProcess` path |
| **Linux visibility** | Full Linux userland visible; Linux shell by default | **Linux is invisible** (`arctic-init`, `udevd`, `iwd`). Linux tools live in isolated **WSL containers** |
| **Hardware & Gaming** | Manual driver/tweaking setup | Out-of-the-box Intel/AMD/NVIDIA, Wi-Fi, audio, DXVK, vkd3d-proton, FPS overlay, GPU/CPU tuning |

---

## System Architecture

```text
┌─────────────────────────────────────────────────────────────────────────┐
│ APPLICATIONS      Chrome · Electron IDEs (VS Code) · Discord · Spotify  │
│                   Games (DXVK / vkd3d-proton) · PowerShell 7 · Git      │
├─────────────────────────────────────────────────────────────────────────┤
│ SHELL             startui (Win11 taskbar, Start, search, widgets) +     │
│                   ReactOS components (explorer, shell32, Control Panel) │
│                   taskmgr · WordPad (DOCX) · Paint · Photos · Snipping  │
├─────────────────────────────────────────────────────────────────────────┤
│ SYSTEM PROCESSES  wininit · csrss (libinput → USER) · dwm (KMS/Vulkan)  │
│ (PE binaries)     services · svchost · lsass · winlogon · windevice     │
├─────────────────────────────────────────────────────────────────────────┤
│ NT RUNTIME        Wine 11.18 + 144 Arctic patches + 60 custom modules   │
│                   ntdll · kernel32 · user32 · win32u · DXVK · vkd3d     │
├─────────────────────────────────────────────────────────────────────────┤
│ BRIDGE MODULES    winewayland.drv (Arctic) · dwmcore · winebth.sys ·    │
│ (Original code)   winhvplatform (KVM) · wlanapi (iwd) · nvcuda          │
├─────────────────────────────────────────────────────────────────────────┤
│ INVISIBLE HOST    arctic-init (PID 1) · wineserver/ntexec · udevd ·     │
│                   iwd · arctic-lxss (WSL) · arctic-smbd · Mesa · NVIDIA │
├─────────────────────────────────────────────────────────────────────────┤
│ LINUX KERNEL      Mainline 7.2.6 + 7 Arctic patches + custom drivers:   │
│                   win32k (USER) · ntimage · ntsync · NTFS · DRM/KMS     │
└─────────────────────────────────────────────────────────────────────────┘
```

### Key Technical Highlights (Implemented Today)
- **In-Kernel `win32k` (`kernel/drivers/win32k`):** 111 USER handlers (`window.c`, `queue.c`, `winstation.c`, `clipboard.c`, `atom.c`, `hook.c`, `class.c`) moved into the Linux kernel via syscalls `0x1000–0x1003`, sharing `desktop_shm` and `queue_shm` read-only with user processes and `dwm.exe`. Toggleable back via `arctic.win32k=0` on the kernel command line.
- **Direct KMS + Vulkan `dwm.exe`:** Atomic KMS modesetting, Independent Flip for fullscreen games, VRR, hardware cursor, acrylic window blur/shadows, taskbar thumbnails, and GPU-scaled non-native resolutions (e.g., 4:3 games).
- **Windows-Grade Memory Behavior:** `ntimage` shared PE image mapping in kernel, `zram` compression, `C:\pagefile.sys` on internal disk installs, KSM page deduplication (`SCHED_IDLE` so games never lose CPU), and **VidMm VRAM eviction** in `win32u` for discrete GPUs.
- **Boot & Updates Like Windows:** `shim` (Secure Boot with `ARCTIC.cer`) → `Limine` → `bootanim` (preserving firmware ACPI BGRT vendor logo + Windows 11 spinner) → `arctic-init`, plus staged atomic updates with rollback (`Arctic, undo the last update`).
- **WSL & Host Isolation:** `wsl` / `bash.exe` run inside isolated user/mount/PID namespaces (`arctic-lxss`). Host root access on a live machine requires `hamam.exe` (UAC + password).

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
- **Games & Graphics:** Steam, Counter-Strike 2 (DXVK), WebGPU in Chrome (vkd3d-proton), DXVK / vkd3d-proton, built-in `gameosd` FPS/telemetry overlay & power tuning panel.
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
| [`kernel/`](kernel) | Linux kernel `7.2.6` config, 7 patches (`kernel/patches/`), and custom drivers (`win32k`, etc.) |
| [`runtime/`](runtime) | Wine `11.18` patches (144), custom Arctic Win32/NT modules (60), ReactOS patches (123), default Windows 11 registry |
| [`host/`](host) | `/init`, `arctic-init` (PID 1), `bootanim`, `arctic-lxss` (WSL), `arctic-volume`, `arctic-smbd`, BSOD screen |
| [`image/`](image) | Bootloader configs (`Limine`), EFI signing, image layout |
| [`ci/`](ci) | Automated Arch Linux container build scripts for kernel, Wine, ReactOS, DXVK, vkd3d-proton, and ISO/USB images |
| [`tests/`](tests) | Automated QEMU VM test scenarios (`tests/vm/`) and `ntbench` microbenchmarks (`tests/tools/`) |
| [`docs/`](docs) | Detailed architecture & engineering logs ([English Docs](docs/en/README.md) · [Ukrainian Docs](docs/PLAN.md)) |
| [`site/`](site) | GitHub Pages static website |

---

## Licensing & Open Source Policy

**All original Project Arctic code, kernel patches/drivers, Wine/ReactOS patches, host daemons, and build infrastructure are 100% open source** under [**LGPL-2.1+**](LICENSE) (and **GPL-2.0** for Linux kernel modules/patches).

Like mainstream Linux distributions (Ubuntu, Fedora/Nobara, Pop!_OS, SteamOS), **prebuilt `arctic.iso` / `arctic-usb.img` images** bundle certain third-party proprietary or vendor-licensed binaries (such as NVIDIA GPU drivers/firmware, hardware microcode, Google Chrome, and Windows-redistributable components) solely so hardware and apps work out of the box — **they are closed-source only because Project Arctic is not their author**, not because Arctic itself is closed. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the full component breakdown.

---

## Contributing & Community

Contributions, hardware boot reports, app/game compatibility reports, and kernel/Wine PRs are very welcome!
- Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a PR.
- Open a [Compatibility / Hardware Report](https://github.com/77450danik/project-arctic/issues/new/choose) or join [GitHub Discussions](https://github.com/77450danik/project-arctic/discussions).

> *Project Arctic is an independent open-source project and is not affiliated with Microsoft Corporation.*

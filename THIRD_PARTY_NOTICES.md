# Third-Party & Licensing Notices

All original code, patches, kernel drivers, host services, and build scripts authored for **Project Arctic** are **100% open source**:

- **Project Arctic runtime, Windows-side system processes, bridge modules, shell (`startui`), host daemons (`arctic-init`, `arctic-lxss`, `arctic-volume`, `arctic-smbd`), and Wine patches:** GNU Lesser General Public License v2.1 or later (**LGPL-2.1+**), matching Wine.
- **Linux kernel patches and kernel modules** (including `win32k` / `ntimage` integrations): **GPL-2.0** (with `win32k` handlers derived from `wineserver` under **LGPL-2.1+** / GPL-2.0-compatible terms).
- **ReactOS shell/system patches:** **GPL-2.0+ / LGPL-2.1+** matching upstream ReactOS components.

---

## Prebuilt Images (`arctic.iso` & `arctic-usb.img`)

Like mainstream Linux distributions (Ubuntu, Fedora/Nobara, Pop!_OS, SteamOS), prebuilt Project Arctic live/USB images bundle certain **third-party, redistributable, or proprietary components** so the OS works out of the box on modern PC hardware without manual setup. These components are closed-source **only because Project Arctic is not their author**, not because Arctic itself is proprietary:

| Component | Upstream / Vendor | License / Status | Why Included |
|---|---|---|---|
| **Linux Kernel** | kernel.org | GPL-2.0 | Hardware drivers, scheduling, KVM, NTFS, DRM/KMS, ALSA, networking |
| **Wine 11.18** | WineHQ | LGPL-2.1+ | NT user-space runtime, Win32 APIs, WoW64 |
| **ReactOS components** | ReactOS Project | GPL-2.0+ / LGPL-2.1+ | `explorer`, `shell32`, `browseui`, Control Panel applets |
| **DXVK** | doitsujin/dxvk | zlib/libpng | Direct3D 8/9/10/11 & DXGI over Vulkan |
| **vkd3d-proton** | HansKristian-Work/vkd3d-proton | LGPL-2.1 | Direct3D 12 over Vulkan |
| **Mesa** | Mesa 3D | MIT | Intel (`anv`), AMD (`radv`), and software (`llvmpipe`) Vulkan/GL drivers |
| **NVIDIA drivers & userspace** | NVIDIA Corporation | Proprietary (NVIDIA License) | Out-of-the-box NVIDIA GPU support (`dwm.exe` Vulkan composition, DXVK, CUDA) |
| **Hardware firmware (`linux-firmware`)** | Various hardware vendors | Vendor redistributable firmware licenses | Wi-Fi (`iwd`), Bluetooth, GPU microcode |
| **Google Chrome** | Google LLC | Proprietary freeware / Chrome Terms | Preinstalled default web browser |
| **PowerShell 7 / Git / .NET / Win32 redistributables** | Microsoft / Git for Windows / upstream | MIT / Microsoft Redistributable Terms | Built-in developer CLI and Windows runtime compatibility |
| **Shim & Limine** | Debian/rhboot (shim), Limine | BSD-2-Clause | UEFI Secure Boot chain (`shimx64.efi`) and bootloader (`Limine`) |

If you build Project Arctic from source (`docs/build.md` / `docs/en/BUILD.md`), all Arctic components, patches, and build scripts in this repository are open source.


# Project Arctic Documentation (English)

Welcome to the English documentation for **Project Arctic** — a hybrid PC operating system with **no `wineserver`**, **native Windows PE execution**, and **full Windows NT kernel subsystems (`ntos` + `win32k` + `ntimage` + `ntsync`) inside the Linux 7.2.6 kernel**, paired with a PE-native **Vulkan `dwm.exe` compositor** and a **Windows 11-style shell**.

> The primary engineering logs in Ukrainian live in [`docs/ntos.md`](../ntos.md), [`docs/win32k.md`](../win32k.md), and [`docs/PLAN.md`](../PLAN.md).

## Index

- [**Architecture & In-Kernel NT (`ARCHITECTURE.md`)**](ARCHITECTURE.md) — How Arctic eliminates `wineserver`, runs `ntos` (`0x0F00`) and `win32k` (`0x1000`) inside the kernel, composites via `dwm.exe` on DRM/KMS + Vulkan, and optimizes memory/NTFS.
- [**Installation & Real Hardware (`INSTALL.md`)**](INSTALL.md) — Live USB persistence, dual-booting alongside Windows on an internal SSD, Secure Boot (`ARCTIC.cer`), and rollback.
- [**Building from Source (`BUILD.md`)**](BUILD.md) — GitHub Actions CI pipeline and local WSL incremental builds (`arctic-build`, `arctic-ros`).
- [**Third-Party & Licensing Notices (`../../THIRD_PARTY_NOTICES.md`)**](../../THIRD_PARTY_NOTICES.md) — Open-source licenses for Arctic code vs. vendor components shipped in prebuilt images.

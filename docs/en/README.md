# Project Arctic Documentation (English)

Welcome to the English documentation for **Project Arctic** — a hybrid operating system combining the **Linux kernel (7.2.6)** with an **in-kernel & user-space Windows NT runtime**, a **PE-native Vulkan `dwm.exe` compositor**, and a **Windows 11-style shell**.

> The primary engineering log in Ukrainian is maintained in [`docs/PLAN.md`](../PLAN.md) alongside topic-specific notes in [`docs/`](../).

## Index

- [**Architecture & Current State (`ARCHITECTURE.md`)**](ARCHITECTURE.md) — How Arctic boots, `win32k` in the Linux kernel, `dwm.exe` on DRM/KMS + Vulkan, NT fast paths, memory management, and benchmarks.
- [**Installation & Real Hardware (`INSTALL.md`)**](INSTALL.md) — Live USB persistence, dual-booting alongside Windows on an internal SSD, Secure Boot (`ARCTIC.cer`), and rollback.
- [**Building from Source (`BUILD.md`)**](BUILD.md) — GitHub Actions CI pipeline, local WSL incremental builds (`arctic-build`, `arctic-ros`), and how Arctic isolates Wine/ReactOS naming.
- [**Third-Party & Licensing Notices (`../../THIRD_PARTY_NOTICES.md`)**](../../THIRD_PARTY_NOTICES.md) — Open-source licenses for Arctic code vs. vendor components shipped in prebuilt images.

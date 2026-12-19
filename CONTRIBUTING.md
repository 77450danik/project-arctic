# Contributing to Project Arctic

Thank you for your interest in **Project Arctic**! Because Arctic spans the Linux kernel, Wine, ReactOS, custom Win32 system processes, and hardware testing, contributions in the form of **hardware boot reports**, **Windows app/game compatibility reports**, **documentation**, and **code/patches** are all super valuable.

## Ways to Contribute

1. **Test on Real Hardware or QEMU**
   - Boot `arctic-usb.img.xz` or `arctic.iso` and share what works or fails using the [Hardware / Compatibility Report](https://github.com/77450danik/project-arctic/issues/new/choose) templates.
   - Include logs from `C:\Windows\Logs\Arctic\` (`kernel.log`, `host.log`, `nt.log`, or `hang-*.txt`) when reporting bugs.
2. **Kernel, Wine, & System Modules**
   - Keep changes aligned with Arctic's design invariants in [`docs/PLAN.md`](docs/PLAN.md) / [`docs/en/ARCHITECTURE.md`](docs/en/ARCHITECTURE.md):
     - One unified NT world (`C:` NTFS, one registry, no per-app prefixes).
     - Fix Arctic rather than modifying Windows applications.
     - Test windowing/NT changes in QEMU (`python tools/vm-test.py`) before submitting.
     - Preserve fallback switches for major kernel subsystems (e.g., `arctic.win32k=0`).
3. **Documentation & Translations**
   - Help expand [`docs/en/`](docs/en/README.md) or improve hardware/compatibility guides.

## Licensing Agreement

By submitting a pull request, you agree to license your contributions under the license of the area you modify:
- **LGPL-2.1+** for Arctic runtime, Win32 system processes, bridge modules, and Wine patches ([`LICENSE`](LICENSE)).
- **GPL-2.0** for Linux kernel patches and kernel modules.
- **GPL-2.0+ / LGPL-2.1+** for ReactOS shell/system patches.


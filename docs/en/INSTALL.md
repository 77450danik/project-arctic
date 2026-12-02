# Installing & Running Project Arctic

> Summarized from [`docs/boot.md`](../boot.md) and [`docs/install.md`](../install.md).

## 1. Images Provided

| Artifact | Purpose | Persistence |
|---|---|---|
| `arctic-usb.img.xz` | Bootable USB image (MBR: 500 MB FAT32 EFI + NTFS `C:`) | **Persistent** — writes to `C:` are saved; expands to full stick on first boot |
| `arctic.iso` | Optical/VM Live ISO | **Non-persistent** — all changes stay in RAM |

---

## 2. Live USB Setup

1. Download `arctic-usb.img.xz` from [GitHub Releases (`dev`)](https://github.com/77450danik/project-arctic/releases/tag/dev) or use **Arctic USB Creator** (`ArcticUsbCreator.exe`) on Windows.
2. Flash the image directly (do **not** extract `.xz` first if using Rufus or balenaEtcher; on Linux use `xzcat arctic-usb.img.xz | sudo dd of=/dev/sdX bs=4M status=progress`).
3. Boot from USB (UEFI or BIOS/CSM).
   - **Secure Boot:** Keep Secure Boot enabled if desired. On first boot on a PC, `shim` opens **MokManager**: select *Enroll key from disk* → `ARCTIC.cer` → *Continue* → *Yes* → *Reboot*.
   - **Recovery / Live-only mode:** Hold a key during the first second of boot to reveal the Limine boot menu (`Arctic, undo the last update` or `Arctic, nothing saved`).

---

## 3. Running in QEMU (Windows / Linux)

On Windows, [`tools/get-iso.ps1`](../../tools/get-iso.ps1) downloads and joins the latest CI `arctic.iso` into `out/arctic.iso`, and [`tools/vm-test.py`](../../tools/vm-test.py) boots it via QEMU + WHPX:

```powershell
python tools/vm-test.py out/arctic.iso --uefi --keep
```

Useful flags:
- `--usb` — test `out/arctic-usb.img` with a persistent QCOW2 overlay (`out/test-local/stick.qcow2`).
- `--sound` — attach HD Audio and USB audio outputs.
- `--monitors 2` — test multi-monitor `virtio-gpu` setups.
- `--append "arctic.win32k=0"` — fall back from in-kernel `win32k` to `wineserver` for A/B comparison.

---

## 4. Dual-Booting on an Internal SSD Alongside Windows

Arctic supports installation onto a dedicated GPT NTFS partition (`C:`) on an internal SSD alongside Windows 10/11, sharing the Windows EFI System Partition (`\EFI\Arctic\shimx64.efi`):
- Partitioning and install scripts live in `tools/windows/install-1-partition.ps1`, `tools/wsl/make-install-set.sh`, and `tools/windows/install-2-write.ps1`.
- In internal-disk mode (`ARCTIC_C=disk`), Arctic writes directly to NTFS without USB lazy-flush caching, enables a standard `C:\pagefile.sys`, and hides only the Arctic `C:` partition while leaving existing Windows/Data partitions mounted with drive letters.

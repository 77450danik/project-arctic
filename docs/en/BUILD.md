# Building Project Arctic from Source

> Summarized from [`docs/build.md`](../build.md) and [`.github/workflows/build.yml`](../../.github/workflows/build.yml).

Project Arctic uses **incremental, content-hashed builds** both in GitHub Actions CI and locally under WSL. Nothing is compiled twice if its inputs did not change.

## 1. GitHub Actions CI Pipeline

[`build.yml`](../../.github/workflows/build.yml) runs four parallel/staged jobs in Arch Linux and Ubuntu 22.04 containers:
1. **`kernel`**: Compiles Linux `7.2.6` with `kernel/patches/` and `kernel/drivers/` (`win32k`, etc.), cached by hash + `ccache`.
2. **`wine`**: Compiles Wine `11.18` with `runtime/wine/patches/` (144 patches) and `runtime/wine/modules/` (60 custom modules), running `ci/wine-names.pl` so runtime modules/registry expose Arctic/Windows-compatible names (`ntexec`, `ntloader`, `winbus.sys`, `Software\Arctic\Runtime`).
3. **`reactos`**: Builds ReactOS shell/system targets (`explorer`, `shell32`, `browseui`, `sysdm.cpl`, etc.) with `runtime/reactos/patches/`.
4. **`image`**: Builds `vkd3d-proton` and `DXVK`, packages the EROFS host image (`ci/build-rootfs.sh`), constructs the NTFS `C:` image (`ci/make-windows-img.sh`), signs Limine EFI binaries (`ci/sign-efi.sh`), produces `arctic.iso` + `arctic-usb.img`, runs a QEMU boot smoke test (`ci/smoke-test.sh`), and publishes to the `dev` release.

---

## 2. Local Incremental Builds (WSL on Windows)

Local builds use two WSL distributions (`arctic-build` on Arch Linux and `arctic-ros` on Ubuntu 22.04 for RosBE):

| Target | Command | Output |
|---|---|---|
| Wine | `wsl -d arctic-build -- bash tools/wsl/build-wine.sh` | `/root/arctic/out/wine` |
| Kernel | `wsl -d arctic-build -- bash tools/wsl/build-kernel.sh` | `/root/arctic/out/kernel` |
| ReactOS | `wsl -d arctic-ros -u root -- bash tools/wsl/build-reactos.sh` | `out/reactos` |
| ISO & USB Image | `hamam -d arctic-build -- bash tools/wsl/build-image.sh` | `out/arctic-local.iso`, `out/arctic-usb.img` |

If no local kernel was built, `build-image.sh` automatically pulls the kernel from the latest CI ISO.

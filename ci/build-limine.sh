#!/bin/bash
# Limine's x86-64 UEFI loader with Arctic's patches (runtime/limine), at the
# version they are made for (LIMINE_VERSION). It used to follow the limine
# package installed, and every update of Arch's package broke the patches
# (2026-11: 12.9.2 in one place, 12.11 in another, neither took both); the
# package's host tool still enrolls the config hash into it (sign-efi.sh),
# the same in all of 12.x. Arch's own build stops at a prompt on laptops
# whose firmware refuses TPM measurements.
# usage: build-limine.sh <out dir>  -> <out dir>/BOOTX64.EFI
# A build is kept in LIMINE_CACHE (default ~/.cache/arctic-limine) by
# version and patches, so it is made once.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEST=${1:?usage: build-limine.sh <out dir>}
VER=${LIMINE_VERSION:-12.9.6}  # both patches apply to 12.9.5 and 12.9.6
PATCHES=$(cat "$ROOT"/runtime/limine/*.patch | sha256sum | cut -c1-16)
CACHE=${LIMINE_CACHE:-$HOME/.cache/arctic-limine}/$VER-$PATCHES
mkdir -p "$DEST"

if [ ! -f "$CACHE/BOOTX64.EFI" ]; then
    command -v clang >/dev/null && command -v ld.lld >/dev/null && command -v nasm >/dev/null &&
        command -v make >/dev/null || pacman -S --noconfirm --needed clang lld llvm nasm make >/dev/null
    WORK=$(mktemp -d)
    trap 'rm -rf "$WORK"' EXIT
    curl -fsSL --retry 5 -o "$WORK/limine.tar.gz" \
        "https://github.com/limine-bootloader/limine/releases/download/v$VER/limine-$VER.tar.gz" ||
        curl -fsSL --retry 5 -o "$WORK/limine.tar.gz" \
            "https://codeberg.org/Limine/Limine/releases/download/v$VER/limine-$VER.tar.gz"
    tar -xzf "$WORK/limine.tar.gz" -C "$WORK"
    SRC="$WORK/limine-$VER"
    for patch in "$ROOT"/runtime/limine/*.patch; do
        echo "limine: applying $(basename "$patch")"
        patch -d "$SRC" -p1 --quiet < "$patch"
    done
    # clang takes TMP/TEMP before /tmp, and a shell started from Windows has
    # them as C:\ paths it cannot use
    (cd "$SRC" && unset TMP TEMP && export TMPDIR=/tmp && ./configure --enable-uefi-x86-64 >/dev/null && make -j"$(nproc)" >/dev/null)
    mkdir -p "$CACHE"
    cp "$SRC/bin/BOOTX64.EFI" "$CACHE/BOOTX64.EFI"
fi
cp "$CACHE/BOOTX64.EFI" "$DEST/BOOTX64.EFI"
echo "limine $VER with Arctic's patches: $DEST/BOOTX64.EFI"

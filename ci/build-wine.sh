#!/bin/bash
# Builds Wine: the upstream tag plus Arctic modules and patches, new WoW64
# (64-bit unix side only).
#
# CI runs it in a clean archlinux container with the ccache of the last run
# (CCACHE_DIR, kept by the workflow), so only what changed is compiled again.
# tools/wsl/build-wine.sh runs it locally with a persistent WINE_WORK, and
# then only what changed gets rebuilt: files are synced into the build tree by
# content, so an untouched file keeps its timestamp even when it was
# regenerated.
#
# Output: $WINE_OUT (default out/wine)/usr/{bin,lib/nt,share/nt}
set -euo pipefail

ROOT=${ARCTIC_ROOT:-$(cd "$(dirname "$0")/.." && pwd)}
TAG=$(cat "$ROOT/runtime/WINE_VERSION")
OUT=${WINE_OUT:-$ROOT/out/wine}
WORK=${WINE_WORK:-/tmp/winebuild}

if [ -z "${SKIP_DEPS:-}" ]; then
    source "$ROOT/ci/arch-prep.sh"
    pacman -Syu --noconfirm --needed base-devel git rsync mingw-w64-gcc ccache \
        freetype2 gnutls alsa-lib vulkan-icd-loader vulkan-headers systemd-libs libusb \
        wayland libxkbcommon libinput mesa libglvnd
fi

# Pristine upstream, fetched once per tag
if [ "$(cat "$WORK/upstream.tag" 2>/dev/null)" != "$TAG" ]; then
    rm -rf "$WORK"
    mkdir -p "$WORK"
    git clone --depth 1 --branch "$TAG" https://github.com/wine-mirror/wine.git "$WORK/upstream"
    echo "$TAG" > "$WORK/upstream.tag"
fi

# Arctic modules and patches on top of upstream (docs/M1-display.md).
# The trees belong to another user in containers; git must work in them anyway.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0='*'
rm -rf "$WORK/stage"
cp -a "$WORK/upstream" "$WORK/stage"
cd "$WORK/stage"
# a module with a .replace file stands instead of Wine's directory of that
# name (make_makefiles would list every source left in it): Task Manager
for marker in $(cd "$ROOT/runtime/wine/modules" && find . -name .replace); do
    rm -rf "./$(dirname "$marker")"
done
cp -a "$ROOT/runtime/wine/modules/." . && rm -f .keep
find . -name .replace -delete
for patch in "$ROOT"/runtime/wine/patches/*.patch; do
    [ -e "$patch" ] || continue
    echo "applying $(basename "$patch")"
    git apply --whitespace=nowarn "$patch"
done
# Wine's name off the registry, the versions of files and the Device Manager
perl "$ROOT/ci/wine-names.pl" .
perl tools/make_requests
# NT's executive in the kernel (kernel/drivers/ntos) is built with a copy of
# these headers (tools/ntos/vendor-headers.sh): the protocol and its requests
# must be the ones ntdll speaks, or every program would fail to start on it
NTOS_INC="$ROOT/kernel/drivers/ntos/wine-include/wine/server_protocol.h"
if [ -f "$NTOS_INC" ] && ! cmp -s include/wine/server_protocol.h "$NTOS_INC"; then
    echo "build-wine: kernel/drivers/ntos/wine-include is not this Wine's (run tools/ntos/vendor-headers.sh):" >&2
    diff include/wine/server_protocol.h "$NTOS_INC" | head -20 >&2
    exit 1
fi
if [ -n "$(find "$ROOT/runtime/wine/modules" -mindepth 1 ! -name .keep -print -quit)" ]; then
    git add -A . # make_makefiles only sees files git knows about
    perl tools/make_makefiles
    autoreconf -fi
fi

# Only files whose content changed get a new timestamp in the build tree
mkdir -p "$WORK/src" "$WORK/build"
rsync -rlc --delete --exclude=.git --exclude=autom4te.cache "$WORK/stage/" "$WORK/src/"

cd "$WORK/build"
source "$ROOT/ci/ccache-env.sh"
# OpenGL through EGL on dwm's Wayland (dmabuf): programs that draw with
# OpenGL (Blender, QEMU's SDL window) found no pixel format without it
config=(
    --prefix=/usr --libdir=/usr/lib
    --enable-archs=i386,x86_64
    --with-alsa --with-freetype --with-gnutls --with-udev --with-usb
    --with-vulkan --with-wayland --with-opengl
    --without-x --without-fontconfig --without-dbus
    --without-cups --without-pulse --without-oss --without-sdl
    --without-gphoto --without-sane --without-v4l2 --without-pcap
    --without-netapi --without-gssapi --without-krb5 --without-capi
    --without-opencl --without-pcsclite --without-gstreamer --without-ffmpeg
)
# configured again when the options change: ccache, falling back to the
# preprocessed source, still has what the new config.h does not touch
if [ ! -f Makefile ] || [ "$(cat .configure-args 2>/dev/null)" != "${config[*]}" ]; then
    cc=() # ccache when available: fast rebuilds after a reconfigure
    if command -v ccache >/dev/null; then
        cc=(CC="ccache gcc" x86_64_CC="ccache x86_64-w64-mingw32-gcc" i386_CC="ccache i686-w64-mingw32-gcc")
    fi
    ../src/configure "${config[@]}" \
        CFLAGS="-O2 -pipe" CROSSCFLAGS="-O2 -pipe" "${cc[@]}"
    grep -q "^#define SONAME_LIBEGL" include/config.h || { echo "build-wine: configure found no EGL" >&2; exit 1; }
    echo "${config[*]}" > .configure-args
fi

make -j"$(nproc)"
! command -v ccache >/dev/null || ccache -s
rm -rf "$OUT"
make install-lib DESTDIR="$OUT"
# for compile checks of runtime changes on the build machine
cp include/config.h "$OUT/build-config.h"

# NT's names (ci/wine-names.pl): the build keeps Wine's layout, the system
# gets ntloader, /usr/lib/nt, /usr/share/nt and nt.inf
(
    cd "$OUT/usr"
    mv lib/wine lib/nt
    mv share/wine share/nt
    mv share/nt/wine.inf share/nt/nt.inf
    # NT's executive is ntos, in the kernel (docs/ntos.md): wineserver is not
    # Arctic's. The build still needs it: ci/build-rootfs.sh makes C: on a
    # kernel without ntos. Beside widl, so it stays out of host.sqfs
    mkdir -p "$OUT/build-tools"
    mv bin/wineserver "$OUT/build-tools/ntexec"
    mv bin/wine bin/ntloader
    for unix in lib/nt/*-unix; do
        mv "$unix/wine" "$unix/ntloader"
        [ ! -e "$unix/wine-preloader" ] || mv "$unix/wine-preloader" "$unix/ntloader-preloader"
    done
    # the programs' links (notepad, regedit...) run through the launcher;
    # winecfg is not one of the system's (its settings are Control Panel's)
    rm -f bin/winecfg lib/nt/*-windows/winecfg.exe
    for link in bin/*; do
        if [ -L "$link" ] && [ "$(readlink "$link")" = wine ]; then ln -sfn ntloader "$link"; fi
    done
)

find "$OUT/usr/lib/nt" -name '*.so' -exec strip --strip-unneeded {} +
find "$OUT/usr/bin" "$OUT/build-tools/ntexec" -type f -exec sh -c 'file -b "$1" | grep -q ELF && strip --strip-unneeded "$1"' _ {} \;
rm -rf "$OUT/usr/share/man" "$OUT/usr/share/applications"
# what is still named after Wine (wineps and winealsa keep it on purpose: ci/wine-names.pl)
(cd "$OUT/usr" && find . -iname '*wine*' ! -name 'wineps*' ! -name 'winealsa*' | sed 's/^/still named wine: /')

echo "$TAG" > "$OUT/version"
# Wine's IDL compiler for the builds that need one (ci/build-vkd3d-proton.sh):
# beside the build's config.h, not in usr/, so it stays out of host.sqfs
install -D -m755 tools/widl/widl "$OUT/build-tools/widl"
du -sh "$OUT"/usr/lib/nt/* "$OUT"/usr/share/nt

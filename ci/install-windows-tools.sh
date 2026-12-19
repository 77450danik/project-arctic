#!/bin/bash
# The tools every developer and agent reaches for, as their Windows builds
# (docs/linux-gate.md, stage 7): in Arctic nothing a person or a program runs
# is Linux, Linux itself is only behind wsl.exe.
#   PowerShell 7            C:\Program Files\PowerShell\7   (powershell.exe runs it)
#   Git for Windows         C:\Program Files\Git            (PortableGit: git, Git Bash)
#   GitHub CLI              C:\Program Files\GitHub CLI
#   Python                  C:\Program Files\Python314      (python.org's NuGet build:
#                                                            the full CPython with pip,
#                                                            no bootstrapper to run)
#   curl                    C:\Windows\System32\curl.exe   (Windows 10 and 11 have it
#                                                            there, scripts call it;
#                                                            curl.se's static build)
# userinit puts their folders on the system PATH (programs/userinit), as their
# installers would. Each download is checked against its SHA-256.
#
# usage: install-windows-tools.sh PREFIX
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
PFX=$1
PF="$PFX/drive_c/Program Files"
DL=${ARCTIC_DOWNLOADS:-/tmp/arctic-downloads}
mkdir -p "$DL"

PWSH_VERSION=7.6.6
PWSH_URL=https://github.com/PowerShell/PowerShell/releases/download/v$PWSH_VERSION/PowerShell-$PWSH_VERSION-win-x64.zip
PWSH_SHA256=02fe458be20493fbdf43f61ea20610b811ee6c738ab1676c61b9cfcd1a33c860
GIT_VERSION=2.56.0
GIT_URL=https://github.com/git-for-windows/git/releases/download/v$GIT_VERSION.windows.1/PortableGit-$GIT_VERSION-64-bit.7z.exe
GIT_SHA256=eceb5e061aa90df2f69ddd3e90f0030e1b8037a7829934bc40e4be1caa1accc1
GH_VERSION=2.102.0
GH_URL=https://github.com/cli/cli/releases/download/v$GH_VERSION/gh_${GH_VERSION}_windows_amd64.zip
GH_SHA256=ae64e556ecc240b200f7eba60d550e4bb60d78e860e69dd88c449405b86067f4
# 3.14 rather than the newest 3.15.0: binary wheels catch up with a new
# minor version months after it comes out
PYTHON_VERSION=3.14.8
PYTHON_URL=https://api.nuget.org/v3-flatcontainer/python/$PYTHON_VERSION/python.$PYTHON_VERSION.nupkg
PYTHON_SHA256=ce85f674d9a63029f709cbff7a3da1c6bc5bfcfaefdd9999f98fa0290470c454
PYTHON_DIR=Python$(echo "$PYTHON_VERSION" | cut -d. -f1,2 | tr -d .)
CURL_VERSION=8.23.0_9
CURL_URL=https://curl.se/windows/dl-$CURL_VERSION/curl-$CURL_VERSION-win64-mingw.zip
CURL_SHA256=89cb71930f4242d884e8e349463455932ab1d089b20f4f99318261a3cbff9167
FFMPEG_VERSION=9.1
FFMPEG_URL=https://github.com/GyanD/codexffmpeg/releases/download/$FFMPEG_VERSION/ffmpeg-$FFMPEG_VERSION-essentials_build.7z
FFMPEG_SHA256=835b9a733445ba7a56a37a26cf7bde84e2f3ce7da2a8ec984276bb2abb1b922c

fetch() { # url sha256 -> path of the checked file
    local file="$DL/$(basename "$1")"
    if ! echo "$2  $file" | sha256sum -c --quiet - >/dev/null 2>&1; then
        curl -fsSL --retry 5 -o "$file" "$1"
        echo "$2  $file" | sha256sum -c --quiet - >&2
    fi
    echo "$file"
}

rm -rf "$PF/PowerShell/7" "$PF/Git" "$PF/GitHub CLI" "$PF/$PYTHON_DIR"
mkdir -p "$PF/PowerShell/7" "$PF/Git" "$PF/GitHub CLI" "$PF/$PYTHON_DIR"

7z x -y -o"$PF/PowerShell/7" "$(fetch "$PWSH_URL" "$PWSH_SHA256")" >/dev/null
7z x -y -o"$PF/Git" "$(fetch "$GIT_URL" "$GIT_SHA256")" >/dev/null
GH_TMP=$(mktemp -d)
7z x -y -o"$GH_TMP" "$(fetch "$GH_URL" "$GH_SHA256")" >/dev/null
cp -a "$GH_TMP/bin/gh.exe" "$PF/GitHub CLI/"
cp -a "$GH_TMP/LICENSE" "$PF/GitHub CLI/LICENSE.txt" 2>/dev/null || true
rm -rf "$GH_TMP"
# the package is a zip whose tools/ is the installed Python
PY_TMP=$(mktemp -d)
7z x -y -o"$PY_TMP" "$(fetch "$PYTHON_URL" "$PYTHON_SHA256")" 'tools/*' >/dev/null
cp -a "$PY_TMP/tools/." "$PF/$PYTHON_DIR/"
rm -rf "$PY_TMP"
CURL_TMP=$(mktemp -d)
7z x -y -o"$CURL_TMP" "$(fetch "$CURL_URL" "$CURL_SHA256")" "curl-$CURL_VERSION-win64-mingw/bin/curl.exe" >/dev/null
mkdir -p "$PFX/drive_c/windows/system32"
cp "$CURL_TMP/curl-$CURL_VERSION-win64-mingw/bin/curl.exe" "$PFX/drive_c/windows/system32/"
rm -rf "$CURL_TMP"
FFMPEG_TMP=$(mktemp -d)
7z x -y -o"$FFMPEG_TMP" "$(fetch "$FFMPEG_URL" "$FFMPEG_SHA256")" "ffmpeg-$FFMPEG_VERSION-essentials_build/bin/ffmpeg.exe" >/dev/null
cp "$FFMPEG_TMP/ffmpeg-$FFMPEG_VERSION-essentials_build/bin/ffmpeg.exe" "$PFX/drive_c/windows/system32/"
rm -rf "$FFMPEG_TMP"
ls -l "$PF/PowerShell/7/pwsh.exe" "$PF/Git/cmd/git.exe" "$PF/Git/bin/bash.exe" "$PF/GitHub CLI/gh.exe" \
    "$PF/$PYTHON_DIR/python.exe" "$PFX/drive_c/windows/system32/curl.exe" \
    "$PFX/drive_c/windows/system32/ffmpeg.exe"

# Start, as their installers leave it
programs="$PFX/drive_c/ProgramData/Microsoft/Windows/Start Menu/Programs"
python_menu="Python $(echo "$PYTHON_VERSION" | cut -d. -f1,2)"
mkdir -p "$programs/PowerShell" "$programs/Git" "$programs/$python_menu"
python3 "$ROOT/ci/mklnk.py" "$programs/PowerShell/PowerShell 7 (x64).lnk" 'C:\Program Files\PowerShell\7\pwsh.exe'
python3 "$ROOT/ci/mklnk.py" "$programs/Git/Git Bash.lnk" 'C:\Program Files\Git\git-bash.exe' --cd-to-home
python3 "$ROOT/ci/mklnk.py" "$programs/Git/Git CMD.lnk" 'C:\Program Files\Git\git-cmd.exe' --cd-to-home
python3 "$ROOT/ci/mklnk.py" "$programs/$python_menu/$python_menu (64-bit).lnk" "C:\\Program Files\\$PYTHON_DIR\\python.exe"
echo "PowerShell $PWSH_VERSION, Git for Windows $GIT_VERSION, GitHub CLI $GH_VERSION, Python $PYTHON_VERSION, curl $CURL_VERSION, FFmpeg $FFMPEG_VERSION"

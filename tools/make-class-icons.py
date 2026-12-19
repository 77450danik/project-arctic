#!/usr/bin/env python3
"""The icons of the classes of devices (Device Manager, SetupDiLoadClassIcon)
as setupapi.dll's own resources, drawn from Win11-icon-theme:
runtime/wine/modules/dlls/setupapi/class<id>.ico. The class keys name them by
their Icon value, -<id> (wine.inf, [ControlClass]).

Win11-icon-theme: https://github.com/yeyushengfan258/Win11-icon-theme (GPL-3.0).
Draws with resvg (pip install resvg-py, on Windows too), else rsvg-convert:

    python tools/make-class-icons.py <Win11-icon-theme> runtime/wine/modules/dlls/setupapi
"""

import os
import struct
import subprocess
import sys
import tempfile

SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 256)

# resource id -> the theme's drawing (category/name), as Windows' Device
# Manager draws each class
CLASSES = {
    100: "mimes/unknown",                         # Other devices
    101: "devices/computer",                      # Computer
    102: "devices/drive-harddisk",                # Disk drives
    103: "apps/preferences-desktop-display",      # Display adapters
    104: "devices/drive-optical",                 # DVD/CD-ROM drives
    105: "devices/drive-multidisk",               # IDE ATA/ATAPI controllers
    106: "preferences/preferences-system-disks",  # Storage controllers
    107: "devices/input-keyboard",                # Keyboards
    108: "devices/input-mouse",                   # Mice and other pointing devices
    109: "devices/audio-card",                    # Sound, video and game controllers
    110: "devices/audio-speakers",                # Audio inputs and outputs
    111: "devices/network-card",                  # Network adapters
    112: "devices/network-rj11-female",           # Ports (COM & LPT)
    113: "devices/printer",                       # Printers, print queues
    114: "apps/preferences-devices-tree",         # System devices
    115: "devices/drive-removable-media-usb",     # Universal Serial Bus controllers
    116: "preferences/preferences-desktop-mouse", # Human Interface Devices
    117: "preferences/preferences-devices-scanner",  # Imaging devices
    118: "devices/camera-web",                    # Cameras
    119: "devices/bluetooth",                     # Bluetooth
    120: "devices/battery",                       # Batteries
    121: "devices/cpu",                           # Processors
    122: "mimes/system-component-application",    # Software devices
    123: "preferences/preferences-security",      # Security devices
    124: "mimes/application-x-firmware",          # Firmware
    125: "devices/phone",                         # Portable Devices
    126: "devices/network-modem",                 # Modems
    127: "devices/drive-partition",               # Storage volumes
    128: "devices/video-television",              # Monitors
    129: "mimes/system-component-addon",          # Software components
}


def find_svg(theme, name):
    category, base = name.split("/")
    for sub in ("scalable", "32"):
        path = os.path.join(theme, "src", category, sub, base + ".svg")
        if os.path.exists(path):
            return path
    return None


def write_ico(path, pngs):
    """An icon of PNG images, as Windows Vista's and later."""
    header = struct.pack("<HHH", 0, 1, len(pngs))
    offset = 6 + 16 * len(pngs)
    entries, data = b"", b""
    for size, png in pngs:
        entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(png), offset + len(data))
        data += png
    with open(path, "wb") as f:
        f.write(header + entries + data)


def render(svg, size, work):
    """The drawing as PNG bytes at size x size"""
    try:
        import resvg_py
        return bytes(resvg_py.svg_to_bytes(svg_path=svg, width=size, height=size, skip_system_fonts=True))
    except ImportError:
        png = os.path.join(work, "icon.png")
        subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), "-o", png, svg], check=True)
        with open(png, "rb") as f:
            return f.read()


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    theme, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    work = tempfile.mkdtemp()
    for icon_id, name in sorted(CLASSES.items()):
        svg = find_svg(theme, name)
        if not svg:
            sys.exit("no drawing %s for %d" % (name, icon_id))
        write_ico(os.path.join(out, "class%d.ico" % icon_id), [(size, render(svg, size, work)) for size in SIZES])
    print("%d icons in %s" % (len(CLASSES), out))


if __name__ == "__main__":
    main()

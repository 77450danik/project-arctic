#!/usr/bin/env python3
"""The pictures of Device Manager's command bar and menus.

The shell's own (tools/menu-icons.py): the same two-tone designs Explorer's
command bar and context menus show, so the program looks like the rest.

Output: icons.bin, the "AMI1" format of menu-icons.py, into
runtime/wine/modules/programs/devmgmt.

    tools/devmgmt-icons.py
"""
import importlib.util
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "runtime/wine/modules/programs/devmgmt/icons.bin")

_spec = importlib.util.spec_from_file_location("menu_icons", os.path.join(ROOT, "tools/menu-icons.py"))
mi = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mi)

SIZES = (16, 20, 24, 28, 32)
TAKEN = ("search", "update", "enable", "disable", "delete", "properties", "view", "refresh", "copy")


def build(icons):
    blob = bytearray(b"AMI1")
    blob += struct.pack("<HB", len(icons), len(SIZES)) + bytes(SIZES)
    for ic in icons:
        canvases = [ic.render(s) for s in SIZES]
        mask = 0
        for cv in canvases:
            for r in range(6):
                if (cv.owner == r).any():
                    mask |= 1 << r
        name = ic.name.encode("ascii")
        blob += bytes((len(name),)) + name + bytes((mask,))
        for cv in canvases:
            for r in range(6):
                if mask & (1 << r):
                    blob += mi.rle(cv.coverage(r).tobytes())
    return bytes(blob)


def main():
    mi.define()
    icons = [next(ic for ic in mi.ICONS if ic.name == name) for name in TAKEN]
    blob = build(icons)
    with open(OUT, "wb") as f:
        f.write(blob)
    print(f"{OUT}: {len(icons)} pictures, {len(blob)} bytes")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Device Manager's icon: a computer with a printer before it, as Windows 11's
is drawn, from Win11-icon-theme's computer and printer (GPL-3.0; see
tools/make-class-icons.py).

    python tools/make-devmgmt-icon.py <Win11-icon-theme>

Output: runtime/wine/modules/programs/devmgmt/devmgmt.ico
"""
import importlib.util
import io
import os
import sys
import tempfile

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "runtime/wine/modules/programs/devmgmt/devmgmt.ico")
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 256)

_spec = importlib.util.spec_from_file_location("class_icons", os.path.join(ROOT, "tools/make-class-icons.py"))
ci = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ci)


def picture(svg, size, work):
    return Image.open(io.BytesIO(ci.render(svg, size, work))).convert("RGBA")


def compose(computer, printer, size, work):
    """the computer filling most of the square at the top left, the printer
    over its bottom right corner"""
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    big = max(1, round(size * 0.86))
    small = max(1, round(size * 0.58))
    canvas.alpha_composite(picture(computer, big, work), (0, 0))
    canvas.alpha_composite(picture(printer, small, work), (size - small, size - small))
    out = io.BytesIO()
    canvas.save(out, "PNG")
    return out.getvalue()


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    theme = sys.argv[1]
    computer, printer = ci.find_svg(theme, "devices/computer"), ci.find_svg(theme, "devices/printer")
    if not computer or not printer:
        sys.exit("no computer or printer in " + theme)
    work = tempfile.mkdtemp()
    ci.write_ico(OUT, [(size, compose(computer, printer, size, work)) for size in SIZES])
    print(OUT)


if __name__ == "__main__":
    main()

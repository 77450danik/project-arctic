#!/usr/bin/env python3
"""The Start button's logo as files: runtime/art/start/start.{svg,png,ico}.

The same shape and colours as draw_start_logo in startui's taskbtn.c, which
draws it in the taskbar; these are for everything else (a site, a picture to
choose). Needs Pillow.
"""
import os
from PIL import Image

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "runtime", "art", "start")
SPLIT, GAP, LEFT, RIGHT, CORNER = 0.4229, 0.0555, 0.3533, 0.4913, 0.022
COLORS = [
    ((41, -34.2, -30.8), (160, -50.1, -44.5), (230, -27.2, -24.9)),
    ((96, -40.8, -28.1), (232, -48.7, -33.6), (262, -22.8, -15.1)),
    ((27, -21.7, -37.3), (142, -46.5, -79.1), (221, -28.4, -46.4)),
    ((69, -36.5, -24.9), (201, -53.9, -36.8), (253, -30.0, -20.5)),
]


def half(x):
    return LEFT + (RIGHT - LEFT) * x


def panes():
    a, b, g = SPLIT - GAP / 2, SPLIT + GAP / 2, GAP / 2
    return [
        (0, a, -half(0), -half(a), -g, -g), (b, 1, -half(b), -half(1), -g, -g),
        (0, a, g, g, half(0), half(a)), (b, 1, g, g, half(b), half(1)),
    ]


def color(pane, u, v):
    return tuple(min(max(c + x * u + y * v, 0), 255) for c, x, y in COLORS[pane])


def inside(x, y, p, r):
    cx = min(max(x, p[0] + r), p[1] - r)
    t = (cx - p[0]) / (p[1] - p[0])
    cy = min(max(y, p[2] + (p[3] - p[2]) * t + r), p[4] + (p[5] - p[4]) * t - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def draw(size, samples=4):
    """as large as it is asked for: its width is 7/8 of the picture"""
    width, image = size * 7 / 8, Image.new("RGBA", (size, size))
    for y in range(size):
        for x in range(size):
            u, v = (x + 0.5 - size / 16) / width, (y + 0.5 - size / 2) / width
            pane = (u > SPLIT) + 2 * (v > 0)
            hits = sum(inside((x + (i + 0.5) / samples - size / 16) / width, (y + (j + 0.5) / samples - size / 2) / width,
                              panes()[pane], CORNER) for i in range(samples) for j in range(samples))
            if hits:
                image.putpixel((x, y), tuple(round(c) for c in color(pane, u, v)) + (round(255 * hits / samples ** 2),))
    return image


def svg():
    """rounded by a line of the same paint around panes as much smaller"""
    k, shapes, paints = 224, [], []
    at = lambda u, v: (16 + u * k, 128 + v * k)
    for n, p in enumerate(panes()):
        l, r, w = p[0] + CORNER, p[1] - CORNER, p[1] - p[0]
        top = lambda x: p[2] + (p[3] - p[2]) * (x - p[0]) / w + CORNER
        bottom = lambda x: p[4] + (p[5] - p[4]) * (x - p[0]) / w - CORNER
        points = [at(l, top(l)), at(r, top(r)), at(r, bottom(r)), at(l, bottom(l))]
        # the way the colour falls: the green plane's, which all three share
        gx, gy = COLORS[n][1][1], COLORS[n][1][2]
        length = (gx * gx + gy * gy) ** 0.5
        dx, dy = -gx / length, -gy / length
        along = [((x - 16) / k) * dx + ((y - 128) / k) * dy for x, y in points]
        mx, my = (p[0] + p[1]) / 2, (p[2] + p[3] + p[4] + p[5]) / 4
        mid = mx * dx + my * dy
        ends = [(mx + (t - mid) * dx, my + (t - mid) * dy) for t in (min(along), max(along))]
        stops = "".join('<stop offset="%d" stop-color="#%02x%02x%02x"/>' % ((i,) + tuple(round(c) for c in color(n, *e)))
                        for i, e in enumerate(ends))
        (x1, y1), (x2, y2) = (at(*e) for e in ends)
        paints.append('<linearGradient id="p%d" gradientUnits="userSpaceOnUse" x1="%.2f" y1="%.2f" x2="%.2f" y2="%.2f">%s'
                      '</linearGradient>' % (n, x1, y1, x2, y2, stops))
        shapes.append('<path d="M%s Z" fill="url(#p%d)" stroke="url(#p%d)" stroke-width="%.2f" stroke-linejoin="round"/>'
                      % (" L".join("%.2f %.2f" % q for q in points), n, n, 2 * CORNER * k))
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256" viewBox="0 0 256 256">\n<defs>\n%s\n</defs>\n%s\n'
            '</svg>\n' % ("\n".join(paints), "\n".join(shapes)))


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "start.svg"), "w", encoding="utf-8", newline="\n") as f:
        f.write(svg())
    big = draw(256)
    big.save(os.path.join(OUT, "start.png"))
    sizes = [16, 20, 24, 32, 40, 48, 64]
    big.save(os.path.join(OUT, "start.ico"), sizes=[(s, s) for s in sizes] + [(256, 256)],
             append_images=[draw(s, 8) for s in sizes])

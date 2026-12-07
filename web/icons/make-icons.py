"""Renders the home-screen / favicon icons in this folder.

An original chunky, chamfered "D" in hot beveled metal over a dark,
hell-glow background -- a nod to the retro title-screen look, not a copy
of the actual DOOM logo. Drawn at 1024px with supersampling, then
downscaled to each output size.

    python web/icons/make-icons.py
"""
import os
from PIL import Image, ImageDraw, ImageChops, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
S = 1024
u = S / 100.0  # design units: 0..100 across the icon


def pts(seq):
    return [(x * u, y * u) for x, y in seq]


def vgradient(size, stops):
    """Vertical gradient image from [(pos 0..1, (r,g,b)), ...]."""
    w, h = size
    img = Image.new("RGB", size)
    px = img.load()
    for y in range(h):
        t = y / (h - 1)
        for i in range(len(stops) - 1):
            p0, c0 = stops[i]
            p1, c1 = stops[i + 1]
            if p0 <= t <= p1:
                f = (t - p0) / (p1 - p0) if p1 > p0 else 0
                c = tuple(round(c0[k] + (c1[k] - c0[k]) * f) for k in range(3))
                break
        for x in range(w):
            px[x, y] = c
    return img


def shift(mask, dx, dy):
    return ImageChops.offset(mask, round(dx), round(dy))


# ---- Background: near-black stone fading into a red glow at the bottom.
# No frame or border: iOS rounds the icon's corners itself and would clip
# one. ----
bg = vgradient((S, S), [(0, (0x12, 0x0e, 0x0c)), (0.5, (0x1e, 0x12, 0x0e)),
                        (0.8, (0x5a, 0x16, 0x0c)), (1, (0xb8, 0x39, 0x1f))])

# ---- The D: an angular outline with a chamfered counter, so it reads as
# cut metal rather than a font glyph. ----
D = Image.new("L", (S, S), 0)
dd = ImageDraw.Draw(D)
dd.polygon(pts([(14, 16), (62, 16), (86, 36), (86, 64), (62, 84), (14, 84)]), fill=255)
dd.polygon(pts([(36, 33), (54, 33), (65, 43), (65, 57), (54, 67), (36, 67)]), fill=0)

# Drop shadow, then a dark outline, then the metal fill with a bevel.
shadow = shift(D, 1.6 * u, 2.4 * u).filter(ImageFilter.GaussianBlur(1.6 * u))
bg.paste((0, 0, 0), mask=shadow.point(lambda v: v * 0.8))
outline = D.filter(ImageFilter.MaxFilter(int(2.2 * u) | 1))
bg.paste((0x0c, 0x09, 0x08), mask=outline)

metal = vgradient((S, S), [(0, (0xff, 0xe0, 0x8a)), (0.22, (0xf0, 0xa0, 0x38)), (0.48, (0xc8, 0x5a, 0x1c)),
                          (0.52, (0x8a, 0x30, 0x10)), (0.78, (0xb0, 0x48, 0x18)), (1, (0x4a, 0x16, 0x08))])
bg.paste(metal, mask=D)
b = 1.4 * u
light = ImageChops.subtract(D, shift(D, b, b))   # top/left edges
dark = ImageChops.subtract(D, shift(D, -b, -b))  # bottom/right edges
bg.paste((0xff, 0xf2, 0xc8), mask=light.point(lambda v: v * 0.8))
bg.paste((0x2a, 0x0c, 0x06), mask=dark.point(lambda v: v * 0.85))

for name, size in [("apple-touch-icon.png", 180), ("icon-512.png", 512), ("favicon-32.png", 32)]:
    bg.resize((size, size), Image.LANCZOS).save(os.path.join(HERE, name), optimize=True)
print("wrote icons to", HERE)

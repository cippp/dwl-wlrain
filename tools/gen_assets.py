#!/usr/bin/env python3
"""
Generate the test patterns.

We do NOT use a uniform background for blur tests: the blur of a solid color
stays the same color (invisible). We need a known pattern, so
we can measure the width of the transition zone at the cell edge.

Pattern ↔ effect relationship: the 16 px cell is chosen to be comparable with
typical blur radii (5–20 px). The transition zone width ≈ 2× the effective
radius of the kernel, so for radius 10 (blur_data_calc_size ≈ 80 at
3 passes) the transition zone is much wider than the cell — that is why we measure
the difference between captures directly, not the transition width.
"""
import os
import sys

from PIL import Image, ImageDraw


def checker(path, size=(1280, 720), cell=16, a=(0, 255, 0), b=(255, 255, 255)):
    """Checkerboard with `cell` px cells, two alternating colors.

    Saturated green + white: green is needed for alpha/corner detection
    (black corners are seen immediately), and white provides high contrast for
    measuring the blur.
    """
    w, h = size
    im = Image.new("RGB", size, a)
    d = ImageDraw.Draw(im)
    for y in range(0, h, cell):
        for x in range(0, w, cell):
            if ((x // cell) + (y // cell)) % 2 == 1:
                d.rectangle([x, y, x + cell - 1, y + cell - 1], fill=b)
    im.save(path)


def checker_blue(path, **kw):
    kw.setdefault("a", (0, 128, 255))
    kw.setdefault("b", (255, 255, 255))
    checker(path, **kw)


def solid(path, size=(1280, 720), color=(0, 255, 0)):
    Image.new("RGB", size, color).save(path)


def gradient(path, size=(1280, 720)):
    """Horizontal gradient — for banding detection."""
    w, h = size
    im = Image.new("RGB", size)
    px = im.load()
    for x in range(w):
        v = x * 255 // max(1, w - 1)
        for y in range(h):
            px[x, y] = (v, 255 - v, v // 2)
    im.save(path)


def generate_all(outdir):
    os.makedirs(outdir, exist_ok=True)
    checker(os.path.join(outdir, "checker_green_16.png"))
    checker_blue(os.path.join(outdir, "checker_blue_16.png"))
    solid(os.path.join(outdir, "solid_green.png"))
    solid(os.path.join(outdir, "solid_blue.png"), color=(0, 128, 255))
    gradient(os.path.join(outdir, "gradient_horizontal.png"))
    return outdir


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "tests/assets"
    print(generate_all(out))

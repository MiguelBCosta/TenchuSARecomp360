#!/usr/bin/env python3
"""Normal maps of stage 1's white wall, made from random noise only: no game data goes in.

Writes assets/pbr/<texture hash>_n.tga (RGB: normal, alpha: shine) for the lower and upper wall pieces.
Needs numpy and Pillow.
"""
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter

OUT = Path(__file__).resolve().parents[1] / "assets" / "pbr"
LOWER, UPPER = "25c09bb2ca9217bc", "22d58cc420f2d556"
SIZE = 256
rng = np.random.default_rng(7)


def noise(sx, sy=None):
    """Seamless noise with unit deviation: filtered in the frequency domain, so it wraps."""
    sy = sx if sy is None else sy
    f = np.fft.fft2(rng.standard_normal((SIZE, SIZE)))
    y = np.fft.fftfreq(SIZE)[:, None]
    x = np.fft.fftfreq(SIZE)[None, :]
    out = np.real(np.fft.ifft2(f * np.exp(-2 * np.pi**2 * ((sx * x) ** 2 + (sy * y) ** 2))))
    return (out - out.mean()) / out.std()


# Raised flecks of paint, small pits and a gentle unevenness.
crumbs = np.clip(noise(1.1) - 0.9, 0, None)
crumbs /= crumbs.max()
pits = np.clip(noise(0.9) - 1.6, 0, None)
pits /= pits.max()
height = crumbs + noise(2.5) * 0.10 + noise(9) * 0.12 - pits * 0.6
gx = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) / 2
gy = (np.roll(height, -1, 0) - np.roll(height, 1, 0)) / 2
normal = np.dstack([-gx * 3.2, -gy * 3.2, np.ones_like(gx)])
normal /= np.sqrt((normal * normal).sum(axis=2, keepdims=True))

# The lower piece is damp: it shines in streaks that climb from the ground.
rows = np.arange(SIZE)[:, None].astype(float)
climb = 150 + noise(4, 40) * 34 + noise(1.6, 18) * 16
rise = np.clip((rows - climb) / 95.0, 0, 1) ** 0.8
run = np.clip(0.80 + noise(2, 22) * 0.28 + noise(3) * 0.14, 0.35, 1.25)
foot = np.clip((rows - 224) / 32.0, 0, 1)
stain = np.clip((rise * run * 0.85 + foot * 0.45) * np.clip((rows - 70) / 60.0, 0, 1), 0, 1)
stain = np.array(Image.fromarray((np.tile(stain, (1, 3)) * 255).astype(np.uint8))
                 .filter(ImageFilter.GaussianBlur(1.6)))[:, SIZE:2 * SIZE] / 255.0

for name, wet in ((LOWER, np.clip(stain * 1.2, 0, 1)), (UPPER, np.zeros((SIZE, SIZE)))):
    pixels = np.dstack([(normal + 1) * 127.5, 14 + wet * 95]).clip(0, 255).astype(np.uint8)
    Image.fromarray(pixels, "RGBA").save(OUT / (name + "_n.tga"))
    print(OUT / (name + "_n.tga"))

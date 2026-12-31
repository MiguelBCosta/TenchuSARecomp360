#!/usr/bin/env python3
"""Puts the project's pictures (assets/hd) where the HD text mod reads them (Xbox 360).

    python tools/install_pictures.py [mods-folder]      (default: dist/xbox360/mods)

Every assets/hd/<name>.png becomes <mods-folder>/<name>.raw: the same pixels as A, R, G, B bytes.
Files already there with other names are left alone.
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "assets", "hd")


def install(mods):
    from PIL import Image

    count = 0
    for folder, _, names in os.walk(SOURCE):
        for name in sorted(names):
            if not name.endswith(".png"):
                continue
            path = os.path.join(folder, name)
            out = os.path.join(mods, os.path.relpath(path, SOURCE)[:-4] + ".raw")
            r, g, b, a = Image.open(path).convert("RGBA").split()
            os.makedirs(os.path.dirname(out), exist_ok=True)
            with open(out, "wb") as f:
                f.write(Image.merge("RGBA", (a, r, g, b)).tobytes())
            count += 1
    return count


if __name__ == "__main__":
    target = sys.argv[1] if len(sys.argv) > 1 else os.path.join("dist", "xbox360", "mods")
    print(install(target), "pictures written to", target)

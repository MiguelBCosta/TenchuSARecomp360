#!/usr/bin/env python3
"""Turns a 4:3 picture into a selection screen background of the HD text mod (Xbox 360).

The game looks for mods/fundo_itens.raw (item selection), mods/fundo_personagem.raw
(character selection) and mods/fundo_mapa.raw (stage map) next to the .xex, and keeps its own
background when a file is missing.
The pictures stay on your machine: they are not part of the build or the repository.

    python tools/make_background.py picture.png [dist/xbox360/mods/fundo_itens.raw]
    python tools/make_background.py dojo.png dist/xbox360/mods/fundo_personagem.raw
"""
import os
import sys

from PIL import Image

WIDTH, HEIGHT = 1024, 768


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join("dist", "xbox360", "mods", "fundo_itens.raw")
    rgb = Image.open(sys.argv[1]).convert("RGB").resize((WIDTH, HEIGHT), Image.LANCZOS)
    r, g, b = rgb.split()
    argb = Image.merge("RGBA", (Image.new("L", rgb.size, 255), r, g, b)).tobytes()  # A, R, G, B bytes
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    with open(out, "wb") as f:
        f.write(argb)
    print(out, len(argb), "bytes")


if __name__ == "__main__":
    main()

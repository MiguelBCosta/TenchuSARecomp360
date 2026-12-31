#!/usr/bin/env python3
"""Draws the vertical Japanese text of a stage introduction in high resolution (HD text mod).

    python tools/make_intro_text.py text.txt font.ttf N

text.txt has one column per line, the first line being the rightmost column; columns longer
than 12 characters are set tighter. N is the game's number of the introduction (1 = first stage). The result,
mods/intro/textoNNN.raw, takes the place of @95_MOJON.TIM. Neither the text nor the font
is part of the repository.
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

SCALE = 3                       # one texel per screen pixel at 720p
SIZES = {1: (336, 188), 2: (224, 200), 3: (176, 196), 4: (256, 186), 5: (272, 188), 6: (256, 219), 7: (256, 228), 8: (240, 198), 10: (352, 192), 11: (320, 192)}  # original picture, by number
PITCH_X, PITCH_Y, TOP = 16, 15.2, 2
TURNED = "「」『』（）ー…"
SMALL = "っゃゅょぁぃぅぇぉッャュョ"


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    columns = open(sys.argv[1], encoding="utf-8").read().split("\n")
    font = ImageFont.truetype(sys.argv[2], int(14.6 * SCALE))
    number = int(sys.argv[3])
    WIDTH, HEIGHT = SIZES[number]
    cover = Image.new("L", (WIDTH * SCALE, HEIGHT * SCALE), 0)
    draw = ImageDraw.Draw(cover)
    for c, column in enumerate(line for line in columns if line):
        centre = (WIDTH - PITCH_X * c - PITCH_X / 2.0) * SCALE
        pitch = min(PITCH_Y, (HEIGHT - TOP - 3.0) / len(column))     # long columns are set tighter
        for r, ch in enumerate(column):
            x, y = centre, (TOP + pitch * r + pitch / 2.0) * SCALE
            if ch in "、。":             # vertical writing puts them at the top right
                x += PITCH_X * 0.55 * SCALE
                y -= PITCH_Y * 0.55 * SCALE
            elif ch in SMALL:
                x += PITCH_X * 0.1 * SCALE
                y -= PITCH_Y * 0.1 * SCALE
            if ch in TURNED:             # brackets and dashes lie along the column
                size = int(20 * SCALE)
                tile = Image.new("L", (size, size), 0)
                ImageDraw.Draw(tile).text((size / 2, size / 2), ch, font=font, fill=255, anchor="mm")
                cover.paste(255, (int(x - size / 2), int(y - size / 2)), tile.rotate(-90, resample=Image.BICUBIC))
            else:
                draw.text((x, y), ch, font=font, fill=255, anchor="mm")
    # white lettering over a soft dark edge, like the original
    shadow = cover.filter(ImageFilter.MaxFilter(3)).filter(ImageFilter.GaussianBlur(1.2))
    shadow = Image.composite(shadow, Image.new("L", cover.size, 0), shadow)
    out = Image.new("RGBA", cover.size, (16, 14, 14, 0))
    out.putalpha(shadow.point(lambda v: int(v * 0.85)))
    out.paste((232, 230, 224, 255), (0, 0), cover)
    r, g, b, a = out.split()
    data = Image.merge("RGBA", (a, r, g, b)).tobytes()    # A, R, G, B bytes
    path = os.path.join("dist", "xbox360", "mods", "intro", "texto%03d.raw" % number)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    preview = Image.new("RGB", cover.size, (0, 0, 0))
    preview.paste(out, (0, 0), out)
    preview.save(os.path.splitext(sys.argv[1])[0] + "_previa.png")
    print(path, len(data), "bytes")


if __name__ == "__main__":
    main()

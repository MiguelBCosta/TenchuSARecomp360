#!/usr/bin/env python3
"""Generate crisp 4-color Xbox 360 button sprites (12x12) + RGB555 palettes for Tenchu SA Recomp.
Logical indices per pixel:
  0 = transparent
  1 = rim / dark outline
  2 = body (vibrant Xbox color)
  3 = highlight (bright specular arc)
  4 = glyph (crisp white or high-contrast letter/arrow)
"""

import argparse
import pathlib
import struct
import zlib

def rgb555_hex(r, g, b):
    return (r & 31) | ((g & 31) << 5) | ((b & 31) << 10)

PALETTES = {
    'A': { # Xbox 360 Green A
        'rim':    rgb555_hex(5, 16, 2),
        'body':   rgb555_hex(19, 29, 7),
        'hi':     rgb555_hex(27, 31, 14),
        'glyph':  rgb555_hex(31, 31, 31),
    },
    'B': { # Xbox 360 Red B
        'rim':    rgb555_hex(16, 2, 2),
        'body':   rgb555_hex(30, 9, 8),
        'hi':     rgb555_hex(31, 20, 17),
        'glyph':  rgb555_hex(31, 31, 31),
    },
    'X': { # Xbox 360 Blue X
        'rim':    rgb555_hex(2, 6, 16),
        'body':   rgb555_hex(9, 20, 30),
        'hi':     rgb555_hex(17, 27, 31),
        'glyph':  rgb555_hex(31, 31, 31),
    },
    'Y': { # Xbox 360 Yellow Y
        'rim':    rgb555_hex(17, 10, 1),
        'body':   rgb555_hex(30, 25, 5),
        'hi':     rgb555_hex(31, 30, 15),
        'glyph':  rgb555_hex(11, 7, 1),
    },
    'START': { # Xbox 360 Start (silver pill + white arrow)
        'rim':    rgb555_hex(3, 3, 4),
        'body':   rgb555_hex(16, 17, 19),
        'hi':     rgb555_hex(28, 29, 31),
        'glyph':  rgb555_hex(31, 31, 31),
    },
}

def make_badge(glyph_rows):
    # 12x12 rounded circle using 0=trans, 1=rim, 2=body, 3=highlight, 4=glyph
    grid = [
        [0,0,1,1,1,1,1,1,1,1,0,0],
        [0,1,3,3,2,2,2,2,2,1,1,0],
        [1,3,3,2,2,2,2,2,2,2,1,1],
        [1,3,2,2,2,2,2,2,2,2,2,1],
        [1,2,2,2,2,2,2,2,2,2,2,1],
        [1,2,2,2,2,2,2,2,2,2,2,1],
        [1,2,2,2,2,2,2,2,2,2,2,1],
        [1,2,2,2,2,2,2,2,2,2,2,1],
        [1,2,2,2,2,2,2,2,2,2,1,1],
        [1,1,2,2,2,2,2,2,2,1,1,0],
        [0,1,1,2,2,2,2,1,1,1,0,0],
        [0,0,1,1,1,1,1,1,0,0,0,0],
    ]
    for r, row in enumerate(glyph_rows):
        for c, ch in enumerate(row):
            if ch == '4':
                grid[2 + r][3 + c] = 4
            elif ch == 'd': # dark accent inside glyph (for top of Y/Start arrow)
                grid[2 + r][3 + c] = 1
    return grid

ICONS = {
    'ICON_A': make_badge([
        '..44..',
        '.4444.',
        '44..44',
        '44..44',
        '444444',
        '44..44',
        '44..44',
    ]),
    'ICON_B': make_badge([
        '44444.',
        '44..44',
        '44..44',
        '44444.',
        '44..44',
        '44..44',
        '44444.',
    ]),
    'ICON_X': make_badge([
        '44..44',
        '44..44',
        '.4444.',
        '..44..',
        '.4444.',
        '44..44',
        '44..44',
    ]),
    'ICON_Y': make_badge([
        '44..44',
        '44..44',
        '.4444.',
        '..44..',
        '..44..',
        '..44..',
        '..44..',
    ]),
    'ICON_START': make_badge([
        '..4...',
        '..44..',
        '..444.',
        '..4444',
        '..444.',
        '..44..',
        '..4...',
    ]),
}

def save_png(path, w, h, rgba):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = bytearray()
    for y in range(h):
        raw.append(0); raw.extend(rgba[y*w*4:(y+1)*w*4])
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(bytes(raw))) + chunk(b'IEND', b'')
    pathlib.Path(path).write_bytes(png)

def rgb555_to_rgba(v):
    r = ((v & 31) << 3) | ((v & 31) >> 2)
    g = (((v >> 5) & 31) << 3) | (((v >> 5) & 31) >> 2)
    b = (((v >> 10) & 31) << 3) | (((v >> 10) & 31) >> 2)
    return (r, g, b, 255)

def render_preview(out_path='build/tex_preview/xbox_buttons_preview.png'):
    items = [('ICON_A','A'), ('ICON_B','B'), ('ICON_X','X'), ('ICON_Y','Y'), ('ICON_START','START')]
    sc = 8
    w = len(items) * 14 * sc
    h = 14 * sc
    img = bytearray(w * h * 4)
    for i in range(w * h):
        img[i*4:i*4+4] = bytes((20, 20, 22, 255))
    for idx, (nm, pk) in enumerate(items):
        grid = ICONS[nm]
        pal = PALETTES[pk]
        colors = [
            (0, 0, 0, 0),
            rgb555_to_rgba(pal['rim']),
            rgb555_to_rgba(pal['body']),
            rgb555_to_rgba(pal['hi']),
            rgb555_to_rgba(pal['glyph']),
        ]
        ox = (idx * 14 + 1) * sc
        oy = 1 * sc
        for y in range(12):
            for x in range(12):
                c = colors[grid[y][x]]
                if c[3] == 0: continue
                for sy in range(sc):
                    for sx in range(sc):
                        o = ((oy + y*sc + sy) * w + (ox + x*sc + sx)) * 4
                        img[o:o+4] = bytes(c)
    pathlib.Path(out_path).parent.mkdir(parents=True, exist_ok=True)
    save_png(out_path, w, h, bytes(img))
    print(f'Saved {out_path}')

def emit_header(path):
    lines = []
    lines.append('#pragma once')
    lines.append('// Auto-generated by tools/gen_xbox_buttons.py — 4-color Xbox 360 button sprites & RGB555 palettes.')
    lines.append('')
    lines.append('#include <cstdint>')
    lines.append('')
    lines.append('namespace xbox_buttons {')
    lines.append('static constexpr uint32_t kTileSize = 12;')
    lines.append('')
    lines.append('// Logical indices per pixel: 0=transparent, 1=rim, 2=body, 3=hi, 4=glyph')
    for nm, grid in ICONS.items():
        lines.append(f'alignas(16) static constexpr uint8_t {nm}[kTileSize * kTileSize] = {{')
        flat = [v for row in grid for v in row]
        for i in range(0, len(flat), 12):
            lines.append('    ' + ', '.join(str(x) for x in flat[i:i+12]) + ',')
        lines.append('};')
    lines.append('')
    for pk, pal in PALETTES.items():
        for k in ('rim', 'body', 'hi', 'glyph'):
            lines.append(f'static constexpr uint16_t kPal_{pk}_{k} = 0x{pal[k]:04X}u;')
        lines.append('')
    lines.append('// Per-icon color table: [icon][0=rim, 1=body, 2=hi, 3=glyph]')
    lines.append('static constexpr uint16_t kIconPalRGB[5][4] = {')
    for pk in ('A', 'B', 'X', 'Y', 'START'):
        pal = PALETTES[pk]
        vals = ', '.join(f'0x{pal[k]:04X}u' for k in ('rim', 'body', 'hi', 'glyph'))
        lines.append(f'    {{ {vals} }}, // {pk}')
    lines.append('};')
    lines.append('')
    lines.append('} // namespace xbox_buttons')
    lines.append('')
    out = pathlib.Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text('\n'.join(lines), encoding='utf-8')
    print(f'Wrote {path}')

def main():
    ap = argparse.ArgumentParser(description='Generate Xbox 360 button sprites header.')
    default_out = pathlib.Path(__file__).resolve().parent.parent / 'runtime' / 'gpu' / 'xbox_button_assets.h'
    ap.add_argument('--out', default=str(default_out), help='Output C++ header path')
    ap.add_argument('--preview', default='', help='Optional PNG preview path')
    args = ap.parse_args()
    if args.preview:
        render_preview(args.preview)
    emit_header(args.out)

if __name__ == '__main__':
    main()

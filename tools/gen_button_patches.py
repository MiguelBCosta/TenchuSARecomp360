#!/usr/bin/env python3
"""Generate C++ texture patch table (runtime/gpu/button_patches.inc) for replacing
PlayStation button icons with Xbox 360 button icons across Tenchu UI screens.

Stdlib-only during normal build/CMake generation (--out). Optional --verify / --preview
require numpy/Pillow and a local Tenchu .bin disc dump.
"""

import argparse
import os
import pathlib
import struct
import sys

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import tenchu_vol as ib
import gen_xbox_buttons as gxb

# Icon IDs
ICON_A = 0
ICON_B = 1
ICON_X = 2
ICON_Y = 3
ICON_START = 4

ICON_GRIDS = {
    ICON_A: gxb.ICONS['ICON_A'],
    ICON_B: gxb.ICONS['ICON_B'],
    ICON_X: gxb.ICONS['ICON_X'],
    ICON_Y: gxb.ICONS['ICON_Y'],
    ICON_START: gxb.ICONS['ICON_START'],
}
ICON_PALS = {
    ICON_A: gxb.PALETTES['A'],
    ICON_B: gxb.PALETTES['B'],
    ICON_X: gxb.PALETTES['X'],
    ICON_Y: gxb.PALETTES['Y'],
    ICON_START: gxb.PALETTES['START'],
}
ICON_PAL_KEYS = ['rim', 'body', 'hi', 'glyph']

# Patch rule definitions:
# Each rule matches a TIM loaded at VRAM (img_ix, img_iy) with CLUT (cx, cy) and bpp (0=4bpp, 1=8bpp).
# Each patch entry: (erase_x, erase_y, erase_w, erase_h, badge_x, badge_y, icon_id)
# All coords are relative to TIM's top-left pixel (0,0) in TIM-local pixels.
# Optional 'sig' = (sx, sy, min_chroma): if set, patch only activates when the original VRAM pixel at
# TIM-local (sx, sy) has chroma >= min_chroma (disambiguates RESULT vs RESULT_E and RS_ENG vs TRN_ENG).
RULES = [
    # --- 4bpp standalone button prompt TIMs (transparent background) ---
    dict(
        name='MBUTTON (Yes/No/Okay)',
        bpp=0, cx=976, cy=511, ix=968, iy=256, iw=24, ih=32, opaque=0,
        patches=[
            (4, 0, 16, 16, 4, 2, ICON_A),      # X (Yes)
            (53, 0, 16, 16, 53, 2, ICON_Y),    # Triangle (No)
            (20, 16, 16, 16, 20, 17, ICON_A),  # X (Okay)
        ],
    ),
    dict(
        name='XTOSEL (to Select)',
        bpp=0, cx=992, cy=511, ix=992, iy=256, iw=16, ih=16, opaque=0,
        patches=[
            (0, 1, 14, 14, 0, 2, ICON_A),      # X (Select)
        ],
    ),
    dict(
        name='GOVER (Quit/Re-try)',
        bpp=0, cx=640, cy=504, ix=640, iy=400, iw=40, ih=20, opaque=0,
        patches=[
            (8, 1, 20, 17, 12, 4, ICON_START), # Start (Quit)
            (85, 1, 18, 17, 88, 4, ICON_A),    # X (Re-try)
        ],
    ),
    dict(
        name='GOV_E (Quit/Re-try E)',
        bpp=0, cx=512, cy=185, ix=512, iy=147, iw=40, ih=20, opaque=0,
        patches=[
            (8, 1, 20, 17, 12, 4, ICON_START),
            (85, 1, 18, 17, 88, 4, ICON_A),
        ],
    ),
    dict(
        name='GOV_F (Quit/Re-try F)',
        bpp=0, cx=512, cy=225, ix=512, iy=152, iw=40, ih=20, opaque=0,
        patches=[
            (0, 1, 23, 18, 4, 4, ICON_START),
            (64, 1, 18, 18, 66, 4, ICON_A),
        ],
    ),
    dict(
        name='GOV_I (Quit/Re-try I)',
        bpp=0, cx=512, cy=179, ix=512, iy=186, iw=40, ih=20, opaque=0,
        patches=[
            (1, 1, 23, 18, 5, 4, ICON_START),
            (92, 1, 18, 18, 95, 4, ICON_A),
        ],
    ),
    dict(
        name='MENU_E 108x16 (Okay/Cancel E)',
        bpp=0, cx=352, cy=244, ix=448, iy=210, iw=27, ih=16, opaque=0,
        patches=[
            (2, 2, 13, 13, 2, 3, ICON_A),      # X (Okay)
            (54, 2, 13, 13, 54, 3, ICON_Y),    # Tri (Cancel)
        ],
    ),
    dict(
        name='MENU_F 108x16 (Okay/Cancel F)',
        bpp=0, cx=352, cy=244, ix=480, iy=203, iw=27, ih=16, opaque=0,
        patches=[
            (0, 2, 11, 13, 0, 4, ICON_A),
            (44, 2, 12, 13, 44, 4, ICON_Y),
        ],
    ),
    dict(
        name='MENU_I 108x16 (Okay/Cancel I)',
        bpp=0, cx=352, cy=244, ix=480, iy=230, iw=27, ih=16, opaque=0,
        patches=[
            (0, 2, 12, 13, 0, 4, ICON_A),
            (46, 2, 12, 13, 46, 4, ICON_Y),
        ],
    ),
    dict(
        name='MENU_N 108x16 (Okay/Cancel N)',
        bpp=0, cx=352, cy=244, ix=480, iy=234, iw=27, ih=16, opaque=0,
        patches=[
            (2, 2, 13, 13, 2, 3, ICON_A),
            (54, 2, 13, 13, 54, 3, ICON_Y),
        ],
    ),
    dict(
        name='MENU_E 104x20 (Select/Exit E)',
        bpp=0, cx=352, cy=245, ix=512, iy=37, iw=26, ih=20, opaque=0,
        patches=[
            (1, 4, 14, 14, 2, 6, ICON_A),
            (58, 5, 13, 14, 59, 7, ICON_Y),
        ],
    ),
    dict(
        name='MENU_N 104x20 (Select/Exit N)',
        bpp=0, cx=352, cy=245, ix=448, iy=483, iw=26, ih=20, opaque=0,
        patches=[
            (1, 4, 14, 14, 2, 6, ICON_A),
            (58, 5, 13, 14, 59, 7, ICON_Y),
        ],
    ),

    # --- 8bpp full-screen backdrops with baked PS1 button icons (opaque background) ---
    dict(
        name='PLAY_E/N (Character Select)',
        bpp=1, cx=320, cy=241, ix=512, iy=0, iw=160, ih=240, opaque=1,
        patches=[
            (106, 217, 14, 12, 107, 217, ICON_A),  # X Select
            (156, 217, 13, 12, 157, 217, ICON_Y),  # Tri Cancel
        ],
    ),
    dict(
        name='PLAY_F (Character Select F)',
        bpp=1, cx=512, cy=242, ix=320, iy=0, iw=160, ih=256, opaque=1,
        patches=[
            (88, 234, 12, 12, 88, 235, ICON_A),
            (177, 234, 12, 12, 177, 235, ICON_Y),
        ],
    ),
    dict(
        name='PLAY_I (Character Select I)',
        bpp=1, cx=512, cy=250, ix=320, iy=0, iw=160, ih=256, opaque=1,
        patches=[
            (99, 234, 12, 12, 99, 235, ICON_A),
            (172, 234, 12, 12, 172, 235, ICON_Y),
        ],
    ),
    dict(
        name='SELSTG_E (Stage Select E)',
        bpp=1, cx=640, cy=326, ix=640, iy=0, iw=320, ih=256, opaque=1,
        patches=[
            (235, 232, 15, 12, 237, 232, ICON_A),  # X Select
            (330, 232, 15, 12, 331, 232, ICON_Y),  # Tri Cancel
        ],
        bg_mode=1, sig=(348, 220, 6), clear=0x00018000,  # shares slot with SELSTG_N (rule 16)
    ),
    dict(
        name='SELSTG_N (Stage Select N)',
        bpp=1, cx=640, cy=480, ix=640, iy=0, iw=320, ih=240, opaque=1,
        patches=[
            (235, 217, 15, 12, 237, 217, ICON_A),
            (330, 217, 15, 12, 331, 217, ICON_Y),
        ],
        bg_mode=1, sig=(238, 220, 8), clear=0x00010000,  # shares slot with SELSTG_E (rule 15)
    ),
    dict(
        name='SEL_ITEM (Item Select EN)',
        bpp=1, cx=704, cy=496, ix=704, iy=256, iw=160, ih=240, opaque=1,
        patches=[
            (10, 215, 12, 12, 10, 215, ICON_A),      # X Add
            (47, 215, 12, 12, 47, 215, ICON_Y),      # Tri Remove
            (101, 215, 13, 12, 102, 215, ICON_START),# Start
        ],
        sig=(14, 219, 8), clear=0x00060000,  # shares slot with ITEMSELE (rule 18)
    ),
    dict(
        name='ITEMSELE (Item Select E)',
        bpp=1, cx=320, cy=511, ix=704, iy=256, iw=160, ih=256, opaque=1,
        patches=[
            (10, 225, 12, 12, 10, 225, ICON_A),
            (47, 225, 12, 12, 47, 225, ICON_Y),
            (101, 225, 13, 12, 102, 225, ICON_START),
        ],
        sig=(14, 229, 8), clear=0x00040000,  # shares slot with SEL_ITEM (rule 17)
    ),
    dict(
        name='RESULT (Results EN)',
        bpp=1, cx=0, cy=487, ix=640, iy=0, iw=160, ih=240, opaque=1,
        patches=[
            (10, 214, 13, 12, 11, 215, ICON_A),      # X Next
            (51, 213, 13, 12, 52, 214, ICON_START),  # Start Re-try
            (102, 214, 14, 12, 103, 215, ICON_Y),    # Tri Quit
        ],
        sig=(16, 218, 6), clear=0x00180000,  # shares slot with RESULT_E (rule 19)
    ),
    dict(
        name='RESULT_E (Results EN alt)',
        bpp=1, cx=0, cy=487, ix=640, iy=0, iw=160, ih=240, opaque=1,
        patches=[
            (30, 213, 13, 12, 31, 214, ICON_START),  # Start Re-try
            (89, 214, 13, 12, 89, 215, ICON_A),      # X Quit
        ],
        sig=(92, 218, 6), clear=0x00100000,  # shares slot with RESULT (rule 18)
    ),
    dict(
        name='RS_ENG (Results 256)',
        bpp=1, cx=320, cy=255, ix=448, iy=256, iw=160, ih=256, opaque=1,
        patches=[
            (10, 221, 13, 12, 11, 222, ICON_A),
            (51, 220, 13, 12, 52, 221, ICON_START),
            (102, 221, 14, 12, 103, 222, ICON_Y),
        ],
        sig=(16, 226, 6), clear=0x00200000,  # shares slot with TRN_ENG (rule 21)
    ),
    dict(
        name='TRN_ENG (Training 256)',
        bpp=1, cx=320, cy=255, ix=448, iy=256, iw=160, ih=256, opaque=1,
        patches=[
            (197, 220, 12, 12, 197, 221, ICON_A),    # X Quit
            (242, 219, 13, 12, 243, 220, ICON_START),# Start Re-try
        ],
        sig=(202, 224, 6), clear=0x00400000,  # shares slot with RS_ENG (rule 20)
    ),
    dict(
        name='TRAINING (Training 240)',
        bpp=1, cx=512, cy=242, ix=512, iy=256, iw=160, ih=240, opaque=1,
        patches=[
            (197, 212, 12, 12, 197, 213, ICON_A),
            (242, 211, 13, 12, 243, 212, ICON_START),
        ],
    ),
    # --- 8bpp Controller Configuration wooden frames (292x200) ---
    dict(
        name='MENU_N Controller (Okay/Cancel N)',
        bpp=1, cx=320, cy=258, ix=320, iy=263, iw=146, ih=200, opaque=1,
        patches=[
            (101, 184, 11, 11, 100, 183, ICON_A),
            (152, 184, 12, 11, 152, 183, ICON_Y),
        ],
        clear=0x0000000005000000,  # shares slot with MENU_F Controller (rule 26)
    ),
    dict(
        name='MENU_E Controller (Okay/Cancel E)',
        bpp=1, cx=320, cy=258, ix=320, iy=1, iw=146, ih=200, opaque=1,
        patches=[
            (101, 184, 11, 11, 100, 183, ICON_A),
            (152, 184, 12, 11, 152, 183, ICON_Y),
        ],
    ),
    dict(
        name='MENU_F Controller (Okay/Cancel F)',
        bpp=1, cx=320, cy=251, ix=320, iy=263, iw=146, ih=200, opaque=1,
        patches=[
            (88, 182, 11, 11, 88, 182, ICON_A),
            (139, 182, 12, 11, 139, 182, ICON_Y),
        ],
        sig=(90, 192, 6), clear=0x0000000005000000,  # shares slot with MENU_N Controller (rule 24)
    ),
    dict(
        name='MENU_I Controller (Okay/Cancel I)',
        bpp=1, cx=320, cy=255, ix=320, iy=264, iw=146, ih=200, opaque=1,
        patches=[
            (85, 182, 11, 11, 85, 182, ICON_A),
            (136, 182, 12, 11, 136, 182, ICON_Y),
        ],
    ),
]

def badge_rgb555(icon_id, bx, by):
    grid = ICON_GRIDS[icon_id]
    pal = ICON_PALS[icon_id]
    if bx < 0 or by < 0 or bx >= 12 or by >= 12:
        return None
    v = grid[by][bx]
    if v == 0:
        return None
    key = ICON_PAL_KEYS[v - 1]
    return pal[key]

def apply_rule_to_tim(rule, data):
    import numpy as np
    res = ib.decode_tim(data, 0)
    if not res: return None
    w, h, ix, iy, bpp, rgba = res
    # Decode raw indices + CLUT
    m, fl = struct.unpack_from('<II', data, 0)
    has = (fl >> 3) & 1
    p = 8
    clen, cx, cy, cw, ch = struct.unpack_from('<IHHHH', data, p)
    clut = [struct.unpack_from('<H', data, p+12+k*2)[0] for k in range(cw*ch)]
    if has: p += clen
    ilen, ix, iy, iw, ih = struct.unpack_from('<IHHHH', data, p)
    pix = p + 12
    # Copy indices
    if bpp == 0:
        arr = np.zeros((h, w), dtype=np.uint8)
        for y in range(h):
            for x in range(w):
                b = data[pix + y*(iw*2) + (x>>1)]
                arr[y, x] = (b & 15) if (x & 1) == 0 else (b >> 4)
    else:
        arr = np.frombuffer(data[pix:pix + w*h], dtype=np.uint8).reshape(h, w).copy()
    out_rgba = bytearray(w * h * 4)
    # Pre-fill from original palette/swapped indices
    for y in range(h):
        for x in range(w):
            v = clut[int(arr[y, x])] if int(arr[y, x]) < len(clut) else 0
            r, g, b = (v&31)*8, ((v>>5)&31)*8, ((v>>10)&31)*8
            a = 0 if (bpp == 0 and v == 0) else 255
            o = (y*w+x)*4
            out_rgba[o:o+4] = bytes((r, g, b, a))
    # Apply patches
    for (ex, ey, ew, eh, bx, by, icon_id) in rule['patches']:
        if rule['opaque']:
            if rule.get('bg_mode', 0) == 1:
                bg_y0 = min(h - 1, ey + eh + 2)
                bg_y1 = min(h, bg_y0 + 4)
            else:
                bg_y0 = max(0, ey - 5)
                bg_y1 = max(bg_y0 + 1, ey - 1)
            # Find mode index in clean band
            cnt = {}
            for yy in range(bg_y0, bg_y1):
                for xx in range(ex, min(w, ex+ew)):
                    idx = int(arr[yy, xx])
                    cnt[idx] = cnt.get(idx, 0) + 1
            mode_idx = max(cnt.items(), key=lambda kv: kv[1])[0] if cnt else 0
            v = clut[mode_idx] if mode_idx < len(clut) else 0
            er = (v&31)*8; eg = ((v>>5)&31)*8; eb = ((v>>10)&31)*8
            for y in range(ey, min(h, ey+eh)):
                for x in range(ex, min(w, ex+ew)):
                    o = (y*w+x)*4
                    out_rgba[o:o+4] = bytes((er, eg, eb, 255))
        else:
            # Transparent erase box
            for y in range(ey, min(h, ey+eh)):
                for x in range(ex, min(w, ex+ew)):
                    o = (y*w+x)*4
                    out_rgba[o:o+4] = bytes((0, 0, 0, 0))
        # Stamp 12x12 badge
        for ty in range(12):
            for tx in range(12):
                v = badge_rgb555(icon_id, tx, ty)
                if v is not None:
                    px, py = bx + tx, by + ty
                    if 0 <= px < w and 0 <= py < h:
                        r = ((v & 31) << 3) | ((v & 31) >> 2)
                        g = (((v >> 5) & 31) << 3) | (((v >> 5) & 31) >> 2)
                        b = (((v >> 10) & 31) << 3) | (((v >> 10) & 31) >> 2)
                        o = (py*w+px)*4
                        out_rgba[o:o+4] = bytes((r, g, b, 255))
    return w, h, bytes(out_rgba)

def save_png(path, w, h, rgba):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = bytearray()
    for y in range(h):
        raw.append(0); raw.extend(rgba[y*w*4:(y+1)*w*4])
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(bytes(raw))) + chunk(b'IEND', b'')
    pathlib.Path(path).write_bytes(png)

def composite_chk(w, h, rgba, bg=(24, 24, 28)):
    out = bytearray(rgba)
    for i in range(w*h):
        if out[i*4+3] == 0:
            c = 32 if ((i % w)//4 + (i // w)//4) & 1 else 56
            out[i*4:i*4+4] = bytes((c, c, c+4, 255))
        else:
            out[i*4+3] = 255
    return bytes(out)

def render_previews(out_root='build/tex_preview'):
    from PIL import Image
    out_dir = pathlib.Path(out_root) / 'patched'
    out_dir.mkdir(parents=True, exist_ok=True)

    # 1. 4bpp standalone previews
    rule_by_prefix = {r['name'].split()[0]: r for r in RULES}
    # Handle duplicate first tokens by unique exact key
    def find_rule(key):
        for r in RULES:
            if r['name'].startswith(key):
                return r
        raise KeyError(key)

    previews_4 = [
        ('MBUTTON', '@172_MBUTTON.TIM', 0, 'MBUTTON'),
        ('XTOSEL', '@172_XTOSEL.TIM', 0, 'XTOSEL'),
        ('GOVER', '@95_GOVER.ARC', 0x48a0, 'GOVER'),
        ('MENU_E_108x16', '@117_MENU_E.ARC', 0x18d8c, 'MENU_E 108x16'),
        ('MENU_E_104x20', '@117_MENU_E.ARC', 0x1893c, 'MENU_E 104x20'),
    ]
    for lbl, arc, pos, rkey in previews_4:
        off, sz = ib.entries[arc]
        d = ib.read_vol(off, sz)[pos:]
        w, h, rgba = apply_rule_to_tim(find_rule(rkey), d)
        sc = 4
        im = Image.frombytes('RGBA', (w, h), composite_chk(w, h, rgba))
        im.resize((w*sc, h*sc), Image.NEAREST).save(out_dir / f'{lbl}.png')
        print(f'Preview 4bpp: {lbl} -> {out_dir}/{lbl}.png')

    # 2. 8bpp backdrop previews (crop bottom prompt bar at 2x)
    previews_8 = [
        ('PLAY_E', '@139_PLAY_E.ARC', 0x10, 'PLAY_E/N', (90, 204, 230, 236)),
        ('SELSTG_N', '@156_SELECTSTG.ARC', 0x94, 'SELSTG_N', (220, 206, 440, 236)),
        ('SELSTG_E', '@156_SELSTG_E.ARC', 0x94, 'SELSTG_E', (220, 222, 440, 250)),
        ('SEL_ITEM', '@95_SEL_ITEM.TIM', 0, 'SEL_ITEM', (0, 206, 196, 234)),
        ('ITEMSELE', '@95_ITEMSELE.TIM', 0, 'ITEMSELE', (0, 216, 196, 244)),
        ('RESULT', '@95_RESULT.TIM', 0, 'RESULT (', (0, 206, 200, 232)),
        ('RESULT_E', '@95_RESULT_E.TIM', 0, 'RESULT_E', (0, 206, 200, 232)),
        ('RS_ENG', '@95_RS_ENG.TIM', 0, 'RS_ENG', (0, 214, 200, 240)),
        ('TRN_ENG', '@95_TRN_ENG.TIM', 0, 'TRN_ENG', (185, 212, 290, 240)),
        ('TRAINING', '@95_TRAINING.TIM', 0, 'TRAINING', (185, 204, 290, 232)),
    ]
    for lbl, arc, pos, rkey, crop in previews_8:
        off, sz = ib.entries[arc]
        d = ib.read_vol(off, sz)[pos:]
        w, h, rgba = apply_rule_to_tim(find_rule(rkey), d)
        im = Image.frombytes('RGBA', (w, h), rgba)
        x0, y0, x1, y1 = crop
        cr = im.crop((x0, y0, x1, y1))
        cr = cr.resize((cr.width*2, cr.height*2), Image.NEAREST)
        cr.save(out_dir / f'{lbl}.png')
        print(f'Preview 8bpp: {lbl} -> {out_dir}/{lbl}.png')

def emit_cpp_include(path, disabled=False):
    # Native TIM VRAM halfword coordinates (ix, iy):
    #   4bpp: 4 pixels per halfword horizontally; 8bpp: 2 pixels per halfword horizontally.
    lines = []
    lines.append('// Auto-generated by tools/gen_button_patches.py — DO NOT EDIT BY HAND.')
    lines.append('// VRAM/CLUT patch table replacing PS1 button icons with Xbox 360 button icons.')
    lines.append('')
    rules = [] if disabled else RULES
    rule_count = len(rules)
    patch_count = sum(len(r['patches']) for r in rules)
    lines.append(f'static constexpr uint32_t kButtonRuleCount = {rule_count}u;')
    lines.append(f'static constexpr uint32_t kButtonPatchCount = {patch_count}u;')
    lines.append('')
    if rule_count == 0:
        lines.append('static constexpr ButtonRule kButtonRules[1] = { { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 255u, 0u, 0ULL } };')
        lines.append('static constexpr ButtonPatch kButtonPatches[1] = { { 0u, 0u, 0u, 0u, 0u, 0u, 0u } };')
    else:
        lines.append('static constexpr ButtonRule kButtonRules[kButtonRuleCount] = {')
        flat_idx = 0
        for ri, r in enumerate(rules):
            p0 = flat_idx
            pn = len(r['patches'])
            flat_idx += pn
            ix = r['ix'] & 1023
            iy = r['iy'] & 511
            iw = r['iw']
            ih = r['ih']
            sig = r.get('sig', (0, 0, 255))
            bg_mode = r.get('bg_mode', 0)
            clear = r.get('clear', 0)
            lines.append(f'    // [{ri}] {r["name"]}')
            lines.append(
                f'    {{ {r["cx"]}u, {r["cy"]}u, {r["bpp"]}u, {r["opaque"]}u, '
                f'{ix}u, {iy}u, {iw}u, {ih}u, {p0}u, {pn}u, '
                f'{sig[0]}u, {sig[1]}u, {sig[2]}u, {bg_mode}u, 0x{clear:016X}ULL }},')
        lines.append('};')
        lines.append('')
        lines.append('static constexpr ButtonPatch kButtonPatches[kButtonPatchCount] = {')
        for r in rules:
            lines.append(f'    // {r["name"]}')
            for (ex, ey, ew, eh, bx, by, icon_id) in r['patches']:
                lines.append(
                    f'    {{ {ex}u, {ey}u, {ew}u, {eh}u, {bx}u, {by}u, {icon_id}u }},')
        lines.append('};')
    lines.append('')
    out = pathlib.Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text('\n'.join(lines), encoding='utf-8')
    print(f'Wrote {path} ({rule_count} rules, {patch_count} icon patches)')


def main():
    ap = argparse.ArgumentParser(description='Generate Tenchu PS1 -> Xbox 360 button texture patch table.')
    default_out = REPO_ROOT / 'runtime' / 'gpu' / 'button_patches.inc'
    ap.add_argument('--out', default=str(default_out), help='Output .inc header path')
    ap.add_argument('--bin', default='', help='Optional Tenchu .bin path for CLUT verification')
    ap.add_argument('--disable', action='store_true', help='Emit empty rule table (original PS1 buttons)')
    ap.add_argument('--verify', action='store_true', help='Verify CLUT slot allocation on all 15 TIMs (needs numpy)')
    ap.add_argument('--preview', default='', help='Optional preview output directory (needs Pillow)')
    args = ap.parse_args()

    if args.bin:
        ib.set_bin_path(args.bin)

    emit_cpp_include(args.out, disabled=args.disable)

    if not args.disable and args.verify:
        import verify_clut_patch
        if not ib.available():
            print('WARN: Tenchu .bin not found; skipped CLUT verification', file=sys.stderr)
        else:
            verify_clut_patch.run_all()

    if not args.disable and args.preview:
        if not ib.available():
            print('WARN: Tenchu .bin not found; skipped previews', file=sys.stderr)
        else:
            render_previews(args.preview)


if __name__ == '__main__':
    main()

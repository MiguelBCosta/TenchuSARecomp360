#!/usr/bin/env python3
"""Simulate the exact C++ xbox_tex_patch::stamp_rule() CLUT-slot allocation on real TIM files
from DATA.VOL and render true 4bpp/8bpp CLUT-looked-up previews."""

import pathlib
import struct
import sys

TOOLS_DIR = pathlib.Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import tenchu_vol as ib
import gen_button_patches as gbp
import numpy as np
from PIL import Image

def sim_rule(rule, data):
    # Decode TIM into raw index array (h, w), clut array (cw*ch), bpp
    m, fl = struct.unpack_from('<II', data, 0)
    bpp = fl & 7; has = (fl >> 3) & 1
    p = 8; clen = 0; clut = []
    if has:
        clen, cx, cy, cw, ch = struct.unpack_from('<IHHHH', data, p)
        clut = [struct.unpack_from('<H', data, p+12+k*2)[0] for k in range(cw*ch)]
        p += clen
    ilen, ix, iy, iw, ih = struct.unpack_from('<IHHHH', data, p)
    pix = p + 12
    w = iw * (4 if bpp == 0 else 2 if bpp == 1 else 1)
    h = ih
    if bpp == 0:
        arr = np.zeros((h, w), dtype=np.uint8)
        for y in range(h):
            for x in range(w):
                b = data[pix + y*(iw*2) + (x>>1)]
                arr[y, x] = (b & 15) if (x & 1) == 0 else (b >> 4)
    else:
        arr = np.frombuffer(data[pix:pix + w*h], dtype=np.uint8).reshape(h, w).copy()

    max_idx = 16 if bpp == 0 else 256
    clut_mut = list(clut) + [0] * (max_idx - len(clut))

    def in_erase(px, py):
        for (ex, ey, ew, eh, bx, by, ic) in rule['patches']:
            if ex <= px < ex + ew and ey <= py < ey + eh:
                return True
        return False

    # Compute bg_idx
    counts_out = [0] * max_idx
    if rule['opaque']:
        ex, ey, ew, eh = rule['patches'][0][:4]
        if rule.get('bg_mode', 0) == 1:
            y0 = min(h - 1, ey + eh + 2); y1 = min(h, y0 + 4)
        else:
            y0 = max(0, ey - 5); y1 = max(y0 + 1, ey - 1)
        hist = [0] * max_idx
        for yy in range(y0, y1):
            for xx in range(ex, min(w, ex + ew)):
                hist[int(arr[yy, xx])] += 1
        bg_idx = int(np.argmax(hist))
        for yy in range(h):
            for xx in range(w):
                if not in_erase(xx, yy):
                    counts_out[int(arr[yy, xx])] += 1
    else:
        for yy in range(h):
            for xx in range(w):
                if not in_erase(xx, yy):
                    counts_out[int(arr[yy, xx])] += 1
        bg_idx = int(np.argmax(counts_out))

    # Pass 1: erase all patch boxes first
    for (ex, ey, ew, eh, bx, by, icon_id) in rule['patches']:
        arr[ey:min(h, ey+eh), ex:min(w, ex+ew)] = bg_idx
    # Recompute counts outside erase boxes
    counts_out = [0] * max_idx
    for yy in range(h):
        for xx in range(w):
            if not in_erase(xx, yy):
                counts_out[int(arr[yy, xx])] += 1

    unique_icons = sorted(set(p[6] for p in rule['patches']))
    global_taken = [False] * max_idx
    global_taken[bg_idx] = True
    total_free = sum(1 for i in range(max_idx) if counts_out[i] == 0)
    free_left = total_free
    icon_done = {}
    icon_slots = {}

    def alloc_or_match(icon_id, target_rgb, can_use_free):
        nonlocal free_left
        if can_use_free and free_left > 0:
            for i in range(max_idx):
                if not global_taken[i] and counts_out[i] == 0:
                    global_taken[i] = True
                    free_left -= 1
                    clut_mut[i] = target_rgb
                    return i
        best_i, best_dist = 0, 999999
        for i in range(max_idx):
            if global_taken[i]: continue
            cv = clut_mut[i]
            dr = (cv & 31) - (target_rgb & 31)
            dg = ((cv >> 5) & 31) - ((target_rgb >> 5) & 31)
            db = ((cv >> 10) & 31) - ((target_rgb >> 10) & 31)
            dist = dr*dr + dg*dg + db*db
            if dist < best_dist: best_dist = dist; best_i = i
        return best_i

    slot_report = []
    for (ex, ey, ew, eh, bx, by, icon_id) in rule['patches']:
        if icon_id not in icon_done:
            icon_done[icon_id] = True
            pal_rgb = [gbp.ICON_PALS[icon_id][k] for k in gbp.ICON_PAL_KEYS]
            bodies_left = sum(1 for ic in unique_icons if ic >= icon_id and not icon_done.get(ic, ic == icon_id and False))
            # Note: icon_done[icon_id] is already True, so count future ones > icon_id not in icon_done
            bodies_future = sum(1 for ic in unique_icons if ic > icon_id and not icon_done.get(ic, False))
            slots = [0, 0, 0, 0]
            slots[0] = alloc_or_match(icon_id, pal_rgb[0], free_left > bodies_future + 1)
            slots[1] = alloc_or_match(icon_id, pal_rgb[1], free_left > 0)
            slots[3] = alloc_or_match(icon_id, pal_rgb[3], free_left > bodies_future)
            if free_left > bodies_future:
                slots[2] = alloc_or_match(icon_id, pal_rgb[2], True)
            else:
                slots[2] = slots[1]
            icon_slots[icon_id] = slots
            slot_report.append((['A','B','X','Y','START'][icon_id], total_free, slots))
        slots = icon_slots[icon_id]
        # 3. stamp
        grid = gbp.ICON_GRIDS[icon_id]
        for ty in range(12):
            for tx in range(12):
                v = grid[ty][tx]
                if v == 0: continue
                px, py = bx + tx, by + ty
                if 0 <= px < w and 0 <= py < h:
                    arr[py, px] = slots[v - 1]
    return w, h, bpp, arr, clut_mut, bg_idx, slot_report

def rgb555_to_rgb8(v):
    r = (v & 31) << 3; g = ((v >> 5) & 31) << 3; b = ((v >> 10) & 31) << 3
    return (r, g, b)

def render_clut(w, h, bpp, arr, clut_mut):
    rgba = bytearray(w * h * 4)
    for y in range(h):
        for x in range(w):
            idx = int(arr[y, x])
            if bpp == 0 and clut_mut[idx] == 0:
                rgba[(y*w+x)*4:(y*w+x)*4+4] = bytes((0,0,0,0))
            else:
                r, g, b = rgb555_to_rgb8(clut_mut[idx])
                rgba[(y*w+x)*4:(y*w+x)*4+4] = bytes((r, g, b, 255))
    return bytes(rgba)

checks = [
    ('MBUTTON', '@172_MBUTTON.TIM', 0, 'MBUTTON'),
    ('XTOSEL', '@172_XTOSEL.TIM', 0, 'XTOSEL'),
    ('GOVER', '@95_GOVER.ARC', 0x48a0, 'GOVER'),
    ('MENU_E_108', '@117_MENU_E.ARC', 0x18d8c, 'MENU_E 108x16'),
    ('MENU_E_104', '@117_MENU_E.ARC', 0x1893c, 'MENU_E 104x20'),
    ('PLAY_E', '@139_PLAY_E.ARC', 0x10, 'PLAY_E/N'),
    ('SELSTG_N', '@156_SELECTSTG.ARC', 0x94, 'SELSTG_N'),
    ('SELSTG_E', '@156_SELSTG_E.ARC', 0x94, 'SELSTG_E'),
    ('SEL_ITEM', '@95_SEL_ITEM.TIM', 0, 'SEL_ITEM'),
    ('ITEMSELE', '@95_ITEMSELE.TIM', 0, 'ITEMSELE'),
    ('RESULT', '@95_RESULT.TIM', 0, 'RESULT ('),
    ('RESULT_E', '@95_RESULT_E.TIM', 0, 'RESULT_E'),
    ('RS_ENG', '@95_RS_ENG.TIM', 0, 'RS_ENG'),
    ('TRN_ENG', '@95_TRN_ENG.TIM', 0, 'TRN_ENG'),
    ('TRAINING', '@95_TRAINING.TIM', 0, 'TRAINING'),
]

def find_rule(key):
    for r in gbp.RULES:
        if r['name'].startswith(key): return r
    raise KeyError(key)

def run_all(out_dir='build/tex_preview/clut_sim'):
    out_path = pathlib.Path(out_dir) if out_dir else None
    if out_path:
        out_path.mkdir(parents=True, exist_ok=True)
    for lbl, arc, pos, rkey in checks:
        off, sz = ib.entries[arc]
        d = ib.read_vol(off, sz)[pos:]
        rule = find_rule(rkey)
        w, h, bpp, arr, clut_mut, bg_idx, rep = sim_rule(rule, d)
        print(f'{lbl:12s} {w}x{h} bpp={bpp} bg={bg_idx}: ' + ' | '.join(f'{nm}:free={fr} slots={sl}' for nm,fr,sl in rep))
        if out_path:
            rgba = render_clut(w, h, bpp, arr, clut_mut)
            im = Image.frombytes('RGBA', (w, h), rgba)
            if w > 200:
                x0 = max(0, rule['patches'][0][0] - 12)
                y0 = max(0, rule['patches'][0][1] - 10)
                x1 = min(w, rule['patches'][-1][0] + rule['patches'][-1][2] + 80)
                y1 = min(h, rule['patches'][0][1] + 30)
                cr = im.crop((x0, y0, x1, y1))
                cr = cr.resize((cr.width*2, cr.height*2), Image.NEAREST)
                cr.save(out_path / f'{lbl}.png')
            else:
                im.resize((w*4, h*4), Image.NEAREST).save(out_path / f'{lbl}.png')


if __name__ == '__main__':
    run_all()

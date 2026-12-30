#!/usr/bin/env python3
"""Generate runtime/gpu/hd_ui_atlas.h containing:
  - Anti-aliased RLE alpha glyph atlases from open-source Apache 2.0 Droid fonts
    (DroidSans-Bold.ttf & DroidSerif-Bold.ttf).
  - 4x-supersampled glossy 48x48 Xbox 360 jewel button badges (A, B, X, Y, START).

Generated header is self-contained, endian-safe (uint32_t ARGB + uint8_t arrays),
and safe to check into a public repository with proper Apache 2.0 font attribution.
"""

import argparse
import math
import os
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

# Point these at the Apache-2.0 Droid fonts (only needed to regenerate the atlas).
DEFAULT_SANS = os.environ.get("DROID_SANS", "DroidSans-Bold.ttf")
DEFAULT_SERIF = os.environ.get("DROID_SERIF", "DroidSerif-Bold.ttf")

BADGE_SIZE = 48
SS = 4  # 4x supersampling (192x192 -> 48x48)


def encode_packbits(data: bytes) -> bytes:
    """Compact PackBits-style RLE:
      ctrl < 128:  literal run of (ctrl + 1) bytes follow
      ctrl >= 128: repeat next byte (ctrl - 128 + 2) times (max 129)
    """
    out = bytearray()
    n = len(data)
    i = 0
    while i < n:
        # Check for a repeat run of length >= 3 (or 2 at end/between runs)
        run_len = 1
        while i + run_len < n and run_len < 129 and data[i + run_len] == data[i]:
            run_len += 1
        if run_len >= 3:
            out.append(128 + (run_len - 2))
            out.append(data[i])
            i += run_len
        else:
            lit_start = i
            while i < n and (i - lit_start) < 128:
                if i + 2 < n and data[i] == data[i + 1] == data[i + 2]:
                    break
                i += 1
            lit_len = i - lit_start
            out.append(lit_len - 1)
            out.extend(data[lit_start:i])
    return bytes(out)


def rasterize_font(ttf_path: str, font_size: int, codepoints: list[int]):
    font = ImageFont.truetype(ttf_path, font_size)
    ascent, descent = font.getmetrics()
    pad = 4
    canvas_w = font_size * 2 + pad * 2
    canvas_h = ascent + descent + pad * 2
    baseline_y = pad + ascent
    origin_x = pad + 4

    glyphs = []
    blob = bytearray()
    for cp in codepoints:
        ch = chr(cp)
        try:
            adv_f = font.getlength(ch)
        except Exception:
            adv_f = float(font_size * 0.5)
        adv = max(1, min(255, int(round(adv_f))))

        im = Image.new("L", (canvas_w, canvas_h), 0)
        draw = ImageDraw.Draw(im)
        if cp not in (0x20, 0x7F):
            draw.text((origin_x, baseline_y), ch, fill=255, font=font, anchor="ls")
        elif cp == 0x7F:
            # Crisp small hollow box matching @322_FONT.TIM slot 0x7F
            bx0, by0 = origin_x + 2, baseline_y - int(ascent * 0.72)
            bx1, by1 = origin_x + int(font_size * 0.52), baseline_y
            draw.rectangle([bx0, by0, bx1, by1], outline=255, width=max(2, font_size // 12))

        bbox = im.getbbox()
        if bbox is None:
            glyphs.append((len(blob), 0, 0, 0, 0, adv))
            continue

        x0, y0, x1, y1 = bbox
        crop = im.crop((x0, y0, x1, y1))
        w, h = crop.size
        raw = crop.tobytes()
        rle = encode_packbits(raw)
        bx = max(-128, min(127, x0 - origin_x))
        by = max(-128, min(127, y0 - baseline_y))
        glyphs.append((len(blob), w, h, bx, by, adv))
        blob.extend(rle)

    return ascent, descent, glyphs, bytes(blob)


def clamp_u8(v: float) -> int:
    if v <= 0.0:
        return 0
    if v >= 255.0:
        return 255
    return int(round(v))


def blend_over(dst, sr, sg, sb, sa):
    da = dst[3]
    out_a = sa + da * (1.0 - sa)
    if out_a <= 1e-6:
        return (0.0, 0.0, 0.0, 0.0)
    out_r = (sr * sa + dst[0] * da * (1.0 - sa)) / out_a
    out_g = (sg * sa + dst[1] * da * (1.0 - sa)) / out_a
    out_b = (sb * sa + dst[2] * da * (1.0 - sa)) / out_a
    return (out_r, out_g, out_b, out_a)


def make_jewel_badge(label: str, body_rgb, rim_rgb, hi_rgb, dark_rgb, font_path: str, is_start: bool = False):
    S = BADGE_SIZE * SS
    cx = (S - 1) * 0.5
    cy = (S - 1) * 0.5
    outer_r = S * 0.445
    rim_r = S * 0.415
    dome_r = S * 0.375

    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    px = im.load()

    if not is_start:
        for y in range(S):
            for x in range(S):
                dx = x - cx
                dy = y - cy
                d = math.hypot(dx, dy)

                # Soft drop shadow shifted slightly down
                ds = math.hypot(dx, dy - S * 0.025)
                col = (0.0, 0.0, 0.0, 0.0)
                if ds < outer_r + S * 0.045:
                    t = 1.0 - max(0.0, (ds - outer_r * 0.90) / (S * 0.095))
                    t = max(0.0, min(1.0, t))
                    col = blend_over(col, 0.0, 0.0, 0.0, 0.55 * t * t)

                # Outer dark chrome ring
                if d <= outer_r + 1.0:
                    a = max(0.0, min(1.0, outer_r + 0.5 - d))
                    # Subtle top-left metallic sheen on bezel
                    bevel = 0.5 - 0.5 * (dy / max(outer_r, 1.0))
                    rr = 28.0 + 38.0 * bevel
                    gg = 30.0 + 38.0 * bevel
                    bb = 34.0 + 42.0 * bevel
                    col = blend_over(col, rr, gg, bb, a)

                # Colored metallic rim
                if d <= rim_r + 1.0:
                    a = max(0.0, min(1.0, rim_r + 0.5 - d))
                    bevel = max(0.0, min(1.0, 0.55 - 0.45 * (dy / max(rim_r, 1.0))))
                    rr = rim_rgb[0] * (0.55 + 0.55 * bevel)
                    gg = rim_rgb[1] * (0.55 + 0.55 * bevel)
                    bb = rim_rgb[2] * (0.55 + 0.55 * bevel)
                    col = blend_over(col, rr, gg, bb, a)

                # Glossy radial dome
                if d <= dome_r + 1.0:
                    a = max(0.0, min(1.0, dome_r + 0.5 - d))
                    nx = dx / dome_r
                    ny = dy / dome_r
                    r2 = min(1.0, nx * nx + ny * ny)
                    nz = math.sqrt(max(0.0, 1.0 - r2))

                    # Base vertical gradient + spherical shading
                    light = max(0.0, -0.20 * nx - 0.52 * ny + 0.83 * nz)
                    bottom_bounce = max(0.0, ny) * (1.0 - nz * 0.5) * 0.40
                    rr = dark_rgb[0] + (body_rgb[0] - dark_rgb[0]) * (0.35 + 0.65 * light) + (hi_rgb[0] - body_rgb[0]) * bottom_bounce
                    gg = dark_rgb[1] + (body_rgb[1] - dark_rgb[1]) * (0.35 + 0.65 * light) + (hi_rgb[1] - body_rgb[1]) * bottom_bounce
                    bb = dark_rgb[2] + (body_rgb[2] - dark_rgb[2]) * (0.35 + 0.65 * light) + (hi_rgb[2] - body_rgb[2]) * bottom_bounce

                    # Subtle inner edge vignette
                    edge_dark = 1.0 - 0.42 * (r2 ** 2.2)
                    rr *= edge_dark
                    gg *= edge_dark
                    bb *= edge_dark

                    # Crisp top crescent specular highlight
                    hy = (ny + 0.46) / 0.42
                    hx = nx / 0.72
                    spec_d = hx * hx + hy * hy
                    if spec_d < 1.0 and ny < 0.05:
                        sp = (1.0 - spec_d) ** 1.65 * (0.78 - 0.35 * max(0.0, ny + 0.5))
                        sp = max(0.0, min(0.80, sp))
                        rr = rr * (1.0 - sp) + 255.0 * sp
                        gg = gg * (1.0 - sp) + 255.0 * sp
                        bb = bb * (1.0 - sp) + 255.0 * sp

                    col = blend_over(col, rr, gg, bb, a)

                if col[3] > 0.0:
                    px[x, y] = (clamp_u8(col[0]), clamp_u8(col[1]), clamp_u8(col[2]), clamp_u8(col[3] * 255.0))

        # Bold crisp centered letter with subtle dark shadow
        glyph_font = ImageFont.truetype(font_path, int(S * 0.56))
        sh = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        sd = ImageDraw.Draw(sh)
        sd.text((cx, cy + S * 0.032), label, fill=(0, 0, 0, 150), font=glyph_font, anchor="mm")
        im = Image.alpha_composite(im, sh)

        fg = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        fd = ImageDraw.Draw(fg)
        fd.text((cx, cy + S * 0.010), label, fill=(255, 255, 255, 255), font=glyph_font, anchor="mm")
        im = Image.alpha_composite(im, fg)
    else:
        # Silver-chrome Xbox 360 START capsule button with right triangle
        pw = S * 0.88
        ph = S * 0.62
        cap_r = ph * 0.5
        half_flat = max(0.0, (pw - ph) * 0.5)

        def pill_sdf(x, y, shrink=0.0):
            dx = max(0.0, abs(x - cx) - half_flat)
            dy = abs(y - cy)
            return math.hypot(dx, dy) - (cap_r - shrink)

        for y in range(S):
            for x in range(S):
                col = (0.0, 0.0, 0.0, 0.0)
                ds = pill_sdf(x, y - S * 0.025, -S * 0.04)
                if ds < 0.0:
                    t = max(0.0, min(1.0, -ds / (S * 0.08)))
                    col = blend_over(col, 0.0, 0.0, 0.0, 0.55 * t * t)

                d0 = pill_sdf(x, y, 0.0)
                if d0 < 1.0:
                    a = max(0.0, min(1.0, 0.5 - d0))
                    bevel = 0.5 - 0.5 * ((y - cy) / cap_r)
                    col = blend_over(col, 26 + 34 * bevel, 30 + 36 * bevel, 36 + 40 * bevel, a)

                d1 = pill_sdf(x, y, S * 0.032)
                if d1 < 1.0:
                    a = max(0.0, min(1.0, 0.5 - d1))
                    ny = (y - cy) / max(cap_r - S * 0.032, 1.0)
                    # Brushed metallic silver vertical gradient
                    t = max(0.0, min(1.0, 0.5 - 0.5 * ny))
                    base = 115.0 + 112.0 * (t ** 1.15)
                    # Glossy top highlight band
                    if ny < -0.05:
                        sp = max(0.0, 1.0 - abs(ny + 0.52) / 0.44) ** 1.8 * 0.55
                        base = base * (1.0 - sp) + 255.0 * sp
                    rr = base * 0.96
                    gg = base * 0.99
                    bb = min(255.0, base * 1.04)
                    # Inner dark rim darkening
                    rim_t = max(0.0, min(1.0, (d1 + S * 0.055) / (S * 0.055)))
                    shade = 1.0 - 0.35 * (rim_t ** 2)
                    col = blend_over(col, rr * shade, gg * shade, bb * shade, a)

                if col[3] > 0.0:
                    px[x, y] = (clamp_u8(col[0]), clamp_u8(col[1]), clamp_u8(col[2]), clamp_u8(col[3] * 255.0))

        # Crisp dark-charcoal right-pointing play triangle with subtle light bevel
        tri_h = S * 0.28
        tri_w = S * 0.25
        tx0 = cx - tri_w * 0.38
        tx1 = tx0 + tri_w
        pts_hi = [(tx0, cy - tri_h * 0.5 + S * 0.015), (tx1, cy + S * 0.015), (tx0, cy + tri_h * 0.5 + S * 0.015)]
        pts = [(tx0, cy - tri_h * 0.5), (tx1, cy), (tx0, cy + tri_h * 0.5)]
        hi_layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        ImageDraw.Draw(hi_layer).polygon(pts_hi, fill=(255, 255, 255, 190))
        im = Image.alpha_composite(im, hi_layer)
        fg = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        ImageDraw.Draw(fg).polygon(pts, fill=(32, 36, 44, 255))
        im = Image.alpha_composite(im, fg)

    return im.resize((BADGE_SIZE, BADGE_SIZE), Image.LANCZOS)


def quantize_badge_argb(im: Image.Image):
    """Quantize a 48x48 RGBA badge to 256-entry ARGB palette (index 0 = transparent)."""
    rgba = im.convert("RGBA")
    w, h = rgba.size
    px = rgba.load()

    # Quantize to 255 colors using Pillow MEDIANCUT (preserves alpha well)
    q = rgba.quantize(colors=255, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    qpx = q.load()
    pal_raw = q.getpalette("RGBA")  # 256 * 4 bytes if RGBA mode supported

    if pal_raw is None or len(pal_raw) < 256 * 4:
        # Fallback: compute average RGBA per bucket
        buckets = [[0, 0, 0, 0, 0] for _ in range(255)]
        for y in range(h):
            for x in range(w):
                r, g, b, a = px[x, y]
                if a == 0:
                    continue
                idx = qpx[x, y] % 255
                bk = buckets[idx]
                bk[0] += r; bk[1] += g; bk[2] += b; bk[3] += a; bk[4] += 1
        pal = [0x00000000]
        for bk in buckets:
            if bk[4] == 0:
                pal.append(0x00000000)
            else:
                n = bk[4]
                pal.append((clamp_u8(bk[3] / n) << 24) | (clamp_u8(bk[0] / n) << 16) |
                           (clamp_u8(bk[1] / n) << 8) | clamp_u8(bk[2] / n))
    else:
        pal = [0x00000000]
        for i in range(255):
            r, g, b, a = pal_raw[i * 4 : i * 4 + 4]
            pal.append((a << 24) | (r << 16) | (g << 8) | b)

    # Remap pixels so transparent -> 0, others -> idx+1 (and trim unused? keep 256 entries for simplicity)
    indices = bytearray(w * h)
    used_map = {0: 0}
    compact_pal = [0x00000000]
    for y in range(h):
        for x in range(w):
            _, _, _, a = px[x, y]
            if a < 2:
                indices[y * w + x] = 0
                continue
            src_idx = (qpx[x, y] % 255) + 1
            if src_idx not in used_map:
                used_map[src_idx] = len(compact_pal)
                compact_pal.append(pal[src_idx])
            indices[y * w + x] = used_map[src_idx]

    while len(compact_pal) < 256:
        compact_pal.append(0x00000000)
    return compact_pal[:256], bytes(indices)


def decode_packbits_py(blob: bytes, off: int, w: int, h: int) -> bytes:
    total = w * h
    out = bytearray()
    i = off
    while len(out) < total:
        ctrl = blob[i]
        i += 1
        if ctrl < 128:
            cnt = ctrl + 1
            out.extend(blob[i : i + cnt])
            i += cnt
        else:
            cnt = (ctrl - 128) + 2
            val = blob[i]
            i += 1
            out.extend(bytes([val]) * cnt)
    return bytes(out[:total])


def format_u8_array(data: bytes, indent: str = " ", cols: int = 32) -> str:
    lines = []
    for i in range(0, len(data), cols):
        chunk = data[i : i + cols]
        lines.append(indent + ",".join(str(b) for b in chunk) + ",")
    return "\n".join(lines)


def format_u32_array(vals: list[int], indent: str = " ", cols: int = 12) -> str:
    lines = []
    for i in range(0, len(vals), cols):
        chunk = vals[i : i + cols]
        lines.append(indent + ",".join(f"0x{v:X}u" for v in chunk) + ",")
    return "\n".join(lines)


def emit_header(out_path: str, sans_info, serif_info, badges):
    s_asc, s_desc, s_glyphs, s_blob = sans_info
    f_asc, f_desc, f_glyphs, f_blob = serif_info

    parts = [
        "#pragma once",
        "",
        "// Auto-generated by tools/gen_hd_ui_atlas.py — DO NOT EDIT BY HAND.",
        "//",
        "// Font Attribution (Apache License 2.0):",
        "//   Droid Sans Bold & Droid Serif Bold — Copyright (C) 2008 Google Corp.",
        "//   Licensed under the Apache License, Version 2.0:",
        "//   https://www.apache.org/licenses/LICENSE-2.0",
        "//",
        "// Xbox 360 jewel button badges are procedurally rendered 4x-supersampled",
        "// 48x48 ARGB8888 sprites. All data is endian-safe (uint32_t ARGB + uint8_t).",
        "",
        "#include <cstdint>",
        "",
        "namespace hd_ui_atlas {",
        "",
        "struct Glyph {",
        "    uint32_t off;   // byte offset into PackBits RLE alpha blob",
        "    uint8_t  w, h;  // tight bounding box size in pixels",
        "    int8_t   bx;    // left bearing from pen X",
        "    int8_t   by;    // top offset from baseline (negative = above baseline)",
        "    uint8_t  adv;   // horizontal advance in pixels",
        "};",
        "",
        f"static constexpr uint32_t kBadgeSize = {BADGE_SIZE}u;",
        "static constexpr uint32_t kBadgeCount = 5u;",
        "",
        f"static constexpr uint32_t kFontSansCount = {len(s_glyphs)}u;",
        f"static constexpr int32_t  kFontSansAscent = {s_asc};",
        f"static constexpr int32_t  kFontSansDescent = {s_desc};",
        "static constexpr uint32_t kFontSansCopyrightIdx = 160u;",
        "",
        "static constexpr Glyph kFontSansGlyphs[kFontSansCount] = {",
    ]
    for g in s_glyphs:
        parts.append(f"    {{ {g[0]:6d}u, {g[1]:2d}u, {g[2]:2d}u, {g[3]:3d}, {g[4]:3d}, {g[5]:2d}u }},")
    parts.append("};")
    parts.append("")
    parts.append(f"static constexpr uint32_t kFontSansBlobSize = {len(s_blob)}u;")
    parts.append("static constexpr uint8_t kFontSansBlob[kFontSansBlobSize] = {")
    parts.append(format_u8_array(s_blob))
    parts.append("};")
    parts.append("")
    parts.append(f"static constexpr uint32_t kFontSerifCount = {len(f_glyphs)}u;")
    parts.append(f"static constexpr int32_t  kFontSerifAscent = {f_asc};")
    parts.append(f"static constexpr int32_t  kFontSerifDescent = {f_desc};")
    parts.append("")
    parts.append("static constexpr Glyph kFontSerifGlyphs[kFontSerifCount] = {")
    for g in f_glyphs:
        parts.append(f"    {{ {g[0]:6d}u, {g[1]:2d}u, {g[2]:2d}u, {g[3]:3d}, {g[4]:3d}, {g[5]:2d}u }},")
    parts.append("};")
    parts.append("")
    parts.append(f"static constexpr uint32_t kFontSerifBlobSize = {len(f_blob)}u;")
    parts.append("static constexpr uint8_t kFontSerifBlob[kFontSerifBlobSize] = {")
    parts.append(format_u8_array(f_blob))
    parts.append("};")
    parts.append("")
    parts.append("struct BadgeAsset {")
    parts.append("    uint32_t palette[256]; // 0xAARRGGBB (index 0 = transparent)")
    parts.append("    uint8_t  pixels[kBadgeSize * kBadgeSize];")
    parts.append("};")
    parts.append("")
    parts.append("static constexpr BadgeAsset kBadges[kBadgeCount] = {")
    badge_names = ["A (Emerald)", "B (Crimson)", "X (Cobalt)", "Y (Amber)", "START (Chrome)"]
    for bi, (pal, idxs) in enumerate(badges):
        parts.append(f"    // Badge {bi}: {badge_names[bi]}")
        parts.append("    {")
        parts.append("        {")
        parts.append(format_u32_array(pal, indent=" ", cols=12))
        parts.append("        },")
        parts.append("        {")
        parts.append(format_u8_array(idxs, indent=" ", cols=40))
        parts.append("        },")
        parts.append("    },")
    parts.append("};")
    parts.append("")
    parts.append("} // namespace hd_ui_atlas")
    parts.append("")

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(parts))


def save_preview(preview_path: str, sans_info, serif_info, badges):
    s_asc, s_desc, s_glyphs, s_blob = sans_info
    f_asc, f_desc, f_glyphs, f_blob = serif_info

    W, H = 920, 620
    im = Image.new("RGBA", (W, H), (24, 24, 36, 255))
    draw = ImageDraw.Draw(im)

    # 1. Badges row (at 1x and 2x)
    draw.text((16, 12), "Glossy 48x48 Xbox 360 Jewel Badges (1x & 2x):", fill=(255, 220, 120, 255))
    for bi, (pal, idxs) in enumerate(badges):
        b_im = Image.new("RGBA", (BADGE_SIZE, BADGE_SIZE), (0, 0, 0, 0))
        bpx = b_im.load()
        for y in range(BADGE_SIZE):
            for x in range(BADGE_SIZE):
                c = pal[idxs[y * BADGE_SIZE + x]]
                bpx[x, y] = ((c >> 16) & 255, (c >> 8) & 255, c & 255, (c >> 24) & 255)
        im.alpha_composite(b_im, (16 + bi * 64, 36))
        b2 = b_im.resize((BADGE_SIZE * 2, BADGE_SIZE * 2), Image.NEAREST)
        im.alpha_composite(b2, (360 + bi * 108, 30))

    # 2. Sans glyphs grid (16x10 + ©)
    draw.text((16, 140), f"DroidSans-Bold (161 glyphs, RLE={len(s_blob)}B):", fill=(180, 220, 255, 255))
    for idx, (off, w, h, bx, by, adv) in enumerate(s_glyphs):
        col = idx % 20
        row = idx // 20
        gx = 16 + col * 42
        gy = 162 + row * 34 + 22
        if w > 0 and h > 0:
            raw = decode_packbits_py(s_blob, off, w, h)
            gim = Image.new("RGBA", (w, h), (255, 255, 255, 0))
            a_im = Image.frombytes("L", (w, h), raw)
            gim.putalpha(a_im)
            im.alpha_composite(gim, (gx + max(0, bx), gy + by))

    # 3. Serif sample
    draw.text((16, 465), f"DroidSerif-Bold (95 glyphs, RLE={len(f_blob)}B):", fill=(220, 255, 180, 255))
    for row_i, text in enumerate(["OPTIONS  DIFFICULTY  Normal  Hard  Stereo  Mono", "Okay  Cancel  Select  Exit  Quit  Re-try  0123456789"]):
        px = 16
        py = 492 + row_i * 44 + f_asc
        for ch in text:
            ci = ord(ch) - 0x20
            if 0 <= ci < len(f_glyphs):
                off, w, h, bx, by, adv = f_glyphs[ci]
                if w > 0 and h > 0:
                    raw = decode_packbits_py(f_blob, off, w, h)
                    gim = Image.new("RGBA", (w, h), (255, 245, 225, 0))
                    gim.putalpha(Image.frombytes("L", (w, h), raw))
                    im.alpha_composite(gim, (px + bx, py + by))
                px += adv

    os.makedirs(os.path.dirname(os.path.abspath(preview_path)), exist_ok=True)
    im.save(preview_path)
    print(f"Saved preview: {preview_path}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sans", default=DEFAULT_SANS)
    ap.add_argument("--serif", default=DEFAULT_SERIF)
    ap.add_argument("--out", default=str(pathlib.Path(__file__).resolve().parent.parent / "runtime/gpu/hd_ui_atlas.h"))
    ap.add_argument("--preview", default="")
    args = ap.parse_args()

    sans_cps = list(range(0x20, 0x80)) + list(range(0xC0, 0x100)) + [0x00A9]
    serif_cps = list(range(0x20, 0x7F))

    sans_info = rasterize_font(args.sans, 28, sans_cps)
    serif_info = rasterize_font(args.serif, 34, serif_cps)

    badge_specs = [
        ("A",     (48, 200, 40),   (14, 64, 18),   (148, 255, 132), (16, 108, 18),  False),
        ("B",     (224, 48, 40),   (78, 16, 14),   (255, 140, 128), (118, 16, 14),  False),
        ("X",     (40, 120, 240),  (14, 40, 94),   (132, 198, 255), (16, 56, 142),  False),
        ("Y",     (244, 184, 24),  (94, 62, 8),    (255, 236, 128), (156, 98, 8),   False),
        ("START", (212, 220, 230), (30, 36, 46),   (255, 255, 255), (108, 118, 132), True),
    ]
    badges = []
    for lbl, body, rim, hi, dark, is_start in badge_specs:
        bim = make_jewel_badge(lbl, body, rim, hi, dark, args.sans, is_start=is_start)
        badges.append(quantize_badge_argb(bim))

    emit_header(args.out, sans_info, serif_info, badges)
    sz = os.path.getsize(args.out)
    print(f"Generated {args.out} ({sz} bytes): sans_rle={len(sans_info[3])}B serif_rle={len(serif_info[3])}B")

    if args.preview:
        save_preview(args.preview, sans_info, serif_info, badges)


if __name__ == "__main__":
    main()

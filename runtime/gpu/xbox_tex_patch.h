#pragma once

// Runtime VRAM texture replacement layer for Tenchu: Stealth Assassins.
// Replaces PlayStation button glyphs (Cross / Triangle / Start) with crisp 4-color
// Xbox 360 button badges (A / B / X / Y / Start) directly in PS1 VRAM,
// working identically on Windows x64 and Xbox 360 (little- and big-endian).

#ifndef ENABLE_XBOX_BUTTON_TEXTURES
#define ENABLE_XBOX_BUTTON_TEXTURES 1
#endif

#include "gpu/psx_gpu.h"
#include "gpu/psx_hd_ui.h" // ENABLE_HD_UI_TEXTURES
#if defined(XBOX_BUTTON_GEN_HEADER)
#include XBOX_BUTTON_GEN_HEADER
#else
#include "gpu/xbox_button_assets.h"
#endif

namespace xbox_tex_patch {

struct ButtonPatch {
    uint16_t ex, ey, ew, eh; // erase box in TIM-local pixels
    uint16_t bx, by;         // 12x12 badge top-left in TIM-local pixels
    uint8_t  icon;           // 0=A, 1=B, 2=X, 3=Y, 4=START
};

struct ButtonRule {
    uint16_t cx, cy;         // native TIM CLUT VRAM halfword coords
    uint8_t  bpp;            // 0=4bpp, 1=8bpp
    uint8_t  opaque;         // 0=transparent bg, 1=opaque backdrop
    uint16_t ix, iy;         // native TIM image VRAM halfword coords (0..1023, 0..511)
    uint16_t iw, ih;         // exact TIM image VRAM halfword dimensions
    uint16_t patch_start;
    uint16_t patch_count;
    // Optional disambiguation signature: pixel inside an original icon whose 5-bit
    // RGB chroma must be >= sig_chroma; 255 = no signature check.
    uint16_t sig_x, sig_y;
    uint8_t  sig_chroma;
    uint8_t  bg_mode;        // 0=bg above box, 1=bg below box
    uint64_t clear_mask;     // bitmask of rules sharing the same VRAM slot
};

#if defined(XBOX_BUTTON_GEN_PATCHES)
#include XBOX_BUTTON_GEN_PATCHES
#else
#include "gpu/button_patches.inc"
#endif

// RGB555 color lookup for a 12x12 4-color badge pixel. Returns 0 if transparent.
static inline uint16_t badge_pixel_rgb555(uint8_t icon, uint32_t tx, uint32_t ty) {
    if (tx >= xbox_buttons::kTileSize || ty >= xbox_buttons::kTileSize) return 0;
    const uint8_t* grid = nullptr;
    uint16_t rim = 0, body = 0, hi = 0, glyph = 0;
    switch (icon) {
        case 0:
            grid = xbox_buttons::ICON_A;
            rim = xbox_buttons::kPal_A_rim; body = xbox_buttons::kPal_A_body;
            hi = xbox_buttons::kPal_A_hi; glyph = xbox_buttons::kPal_A_glyph;
            break;
        case 1:
            grid = xbox_buttons::ICON_B;
            rim = xbox_buttons::kPal_B_rim; body = xbox_buttons::kPal_B_body;
            hi = xbox_buttons::kPal_B_hi; glyph = xbox_buttons::kPal_B_glyph;
            break;
        case 2:
            grid = xbox_buttons::ICON_X;
            rim = xbox_buttons::kPal_X_rim; body = xbox_buttons::kPal_X_body;
            hi = xbox_buttons::kPal_X_hi; glyph = xbox_buttons::kPal_X_glyph;
            break;
        case 3:
            grid = xbox_buttons::ICON_Y;
            rim = xbox_buttons::kPal_Y_rim; body = xbox_buttons::kPal_Y_body;
            hi = xbox_buttons::kPal_Y_hi; glyph = xbox_buttons::kPal_Y_glyph;
            break;
        case 4:
            grid = xbox_buttons::ICON_START;
            rim = xbox_buttons::kPal_START_rim; body = xbox_buttons::kPal_START_body;
            hi = xbox_buttons::kPal_START_hi; glyph = xbox_buttons::kPal_START_glyph;
            break;
        default:
            return 0;
    }
    uint8_t v = grid[ty * xbox_buttons::kTileSize + tx];
    switch (v) {
        case 1: return rim;
        case 2: return body;
        case 3: return hi;
        case 4: return glyph;
        default: return 0;
    }
}

static inline int rgb555_chroma(uint16_t v) {
    int r = (int)(v & 31u);
    int g = (int)((v >> 5) & 31u);
    int b = (int)((v >> 10) & 31u);
    int hi = (r > g) ? ((r > b) ? r : b) : ((g > b) ? g : b);
    int lo = (r < g) ? ((r < b) ? r : b) : ((g < b) ? g : b);
    return hi - lo;
}

static inline uint16_t read_vram_hw(const PsxGpu& gpu, int32_t hx, int32_t y) {
    return gpu.vram[((uint32_t)y & 511u) * PsxGpu::VRAM_W + ((uint32_t)hx & 1023u)];
}

static inline void write_vram_hw(PsxGpu& gpu, int32_t hx, int32_t y, uint16_t val) {
    gpu.vram[((uint32_t)y & 511u) * PsxGpu::VRAM_W + ((uint32_t)hx & 1023u)] = val;
}

// Read/write a single palette-index byte/nibble at TIM-local (px, py) in native PS1 VRAM halfwords.
static inline uint8_t read_texel_index(const PsxGpu& gpu, const ButtonRule& r, int32_t px, int32_t py) {
    if (px < 0 || py < 0) return 0;
    if (r.bpp == 0) {
        uint16_t hw = read_vram_hw(gpu, (int32_t)r.ix + (px >> 2), (int32_t)r.iy + py);
        return (uint8_t)((hw >> ((px & 3) * 4)) & 0xFu);
    } else {
        uint16_t hw = read_vram_hw(gpu, (int32_t)r.ix + (px >> 1), (int32_t)r.iy + py);
        return (px & 1) ? (uint8_t)(hw >> 8) : (uint8_t)(hw & 0xFFu);
    }
}

static inline void write_texel_index(PsxGpu& gpu, const ButtonRule& r, int32_t px, int32_t py, uint8_t idx) {
    if (px < 0 || py < 0) return;
    if (r.bpp == 0) {
        int32_t hx = (int32_t)r.ix + (px >> 2);
        int32_t y  = (int32_t)r.iy + py;
        uint16_t hw = read_vram_hw(gpu, hx, y);
        uint32_t shift = (uint32_t)((px & 3) * 4);
        hw = (uint16_t)((hw & ~(0xFu << shift)) | ((uint16_t)(idx & 0xFu) << shift));
        write_vram_hw(gpu, hx, y, hw);
    } else {
        int32_t hx = (int32_t)r.ix + (px >> 1);
        int32_t y  = (int32_t)r.iy + py;
        uint16_t hw = read_vram_hw(gpu, hx, y);
        if (px & 1) hw = (uint16_t)((hw & 0x00FFu) | ((uint16_t)idx << 8));
        else        hw = (uint16_t)((hw & 0xFF00u) | (uint16_t)idx);
        write_vram_hw(gpu, hx, y, hw);
    }
}

static inline uint16_t read_clut_entry(const PsxGpu& gpu, uint16_t idx, uint16_t cx, uint16_t cy) {
    return read_vram_hw(gpu, (int32_t)cx + (int32_t)idx, (int32_t)cy);
}

static inline void write_clut_entry(PsxGpu& gpu, uint16_t idx, uint16_t cx, uint16_t cy, uint16_t rgb555) {
    write_vram_hw(gpu, (int32_t)cx + (int32_t)idx, (int32_t)cy, rgb555 & 0x7FFFu);
}

static inline uint16_t texel_rgb555(const PsxGpu& gpu, const ButtonRule& r, int32_t px, int32_t py) {
    uint8_t idx = read_texel_index(gpu, r, px, py);
    return read_clut_entry(gpu, idx, r.cx, r.cy);
}

static inline int rule_match_score(const PsxGpu& gpu, const ButtonRule& r) {
    if (r.sig_chroma == 255) {
        return 0;
    }
    uint16_t rgb = texel_rgb555(gpu, r, (int32_t)r.sig_x, (int32_t)r.sig_y);
    int c = rgb555_chroma(rgb);
    if (c < (int)r.sig_chroma) {
        return -1;
    }
    return c;
}

static inline bool box_overlaps(const ButtonRule& r, int px, int py) {
    for (uint32_t k = 0; k < r.patch_count; ++k) {
        const ButtonPatch& q = kButtonPatches[r.patch_start + k];
        if (px >= (int)q.ex && px < (int)q.ex + (int)q.ew &&
            py >= (int)q.ey && py < (int)q.ey + (int)q.eh) return true;
    }
    return false;
}

static inline void stamp_rule(PsxGpu& gpu, const ButtonRule& r) {
    const int max_idx = (r.bpp == 0) ? 16 : 256;
    const int scan_w = (int)r.iw * ((r.bpp == 0) ? 4 : 2);
    const int scan_h = (int)r.ih;

    if (scan_w <= 0 || scan_h <= 0) return;

    // 1. Determine background / transparent palette index.
    uint32_t counts_outside[256] = {};
    uint8_t bg_idx = 0;
    if (r.opaque) {
        const ButtonPatch& p0 = kButtonPatches[r.patch_start];
        int32_t band_y0 = 0, band_y1 = 1;
        if (r.bg_mode == 1) {
            band_y0 = (int32_t)p0.ey + (int32_t)p0.eh + 2;
            band_y1 = band_y0 + 4;
        } else {
            band_y0 = (int32_t)p0.ey - 5;
            band_y1 = band_y0 + 4;
            if (band_y0 < 0) { band_y0 = 0; band_y1 = 1; }
        }
        if (band_y0 >= scan_h) band_y0 = scan_h - 1;
        if (band_y1 > scan_h) band_y1 = scan_h;
        uint16_t hist[256] = {};
        for (int32_t y = band_y0; y < band_y1; ++y) {
            for (int32_t dx = 0; dx < (int32_t)p0.ew; ++dx) {
                int32_t sx = (int32_t)p0.ex + dx;
                if (sx >= 0 && sx < scan_w) {
                    hist[read_texel_index(gpu, r, sx, y)]++;
                }
            }
        }
        uint16_t best_cnt = 0;
        for (int i = 0; i < max_idx; ++i) {
            if (hist[i] > best_cnt) { best_cnt = hist[i]; bg_idx = (uint8_t)i; }
        }
    } else {
        for (int y = 0; y < scan_h; ++y) {
            for (int x = 0; x < scan_w; ++x) {
                if (box_overlaps(r, x, y)) continue;
                uint8_t idx = read_texel_index(gpu, r, x, y);
                if ((int)idx < max_idx) counts_outside[idx]++;
            }
        }
        // Strictly pick a true transparent (0x0000) CLUT entry; never erase onto an opaque color.
        bool found_zero = false;
        uint32_t best_cnt = 0;
        for (int i = 0; i < max_idx; ++i) {
            if (read_clut_entry(gpu, (uint16_t)i, r.cx, r.cy) != 0x0000u) continue;
            if (!found_zero || counts_outside[i] > best_cnt) {
                found_zero = true;
                best_cnt = counts_outside[i];
                bg_idx = (uint8_t)i;
            }
        }
        if (!found_zero) return;
    }

    // 2. Pass 1: erase ALL patch boxes first so colors used only by old PS1 icons become free CLUT slots.
    for (uint32_t pi = 0; pi < r.patch_count; ++pi) {
        const ButtonPatch& p = kButtonPatches[r.patch_start + pi];
        if (p.icon >= 5) continue;
        for (int32_t dy = 0; dy < (int32_t)p.eh; ++dy) {
            int32_t py = (int32_t)p.ey + dy;
            if (py < 0 || py >= scan_h) continue;
            for (int32_t dx = 0; dx < (int32_t)p.ew; ++dx) {
                int32_t px = (int32_t)p.ex + dx;
                if (px < 0 || px >= scan_w) continue;
                write_texel_index(gpu, r, px, py, bg_idx);
            }
        }
    }

#if (defined(__XSDK__) || defined(TARGET_XBOX360)) && ENABLE_HD_UI_TEXTURES
    // On the console the 8-bit screens get the glossy badges drawn over them: a pixel icon
    // underneath would show around their edges, so the old icon is only erased.
    if (r.bpp == 1u && r.opaque) return;
#endif

    // 3. Recompute usage histogram outside all erase boxes over exact TIM bounds.
    for (int i = 0; i < max_idx; ++i) counts_outside[i] = 0;
    for (int y = 0; y < scan_h; ++y) {
        for (int x = 0; x < scan_w; ++x) {
            if (box_overlaps(r, x, y)) continue;
            uint8_t idx = read_texel_index(gpu, r, x, y);
            if ((int)idx < max_idx) counts_outside[idx]++;
        }
    }

    // 4. Unique icons in this rule.
    bool unique_icons[5] = {};
    for (uint32_t pi = 0; pi < r.patch_count; ++pi) {
        uint8_t ic = kButtonPatches[r.patch_start + pi].icon;
        if (ic < 5) unique_icons[ic] = true;
    }

    // Reserve transparent (0x0000) and background indices so they are NEVER overwritten
    // or picked as icon colors; track newly allocated free slots separately.
    bool clut_reserved[256] = {};
    bool slot_allocated[256] = {};
    clut_reserved[bg_idx] = true;
    if (!r.opaque) {
        for (int i = 0; i < max_idx; ++i) {
            if (read_clut_entry(gpu, (uint16_t)i, r.cx, r.cy) == 0x0000u) {
                clut_reserved[i] = true;
            }
        }
    }

    int free_left = 0;
    for (int i = 0; i < max_idx; ++i) {
        if (counts_outside[i] == 0 && !clut_reserved[i]) free_left++;
    }

    auto alloc_or_match = [&](uint16_t target_rgb, bool can_use_free) -> uint8_t {
        if (can_use_free && free_left > 0) {
            for (int i = 0; i < max_idx; ++i) {
                if (!clut_reserved[i] && !slot_allocated[i] && counts_outside[i] == 0) {
                    slot_allocated[i] = true;
                    free_left--;
                    write_clut_entry(gpu, (uint16_t)i, r.cx, r.cy, target_rgb);
                    return (uint8_t)i;
                }
            }
        }
        int best_i = 0;
        int best_dist = 999999;
        bool found = false;
        for (int i = 0; i < max_idx; ++i) {
            if (clut_reserved[i]) continue;
            uint16_t cv = read_clut_entry(gpu, (uint16_t)i, r.cx, r.cy);
            int dr = (int)(cv & 31) - (int)(target_rgb & 31);
            int dg = (int)((cv >> 5) & 31) - (int)((target_rgb >> 5) & 31);
            int db = (int)((cv >> 10) & 31) - (int)((target_rgb >> 10) & 31);
            int dist = dr*dr + dg*dg + db*db;
            if (!found || dist < best_dist) { found = true; best_dist = dist; best_i = i; }
        }
        return found ? (uint8_t)best_i : bg_idx;
    };

    // 5. Allocate CLUT slots once per unique icon, then stamp all patched icons.
    bool icon_done[5] = {};
    uint8_t icon_slots[5][4] = {};
    for (uint32_t pi = 0; pi < r.patch_count; ++pi) {
        const ButtonPatch& p = kButtonPatches[r.patch_start + pi];
        if (p.icon >= 5) continue;

        if (!icon_done[p.icon]) {
            icon_done[p.icon] = true;
            const uint16_t* target = xbox_buttons::kIconPalRGB[p.icon];
            int bodies_future = 0;
            for (int ic = p.icon + 1; ic < 5; ++ic) {
                if (unique_icons[ic] && !icon_done[ic]) bodies_future++;
            }
            // 0: rim, 1: body, 2: highlight, 3: glyph
            icon_slots[p.icon][0] = alloc_or_match(target[0], free_left > bodies_future + 1);
            icon_slots[p.icon][1] = alloc_or_match(target[1], free_left > 0);
            icon_slots[p.icon][3] = alloc_or_match(target[3], free_left > bodies_future);
            if (free_left > bodies_future) {
                icon_slots[p.icon][2] = alloc_or_match(target[2], true);
            } else {
                icon_slots[p.icon][2] = icon_slots[p.icon][1];
            }
        }
        const uint8_t* slots = icon_slots[p.icon];

        const uint8_t* grid = nullptr;
        switch (p.icon) {
            case 0: grid = xbox_buttons::ICON_A; break;
            case 1: grid = xbox_buttons::ICON_B; break;
            case 2: grid = xbox_buttons::ICON_X; break;
            case 3: grid = xbox_buttons::ICON_Y; break;
            case 4: grid = xbox_buttons::ICON_START; break;
            default: continue;
        }
        for (int32_t ty = 0; ty < 12; ++ty) {
            int32_t py = (int32_t)p.by + ty;
            if (py < 0 || py >= scan_h) continue;
            for (int32_t tx = 0; tx < 12; ++tx) {
                uint8_t v = grid[ty * 12 + tx];
                if (v == 0) continue;
                int32_t px = (int32_t)p.bx + tx;
                if (px < 0 || px >= scan_w) continue;
                write_texel_index(gpu, r, px, py, slots[v - 1]);
            }
        }
    }
    gpu.mark_vram_dirty(r.cx, r.cy, (r.bpp == 0) ? 16u : 256u, 1u);
    gpu.mark_vram_dirty(r.ix, r.iy, r.iw, r.ih);
}

static inline bool rects_overlap(uint32_t ax, uint32_t ay, uint32_t aw, uint32_t ah,
                                 uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh) {
    return (ax < bx + bw) && (bx < ax + aw) && (ay < by + bh) && (by < ay + ah);
}

// Called once when a GP0(0xA0) CPU->VRAM transfer finishes.
// Patches each rule EXACTLY ONCE when both its exact image rectangle and its CLUT are present in VRAM.
static inline void on_vram_upload(PsxGpu& gpu, uint32_t xfer_x, uint32_t xfer_y, uint32_t xfer_w, uint32_t xfer_h) {
    uint64_t touched_mask = 0;
    for (uint32_t ri = 0; ri < kButtonRuleCount; ++ri) {
        const ButtonRule& r = kButtonRules[ri];
        const uint64_t bit = 1ULL << ri;
        const uint32_t clut_w = (r.bpp == 0) ? 16u : 256u;

        // Image slot overlap tracking
        if (rects_overlap(xfer_x, xfer_y, xfer_w, xfer_h, r.ix, r.iy, r.iw, r.ih)) {
            if (xfer_x == r.ix && xfer_y == r.iy && xfer_w == r.iw && xfer_h == r.ih) {
                gpu.btn_img_mask |= bit;
                gpu.btn_stamped_mask &= ~bit;
                touched_mask |= bit;
            } else {
                gpu.btn_img_mask &= ~bit;
                gpu.btn_stamped_mask &= ~bit;
            }
        }

        // CLUT slot overlap tracking
        if (rects_overlap(xfer_x, xfer_y, xfer_w, xfer_h, r.cx, r.cy, clut_w, 1u)) {
            if (xfer_x <= r.cx && (xfer_x + xfer_w) >= (r.cx + clut_w) &&
                xfer_y <= r.cy && (xfer_y + xfer_h) > r.cy && xfer_h <= 16u) {
                gpu.btn_clut_mask |= bit;
                gpu.btn_stamped_mask &= ~bit;
                touched_mask |= bit;
            } else {
                gpu.btn_clut_mask &= ~bit;
                gpu.btn_stamped_mask &= ~bit;
            }
        }
    }

    if (touched_mask == 0) return;

    int best_ri = -1;
    int best_score = -1;
    for (uint32_t ri = 0; ri < kButtonRuleCount; ++ri) {
        const uint64_t bit = 1ULL << ri;
        if ((touched_mask & bit) == 0) continue;
        if ((gpu.btn_img_mask & bit) == 0) continue;
        if ((gpu.btn_clut_mask & bit) == 0) continue;
        if ((gpu.btn_stamped_mask & bit) != 0) continue;
        int score = rule_match_score(gpu, kButtonRules[ri]);
        if (score >= 0 && score > best_score) {
            best_score = score;
            best_ri = (int)ri;
        }
    }

    if (best_ri >= 0) {
        const ButtonRule& br = kButtonRules[best_ri];
        stamp_rule(gpu, br);
        gpu.btn_stamped_mask |= (1ULL << (uint32_t)best_ri) | br.clear_mask;
    }
}

} // namespace xbox_tex_patch

#include "gpu/psx_hd_ui.h"
#include "gpu/hd_ui_atlas.h"
#include "gpu/psx_gpu.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#if TENCHU_MOD_HD_TEXT
#include "hd_name_font.h"
#include "hd_strings.h"
#endif

namespace psx_hd_ui {

static constexpr HdUiSheetDef kSheets[kSheetCount] = {
    // id, name, ix, iy, iw, ih, tpage_key, u0, v0, pw, ph, req_clut_y, hd_w, hd_h, content_w, content_h, flags
    { SHEET_FONT322,       "FONT322",       640, 256,  48, 160, 0x01A,   0,   0, 192, 160, 0xFFFF, 512, 512, 512, 480, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_OPTS,     "MENU_OPTS",     640,   0,  25, 120, 0x00A,   0,   0, 100, 120,    242, 512, 512, 400, 480, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_SELEXIT,  "MENU_SELEXIT",  448, 483,  26,  20, 0x017,   0, 227, 104,  20,    245, 512, 128, 416,  80, HD_FLAG_FORCE_OPAQUE },
    { SHEET_MENU_OKCANC,   "MENU_OKCANC",   480, 234,  27,  16, 0x007, 128, 234, 108,  16,    244, 512,  64, 432,  64, HD_FLAG_FORCE_OPAQUE },
    { SHEET_MENU_NORM_OFF, "MENU_NORM_OFF", 480,  86,  18, 108, 0x007, 128,  86,  72, 108,    243, 256, 512, 256, 384, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_LANG,     "MENU_LANG",     480,   0,  18,  84, 0x007, 128,   0,  72,  84,    249, 256, 512, 256, 298, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_CTRL_DEF, "MENU_CTRL_DEF", 612, 407,  20,  96, 0x019, 144, 151,  80,  96,    243, 512, 512, 320, 384, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_CTRL_LBL, "MENU_CTRL_LBL", 576, 133,  15,  72, 0x009,   0, 133,  60,  72,    245, 256, 512, 240, 288, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_LOADSAVE, "MENU_LOADSAVE", 480, 194,  25,  40, 0x007, 128, 194, 100,  40,    246, 512, 256, 400, 160, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_MUSFX,    "MENU_MUSFX",    576, 205,  22,  40, 0x009,   0, 205,  88,  40,    242, 512, 256, 352, 160, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_PLAYMFX,  "MENU_PLAYMFX",  640, 180,  34,  32, 0x00A,   0, 180, 136,  32,    241, 512, 128, 512, 120, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_DIGITS,   "MENU_DIGITS",   640, 144,  35,  16, 0x00A,   0, 144, 140,  16,    246, 512,  64, 490,  56, HD_FLAG_CLUT_TINT },
    { SHEET_MENU_LEVELS,   "MENU_LEVELS",   481, 336,  11, 176, 0x017, 132,  80,  44, 176,    248, 256, 512, 128, 512, HD_FLAG_NONE },
    { SHEET_MENU_LAYOUT,   "MENU_LAYOUT",   320, 487,  62,  12, 0x015,   0, 231, 248,  12,    247, 512,  64, 496,  24, HD_FLAG_NONE },
    { SHEET_MENU_HDR1,     "MENU_HDR1",     592,   2,  34, 144, 0x009,  64,   2, 136, 144,    247, 512, 512, 480, 508, HD_FLAG_NONE },
    { SHEET_MENU_HDR2,     "MENU_HDR2",     512, 112,  34, 120, 0x008,   0, 112, 136, 120,    248, 512, 512, 480, 424, HD_FLAG_NONE },
    { SHEET_TTL_SEL,       "TTL_SEL",       320,   0,  28,  96, 0x005,   0,   0, 112,  96,    200, 512, 512, 448, 384, HD_FLAG_NONE },
    { SHEET_TTL_UNSEL,     "TTL_UNSEL",     348,   0,  28,  96, 0x005, 112,   0, 112,  96,    201, 512, 512, 448, 384, HD_FLAG_NONE },
    { SHEET_TTL_COPY_L,    "TTL_COPY_L",    512,   0,  38,  52, 0x008,   0,   0, 152,  52,    250, 512, 256, 456, 156, HD_FLAG_CLUT_TINT },
    { SHEET_TTL_COPY_R,    "TTL_COPY_R",    512,  52,  38,  52, 0x008,   0,  52, 152,  52,    251, 512, 256, 456, 156, HD_FLAG_CLUT_TINT },
    { SHEET_MBUTTON,       "MBUTTON",       968, 256,  24,  32, 0x01F,  32,   0,  96,  32,    511, 512, 128, 384, 128, HD_FLAG_NONE },
    { SHEET_XTOSEL,        "XTOSEL",        992, 256,  16,  16, 0x01F, 128,   0,  64,  16,    511, 256,  64, 256,  64, HD_FLAG_FORCE_OPAQUE },
    { SHEET_GOVER_PROMPT,  "GOVER_PROMPT",  640, 400,  40,  20, 0x01A,   0, 144, 160,  20,    504, 512, 128, 480,  60, HD_FLAG_NONE },
};

const HdUiSheetDef& get_sheet_def(uint32_t sheet_id) {
    if (sheet_id >= kSheetCount) return kSheets[0];
    return kSheets[sheet_id];
}

static inline bool rects_overlap(uint32_t ax, uint32_t ay, uint32_t aw, uint32_t ah,
                                 uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh) {
    return (ax < bx + bw) && (bx < ax + aw) && (ay < by + bh) && (by < ay + ah);
}

void on_vram_upload(PsxGpu& gpu, uint32_t xfer_x, uint32_t xfer_y, uint32_t xfer_w, uint32_t xfer_h) {
    for (uint32_t i = 0; i < kSheetCount; ++i) {
        const HdUiSheetDef& d = kSheets[i];
        const uint64_t bit = 1ULL << i;
        if (rects_overlap(xfer_x, xfer_y, xfer_w, xfer_h, d.ix, d.iy, d.iw, d.ih)) {
            if (xfer_x == d.ix && xfer_y == d.iy && xfer_w == d.iw && xfer_h == d.ih) {
                gpu.hd_ui_active_mask |= bit;
            } else {
                gpu.hd_ui_active_mask &= ~bit;
            }
        }
    }
}

void on_vram_copy(PsxGpu& gpu, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    for (uint32_t i = 0; i < kSheetCount; ++i) {
        const HdUiSheetDef& d = kSheets[i];
        if (rects_overlap(x, y, w, h, d.ix, d.iy, d.iw, d.ih)) {
            gpu.hd_ui_active_mask &= ~(1ULL << i);
        }
    }
}

static bool match_sheet_uv(const HdUiSheetDef& d, const PsxHwPrim& pr) {
    int32_t umin = pr.v[0].u, umax = pr.v[0].u;
    int32_t vmin = pr.v[0].v, vmax = pr.v[0].v;
    for (int i = 1; i < 3; ++i) {
        if (pr.v[i].u < umin) umin = pr.v[i].u;
        if (pr.v[i].u > umax) umax = pr.v[i].u;
        if (pr.v[i].v < vmin) vmin = pr.v[i].v;
        if (pr.v[i].v > vmax) vmax = pr.v[i].v;
    }
    if (umax <= umin || vmax <= vmin) return false;
    const int32_t x0 = (int32_t)d.u0;
    const int32_t y0 = (int32_t)d.v0;
    const int32_t x1 = x0 + (int32_t)d.pw;
    const int32_t y1 = y0 + (int32_t)d.ph;
    // Containment with slight tolerance (+-2 texels) for PS1 rect rounding.
    if (umin < x0 - 2 || umax > x1 + 2 || vmin < y0 - 2 || vmax > y1 + 2) return false;
    // Midpoint must lie strictly inside the sheet bounds.
    const int32_t umid = (umin + umax) >> 1;
    const int32_t vmid = (vmin + vmax) >> 1;
    return (umid >= x0 && umid < x1 && vmid >= y0 && vmid < y1);
}

static constexpr uint32_t build_hd_tpage_mask() {
    uint32_t m = 0;
    for (uint32_t i = 0; i < kSheetCount; ++i) {
        if (kSheets[i].tpage_key < 32u) {
            m |= (1u << kSheets[i].tpage_key);
        }
    }
    return m;
}
static constexpr uint32_t kHdTpageMask = build_hd_tpage_mask();

int32_t match_prim(uint64_t active_mask, const PsxHwPrim& pr) {
    if (active_mask == 0 || (pr.flags & PSX_HW_TEXTURED) == 0) return -1;
    if ((pr.flags & PSX_HW_PGXP) != 0u) return -1; // 3D PGXP world geometry is never a 2D menu sheet
    const uint16_t tpage_key = (uint16_t)(pr.tpage & 0x19Fu);
    if (tpage_key >= 32u || (kHdTpageMask & (1u << tpage_key)) == 0u) return -1;
    const uint16_t clut_y = (uint16_t)((pr.clut >> 6) & 0x1FFu);

    // Pass 1: exact CLUT y match (ensures GOVER_PROMPT wins over FONT322 on tpage 0x01A)
    for (uint32_t i = 0; i < kSheetCount; ++i) {
        if ((active_mask & (1ULL << i)) == 0) continue;
        const HdUiSheetDef& d = kSheets[i];
        if (d.req_clut_y == 0xFFFFu) continue;
        if (d.tpage_key != tpage_key || d.req_clut_y != clut_y) continue;
        if (match_sheet_uv(d, pr)) return (int32_t)i;
    }

    // Pass 2: wildcard CLUT y sheets (FONT322)
    for (uint32_t i = 0; i < kSheetCount; ++i) {
        if ((active_mask & (1ULL << i)) == 0) continue;
        const HdUiSheetDef& d = kSheets[i];
        if (d.req_clut_y != 0xFFFFu) continue;
        if (d.tpage_key != tpage_key) continue;
        if (match_sheet_uv(d, pr)) return (int32_t)i;
    }
    return -1;
}

void sample_clut_tint(const PsxGpu& gpu, uint16_t clut, float& out_r, float& out_g, float& out_b) {
    const uint32_t cx = (clut & 0x3Fu) * 16u;
    const uint32_t cy = (clut >> 6) & 0x1FFu;
    int32_t best_lum = -1;
    uint16_t best_px = 0;
    const uint16_t* row = &gpu.vram[(cy & 511u) * PsxGpu::VRAM_W];
    for (uint32_t i = 0; i < 16u; ++i) {
        uint16_t p = row[(cx + i) & 1023u];
        if (p == 0) continue;
        int32_t r = p & 0x1Fu;
        int32_t g = (p >> 5) & 0x1Fu;
        int32_t b = (p >> 10) & 0x1Fu;
        int32_t lum = r * 3 + g * 6 + b;
        if (lum > best_lum) {
            best_lum = lum;
            best_px = p;
        }
    }
    if (best_lum <= 0) {
        out_r = out_g = out_b = 1.0f;
        return;
    }
    out_r = (float)(best_px & 0x1Fu) * (1.0f / 31.0f);
    out_g = (float)((best_px >> 5) & 0x1Fu) * (1.0f / 31.0f);
    out_b = (float)((best_px >> 10) & 0x1Fu) * (1.0f / 31.0f);
}

// ============================================================================
// Software ARGB canvas & PackBits RLE glyph renderer (scratch buffer <= 64x64)
// ============================================================================
namespace {

// Static scratch buffer for decoding one glyph at a time (never on stack).
static uint8_t g_glyph_buf[64 * 64];

enum FontKind : uint8_t { FONT_SANS = 0, FONT_SERIF = 1 };
enum Align : uint8_t { ALIGN_LEFT = 0, ALIGN_CENTER = 1 };

struct Canvas {
    uint32_t* px;
    int32_t w;
    int32_t h;
};

static inline void blend_pixel_over(Canvas& c, int32_t x, int32_t y, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0 || x < 0 || y < 0 || x >= c.w || y >= c.h) return;
    uint32_t& dst = c.px[y * c.w + x];
    if (sa == 255) {
        dst = (0xFFu << 24) | ((uint32_t)sr << 16) | ((uint32_t)sg << 8) | sb;
        return;
    }
    const uint32_t da = (dst >> 24) & 0xFFu;
    if (da == 0) {
        dst = ((uint32_t)sa << 24) | ((uint32_t)sr << 16) | ((uint32_t)sg << 8) | sb;
        return;
    }
    const float fa = (float)sa * (1.0f / 255.0f);
    const float fda = (float)da * (1.0f / 255.0f);
    const float out_a = fa + fda * (1.0f - fa);
    const float inv_a = 1.0f / out_a;
    const float dr = (float)((dst >> 16) & 0xFFu);
    const float dg = (float)((dst >> 8) & 0xFFu);
    const float db = (float)(dst & 0xFFu);
    const uint32_t oa = (uint32_t)std::clamp((int32_t)(out_a * 255.0f + 0.5f), 0, 255);
    const uint32_t or_ = (uint32_t)std::clamp((int32_t)((sr * fa + dr * fda * (1.0f - fa)) * inv_a + 0.5f), 0, 255);
    const uint32_t og = (uint32_t)std::clamp((int32_t)((sg * fa + dg * fda * (1.0f - fa)) * inv_a + 0.5f), 0, 255);
    const uint32_t ob = (uint32_t)std::clamp((int32_t)((sb * fa + db * fda * (1.0f - fa)) * inv_a + 0.5f), 0, 255);
    dst = (oa << 24) | (or_ << 16) | (og << 8) | ob;
}

static void decode_packbits(const uint8_t* blob, uint32_t off, uint32_t total, uint8_t* out) {
    uint32_t i = off;
    uint32_t o = 0;
    while (o < total) {
        uint8_t ctrl = blob[i++];
        if (ctrl < 128u) {
            uint32_t cnt = (uint32_t)ctrl + 1u;
            for (uint32_t k = 0; k < cnt && o < total; ++k) out[o++] = blob[i++];
        } else {
            uint32_t cnt = (uint32_t)(ctrl - 128u) + 2u;
            uint8_t val = blob[i++];
            for (uint32_t k = 0; k < cnt && o < total; ++k) out[o++] = val;
        }
    }
}

static void get_font_info(FontKind fk, const hd_ui_atlas::Glyph*& glyphs, uint32_t& count,
                          const uint8_t*& blob, int32_t& ascent, int32_t& descent) {
    if (fk == FONT_SERIF) {
        glyphs = hd_ui_atlas::kFontSerifGlyphs;
        count = hd_ui_atlas::kFontSerifCount;
        blob = hd_ui_atlas::kFontSerifBlob;
        ascent = hd_ui_atlas::kFontSerifAscent;
        descent = hd_ui_atlas::kFontSerifDescent;
    } else {
        glyphs = hd_ui_atlas::kFontSansGlyphs;
        count = hd_ui_atlas::kFontSansCount;
        blob = hd_ui_atlas::kFontSansBlob;
        ascent = hd_ui_atlas::kFontSansAscent;
        descent = hd_ui_atlas::kFontSansDescent;
    }
}

static int32_t next_glyph_idx(FontKind fk, const char*& p) {
    uint8_t c = (uint8_t)(*p++);
    if (c == 0) return -1;
    // Handle UTF-8 copyright sign © (0xC2 0xA9)
    if (c == 0xC2u && (uint8_t)(*p) == 0xA9u) {
        p++;
        return (fk == FONT_SANS) ? (int32_t)hd_ui_atlas::kFontSansCopyrightIdx : (int32_t)('c' - 0x20);
    }
    if (c == 0x01u && fk == FONT_SANS) return (int32_t)hd_ui_atlas::kFontSansCopyrightIdx;
    if (c >= 0x20u && c <= 0x7Eu) return (int32_t)(c - 0x20u);
    if (fk == FONT_SANS && c >= 0xC0u) return (int32_t)(96u + (c - 0xC0u));
    return 0; // space fallback
}

static float sample_alpha_bilinear(const uint8_t* img, int32_t w, int32_t h, float sx, float sy) {
    if (sx <= -1.0f || sy <= -1.0f || sx >= (float)w || sy >= (float)h) return 0.0f;
    int32_t x0 = (int32_t)std::floor(sx);
    int32_t y0 = (int32_t)std::floor(sy);
    float fx = sx - (float)x0;
    float fy = sy - (float)y0;
    auto at = [&](int32_t x, int32_t y) -> float {
        if (x < 0 || y < 0 || x >= w || y >= h) return 0.0f;
        return (float)img[y * w + x];
    };
    float top = at(x0, y0) * (1.0f - fx) + at(x0 + 1, y0) * fx;
    float bot = at(x0, y0 + 1) * (1.0f - fx) + at(x0 + 1, y0 + 1) * fx;
    return top * (1.0f - fy) + bot * fy;
}

static void draw_glyph_scaled(Canvas& c, const uint8_t* src, int32_t sw, int32_t sh,
                              float dx, float dy, float scale_x, float scale_y,
                              uint32_t color_argb, float alpha_mul,
                              int32_t clip_x0, int32_t clip_x1) {
    if (sw <= 0 || sh <= 0 || scale_x <= 0.0f || scale_y <= 0.0f) return;
    const uint8_t cr = (uint8_t)((color_argb >> 16) & 0xFFu);
    const uint8_t cg = (uint8_t)((color_argb >> 8) & 0xFFu);
    const uint8_t cb = (uint8_t)(color_argb & 0xFFu);
    const float ca = (float)((color_argb >> 24) & 0xFFu) * (1.0f / 255.0f) * alpha_mul;
    const float dw = (float)sw * scale_x;
    const float dh = (float)sh * scale_y;

    int32_t ix0 = std::max(clip_x0, (int32_t)std::floor(dx));
    int32_t ix1 = std::min(clip_x1, (int32_t)std::ceil(dx + dw));
    int32_t iy0 = std::max(0, (int32_t)std::floor(dy));
    int32_t iy1 = std::min(c.h, (int32_t)std::ceil(dy + dh));
    const float inv_sx = 1.0f / scale_x;
    const float inv_sy = 1.0f / scale_y;

    for (int32_t y = iy0; y < iy1; ++y) {
        float sy = ((float)y + 0.5f - dy) * inv_sy - 0.5f;
        for (int32_t x = ix0; x < ix1; ++x) {
            float sx = ((float)x + 0.5f - dx) * inv_sx - 0.5f;
            float a = sample_alpha_bilinear(src, sw, sh, sx, sy) * ca;
            if (a > 0.5f) {
                blend_pixel_over(c, x, y, cr, cg, cb, (uint8_t)std::min(255.0f, a + 0.5f));
            }
        }
    }
}

static float measure_text(FontKind fk, const char* text) {
    const hd_ui_atlas::Glyph* glyphs; uint32_t count; const uint8_t* blob;
    int32_t asc, desc;
    get_font_info(fk, glyphs, count, blob, asc, desc);
    float total = 0.0f;
    const char* p = text;
    while (*p) {
        int32_t gi = next_glyph_idx(fk, p);
        if (gi >= 0 && (uint32_t)gi < count) total += (float)glyphs[gi].adv;
    }
    return total;
}

static void draw_text_pass(Canvas& c, FontKind fk, const char* text, float pen_x, float baseline_y,
                           float scale_x, float scale_y, uint32_t color_argb, float alpha_mul,
                           int32_t clip_x0, int32_t clip_x1, int32_t x_shift) {
    const hd_ui_atlas::Glyph* glyphs; uint32_t count; const uint8_t* blob;
    int32_t asc, desc;
    get_font_info(fk, glyphs, count, blob, asc, desc);
    const char* p = text;
    float px = pen_x;
    while (*p) {
        int32_t gi = next_glyph_idx(fk, p);
        if (gi < 0 || (uint32_t)gi >= count) continue;
        const hd_ui_atlas::Glyph& g = glyphs[gi];
        if (g.w > 0 && g.h > 0 && (uint32_t)g.w * g.h <= sizeof(g_glyph_buf)) {
            decode_packbits(blob, g.off, (uint32_t)g.w * g.h, g_glyph_buf);
            float dx = px + (float)g.bx * scale_x - (float)x_shift;
            float dy = baseline_y + (float)g.by * scale_y;
            draw_glyph_scaled(c, g_glyph_buf, g.w, g.h, dx, dy, scale_x, scale_y,
                              color_argb, alpha_mul, clip_x0, clip_x1);
        }
        px += (float)g.adv * scale_x;
    }
}

struct TextStyle {
    FontKind font = FONT_SANS;
    Align align = ALIGN_CENTER;
    uint32_t fg = 0xFFFFFFFFu;
    uint32_t outline = 0x00000000u; // alpha == 0 -> no outline
    float outline_px = 0.0f;
    float shadow_x = 0.0f;
    float shadow_y = 0.0f;
    uint32_t shadow_col = 0x00000000u;
    bool allow_hscale_up = false;
    int32_t x_shift = 0;            // virtual x offset subtracted when drawing split sheets
    int32_t clip_x0 = 0;
    int32_t clip_x1 = 10000;
};

static void draw_text_box(Canvas& c, const char* text, float bx, float by, float bw, float bh,
                          const TextStyle& st) {
    const hd_ui_atlas::Glyph* glyphs; uint32_t count; const uint8_t* blob;
    int32_t asc, desc;
    get_font_info(st.font, glyphs, count, blob, asc, desc);
    float raw_h = (float)(asc + desc);
    float scale_y = (bh * 0.96f) / std::max(1.0f, raw_h);
    float raw_w = measure_text(st.font, text);
    float scale_x = scale_y;
    if (raw_w * scale_x > bw && raw_w > 0.0f) {
        scale_x = bw / raw_w;
    } else if (st.allow_hscale_up && raw_w > 0.0f) {
        scale_x = std::min(scale_y * 1.15f, bw / raw_w);
    }
    float drawn_w = raw_w * scale_x;
    float pen_x = (st.align == ALIGN_CENTER) ? (bx + (bw - drawn_w) * 0.5f) : bx;
    float baseline_y = by + (bh - (float)asc * scale_y) * 0.5f + (float)asc * scale_y - (float)desc * scale_y * 0.30f;

    const int32_t cx0 = std::max(0, st.clip_x0);
    const int32_t cx1 = std::min(c.w, st.clip_x1);

    // Subtle drop shadow pass
    if ((st.shadow_col >> 24) != 0) {
        draw_text_pass(c, st.font, text, pen_x + st.shadow_x, baseline_y + st.shadow_y,
                       scale_x, scale_y, st.shadow_col, 1.0f, cx0, cx1, st.x_shift);
    }

    // Crisp multi-ring outline pass (if enabled)
    if ((st.outline >> 24) != 0 && st.outline_px > 0.0f) {
        static const float kDirs[8][2] = {
            { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
            { -0.71f, -0.71f }, { 0.71f, -0.71f }, { -0.71f, 0.71f }, { 0.71f, 0.71f }
        };
        if (st.outline_px > 2.2f) {
            for (int d = 0; d < 8; ++d) {
                draw_text_pass(c, st.font, text,
                               pen_x + kDirs[d][0] * st.outline_px,
                               baseline_y + kDirs[d][1] * st.outline_px,
                               scale_x, scale_y, st.outline, 0.65f, cx0, cx1, st.x_shift);
            }
        }
        const float r_in = (st.outline_px > 2.2f) ? (st.outline_px * 0.55f) : st.outline_px;
        for (int d = 0; d < 8; ++d) {
            draw_text_pass(c, st.font, text,
                           pen_x + kDirs[d][0] * r_in,
                           baseline_y + kDirs[d][1] * r_in,
                           scale_x, scale_y, st.outline, 0.90f, cx0, cx1, st.x_shift);
        }
    }

    // Main foreground pass
    draw_text_pass(c, st.font, text, pen_x, baseline_y, scale_x, scale_y,
                   st.fg, 1.0f, cx0, cx1, st.x_shift);
}

static void draw_badge_scaled(Canvas& c, uint32_t icon, float dx, float dy, float dw, float dh) {
    if (icon >= hd_ui_atlas::kBadgeCount || dw <= 0.0f || dh <= 0.0f) return;
    const hd_ui_atlas::BadgeAsset& b = hd_ui_atlas::kBadges[icon];
    const int32_t S = (int32_t)hd_ui_atlas::kBadgeSize;
    int32_t ix0 = std::max(0, (int32_t)std::floor(dx));
    int32_t ix1 = std::min(c.w, (int32_t)std::ceil(dx + dw));
    int32_t iy0 = std::max(0, (int32_t)std::floor(dy));
    int32_t iy1 = std::min(c.h, (int32_t)std::ceil(dy + dh));
    const float sx_step = (float)S / dw;
    const float sy_step = (float)S / dh;

    auto sample_p = [&](int32_t x, int32_t y, float& pr, float& pg, float& pb, float& pa) {
        if (x < 0 || y < 0 || x >= S || y >= S) { pr = pg = pb = pa = 0.0f; return; }
        uint32_t col = b.palette[b.pixels[y * S + x]];
        pa = (float)((col >> 24) & 0xFFu);
        // Premultiply for halo-free bilinear filtering
        float f = pa * (1.0f / 255.0f);
        pr = (float)((col >> 16) & 0xFFu) * f;
        pg = (float)((col >> 8) & 0xFFu) * f;
        pb = (float)(col & 0xFFu) * f;
    };

    for (int32_t y = iy0; y < iy1; ++y) {
        float sy = ((float)y + 0.5f - dy) * sy_step - 0.5f;
        int32_t y0 = (int32_t)std::floor(sy);
        float fy = sy - (float)y0;
        for (int32_t x = ix0; x < ix1; ++x) {
            float sx = ((float)x + 0.5f - dx) * sx_step - 0.5f;
            int32_t x0 = (int32_t)std::floor(sx);
            float fx = sx - (float)x0;
            float r00, g00, b00, a00, r10, g10, b10, a10;
            float r01, g01, b01, a01, r11, g11, b11, a11;
            sample_p(x0, y0, r00, g00, b00, a00);
            sample_p(x0 + 1, y0, r10, g10, b10, a10);
            sample_p(x0, y0 + 1, r01, g01, b01, a01);
            sample_p(x0 + 1, y0 + 1, r11, g11, b11, a11);
            float r0 = r00 * (1 - fx) + r10 * fx, r1 = r01 * (1 - fx) + r11 * fx;
            float g0 = g00 * (1 - fx) + g10 * fx, g1 = g01 * (1 - fx) + g11 * fx;
            float b0 = b00 * (1 - fx) + b10 * fx, b1 = b01 * (1 - fx) + b11 * fx;
            float a0 = a00 * (1 - fx) + a10 * fx, a1 = a01 * (1 - fx) + a11 * fx;
            float pa = a0 * (1 - fy) + a1 * fy;
            if (pa < 1.0f) continue;
            float inv = 255.0f / pa;
            uint8_t sr = (uint8_t)std::clamp((int32_t)((r0 * (1 - fy) + r1 * fy) * inv + 0.5f), 0, 255);
            uint8_t sg = (uint8_t)std::clamp((int32_t)((g0 * (1 - fy) + g1 * fy) * inv + 0.5f), 0, 255);
            uint8_t sb = (uint8_t)std::clamp((int32_t)((b0 * (1 - fy) + b1 * fy) * inv + 0.5f), 0, 255);
            uint8_t sa = (uint8_t)std::clamp((int32_t)(pa + 0.5f), 0, 255);
            blend_pixel_over(c, x, y, sr, sg, sb, sa);
        }
    }
}

static void draw_rows(Canvas& c, const char* const* rows, uint32_t num_rows,
                      float content_w, float content_h, float row_h_psx, float psx_h,
                      float x_pad, float y_pad, const TextStyle& st) {
    const float sy = content_h / psx_h;
    const float sx = content_w / (st.font == FONT_SANS ? content_w : content_w);
    (void)sx;
    for (uint32_t i = 0; i < num_rows; ++i) {
        float y = (i * row_h_psx + y_pad) * sy;
        float h = (row_h_psx - y_pad * 2.0f) * sy;
        draw_text_box(c, rows[i], x_pad, y, content_w - x_pad * 2.0f, h, st);
    }
}

} // namespace

void synthesize_badges_atlas(uint32_t* out_argb) {
    std::memset(out_argb, 0, 256u * 64u * sizeof(uint32_t));
    const uint32_t S = hd_ui_atlas::kBadgeSize;
    for (uint32_t bi = 0; bi < hd_ui_atlas::kBadgeCount; ++bi) {
        const hd_ui_atlas::BadgeAsset& b = hd_ui_atlas::kBadges[bi];
        const uint32_t ox = bi * S;
        for (uint32_t y = 0; y < S; ++y) {
            for (uint32_t x = 0; x < S; ++x) {
                out_argb[y * 256u + ox + x] = b.palette[b.pixels[y * S + x]];
            }
        }
    }
}

void synthesize_sheet(uint32_t sheet_id, uint32_t* out_argb) {
    const HdUiSheetDef& d = get_sheet_def(sheet_id);
    std::memset(out_argb, 0, (size_t)d.hd_w * d.hd_h * sizeof(uint32_t));
    Canvas c{ out_argb, (int32_t)d.hd_w, (int32_t)d.hd_h };
    const float cw = (float)d.content_w;
    const float ch = (float)d.content_h;
    const float sx = cw / (float)d.pw;
    const float sy = ch / (float)d.ph;

    switch (sheet_id) {
        case SHEET_FONT322: {
            // 16x10 grid of 32x48 cells matching @322_FONT.TIM (192x160 = 12x16 px/cell)
            const hd_ui_atlas::Glyph* glyphs; uint32_t count; const uint8_t* blob;
            int32_t asc, desc;
            get_font_info(FONT_SANS, glyphs, count, blob, asc, desc);
            const float cell_w = 32.0f;
            const float cell_h = 48.0f;
            const float scale_y = (cell_h - 8.0f) / (float)(asc + desc);
            for (uint32_t idx = 0; idx < 160u && idx < count; ++idx) {
                const hd_ui_atlas::Glyph& g = glyphs[idx];
                if (g.w == 0 || g.h == 0 || (uint32_t)g.w * g.h > sizeof(g_glyph_buf)) continue;
                decode_packbits(blob, g.off, (uint32_t)g.w * g.h, g_glyph_buf);
                float col_x = (float)(idx % 16u) * cell_w;
                float row_y = (float)(idx / 16u) * cell_h;
                float scale_x = scale_y;
                if ((float)g.w * scale_x > cell_w - 4.0f) scale_x = (cell_w - 4.0f) / (float)g.w;
                float dx = col_x + (cell_w - (float)g.w * scale_x) * 0.5f;
                float base_y = row_y + 4.0f + (float)asc * scale_y;
                float dy = base_y + (float)g.by * scale_y;
                dy = std::clamp(dy, row_y + 2.0f, row_y + cell_h - 2.0f - (float)g.h * scale_y);
                int32_t cx0 = (int32_t)col_x;
                int32_t cx1 = (int32_t)(col_x + cell_w);
                draw_glyph_scaled(c, g_glyph_buf, g.w, g.h, dx + 1.5f, dy + 1.5f, scale_x, scale_y, 0xB0000000u, 1.0f, cx0, cx1);
                draw_glyph_scaled(c, g_glyph_buf, g.w, g.h, dx, dy, scale_x, scale_y, 0xFFFFFFFFu, 1.0f, cx0, cx1);
            }
            break;
        }
        case SHEET_MENU_OPTS: {
            static const char* const kRows[10] = {
                "RECORD", "DIFFICULTY", "STEREO/MONO", "VOLUME", "MUSIC TEST",
                "CONTROLLER", "FEEDBACK", "MEMORY CARD", "AUTO SAVE", "LANGUAGE"
            };
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFFFFFFFu;
            st.shadow_col = 0xB8000000u;
            st.shadow_x = 1.5f;
            st.shadow_y = 1.5f;
            draw_rows(c, kRows, 10, cw, ch, 12.0f, 120.0f, 2.0f * sx, 1.2f, st);
            break;
        }
        case SHEET_MENU_SELEXIT: {
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFFFFFFFu;
            st.outline = 0xE80A0C12u;
            st.outline_px = 2.4f;
            draw_badge_scaled(c, 0u /*A*/, 1.5f * sx, 3.0f * sy, 14.5f * sx, 14.5f * sy);
            draw_text_box(c, "Select", 17.5f * sx, 2.5f * sy, 37.5f * sx, 15.0f * sy, st);
            draw_badge_scaled(c, 3u /*Y*/, 58.0f * sx, 3.0f * sy, 14.5f * sx, 14.5f * sy);
            draw_text_box(c, "Exit", 74.0f * sx, 2.5f * sy, 28.0f * sx, 15.0f * sy, st);
            break;
        }
        case SHEET_MENU_OKCANC: {
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFFFFFFFu;
            st.outline = 0xE80A0C12u;
            st.outline_px = 2.2f;
            draw_badge_scaled(c, 0u /*A*/, 1.5f * sx, 1.2f * sy, 13.5f * sx, 13.5f * sy);
            draw_text_box(c, "Okay", 16.5f * sx, 1.0f * sy, 35.0f * sx, 14.0f * sy, st);
            draw_badge_scaled(c, 3u /*Y*/, 53.5f * sx, 1.2f * sy, 13.5f * sx, 13.5f * sy);
            draw_text_box(c, "Cancel", 68.5f * sx, 1.0f * sy, 38.0f * sx, 14.0f * sy, st);
            break;
        }
        case SHEET_MENU_NORM_OFF: {
            // Pure white mask (NO outline) so B-F subtractive wood-panel ink has zero artifacts.
            static const char* const kRows[6] = { "Normal", "Hard", "Stereo", "Mono", "On", "Off" };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            draw_rows(c, kRows, 6, cw, ch, 18.0f, 108.0f, 2.0f * sx, 1.2f, st);
            break;
        }
        case SHEET_MENU_LANG: {
            static const char* const kRows[3] = { "English", "French", "Italian" };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            for (uint32_t i = 0; i < 3; ++i) {
                float y = (i * 28.0f + 4.0f) * sy;
                draw_text_box(c, kRows[i], 1.5f * sx, y, cw - 3.0f * sx, 20.0f * sy, st);
            }
            break;
        }
        case SHEET_MENU_CTRL_DEF: {
            static const char* const kRows[4] = { "Default", "Alt1", "Alt2", "Alt3" };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            draw_rows(c, kRows, 4, cw, ch, 24.0f, 96.0f, 1.5f * sx, 2.5f, st);
            break;
        }
        case SHEET_MENU_CTRL_LBL: {
            static const char* const kRows[6] = { "Item Select", "Camera", "Use Item", "Stealth", "Jump", "Strike" };
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            st.shadow_col = 0xB8000000u;
            st.shadow_x = 1.2f;
            st.shadow_y = 1.2f;
            draw_rows(c, kRows, 6, cw, ch, 12.0f, 72.0f, 1.5f * sx, 1.4f, st);
            break;
        }
        case SHEET_MENU_LOADSAVE: {
            static const char* const kRows[2] = { "LOAD", "SAVE" };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            draw_rows(c, kRows, 2, cw, ch, 20.0f, 40.0f, 4.0f * sx, 2.5f, st);
            break;
        }
        case SHEET_MENU_MUSFX: {
            static const char* const kRows[2] = { "MUSIC", "EFFECTS" };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            draw_rows(c, kRows, 2, cw, ch, 20.0f, 40.0f, 2.0f * sx, 2.0f, st);
            break;
        }
        case SHEET_MENU_PLAYMFX: {
            static const char* const kRows[2] = { "PLAY MUSIC", "PLAY EFFECTS" };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            st.shadow_col = 0xC8000000u;
            st.shadow_x = 1.8f;
            st.shadow_y = 1.8f;
            draw_rows(c, kRows, 2, cw, ch, 16.0f, 32.0f, 4.0f * sx, 1.2f, st);
            break;
        }
        case SHEET_MENU_DIGITS: {
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFFFFFu;
            st.shadow_col = 0xC8000000u;
            st.shadow_x = 1.5f;
            st.shadow_y = 1.5f;
            for (int d_i = 0; d_i < 10; ++d_i) {
                char buf[2] = { (char)('0' + d_i), 0 };
                draw_text_box(c, buf, (float)(d_i * 14) * sx, 0.5f * sy, 14.0f * sx, 14.5f * sy, st);
            }
            break;
        }
        case SHEET_MENU_LEVELS: {
            static const char* const kRows[11] = {
                "Level 1", "Level 2", "Level 3", "Level 4", "Level 5",
                "Level 6", "Level 7", "Level 8", "Level 9", "Level 10", "Training"
            };
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFE8C8E4u;
            st.outline = 0xE81C1220u;
            st.outline_px = 1.6f;
            draw_rows(c, kRows, 11, cw, ch, 16.0f, 176.0f, 2.0f * sx, 1.5f, st);
            break;
        }
        case SHEET_MENU_LAYOUT: {
            // Exact verified spans in 248x12 MENU_LAYOUT TIM:
            // Layout A: [1..43], Layout B: [67..109], Layout C: [132..173], SCORE: [192..219], TIME: [228..246]
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_CENTER;
            st.fg = 0xFF40D898u;
            st.outline = 0xF0082014u;
            st.outline_px = 1.5f;
            draw_text_box(c, "Layout A",   1.0f * sx, 1.5f * sy, 43.0f * sx, 9.0f * sy, st);
            draw_text_box(c, "Layout B",  67.0f * sx, 1.5f * sy, 43.0f * sx, 9.0f * sy, st);
            draw_text_box(c, "Layout C", 132.0f * sx, 1.5f * sy, 42.0f * sx, 9.0f * sy, st);
            draw_text_box(c, "SCORE",    192.0f * sx, 1.5f * sy, 28.0f * sx, 9.0f * sy, st);
            draw_text_box(c, "TIME",     228.0f * sx, 1.5f * sy, 19.0f * sx, 9.0f * sy, st);
            break;
        }
        case SHEET_MENU_HDR1: {
            static const char* const kRows[6] = {
                "OPTIONS", "RECORD", "DIFFICULTY", "STEREO/MONO", "VOLUME", "MUSIC TEST"
            };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFF4F4F6u;
            st.outline = 0xF0121218u;
            st.outline_px = 3.2f;
            st.shadow_col = 0xA0000000u;
            st.shadow_x = 2.0f;
            st.shadow_y = 2.5f;
            draw_rows(c, kRows, 6, cw, ch, 24.0f, 144.0f, 4.0f * sx, 2.2f, st);
            break;
        }
        case SHEET_MENU_HDR2: {
            static const char* const kRows[5] = {
                "CONTROLLER", "FEEDBACK", "MEMORY CARD", "AUTO SAVE", "LANGUAGE"
            };
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFF4F4F6u;
            st.outline = 0xF0121218u;
            st.outline_px = 3.2f;
            st.shadow_col = 0xA0000000u;
            st.shadow_x = 2.0f;
            st.shadow_y = 2.5f;
            draw_rows(c, kRows, 5, cw, ch, 24.0f, 120.0f, 4.0f * sx, 2.2f, st);
            break;
        }
        case SHEET_TTL_SEL: {
            static const char* const kRows[3] = { "START", "TRAINING", "OPTIONS" };
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_CENTER;
            st.fg = 0xFFFFF8E4u;
            st.outline = 0xF53B220Au;
            st.outline_px = 3.8f;
            st.shadow_col = 0xB8200D00u;
            st.shadow_x = 0.0f;
            st.shadow_y = 3.0f;
            draw_rows(c, kRows, 3, cw, ch, 32.0f, 96.0f, 4.0f * sx, 3.0f, st);
            break;
        }
        case SHEET_TTL_UNSEL: {
            static const char* const kRows[3] = { "START", "TRAINING", "OPTIONS" };
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_CENTER;
            st.fg = 0xFF5C8DC2u;
            st.outline = 0xF00B1424u;
            st.outline_px = 3.6f;
            st.shadow_col = 0x90040812u;
            st.shadow_x = 0.0f;
            st.shadow_y = 2.5f;
            draw_rows(c, kRows, 3, cw, ch, 32.0f, 96.0f, 4.0f * sx, 3.0f, st);
            break;
        }
        case SHEET_TTL_COPY_L:
        case SHEET_TTL_COPY_R: {
            // Unified 304px virtual canvas split seamlessly at x=152 (no seam!)
            static const char* const kLines[4] = {
                "\xC2\xA9""1998 Sony Music Entertainment (Japan) Inc. Tenchu is a trademark",
                "of Sony Music Entertainment (Japan) Inc. Published and distributed",
                "under license by Activision, Inc. Activision is a registered trademark of",
                "Activision, Inc. All rights reserved."
            };
            const float virt_w = 304.0f * sx;
            TextStyle st;
            st.font = FONT_SANS;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFFFFFFFu;
            st.outline = 0xD8000000u;
            st.outline_px = 1.4f;
            st.x_shift = (sheet_id == SHEET_TTL_COPY_R) ? (int32_t)d.content_w : 0;
            st.clip_x0 = 0;
            st.clip_x1 = (int32_t)d.content_w;
            for (int li = 0; li < 4; ++li) {
                float y = (9.5f + li * 10.0f) * sy;
                draw_text_box(c, kLines[li], 2.0f * sx, y, virt_w - 4.0f * sx, 8.8f * sy, st);
            }
            break;
        }
        case SHEET_MBUTTON: {
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFFFFFFFu;
            st.outline = 0xEC0A0C12u;
            st.outline_px = 2.4f;
            draw_badge_scaled(c, 0u /*A*/,  3.5f * sx,  0.8f * sy, 14.5f * sx, 14.5f * sy);
            draw_text_box(c, "Yes",        19.5f * sx,  1.0f * sy, 29.0f * sx, 14.0f * sy, st);
            draw_badge_scaled(c, 3u /*Y*/, 52.5f * sx,  0.8f * sy, 14.5f * sx, 14.5f * sy);
            draw_text_box(c, "No",         68.5f * sx,  1.0f * sy, 24.0f * sx, 14.0f * sy, st);
            draw_badge_scaled(c, 0u /*A*/, 19.5f * sx, 16.8f * sy, 14.5f * sx, 14.5f * sy);
            draw_text_box(c, "Okay",       36.0f * sx, 17.0f * sy, 40.0f * sx, 14.0f * sy, st);
            break;
        }
        case SHEET_XTOSEL: {
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_LEFT;
            st.fg = 0xFFFFFFFFu;
            st.outline = 0xEC0A0C12u;
            st.outline_px = 2.2f;
            draw_badge_scaled(c, 0u /*A*/,  0.0f * sx, 1.0f * sy, 14.0f * sx, 14.0f * sy);
            draw_text_box(c, "to Select",  15.0f * sx, 1.0f * sy, 48.0f * sx, 14.0f * sy, st);
            break;
        }
        case SHEET_GOVER_PROMPT: {
            TextStyle st;
            st.font = FONT_SERIF;
            st.align = ALIGN_LEFT;
            st.fg = 0xFF7AE838u;
            st.outline = 0xF00A1408u;
            st.outline_px = 2.2f;
            draw_badge_scaled(c, 4u /*START*/,  8.0f * sx, 2.0f * sy, 21.0f * sx, 16.0f * sy);
            draw_text_box(c, "Quit",           31.0f * sx, 2.0f * sy, 42.0f * sx, 16.0f * sy, st);
            draw_badge_scaled(c, 0u /*A*/,     85.0f * sx, 2.0f * sy, 16.0f * sx, 16.0f * sy);
            draw_text_box(c, "Re-try",        103.5f * sx, 2.0f * sy, 52.0f * sx, 16.0f * sy, st);
            break;
        }
        default:
            break;
    }
}

#if TENCHU_MOD_HD_TEXT
// ---------------------------------------------------------------------------
// Mod: HD mission briefings. The game's briefing is a 320x240 picture (@3xx_TITLE*.TIM,
// 8-bit at VRAM (640,0), palette at (640,480)); it is recognised by a hash of its pixels.
// ---------------------------------------------------------------------------
struct BriefingLine {
    const char* text;
    float x, baseline, right, bullet; // in the picture's 320x240 pixels, measured on the original
};
struct Briefing {
    uint32_t hash;
    float title_bottom; // rows above this keep the original title art
    float cap;          // height of the capitals
    BriefingLine lines[3];
};

static constexpr Briefing kBriefings[] = {
    { 0xA3BB9EBEu, 85.0f, 11.0f, // @365_TITLE.TIM
      { { "Avoid the main gate.", 54.0f, 99.0f, 231.0f, 44.0f },
        { "Use the grappling hook.", 54.0f, 123.0f, 257.0f, 44.0f },
        { "Never harm the innocent.", 54.0f, 147.0f, 271.0f, 44.0f } } },
    { 0x20C5CC59u, 116.0f, 10.0f, // @380_TITLE.TIM
      { { "Find the body guard first.", 53.0f, 129.0f, 258.0f, 42.5f },
        { "Beware of hidden archers.", 53.0f, 151.0f, 265.0f, 42.5f },
        { "Never harm the innocent.", 52.0f, 174.0f, 259.0f, 42.5f } } },
    { 0x33DF043Fu, 98.0f, 9.0f, // @395_TITLE.TIM
      { { "Use narrow spaces to your advantage.", 29.0f, 110.0f, 301.0f, 20.5f },
        { "Always be alert for hostile ninjas.", 29.0f, 130.0f, 266.0f, 20.5f },
        { "Be careful in the castle tower.", 29.0f, 150.0f, 241.0f, 20.5f } } },
    { 0xEAB6EE58u, 94.0f, 12.0f, // @411_TITLE.TIM
      { { "Beware of pitfalls.", 60.0f, 109.0f, 209.0f, 49.5f },
        { "Kill quickly and silently.", 60.0f, 131.0f, 255.0f, 49.5f },
        { "Beware of wild beasts.", 60.0f, 154.0f, 248.0f, 49.5f } } },
    { 0xF878031Fu, 99.0f, 9.0f, // @427_TITLE.TIM
      { { "The herb is at the summit.", 27.0f, 111.0f, 214.0f, 18.5f },
        { "Watch your step.", 27.0f, 131.0f, 147.0f, 18.5f },
        { "Demons await to challenge trespassers.", 27.0f, 151.0f, 302.0f, 18.5f } } },
    { 0xF363C81Eu, 95.0f, 10.0f, // @442_TITLE.TIM
      { { "Mark your path with colored rice.", 37.0f, 108.0f, 294.0f, 27.5f },
        { "Beware of enemies on the roofs.", 37.0f, 130.0f, 287.0f, 27.5f },
        { "Never harm the innocent.", 37.0f, 151.0f, 234.0f, 27.5f } } },
    { 0x2A7240F7u, 105.0f, 9.0f, // @457_TITLE.TIM
      { { "Show no mercy to the foreign invaders.", 25.0f, 117.0f, 307.0f, 16.5f },
        { "Overcome guns with stealth.", 25.0f, 137.0f, 227.0f, 16.5f },
        { "Never harm the innocent.", 25.0f, 157.0f, 207.0f, 16.5f } } },
    { 0x290EBD87u, 95.0f, 9.0f, // @473_TITLE.TIM
      { { "Sneak underneath your enemies.", 37.0f, 106.0f, 265.0f, 29.5f },
        { "Use the bridge to your advantage.", 37.0f, 126.0f, 259.0f, 29.5f },
        { "Quickness beats two handed strength.", 37.0f, 145.0f, 300.0f, 29.5f } } },
    { 0xFCAF2B97u, 93.0f, 10.0f, // @488_TITLE.TIM
      { { "Ninjas live by stealth and cunning.", 46.0f, 106.0f, 278.0f, 38.0f },
        { "Never let the enemy see your face.", 46.0f, 126.0f, 285.0f, 38.0f },
        { "Fade into your surroundings.", 46.0f, 146.0f, 248.0f, 38.0f } } },
    { 0x66F587FFu, 99.0f, 8.0f, // @515_TITLE.TIM
      { { "Beware of deranged cultists.", 31.0f, 111.0f, 223.0f, 22.5f },
        { "Stay alert, stay alive.", 30.0f, 130.0f, 172.0f, 22.5f },
        { "Examine the statue from top to bottom.", 31.0f, 149.0f, 300.0f, 22.5f } } },
    { 0x99672755u, 96.0f, 9.0f, // @530_TITLE.TIM
      { { "Prepare for the ultimate challenge.", 36.0f, 108.0f, 283.0f, 27.5f },
        { "Flames and lava bring instant death.", 36.0f, 128.0f, 296.0f, 27.5f },
        { "Follow the princess's voice.", 36.0f, 148.0f, 230.0f, 27.5f } } },
};

const Briefing* find_briefing(const PsxGpu& gpu) {
    uint32_t h = 2166136261u;
    for (uint32_t y = 0; y < 240u; ++y) {
        const uint16_t* row = &gpu.vram[y * PsxGpu::VRAM_W + 640u];
        for (uint32_t x = 0; x < 160u; ++x) {
            h = (h ^ (row[x] & 0xFFu)) * 16777619u;
            h = (h ^ (row[x] >> 8)) * 16777619u;
        }
    }
    for (const Briefing& b : kBriefings) {
        if (b.hash == h) return &b;
    }
    return nullptr;
}

void synthesize_briefing(const PsxGpu& gpu, const Briefing& briefing, uint32_t* out_argb) {
    constexpr float kScale = (float)kBriefingW / 320.0f;
    for (uint32_t i = 0; i < kBriefingW * kBriefingTexH; ++i) out_argb[i] = 0xFF000000u;

    // Original pixel (x, y) as 0..255 channels, through the palette.
    const uint16_t* clut = &gpu.vram[480u * PsxGpu::VRAM_W + 640u];
    auto texel = [&](int x, int y, int ch) {
        x = std::clamp(x, 0, 319);
        y = std::clamp(y, 0, 239);
        const uint16_t word = gpu.vram[(uint32_t)y * PsxGpu::VRAM_W + 640u + (uint32_t)(x >> 1)];
        const uint16_t c = clut[(x & 1) ? (word >> 8) : (word & 0xFFu)];
        return (float)(((c >> (5 * ch)) & 31u) * 255u / 31u);
    };
    auto cubic = [](float a, float b, float c, float d, float t) {
        return b + 0.5f * t * (c - a + t * (2.0f * a - 5.0f * b + 4.0f * c - d + t * (3.0f * (b - c) + d - a)));
    };
    // Title art, enlarged with a bicubic filter.
    const int title_rows = (int)(briefing.title_bottom * kScale);
    for (int py = 0; py < title_rows; ++py) {
        const float sy = (py + 0.5f) / kScale - 0.5f;
        const int y0 = (int)std::floor(sy);
        for (int px = 0; px < (int)kBriefingW; ++px) {
            const float sx = (px + 0.5f) / kScale - 0.5f;
            const int x0 = (int)std::floor(sx);
            uint32_t rgb[3];
            for (int ch = 0; ch < 3; ++ch) {
                float col[4];
                for (int k = 0; k < 4; ++k) {
                    col[k] = cubic(texel(x0 - 1, y0 - 1 + k, ch), texel(x0, y0 - 1 + k, ch),
                                   texel(x0 + 1, y0 - 1 + k, ch), texel(x0 + 2, y0 - 1 + k, ch), sx - x0);
                }
                rgb[ch] = (uint32_t)std::clamp(cubic(col[0], col[1], col[2], col[3], sy - y0), 0.0f, 255.0f);
            }
            out_argb[py * (int)kBriefingW + px] = 0xFF000000u | (rgb[0] << 16) | (rgb[1] << 8) | rgb[2];
        }
    }

    // The three lines, with the serif face; each is fitted to the width of the original.
    Canvas c{ out_argb, (int32_t)kBriefingW, (int32_t)kBriefingTexH };
    const hd_ui_atlas::Glyph* glyphs; uint32_t count; const uint8_t* blob;
    int32_t asc, desc;
    get_font_info(FONT_SERIF, glyphs, count, blob, asc, desc);
    const float cap = (float)-glyphs['A' - 0x20].by; // capital height of the face, in atlas pixels
    for (const BriefingLine& line : briefing.lines) {
        float advance = 0.0f;
        for (const char* p = line.text; *p; ++p) {
            const uint32_t idx = (uint32_t)(uint8_t)*p - 0x20u;
            if (idx < count) advance += (float)glyphs[idx].adv;
        }
        const float scale_y = briefing.cap * kScale / cap;
        const float scale_x = std::min(scale_y * 1.15f, (line.right - line.x) * kScale / std::max(1.0f, advance));
        const float pen = line.x * kScale, base = line.baseline * kScale;
        draw_text_pass(c, FONT_SERIF, line.text, pen, base, scale_x, scale_y, 0xFFFFFFFFu, 1.0f, 0,
                       (int32_t)kBriefingW, 0);
        // bullet, 12 pixels to the left of the text
        const float bx = line.bullet * kScale, by = (line.baseline - briefing.cap * 0.5f) * kScale;
        const float r = briefing.cap * 0.2f * kScale;
        for (int y = (int)(by - r - 1); y <= (int)(by + r + 1); ++y) {
            for (int x = (int)(bx - r - 1); x <= (int)(bx + r + 1); ++x) {
                const float d = std::sqrt((x + 0.5f - bx) * (x + 0.5f - bx) + (y + 0.5f - by) * (y + 0.5f - by));
                const float a = std::clamp(r - d + 0.5f, 0.0f, 1.0f);
                if (a > 0.0f) blend_pixel_over(c, x, y, 255, 255, 255, (uint8_t)(a * 255.0f));
            }
        }
    }

    // "Press (A) to continue": a strip of kPromptW x kPromptH picture pixels at row kPromptRow.
    // The button badge is drawn over the gap by the renderer.
    const float scale_y = 7.0f * kScale / cap;
    auto width_of = [&](const char* text) {
        float advance = 0.0f;
        for (const char* p = text; *p; ++p) advance += (float)glyphs[(uint8_t)*p - 0x20u].adv;
        return advance;
    };
    const float base = (float)kPromptRow + 10.0f * kScale;
    const float press_w = width_of("Press") * scale_y;
    draw_text_pass(c, FONT_SERIF, "Press", 31.0f * kScale - press_w, base, scale_y, scale_y, 0xFFFFE8C8u, 1.0f, 0,
                   (int32_t)kBriefingW, 0);
    const float rest_x = std::min(scale_y * 1.15f, 68.0f * kScale / width_of("to continue"));
    draw_text_pass(c, FONT_SERIF, "to continue", 48.0f * kScale, base, rest_x, scale_y, 0xFFFFE8C8u, 1.0f, 0,
                   (int32_t)kBriefingW, 0);
}
// ---------------------------------------------------------------------------
// Mod: HD item descriptions
// ---------------------------------------------------------------------------
struct ItemHelp {
    uint32_t hash;
    float x, right; // where the sentence starts and ends in the 244x32 picture
    const char* text;
    const char* name; // empty for the two warnings
};
static constexpr ItemHelp kItemHelp[kItemHelpCount] = {
    { 0xA3928CC4u, 11.0f, 133.0f, "A deadly thrown weapon.", "Shuriken" },
    { 0xC23F2D5Cu, 12.0f, 138.0f, "Scatter to injure pursuers.", "Caltrops" },
    { 0xE3F497B3u, 12.0f, 90.0f, "Restores health.", "Healing Potion" },
    { 0xDF79C244u, 13.0f, 110.0f, "Explodes on impact.", "Grenade" },
    { 0x84298094u, 11.0f, 211.0f, "Generates smoke to obscure and confuse.", "Smoke Bomb" },
    { 0x2918F5FDu, 11.0f, 144.0f, "Explodes when stepped on.", "Mine" },
    { 0xB8384F75u, 11.0f, 210.0f, "Causes temporary paralysis when eaten.", "Poison Rice" },
    { 0xB94B22D1u, 17.0f, 143.0f, "Use as a trail marker.", "Colored Rice" },
    { 0xA5EB6349u, 11.0f, 81.0f, "Induces sleep.", "Sleeping Gas" },
    { 0x79BDB152u, 10.0f, 213.0f, "Automatically restores health upon death.", "Resurrection Leaf" },
    { 0x47B6BB65u, 12.0f, 209.0f, "Temporarily disguises you as an enemy.", "Chameleon Spell" },
    { 0x35AC426Cu, 12.0f, 211.0f, "Temporarily boosts offense and defense.", "Protection Amulet" },
    { 0x06342FC2u, 11.0f, 196.0f, "Use to instantly move a long distance.", "Lightfoot Scroll" },
    { 0x945C5E24u, 12.0f, 179.0f, "Creates an attention-getting decoy.", "Shadow Decoy" },
    { 0x650F8AB9u, 12.0f, 176.0f, "Fires 8 shurikens simultaneously.", "Super-Shuriken" },
    { 0x68F68AC7u, 11.0f, 130.0f, "Summons an attack dog.", "Dog Bone" },
    { 0xE2A0AACCu, 12.0f, 104.0f, "Use to breathe fire.", "Fire-Eater Scroll" },
    { 0xB434BAA7u, 12.0f, 198.0f, "Mimics an animal call to fool enemies.", "Decoy Whistle" },
    { 0x83D73012u, 11.0f, 235.0f, "Reduces the damage of enemy attack by 30%.", "Ninja Armor" },
    { 0xDEEA069Au, 11.0f, 148.0f, "Can't select any more items.", "" },
    { 0xF439FE3Du, 11.0f, 203.0f, "Only four kinds of items can be carried.", "" },
};

// Capitals only: a larger one opens each word, smaller ones follow, as in the original lettering.
static void draw_item_name(Canvas& c, const char* name, float left, float right, float baseline,
                           float cap, uint32_t colour, float small_size = 0.78f) {
    using hd_name_font::kGlyphs;
    const float big = cap / (float)-kGlyphs['H' - hd_name_font::kFirst].by;
    const float kSmall = small_size;
    auto glyph = [](char ch) -> const hd_ui_atlas::Glyph& {
        const uint32_t cp = (uint32_t)(uint8_t)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch);
        return kGlyphs[cp - hd_name_font::kFirst];
    };
    // Width of the ink at size `big` and no horizontal fitting.
    float pen = 0.0f, first = 0.0f, last = 0.0f;
    bool start = true;
    for (const char* p = name; *p; ++p) {
        const hd_ui_atlas::Glyph& g = glyph(*p);
        const float size = start ? big : big * kSmall;
        if (p == name) first = g.bx * size;
        last = pen + (g.bx + g.w) * size;
        pen += g.adv * size;
        start = (*p == ' ' || *p == '-');
    }
    const float fit = (right - left) / std::max(1.0f, last - first);
    pen = left - first * fit;
    start = true;
    for (const char* p = name; *p; ++p) {
        const hd_ui_atlas::Glyph& g = glyph(*p);
        const float size = start ? big : big * kSmall;
        if (g.w > 0 && g.h > 0 && (uint32_t)g.w * g.h <= sizeof(g_glyph_buf)) {
            decode_packbits(hd_name_font::kBlob, g.off, (uint32_t)g.w * g.h, g_glyph_buf);
            draw_glyph_scaled(c, g_glyph_buf, g.w, g.h, pen + g.bx * size * fit, baseline + g.by * size,
                              size * fit, size, colour, 1.0f, 0, c.w);
        }
        pen += g.adv * size * fit;
        start = (*p == ' ' || *p == '-');
    }
}

int find_item_help(const PsxGpu& gpu) {
    uint32_t h = 2166136261u;
    for (uint32_t y = 256u; y < 288u; ++y) {
        const uint16_t* row = &gpu.vram[y * PsxGpu::VRAM_W + 640u];
        for (uint32_t x = 0; x < 61u; ++x) {
            h = (h ^ (row[x] & 0xFFu)) * 16777619u;
            h = (h ^ (row[x] >> 8)) * 16777619u;
        }
    }
    for (int i = 0; i < (int)kItemHelpCount; ++i) {
        if (kItemHelp[i].hash == h) return i;
    }
    return -1;
}

void synthesize_item_help(const PsxGpu& gpu, int index, uint32_t* out_argb) {
    constexpr float kScale = 4.0f;
    constexpr int kNameRows = 19; // picture rows with the name; the sentence starts at row 21
    std::memset(out_argb, 0, (size_t)kItemHelpW * kItemHelpH * sizeof(uint32_t));
    const uint16_t* clut = &gpu.vram[306u * PsxGpu::VRAM_W + 640u];
    auto texel = [&](int x, int y) -> uint16_t {
        if (x < 0 || x >= 244 || y < 0 || y >= kNameRows) return 0;
        const uint16_t word = gpu.vram[(256u + (uint32_t)y) * PsxGpu::VRAM_W + 640u + (uint32_t)(x >> 2)];
        return clut[(word >> ((x & 3) * 4)) & 15u]; // 4-bit picture
    };
    // The name is redrawn with a marker face. Its place, size and colour come from the original:
    // the box of the lettering, its baseline and the average of its brightest pixels.
    float top = 0.0f;
    for (int y = 0; y < kNameRows; ++y) {
        for (int x = 0; x < 244; ++x) top = std::max(top, (float)((texel(x, y) >> 10) & 31u));
    }
    float ink[3] = {}, inked = 0.0f;
    int x0 = 244, x1 = 0, y0 = kNameRows, row_count[kNameRows] = {}, row_max = 0;
    for (int y = 0; y < kNameRows; ++y) {
        for (int x = 0; x < 244; ++x) {
            const uint16_t t = texel(x, y);
            if (t == 0u || (float)((t >> 10) & 31u) < 0.5f * top) continue;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x + 1);
            y0 = std::min(y0, y);
            row_max = std::max(row_max, ++row_count[y]);
            if ((float)((t >> 10) & 31u) < 0.9f * top) continue;
            for (int ch = 0; ch < 3; ++ch) ink[ch] += (float)(((t >> (5 * ch)) & 31u) * 255u / 31u);
            inked += 1.0f;
        }
    }
    int baseline = y0;
    for (int y = 0; y < kNameRows; ++y) {
        if (row_count[y] * 10 >= row_max * 3) baseline = y + 1;
    }
    const char* name = kItemHelp[index].name;
    if (*name && inked > 0.0f && baseline > y0) {
        const uint32_t colour = 0xFF000000u | ((uint32_t)(ink[0] / inked) << 16) |
                                ((uint32_t)(ink[1] / inked) << 8) | (uint32_t)(ink[2] / inked);
        Canvas names{ out_argb, (int32_t)kItemHelpW, (int32_t)kItemHelpH };
        draw_item_name(names, name, x0 * kScale, x1 * kScale, baseline * kScale, (baseline - y0) * kScale, colour);
    }

    const ItemHelp& item = kItemHelp[index];
    Canvas c{ out_argb, (int32_t)kItemHelpW, (int32_t)kItemHelpH };
    const hd_ui_atlas::Glyph* glyphs; uint32_t count; const uint8_t* blob;
    int32_t asc, desc;
    get_font_info(FONT_SERIF, glyphs, count, blob, asc, desc);
    float advance = 0.0f;
    for (const char* p = item.text; *p; ++p) advance += (float)glyphs[(uint8_t)*p - 0x20u].adv;
    const float scale_y = 7.0f * kScale / (float)-glyphs['A' - 0x20].by; // capitals of 7 pixels
    const float scale_x = std::min(scale_y * 1.15f, (item.right - item.x) * kScale / advance);
    draw_text_pass(c, FONT_SERIF, item.text, item.x * kScale, 28.0f * kScale, scale_x, scale_y, 0xFFFFFFFFu, 1.0f,
                   0, (int32_t)kItemHelpW, 0);
}
// ---------------------------------------------------------------------------
// Mod: HD menu words and digits
// ---------------------------------------------------------------------------
struct ScreenWord {
    const char* text;
    int x0, y0, x1, y1; // where to look for the original lettering, in 320x240 picture pixels
    int level;          // pixels brighter than this belong to it
    int grow;           // pixels around it (edges, shadow) erased too
};
struct ScreenText {
    uint32_t vram_x, vram_y, clut_x, clut_y; // the 8-bit picture and its palette
    uint32_t check_x, check_y, check_w, check_h, hash; // words and rows that identify it
    int dy;                                   // vertical offset of the word boxes
    const ScreenWord* words;
    uint32_t count;
};

static constexpr ScreenWord kItemWords[] = {
    { "Items", 122, 27, 194, 52, 150, 1 },   { "Remaining", 104, 62, 184, 83, 135, 1 },
    { "Add", 22, 214, 47, 229, 70, 1 },      { "Remove", 58, 214, 103, 229, 70, 1 },
    { "Start", 115, 214, 148, 229, 70, 1 },
};
static constexpr ScreenWord kCharacterWords[] = {
    { "Rikimaru", 17, 190, 120, 213, 62, 2 }, { "Ayame", 213, 189, 297, 213, 70, 2 },
    { "Select", 120, 213, 156, 231, 70, 1 },  { "Cancel", 169, 213, 208, 231, 70, 1 },
};
static constexpr ScreenWord kNoWords[] = { { "", 0, 0, 0, 0, 0, 0 } };
// The still picture behind each stage's introduction (dy = its place in kIntroNumbers).
static constexpr ScreenWord kIntroWords[] = { { "", 0, 0, 0, 0, 0, 0 } };
static constexpr int kIntroNumbers[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 10, 11 };
static constexpr ScreenText kScreens[] = {
    { 704u, 256u, 704u, 496u, 54u, 65u, 36u, 15u, 0x8C028D1Eu, 0, kItemWords, 5u },  // @95_SEL_ITEM
    { 704u, 256u, 320u, 511u, 54u, 73u, 36u, 15u, 0x3C145B97u, 8, kItemWords, 5u },  // @95_ITEMSELE
    { 512u, 0u, 320u, 241u, 10u, 192u, 48u, 15u, 0x7D6475DEu, 0, kCharacterWords, 4u }, // @139_PLAY_E
    { 640u, 0u, 640u, 480u, 100u, 100u, 60u, 20u, 0x8B6ED063u, 0, kNoWords, 0u },          // @156_SELECTSTG, 640 wide
    { 640u, 256u, 640u, 510u, 40u, 100u, 60u, 20u, 0x7A5F28BDu, 0, kIntroWords, 0u }, // @95_ST001
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0xB92B2CBDu, 1, kIntroWords, 0u }, // @95_ST002
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0x8DDEB49Bu, 2, kIntroWords, 0u }, // @95_ST003
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0xB4A56E93u, 3, kIntroWords, 0u }, // @95_ST004
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0x4818B466u, 4, kIntroWords, 0u }, // @95_ST005
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0x711F744Cu, 5, kIntroWords, 0u }, // @95_ST006
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0xD0044197u, 6, kIntroWords, 0u }, // @95_ST007
    { 640u, 256u, 640u, 511u, 40u, 100u, 60u, 20u, 0x1982DFCCu, 7, kIntroWords, 0u }, // @95_ST008
    { 640u, 256u, 640u, 11u, 40u, 100u, 60u, 20u, 0xDF8B2C61u, 8, kIntroWords, 0u }, // @95_ST010
    { 640u, 256u, 640u, 11u, 40u, 100u, 60u, 20u, 0x50E6C493u, 9, kIntroWords, 0u }, // @95_ST011
};

static uint32_t hash_vram(const PsxGpu& gpu, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    uint32_t hash = 2166136261u;
    for (uint32_t r = y; r < y + h; ++r) {
        const uint16_t* row = &gpu.vram[r * PsxGpu::VRAM_W + x];
        for (uint32_t i = 0; i < w; ++i) {
            hash = (hash ^ (row[i] & 0xFFu)) * 16777619u;
            hash = (hash ^ (row[i] >> 8)) * 16777619u;
        }
    }
    return hash;
}

const ScreenText* find_screen_text(const PsxGpu& gpu, uint32_t vram_x, uint32_t vram_y) {
    for (const ScreenText& s : kScreens) {
        if (s.vram_x == vram_x && s.vram_y == vram_y &&
            hash_vram(gpu, s.vram_x + s.check_x, s.vram_y + s.check_y, s.check_w, s.check_h) == s.hash) {
            return &s;
        }
    }
    return nullptr;
}

bool screen_text_is(const ScreenText& s, uint32_t vram_x, uint32_t vram_y, uint16_t clut) {
    return s.vram_x == vram_x && s.vram_y == vram_y && clut == (uint16_t)((s.clut_y << 6) | (s.clut_x >> 4));
}

// Draws `text` as coverage (white on a clear buffer) and then paints it with `colour_of(row)`
// over the canvas, with a dark shadow below and to the right.
template <typename ColourOf>
static void paint_word(Canvas& c, const char* text, float left, float right, float baseline, float cap,
                       float shadow, ColourOf colour_of) {
    static std::vector<uint32_t> ink;
    ink.assign((size_t)c.w * c.h, 0u);
    Canvas mask{ ink.data(), c.w, c.h };
    draw_item_name(mask, text, left, right, baseline, cap, 0xFFFFFFFFu);
    const int y0 = std::max(0, (int)(baseline - cap * 1.5f)), y1 = std::min((int)c.h, (int)(baseline + cap * 0.5f));
    const int x0 = std::max(0, (int)left - 16), x1 = std::min((int)c.w, (int)right + 16);
    const int off = (int)shadow;
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = y0; y < y1; ++y) {
            const uint32_t rgb = pass == 0 ? 0x101010u : colour_of(y);
            for (int x = x0; x < x1; ++x) {
                const int sx = pass == 0 ? x - off : x, sy = pass == 0 ? y - off : y;
                if (sx < 0 || sy < 0) continue;
                const uint8_t a = (uint8_t)(ink[(size_t)sy * c.w + sx] >> 24);
                if (a) blend_pixel_over(c, x, y, (rgb >> 16) & 255u, (rgb >> 8) & 255u, rgb & 255u, a);
            }
        }
    }
}

int screen_background_index(const ScreenText& screen) {
    if (screen.words == kIntroWords) return 3 + screen.dy;
    return screen.words == kItemWords ? 0 : screen.words == kCharacterWords ? 1 : 2;
}
int intro_picture_number(int index) { return kIntroNumbers[index - 3]; }
int screen_picture_width(const ScreenText& screen) { return screen.words == kNoWords ? 640 : 320; }

void synthesize_screen_text(const PsxGpu& gpu, const ScreenText& screen, uint32_t* out_argb, bool erase_old) {
    constexpr float kZoom = (float)kBriefingW / 320.0f;
    std::memset(out_argb, 0, (size_t)kBriefingW * kBriefingTexH * sizeof(uint32_t));
    Canvas c{ out_argb, (int32_t)kBriefingW, (int32_t)kBriefingTexH };
    const uint16_t* clut = &gpu.vram[screen.clut_y * PsxGpu::VRAM_W + screen.clut_x];
    auto texel = [&](int x, int y, int ch) {
        const uint16_t word = gpu.vram[(screen.vram_y + (uint32_t)y) * PsxGpu::VRAM_W + screen.vram_x + (uint32_t)(x >> 1)];
        const uint16_t t = clut[(x & 1) ? (word >> 8) : (word & 0xFFu)];
        return (int)(((t >> (5 * ch)) & 31u) * 255u / 31u);
    };
    for (uint32_t wi = 0; wi < screen.count; ++wi) {
        const ScreenWord& word = screen.words[wi];
        const int bx = word.x0, by = word.y0 + screen.dy, bw = word.x1 - word.x0, bh = word.y1 - word.y0;
        std::vector<uint8_t> letter((size_t)bw * bh, 0), erase((size_t)bw * bh, 0);
        std::vector<float> fill((size_t)bw * bh * 3, 0.0f);
        int lx0 = bw, lx1 = 0, ly0 = bh, ly1 = 0;
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                const int lum = std::max({ texel(bx + x, by + y, 0), texel(bx + x, by + y, 1), texel(bx + x, by + y, 2) });
                for (int ch = 0; ch < 3; ++ch) fill[(y * bw + x) * 3 + ch] = (float)texel(bx + x, by + y, ch);
                if (lum <= word.level) continue;
                letter[y * bw + x] = 1;
                lx0 = std::min(lx0, x); lx1 = std::max(lx1, x + 1);
                ly0 = std::min(ly0, y); ly1 = std::max(ly1, y + 1);
                for (int dy = -word.grow; dy <= word.grow; ++dy) {
                    for (int dx = -word.grow; dx <= word.grow; ++dx) {
                        if (x + dx >= 0 && x + dx < bw && y + dy >= 0 && y + dy < bh) erase[(y + dy) * bw + x + dx] = 1;
                    }
                }
            }
        }
        if (lx1 <= lx0) continue;
        // Rebuild what was under the letters from the pixels around them.
        std::vector<uint8_t> known((size_t)bw * bh);
        for (size_t i = 0; i < known.size(); ++i) known[i] = erase[i] ? 0 : 1;
        for (int pass = 0; pass < 64; ++pass) {
            std::vector<uint8_t> next = known;
            for (int y = 0; y < bh; ++y) {
                for (int x = 0; x < bw; ++x) {
                    if (!erase[y * bw + x]) continue;
                    float sum[3] = {}; int n = 0;
                    const int near[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
                    for (const auto& d : near) {
                        const int xx = x + d[0], yy = y + d[1];
                        if (xx < 0 || yy < 0 || xx >= bw || yy >= bh || !known[yy * bw + xx]) continue;
                        for (int ch = 0; ch < 3; ++ch) sum[ch] += fill[(yy * bw + xx) * 3 + ch];
                        ++n;
                    }
                    if (!n) continue;
                    for (int ch = 0; ch < 3; ++ch) fill[(y * bw + x) * 3 + ch] = sum[ch] / (float)n;
                    next[y * bw + x] = 1;
                }
            }
            known.swap(next);
        }
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                // A replacement dojo has no name plates: bring the original ones over, with
                // the old letters already rebuilt. Elsewhere only the letters are covered.
                bool plate = false;
                if (!erase_old && screen.words == kCharacterWords && wi < 2u) {
                    const int px = bx + x, py = by + y;
                    plate = py >= 190 && py < 212 && (wi == 0u ? px >= 17 && px < 120 : px >= 213 && px < 297);
                }
                if (!plate && (!erase_old || !erase[y * bw + x])) continue;
                const float* f = &fill[(y * bw + x) * 3];
                const uint32_t argb = 0xFF000000u | ((uint32_t)f[0] << 16) | ((uint32_t)f[1] << 8) | (uint32_t)f[2];
                for (int py = (int)((by + y) * kZoom); py < (int)((by + y + 1) * kZoom); ++py) {
                    uint32_t value = argb;
                    if (plate) { // as in the original: the floor shows through, less and less downwards
                        const float t = std::clamp(((float)py / kZoom - 190.0f) / 22.0f, 0.0f, 1.0f);
                        const float alpha = 0.06f + 0.80f * t * t * (3.0f - 2.0f * t);
                        auto lift = [&](int shift) { return std::min(255u, ((argb >> shift) & 255u) * 5u / 4u) << shift; };
                        value = ((uint32_t)(alpha * 255.0f) << 24) | lift(16) | lift(8) | lift(0);
                    }
                    for (int px = (int)((bx + x) * kZoom); px < (int)((bx + x + 1) * kZoom); ++px) {
                        out_argb[py * (int)kBriefingW + px] = value;
                    }
                }
            }
        }
        // Colour of each row of the original lettering (its brighter half), for the gradient.
        std::vector<uint32_t> tint((size_t)bh, 0u);
        for (int y = ly0; y < ly1; ++y) {
            int best = 0;
            for (int x = lx0; x < lx1; ++x) {
                if (letter[y * bw + x]) best = std::max(best, texel(bx + x, by + y, 0) + texel(bx + x, by + y, 1) + texel(bx + x, by + y, 2));
            }
            int sum[3] = {}, n = 0;
            for (int x = lx0; x < lx1; ++x) {
                if (!letter[y * bw + x] ||
                    (texel(bx + x, by + y, 0) + texel(bx + x, by + y, 1) + texel(bx + x, by + y, 2)) * 4 < best * 3) continue;
                for (int ch = 0; ch < 3; ++ch) sum[ch] += texel(bx + x, by + y, ch);
                ++n;
            }
            tint[y] = n ? ((uint32_t)(sum[0] / n) << 16) | ((uint32_t)(sum[1] / n) << 8) | (uint32_t)(sum[2] / n)
                        : (y > ly0 ? tint[y - 1] : 0xC0C0C0u);
        }
        paint_word(c, word.text, (bx + lx0) * kZoom, (bx + lx1) * kZoom, (by + ly1) * kZoom, (ly1 - ly0) * kZoom,
                   kZoom, [&](int py) {
                       const int y = std::clamp((int)(py / kZoom) - by, ly0, ly1 - 1);
                       return tint[y];
                   });
    }
}

bool heading_loaded(const PsxGpu& gpu) { return hash_vram(gpu, 320u, 64u, 32u, 32u) == 0xE5DAA092u; }

void synthesize_heading(const PsxGpu& gpu, uint32_t* out_argb) {
    constexpr float kZoom = 8.0f;
    std::memset(out_argb, 0, (size_t)kHeadingW * kHeadingH * sizeof(uint32_t));
    Canvas c{ out_argb, (int32_t)kHeadingW, (int32_t)kHeadingH };
    const uint16_t* clut = &gpu.vram[256u * PsxGpu::VRAM_W + 320u];
    // The original is black lettering in a raised grey frame with a dark edge. Take the box of
    // the whole thing and the grey of the frame on each row.
    int x0 = 128, x1 = 0, y0 = 32, y1 = 0;
    uint32_t grey[32] = {};
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 128; ++x) {
            const uint16_t word = gpu.vram[(64u + (uint32_t)y) * PsxGpu::VRAM_W + 320u + (uint32_t)(x >> 2)];
            const uint16_t t = clut[(word >> ((x & 3) * 4)) & 15u];
            if (!t) continue;
            x0 = std::min(x0, x); x1 = std::max(x1, x + 1);
            y0 = std::min(y0, y); y1 = std::max(y1, y + 1);
            grey[y] = std::max(grey[y], (uint32_t)(t & 31) * 255u / 31u);
        }
    }
    if (x1 <= x0) return;
    constexpr int kRim = 14, kEdge = 21; // HD pixels around the black lettering
    const float left = x0 * kZoom + kEdge, right = x1 * kZoom - kEdge;
    const float top = y0 * kZoom + kEdge, base = y1 * kZoom - kEdge, cap = base - top;
    std::vector<uint32_t> ink((size_t)c.w * c.h, 0u);
    Canvas mask{ ink.data(), c.w, c.h };
    draw_item_name(mask, "CHARACTER", left, right, base, cap, 0xFFFFFFFFu, 1.0f); // all one size
    // Distance of every pixel to the lettering, in two sweeps (8-neighbour vectors).
    constexpr int kFar = 4096;
    std::vector<int16_t> near_x((size_t)c.w * c.h, kFar), near_y((size_t)c.w * c.h, kFar);
    for (size_t i = 0; i < ink.size(); ++i) {
        if ((ink[i] >> 24) >= 128u) near_x[i] = near_y[i] = 0;
    }
    auto pull = [&](int x, int y, int ox, int oy) { // take the neighbour's nearest point if closer
        const int nx = x + ox, ny = y + oy;
        if (nx < 0 || ny < 0 || nx >= c.w || ny >= c.h) return;
        const size_t i = (size_t)y * c.w + x, n = (size_t)ny * c.w + nx;
        const int dx = near_x[n] + (ox < 0 ? -ox : ox), dy = near_y[n] + (oy < 0 ? -oy : oy);
        if (dx * dx + dy * dy < near_x[i] * near_x[i] + near_y[i] * near_y[i]) {
            near_x[i] = (int16_t)dx;
            near_y[i] = (int16_t)dy;
        }
    };
    for (int y = 0; y < c.h; ++y) {
        for (int x = 0; x < c.w; ++x) { pull(x, y, -1, 0); pull(x, y, 0, -1); pull(x, y, -1, -1); pull(x, y, 1, -1); }
        for (int x = c.w - 1; x >= 0; --x) pull(x, y, 1, 0);
    }
    for (int y = c.h - 1; y >= 0; --y) {
        for (int x = c.w - 1; x >= 0; --x) { pull(x, y, 1, 0); pull(x, y, 0, 1); pull(x, y, 1, 1); pull(x, y, -1, 1); }
        for (int x = 0; x < c.w; ++x) pull(x, y, -1, 0);
    }
    // Coverage of the lettering spread by `radius`.
    auto spread = [&](int x, int y, int radius) {
        const size_t i = (size_t)y * c.w + x;
        const float d = std::sqrt((float)(near_x[i] * near_x[i] + near_y[i] * near_y[i]));
        const uint32_t own = ink[i] >> 24;
        return (uint8_t)std::max<uint32_t>(own, (uint32_t)(std::clamp((float)radius + 0.5f - d, 0.0f, 1.0f) * 255.0f));
    };
    for (int y = 0; y < c.h; ++y) {
        const float sy = std::clamp((y + 0.5f) / kZoom - 0.5f, (float)y0 + 1.0f, (float)y1 - 2.0f);
        const int row = (int)sy;
        const uint8_t tone = (uint8_t)((float)grey[row] + ((float)grey[row + 1] - (float)grey[row]) * (sy - row));
        for (int x = 0; x < c.w; ++x) {
            if ((float)x < left - 32 || (float)x > right + 32 || (float)y < top - 48 || (float)y > base + 32) continue;
            if (const uint8_t a = spread(x, y, kEdge)) blend_pixel_over(c, x, y, 0x10, 0x10, 0x10, a);
            if (const uint8_t a = spread(x, y, kRim)) blend_pixel_over(c, x, y, tone * 4 / 5, tone * 4 / 5, tone * 4 / 5, a);
            if (const uint8_t a = (uint8_t)(ink[(size_t)y * c.w + x] >> 24)) blend_pixel_over(c, x, y, 0x12, 0x12, 0x12, a);
        }
    }
}

bool beam_loaded(const PsxGpu& gpu) { return hash_vram(gpu, 672u, 0u, 88u, 208u) == 0xFB74914Du; }

// The original has 32 shades of grey and shows bands. It is smoothed along the rays, which
// meet above the picture, so the streaks across them stay sharp; then enlarged and dithered.
void synthesize_beam(const PsxGpu& gpu, uint32_t* out_argb) {
    constexpr int W = 176, H = 208;
    constexpr float kApexX = 220.0f, kApexY = -154.0f; // where the edges of the beam cross
    std::memset(out_argb, 0, (size_t)kBeamW * kBeamH * sizeof(uint32_t));
    const uint16_t* clut = &gpu.vram[255u * PsxGpu::VRAM_W + 512u];
    static float light[H][W], cover[H][W], soft_light[H][W], soft_cover[H][W];
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const uint16_t word = gpu.vram[(uint32_t)y * PsxGpu::VRAM_W + 672u + (uint32_t)(x >> 1)];
            const uint16_t t = clut[(x & 1) ? (word >> 8) : (word & 0xFFu)];
            light[y][x] = (float)(t & 31u) * 255.0f / 31.0f;
            cover[y][x] = t ? 1.0f : 0.0f;
        }
    }
    auto sample = [](const float (&img)[H][W], float x, float y) {
        x = std::clamp(x, 0.0f, (float)(W - 1));
        y = std::clamp(y, 0.0f, (float)(H - 1));
        const int x0 = (int)x, y0 = (int)y, x1 = std::min(x0 + 1, W - 1), y1 = std::min(y0 + 1, H - 1);
        const float fx = x - x0, fy = y - y0;
        return (img[y0][x0] * (1 - fx) + img[y0][x1] * fx) * (1 - fy) + (img[y1][x0] * (1 - fx) + img[y1][x1] * fx) * fy;
    };
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            float dx = x - kApexX, dy = y - kApexY;
            const float len = std::sqrt(dx * dx + dy * dy);
            dx /= len;
            dy /= len;
            const float cx = -dy, cy = dx; // across the rays
            float l = 0.0f, c = 0.0f, total = 0.0f;
            for (int i = -7; i <= 7; ++i) {
                const float along = 1.6f * i, wa = std::exp(-along * along / (2.0f * 6.0f * 6.0f));
                for (int j = -1; j <= 1; ++j) {
                    const float across = 0.7f * j, w = wa * (j ? 0.5f : 1.0f);
                    const float sx = x + dx * along + cx * across, sy = y + dy * along + cy * across;
                    l += w * sample(light, sx, sy);
                    c += w * sample(cover, sx, sy);
                    total += w;
                }
            }
            soft_light[y][x] = l / total;
            soft_cover[y][x] = c / total;
        }
    }
    static const float kDither[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    for (int py = 0; py < H * 4; ++py) {
        for (int px = 0; px < W * 4; ++px) {
            const float x = (px + 0.5f) / 4.0f - 0.5f, y = (py + 0.5f) / 4.0f - 0.5f;
            const float a = std::clamp(sample(soft_cover, x, y), 0.0f, 1.0f);
            if (a <= 0.004f) continue;
            // colour times coverage gives the light: right for both additive and averaged blending
            const float d = (kDither[py & 3][px & 3] - 7.5f) / 16.0f;
            const uint32_t g = (uint32_t)std::clamp(sample(soft_light, x, y) / a + d + 0.5f, 0.0f, 255.0f);
            const uint32_t alpha = (uint32_t)std::clamp(a * 255.0f + d + 0.5f, 0.0f, 255.0f);
            out_argb[py * (int)kBeamW + px] = (alpha << 24) | (g << 16) | (g << 8) | g;
        }
    }
}

bool digits_loaded(const PsxGpu& gpu) { return hash_vram(gpu, 384u, 360u, 39u, 12u) == 0x4D90A42Bu; }

void synthesize_digits(const PsxGpu& gpu, uint32_t* out_argb) {
    std::memset(out_argb, 0, (size_t)kDigitsW * kDigitsH * sizeof(uint32_t));
    Canvas c{ out_argb, (int32_t)kDigitsW, (int32_t)kDigitsH };
    const uint16_t* clut = &gpu.vram[373u * PsxGpu::VRAM_W + 384u];
    static const char kChars[] = "0123456789-:/";
    for (int i = 0; i < 13; ++i) {
        int x0 = 12, x1 = 0, y0 = 12, y1 = 0, best = 0;
        uint32_t rgb = 0xC8C8C8u;
        for (int y = 0; y < 12; ++y) {
            for (int x = 0; x < 12; ++x) {
                const int px = i * 12 + x;
                const uint16_t word = gpu.vram[(360u + (uint32_t)y) * PsxGpu::VRAM_W + 384u + (uint32_t)(px >> 2)];
                const uint16_t t = clut[(word >> ((px & 3) * 4)) & 15u];
                if (!t) continue;
                const int r = (t & 31) * 255 / 31, g = ((t >> 5) & 31) * 255 / 31, b = ((t >> 10) & 31) * 255 / 31;
                if (r + g + b < 250) continue; // the dark edge of the original
                x0 = std::min(x0, x); x1 = std::max(x1, x + 1);
                y0 = std::min(y0, y); y1 = std::max(y1, y + 1);
                if (r + g + b > best) { best = r + g + b; rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b; }
            }
        }
        if (x1 <= x0) continue;
        const char text[2] = { kChars[i], 0 };
        const float left = (i * 12 + x0) * 4.0f, right = (i * 12 + x1) * 4.0f;
        if (i < 10) {
            paint_word(c, text, left, right, y1 * 4.0f, (y1 - y0) * 4.0f, 3.0f, [&](int) { return rgb; });
        } else { // punctuation: its height says nothing about the capitals, use the digits'
            paint_word(c, text, left, right, 11.0f * 4.0f, 9.0f * 4.0f, 3.0f, [&](int) { return rgb; });
        }
    }
}
// ---------------------------------------------------------------------------
// Mod: HD stage selection
// ---------------------------------------------------------------------------
struct ArtSlot {
    uint32_t x, y, words, rows, bpp, clut_x, clut_y; // where the game keeps the picture
};
struct ArtEntry {
    uint32_t slot, kind, index, hash; // kind: 0 scroll, 1 stage name, 2 rank title, 3 small rank title, 4 stage photo, 5 intro text
};
static constexpr ArtSlot kArtSlots[] = {
    { 640u, 400u, 296u, 68u, 8u, 640u, 484u },
    { 768u, 256u, 98u, 12u, 4u, 640u, 486u },
    { 640u, 360u, 64u, 18u, 4u, 640u, 494u },
    { 960u, 60u, 21u, 24u, 4u, 640u, 487u },
    { 984u, 60u, 21u, 24u, 4u, 640u, 488u },
    { 960u, 84u, 21u, 24u, 4u, 640u, 489u },
    { 984u, 84u, 21u, 24u, 4u, 640u, 490u },
    { 960u, 108u, 21u, 24u, 4u, 640u, 491u },
    { 960u, 174u, 32u, 48u, 4u, 640u, 481u }, // stage photos
    { 832u, 256u, 88u, 228u, 4u, 832u, 509u }, // intro text (the largest of them)
};
// words and rows of @95_MOJOn.TIM, by the game's number n
static constexpr uint32_t kTextSize[12][2] = {
    { 0u, 0u },
    { 84u, 188u },
    { 56u, 200u },
    { 44u, 196u },
    { 64u, 186u },
    { 68u, 188u },
    { 64u, 219u },
    { 64u, 228u },
    { 60u, 198u },
    { 0u, 0u },
    { 88u, 192u },
    { 80u, 192u },
};
static constexpr ArtEntry kArtEntries[kStageArtCount] = {
    { 0u, 0u, 0u, 0x20B872AFu },
    { 0u, 0u, 0u, 0xDFDDEC60u },
    { 1u, 1u, 0u, 0x2C1B4467u },
    { 1u, 1u, 1u, 0x901F4D1Fu },
    { 1u, 1u, 2u, 0xF145254Eu },
    { 1u, 1u, 3u, 0x8055E38Eu },
    { 1u, 1u, 4u, 0x7B520DD7u },
    { 1u, 1u, 5u, 0xDCA78985u },
    { 1u, 1u, 6u, 0x2359676Du },
    { 1u, 1u, 7u, 0xD7FDD89Cu },
    { 1u, 1u, 8u, 0x6A6935DAu },
    { 1u, 1u, 9u, 0xC39B3DA5u },
    { 2u, 2u, 0u, 0x3B569CAFu },
    { 2u, 2u, 1u, 0x1DE0A397u },
    { 2u, 2u, 2u, 0xC670814Du },
    { 2u, 2u, 3u, 0x0C875A97u },
    { 2u, 2u, 4u, 0xAE9A255Bu },
    { 3u, 3u, 0u, 0x8ECCBB39u },
    { 4u, 3u, 1u, 0xB16C21BEu },
    { 5u, 3u, 2u, 0x20DDA702u },
    { 6u, 3u, 3u, 0x568008DDu },
    { 7u, 3u, 4u, 0x8A428C01u },
    { 8u, 4u, 0u, 0x889672D2u },
    { 8u, 4u, 1u, 0xB3C9CDEFu },
    { 8u, 4u, 2u, 0xE2D76666u },
    { 8u, 4u, 3u, 0x817CF0D8u },
    { 8u, 4u, 4u, 0x63F29923u },
    { 8u, 4u, 5u, 0x5A35DA08u },
    { 8u, 4u, 6u, 0xF0533907u },
    { 8u, 4u, 7u, 0xCFAF2BC2u },
    { 8u, 4u, 8u, 0x2C013AB9u },
    { 8u, 4u, 9u, 0xBD202F1Cu },
    { 9u, 5u, 1u, 0x08AD0BCEu },
    { 9u, 5u, 2u, 0x5D527B09u },
    { 9u, 5u, 3u, 0xA84E3194u },
    { 9u, 5u, 4u, 0xE8E5E602u },
    { 9u, 5u, 5u, 0x7E0628FAu },
    { 9u, 5u, 6u, 0x52D6D669u },
    { 9u, 5u, 7u, 0x3AB23390u },
    { 9u, 5u, 8u, 0x2AB9FBC1u },
    { 9u, 5u, 10u, 0xF0304C44u },
    { 9u, 5u, 11u, 0x4F9D5644u },
};

int stage_art_slot(uint16_t tpage, uint16_t clut, int u, int v, int& tx, int& ty, int& width, int& height) {
    const uint32_t bpp = ((tpage >> 7) & 3u) == 0u ? 4u : ((tpage >> 7) & 3u) == 1u ? 8u : 16u;
    const int page_x = (int)(tpage & 15u) * 64, page_y = (int)((tpage >> 4) & 1u) * 256;
    for (int i = 0; i < (int)(sizeof(kArtSlots) / sizeof(kArtSlots[0])); ++i) {
        const ArtSlot& s = kArtSlots[i];
        if (s.bpp != bpp || clut != (uint16_t)((s.clut_y << 6) | (s.clut_x >> 4))) continue;
        const int per_word = (int)(16u / s.bpp);
        tx = (page_x - (int)s.x) * per_word + u;
        ty = page_y + v - (int)s.y;
        width = (int)s.words * per_word;
        height = (int)s.rows;
        // the seventh stage's photo is four texels wider than the others
        if (tx >= 0 && ty >= 0 && tx <= width + (i >= 8 ? 4 : 0) && ty <= height + (i >= 9 ? 4 : 0)) return i;
    }
    return -1;
}

int stage_art_identify(const PsxGpu& gpu, int slot) {
    const ArtSlot& s = kArtSlots[slot];
    const uint32_t hash = hash_vram(gpu, s.x, s.y, s.words, s.rows);
    for (int i = 0; i < (int)kStageArtCount; ++i) {
        const ArtEntry& e = kArtEntries[i];
        if (e.slot != (uint32_t)slot) continue;
        if (e.kind == 5u) {
            if (hash_vram(gpu, s.x, s.y, kTextSize[e.index][0], kTextSize[e.index][1]) == e.hash) return i;
        } else if (e.hash == hash) {
            return i;
        }
    }
    return -1;
}

// Square pixels on the 960x720 picture of a 640x240 screen: 1.5 across, 3 down per texel;
// the text textures use 2 and 4, to stay sharp when filtered.
StageArtInfo stage_art_info(int entry) {
    const ArtEntry& e = kArtEntries[entry];
    const ArtSlot& s = kArtSlots[e.slot];
    const uint32_t w = s.words * (16u / s.bpp), h = s.rows;
    if (e.kind == 0u) return { 1024u, 256u, w * 3u / 2u, h * 3u };
    if (e.kind == 1u) return { 1024u, 64u, w * 2u, h * 4u };
    if (e.kind == 2u) return { 1024u, 128u, w * 3u, h * 6u };
    if (e.kind == 4u) return { 256u, 256u, 192u, 144u }; // one texel per screen pixel
    if (e.kind == 5u) { // the longest text is 1056 texels wide
        const uint32_t cw = kTextSize[e.index][0] * 4u * 3u;
        return { cw > 1024u ? 2048u : 1024u, 1024u, cw, kTextSize[e.index][1] * 3u };
    }
    return { 256u, 256u, w * 3u, h * 6u };
}
bool stage_art_is_scroll(int entry) { return kArtEntries[entry].kind == 0u; }
int stage_art_intro_text(int entry) { return kArtEntries[entry].kind == 5u ? (int)kArtEntries[entry].index : 0; }
int stage_art_photo(int entry) { return kArtEntries[entry].kind == 4u ? (int)kArtEntries[entry].index + 1 : 0; }

void synthesize_stage_art(const PsxGpu& gpu, int entry, uint32_t* out_argb) {
    const ArtEntry& e = kArtEntries[entry];
    const ArtSlot& s = kArtSlots[e.slot];
    const StageArtInfo info = stage_art_info(entry);
    const int w = (int)(s.words * (16u / s.bpp)), h = (int)s.rows;
    std::memset(out_argb, 0, (size_t)info.tex_w * info.tex_h * sizeof(uint32_t));
    const uint16_t* clut = &gpu.vram[s.clut_y * PsxGpu::VRAM_W + s.clut_x];
    auto texel = [&](int x, int y) -> uint16_t {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
        const uint16_t* row = &gpu.vram[(s.y + (uint32_t)y) * PsxGpu::VRAM_W + s.x];
        if (s.bpp == 8u) return clut[(row[x >> 1] >> ((x & 1) * 8)) & 255u];
        return clut[(row[x >> 2] >> ((x & 3) * 4)) & 15u];
    };
    auto channel = [](uint16_t t, int ch) { return (float)(((t >> (5 * ch)) & 31u) * 255u / 31u); };
    const float kx = (float)info.content_w / (float)w, ky = (float)info.content_h / (float)h;
    if (e.kind == 0u) { // the paper itself: smooth enlargement with a little fibre
        auto weight = [](float t) {
            t = std::fabs(t);
            if (t < 1.0f) return 1.5f * t * t * t - 2.5f * t * t + 1.0f;
            if (t < 2.0f) return -0.5f * t * t * t + 2.5f * t * t - 4.0f * t + 2.0f;
            return 0.0f;
        };
        for (int py = 0; py < (int)info.content_h; ++py) {
            const float sy = (py + 0.5f) / ky - 0.5f;
            const int y0 = (int)std::floor(sy);
            for (int px = 0; px < (int)info.content_w; ++px) {
                const float sx = (px + 0.5f) / kx - 0.5f;
                const int x0 = (int)std::floor(sx);
                float cover = 0.0f, rgb[3] = {}, solid = 0.0f;
                for (int dy = -1; dy <= 2; ++dy) {
                    for (int dx = -1; dx <= 2; ++dx) {
                        const uint16_t t = texel(x0 + dx, y0 + dy);
                        const float wt = weight(sx - (x0 + dx)) * weight(sy - (y0 + dy));
                        if (t == 0u) continue;
                        cover += wt;
                        solid += wt;
                        for (int ch = 0; ch < 3; ++ch) rgb[ch] += wt * channel(t, ch);
                    }
                }
                const float a = std::clamp((cover - 0.5f) * 1.6f + 0.5f, 0.0f, 1.0f);
                if (a <= 0.0f || solid <= 0.05f) continue;
                uint32_t n = (uint32_t)px * 374761393u + (uint32_t)py * 668265263u;
                n = (n ^ (n >> 13)) * 1274126177u;
                const float grain = (float)((n >> 24) & 255u) / 255.0f * 7.0f - 3.5f;
                uint32_t c[3];
                for (int ch = 0; ch < 3; ++ch) c[ch] = (uint32_t)std::clamp(rgb[ch] / solid + grain, 0.0f, 255.0f);
                out_argb[py * (int)info.tex_w + px] =
                    ((uint32_t)(a * 255.0f) << 24) | (c[0] << 16) | (c[1] << 8) | c[2];
            }
        }
        return;
    }

    if (e.kind >= 2u) { // rank titles: the game's own lettering, its contours redrawn smooth
        // Two layers: the whole shape in its dark side colour, then the bright face over it.
        std::vector<float> shape((size_t)w * h, 0.0f), face((size_t)w * h, 0.0f);
        float dark[3] = {}, dark_n = 0.0f;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint16_t t = texel(x, y);
                if (t == 0u) continue;
                shape[y * w + x] = 1.0f;
                if (std::max({ channel(t, 0), channel(t, 1), channel(t, 2) }) > 120.0f) {
                    face[y * w + x] = 1.0f;
                } else {
                    for (int ch = 0; ch < 3; ++ch) dark[ch] += channel(t, ch);
                    dark_n += 1.0f;
                }
            }
        }
        const float n = std::max(1.0f, dark_n);
        constexpr float kSpread = 0.45f, kLevel = 0.45f, kEdge = 0.09f;
        // The scales are whole numbers, so the weights repeat every kx by ky texels.
        const int kxi = (int)kx, kyi = (int)ky;
        float wx[8][4] = {}, wy[8][4] = {};
        for (int ph = 0; ph < kxi; ++ph) {
            const float sx = (ph + 0.5f) / kx - 0.5f, f = sx - std::floor(sx);
            for (int d = 0; d < 4; ++d) wx[ph][d] = std::exp(-(f - (d - 1)) * (f - (d - 1)) / (2.0f * kSpread * kSpread));
        }
        for (int ph = 0; ph < kyi; ++ph) {
            const float sy = (ph + 0.5f) / ky - 0.5f, f = sy - std::floor(sy);
            for (int d = 0; d < 4; ++d) wy[ph][d] = std::exp(-(f - (d - 1)) * (f - (d - 1)) / (2.0f * kSpread * kSpread));
        }
        for (int py = 0; py < (int)info.content_h; ++py) {
            const float sy = (py + 0.5f) / ky - 0.5f;
            for (int px = 0; px < (int)info.content_w; ++px) {
                const float sx = (px + 0.5f) / kx - 0.5f;
                const int ix = (int)std::floor(sx), iy = (int)std::floor(sy);
                float whole = 0.0f, lit = 0.0f, total = 0.0f, rgb[3] = {}, tinted = 0.0f;
                for (int dy = -1; dy <= 2; ++dy) {
                    for (int dx = -1; dx <= 2; ++dx) {
                        const int x = ix + dx, y = iy + dy;
                        const float wt = wx[px % kxi][dx + 1] * wy[py % kyi][dy + 1];
                        total += wt;
                        if (x < 0 || y < 0 || x >= w || y >= h) continue;
                        whole += wt * shape[y * w + x];
                        if (face[y * w + x] == 0.0f) continue;
                        lit += wt;
                        tinted += wt;
                        const uint16_t t = texel(x, y);
                        for (int ch = 0; ch < 3; ++ch) rgb[ch] += wt * channel(t, ch);
                    }
                }
                auto edge = [&](float cover) {
                    const float a = std::clamp((cover / total - (kLevel - kEdge)) / (2.0f * kEdge), 0.0f, 1.0f);
                    return a * a * (3.0f - 2.0f * a);
                };
                const float a_shape = edge(whole), a_face = tinted > 0.0f ? edge(lit) : 0.0f;
                const float a = std::max(a_shape, a_face);
                if (a <= 0.0f) continue;
                uint32_t c[3];
                for (int ch = 0; ch < 3; ++ch) {
                    const float below = dark[ch] / n, above = tinted > 0.0f ? rgb[ch] / tinted : below;
                    c[ch] = (uint32_t)(below + (above - below) * std::min(1.0f, a_face / a));
                }
                out_argb[py * (int)info.tex_w + px] = ((uint32_t)(a * 255.0f) << 24) | (c[0] << 16) | (c[1] << 8) | c[2];
            }
        }
        return;
    }

    // Text: colour and place come from the original lettering.
    int x0 = w, x1 = 0, y0 = h, y1 = 0;
    uint32_t count[256] = {};
    uint16_t colours[256] = {};
    int used = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint16_t t = texel(x, y);
            if (t == 0u) continue;
            x0 = std::min(x0, x); x1 = std::max(x1, x + 1);
            y0 = std::min(y0, y); y1 = std::max(y1, y + 1);
            int k = 0;
            while (k < used && colours[k] != t) ++k;
            if (k == used && used < 256) colours[used++] = t;
            if (k < 256) ++count[k];
        }
    }
    if (x1 <= x0) return;
    uint32_t main_colour = 0xFF302008u, best = 0;
    for (int k = 0; k < used; ++k) {
        const uint32_t r = (uint32_t)channel(colours[k], 0), g = (uint32_t)channel(colours[k], 1), b = (uint32_t)channel(colours[k], 2);
        if (count[k] > best) {
            best = count[k];
            main_colour = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    Canvas c{ out_argb, (int32_t)info.tex_w, (int32_t)info.tex_h };
    const float left = x0 * kx, right = x1 * kx;
    const hd_ui_atlas::Glyph* glyphs; uint32_t n; const uint8_t* blob;
    int32_t asc, desc;
    get_font_info(FONT_SERIF, glyphs, n, blob, asc, desc);
    const char* text = hd_strings::kStageNames[e.index];
    float advance = 0.0f;
    for (const char* p = text; *p; ++p) advance += (float)glyphs[(uint8_t)*p - 0x20u].adv;
    // capitals take the picture's height, less the room the descenders need
    const float cap = (float)(y1 - y0) * ky * 0.78f;
    const float scale_y = cap / (float)-glyphs['A' - 0x20].by;
    const float scale_x = std::min(scale_y * 1.1f, (right - left) / std::max(1.0f, advance));
    draw_text_pass(c, FONT_SERIF, text, left, y0 * ky + cap, scale_x, scale_y, main_colour, 1.0f, 0,
                   (int32_t)info.tex_w, 0);
}

#endif

} // namespace psx_hd_ui

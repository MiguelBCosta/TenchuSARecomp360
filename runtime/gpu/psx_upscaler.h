#pragma once

// Edge-adaptive Scale3x (EPX3) and sharp-bilinear upscaler for PS1 display frames.
// Header-only, integer/SWAR, zero-float, endian-safe for PC (LE) and Xbox 360 (BE).

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace psx_upscaler {

static inline bool px_similar(uint32_t a, uint32_t b) {
    if (a == b) return true;
    const int32_t dr = static_cast<int32_t>((a >> 16) & 0xFFu) - static_cast<int32_t>((b >> 16) & 0xFFu);
    const int32_t dg = static_cast<int32_t>((a >> 8) & 0xFFu) - static_cast<int32_t>((b >> 8) & 0xFFu);
    const int32_t db = static_cast<int32_t>(a & 0xFFu) - static_cast<int32_t>(b & 0xFFu);
    const int32_t dist = (dr < 0 ? -dr : dr) + (dg < 0 ? -dg : dg) + (db < 0 ? -db : db);
    return dist < 48;
}

static inline uint32_t blend50(uint32_t a, uint32_t b) {
    return 0xFF000000u | ((a & b & 0x00FFFFFFu) + (((a ^ b) & 0x00FEFEFEu) >> 1));
}

static inline uint32_t blend75_25(uint32_t a, uint32_t b) {
    return blend50(a, blend50(a, b));
}

template <bool BswapOut>
static inline uint32_t pack_out(uint32_t px) {
    const uint32_t v = 0xFF000000u | (px & 0x00FFFFFFu);
    if constexpr (BswapOut) {
#if defined(__GNUC__) || defined(__clang__)
        return __builtin_bswap32(v);
#else
        return ((v & 0x000000FFu) << 24) |
               ((v & 0x0000FF00u) << 8)  |
               ((v & 0x00FF0000u) >> 8)  |
               ((v & 0xFF000000u) >> 24);
#endif
    } else {
        return v;
    }
}

template <bool BswapOut>
inline void upscale_scale3x(const uint32_t* src, uint32_t src_w, uint32_t src_h,
                            uint32_t* dst, uint32_t dst_stride,
                            uint32_t off_x, uint32_t off_y) {
    for (uint32_t y = 0; y < src_h; ++y) {
        const uint32_t yu = (y > 0) ? (y - 1u) : 0u;
        const uint32_t yd = (y + 1u < src_h) ? (y + 1u) : (src_h - 1u);
        const uint32_t* ru = src + yu * src_w;
        const uint32_t* rc = src + y * src_w;
        const uint32_t* rd = src + yd * src_w;

        uint32_t* out0 = dst + (off_y + y * 3u + 0u) * dst_stride + off_x;
        uint32_t* out1 = out0 + dst_stride;
        uint32_t* out2 = out1 + dst_stride;

        for (uint32_t x = 0; x < src_w; ++x) {
            const uint32_t xl = (x > 0) ? (x - 1u) : 0u;
            const uint32_t xr = (x + 1u < src_w) ? (x + 1u) : (src_w - 1u);

            const uint32_t B = ru[x];
            const uint32_t D = rc[xl];
            const uint32_t E = rc[x];
            const uint32_t F = rc[xr];
            const uint32_t H = rd[x];

            const uint32_t dx = x * 3u;
            if (px_similar(B, H) || px_similar(D, F)) {
                const uint32_t pe = pack_out<BswapOut>(E);
                out0[dx + 0u] = pe;
                out0[dx + 1u] = pe;
                out0[dx + 2u] = pe;
                out1[dx + 0u] = pe;
                out1[dx + 1u] = pe;
                out1[dx + 2u] = pe;
                out2[dx + 0u] = pe;
                out2[dx + 1u] = pe;
                out2[dx + 2u] = pe;
                continue;
            }

            const uint32_t A = ru[xl];
            const uint32_t C = ru[xr];
            const uint32_t G = rd[xl];
            const uint32_t I = rd[xr];

            const bool db = px_similar(D, B);
            const bool bf = px_similar(B, F);
            const bool dh = px_similar(D, H);
            const bool hf = px_similar(H, F);

            const uint32_t e0 = db ? blend50(D, B) : E;
            const uint32_t e2 = bf ? blend50(B, F) : E;
            const uint32_t e6 = dh ? blend50(D, H) : E;
            const uint32_t e8 = hf ? blend50(H, F) : E;

            const uint32_t e1 = ((db && !px_similar(E, C)) || (bf && !px_similar(E, A))) ? blend50(B, E) : E;
            const uint32_t e3 = ((db && !px_similar(E, G)) || (dh && !px_similar(E, A))) ? blend50(D, E) : E;
            const uint32_t e5 = ((bf && !px_similar(E, I)) || (hf && !px_similar(E, C))) ? blend50(F, E) : E;
            const uint32_t e7 = ((dh && !px_similar(E, I)) || (hf && !px_similar(E, G))) ? blend50(H, E) : E;
            const uint32_t e4 = E;

            out0[dx + 0u] = pack_out<BswapOut>(e0);
            out0[dx + 1u] = pack_out<BswapOut>(e1);
            out0[dx + 2u] = pack_out<BswapOut>(e2);
            out1[dx + 0u] = pack_out<BswapOut>(e3);
            out1[dx + 1u] = pack_out<BswapOut>(e4);
            out1[dx + 2u] = pack_out<BswapOut>(e5);
            out2[dx + 0u] = pack_out<BswapOut>(e6);
            out2[dx + 1u] = pack_out<BswapOut>(e7);
            out2[dx + 2u] = pack_out<BswapOut>(e8);
        }
    }
}

template <bool BswapOut>
inline void upscale_sharp_bilinear(const uint32_t* src, uint32_t src_w, uint32_t src_h,
                                   uint32_t* dst, uint32_t dst_stride,
                                   uint32_t off_x, uint32_t off_y,
                                   uint32_t dst_w, uint32_t dst_h,
                                   uint32_t* sx_lut, uint32_t& lut_src_w, uint32_t& lut_dst_w) {
    if (lut_src_w != src_w || lut_dst_w != dst_w) {
        for (uint32_t dx = 0; dx < dst_w; ++dx) {
            sx_lut[dx] = (dx * src_w) / dst_w;
        }
        lut_src_w = src_w;
        lut_dst_w = dst_w;
    }

    const bool smooth = (src_w >= 64u && src_h >= 64u);
    uint32_t prev_sy = 0xFFFFFFFFu;
    uint32_t* prev_dst = nullptr;

    for (uint32_t dy = 0; dy < dst_h; ++dy) {
        const uint32_t sy = (dy * src_h) / dst_h;
        uint32_t* out = dst + (off_y + dy) * dst_stride + off_x;

        if (!smooth) {
            if (sy == prev_sy && prev_dst) {
                std::memcpy(out, prev_dst, dst_w * sizeof(uint32_t));
            } else {
                const uint32_t* row = src + sy * src_w;
                for (uint32_t dx = 0; dx < dst_w; ++dx) {
                    out[dx] = pack_out<BswapOut>(row[sx_lut[dx]]);
                }
                prev_sy = sy;
                prev_dst = out;
            }
            continue;
        }

        const uint32_t sy_prev = (dy > 0) ? (((dy - 1u) * src_h) / dst_h) : sy;
        const uint32_t sy_next = (dy + 1u < dst_h) ? (((dy + 1u) * src_h) / dst_h) : sy;
        const bool v_blend_prev = (sy != sy_prev);
        const bool v_blend_next = (sy != sy_next);
        const uint32_t v_neighbor = v_blend_prev ? sy_prev : (v_blend_next ? sy_next : sy);
        const bool do_v = v_blend_prev || v_blend_next;

        const uint32_t* row_c = src + sy * src_w;
        const uint32_t* row_v = src + v_neighbor * src_w;

        for (uint32_t dx = 0; dx < dst_w; ++dx) {
            const uint32_t sx = sx_lut[dx];
            uint32_t px = row_c[sx];

            const bool h_blend_prev = (dx > 0) && (sx != sx_lut[dx - 1u]);
            const bool h_blend_next = (dx + 1u < dst_w) && (sx != sx_lut[dx + 1u]);
            if (h_blend_prev) {
                px = blend75_25(px, row_c[sx_lut[dx - 1u]]);
            } else if (h_blend_next) {
                px = blend75_25(px, row_c[sx_lut[dx + 1u]]);
            }

            if (do_v) {
                px = blend75_25(px, row_v[sx]);
            }

            out[dx] = pack_out<BswapOut>(px);
        }
    }
}

template <bool BswapOut>
inline void upscale_psx_to_fb(const uint32_t* src, uint32_t src_w, uint32_t src_h,
                              uint32_t* dst, uint32_t disp_w, uint32_t disp_h,
                              uint32_t* sx_lut, uint32_t& lut_src_w, uint32_t& lut_dst_w) {
    if (!src || !dst || src_w == 0 || src_h == 0 || disp_w == 0 || disp_h == 0) return;

    uint32_t dst_w = (disp_h * 4u) / 3u;
    uint32_t dst_h = disp_h;
    if (dst_w > disp_w) {
        dst_w = disp_w;
        dst_h = (disp_w * 3u) / 4u;
    }
    const uint32_t off_x = (disp_w - dst_w) / 2u;
    const uint32_t off_y = (disp_h - dst_h) / 2u;

    if (dst_w == src_w * 3u && dst_h == src_h * 3u && src_w >= 64u && src_h >= 64u) {
        upscale_scale3x<BswapOut>(src, src_w, src_h, dst, disp_w, off_x, off_y);
    } else {
        upscale_sharp_bilinear<BswapOut>(src, src_w, src_h, dst, disp_w, off_x, off_y,
                                         dst_w, dst_h, sx_lut, lut_src_w, lut_dst_w);
    }
}

} // namespace psx_upscaler

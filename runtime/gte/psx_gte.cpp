#include "gte/psx_gte.h"
#include "cpu/psx_context.h"

#include <algorithm>
#include <cstring>

// Unsigned reciprocal table for PS1 GTE UNR division (257 entries)
static uint32_t gte_unr_divide(uint32_t n, uint32_t d) {
    if (n >= d * 2u) return 0x1FFFFu;
    int shift = 0;
    uint32_t dt = d;
    while (shift < 16 && (dt & 0x8000u) == 0) {
        dt <<= 1;
        shift++;
    }
    uint32_t num = n << shift;
    uint32_t den = d << shift;
    uint64_t q = ((uint64_t)num << 16) / (den ? den : 1u);
    if (q > 0x1FFFFu) q = 0x1FFFFu;
    return (uint32_t)q;
}

static inline int32_t s16(uint32_t v) { return (int32_t)(int16_t)(v & 0xFFFFu); }
static inline int32_t s16_hi(uint32_t v) { return (int32_t)(int16_t)(v >> 16); }

void PsxGte::reset() {
    std::memset(dr, 0, sizeof(dr));
    std::memset(cr, 0, sizeof(cr));
    pgxp_sxy[0] = PgxpVert{};
    pgxp_sxy[1] = PgxpVert{};
    pgxp_sxy[2] = PgxpVert{};
}

static inline uint32_t count_leading_zero_or_one(uint32_t val) {
    uint32_t x = (val & 0x80000000u) ? ~val : val;
    if (x == 0) return 32;
    uint32_t n = 0;
    for (int i = 31; i >= 0; --i) {
        if (x & (1u << i)) break;
        n++;
    }
    return n;
}

uint32_t PsxGte::read_data(uint32_t reg) const {
    reg &= 31u;
    switch (reg) {
        case 15: return dr[14]; // SXYP mirrors SXY2
        case 28:
        case 29: {
            int32_t r = std::clamp((int32_t)dr[9] >> 7, 0, 0x1F);
            int32_t g = std::clamp((int32_t)dr[10] >> 7, 0, 0x1F);
            int32_t b = std::clamp((int32_t)dr[11] >> 7, 0, 0x1F);
            return (uint32_t)(r | (g << 5) | (b << 10));
        }
        case 31: return count_leading_zero_or_one(dr[30]);
        default: return dr[reg];
    }
}

uint32_t PsxGte::read_ctrl(uint32_t reg) const {
    reg &= 31u;
    if (reg == 31) {
        uint32_t f = cr[31] & 0x7FFFF000u;
        if (f & 0x7F87E000u) f |= 0x80000000u;
        return f;
    }
    return cr[reg];
}

void PsxGte::write_data(uint32_t reg, uint32_t val) {
    reg &= 31u;
    switch (reg) {
        case 1: case 3: case 5: case 8: case 9: case 10: case 11:
            dr[reg] = (uint32_t)(int32_t)(int16_t)(val & 0xFFFFu);
            break;
        case 7: case 16: case 17: case 18: case 19:
            dr[reg] = val & 0xFFFFu;
            break;
        case 12:
            dr[12] = val;
            pgxp_sxy[0] = PgxpVert{};
            break;
        case 13:
            dr[13] = val;
            pgxp_sxy[1] = PgxpVert{};
            break;
        case 14:
            dr[14] = val;
            pgxp_sxy[2] = PgxpVert{};
            break;
        case 15: // SXYP push
            dr[12] = dr[13];
            dr[13] = dr[14];
            dr[14] = val;
            pgxp_sxy[0] = pgxp_sxy[1];
            pgxp_sxy[1] = pgxp_sxy[2];
            pgxp_sxy[2] = PgxpVert{};
            break;
        case 28: // IRGB
            dr[9]  = (val & 0x1Fu) << 7;
            dr[10] = ((val >> 5) & 0x1Fu) << 7;
            dr[11] = ((val >> 10) & 0x1Fu) << 7;
            dr[28] = val;
            break;
        case 30:
            dr[30] = val;
            dr[31] = count_leading_zero_or_one(val);
            break;
        default:
            dr[reg] = val;
            break;
    }
}

void PsxGte::write_ctrl(uint32_t reg, uint32_t val) {
    reg &= 31u;
    switch (reg) {
        case 4: case 12: case 20: case 27: case 29: case 30:
            cr[reg] = (uint32_t)(int32_t)(int16_t)(val & 0xFFFFu);
            break;
        case 26:
            cr[reg] = val & 0xFFFFu;
            break;
        case 31:
            cr[31] = val & 0x7FFFF000u;
            break;
        default:
            cr[reg] = val;
            break;
    }
}

int64_t PsxGte::check_mac(int idx, int64_t val) {
    if (val > 0x7FFFFFFFFFFLL)  cr[31] |= (1u << (30 - (idx - 1)));
    if (val < -0x80000000000LL) cr[31] |= (1u << (27 - (idx - 1)));
    // Keep 44-bit signed wrap
    int64_t res = (val << 20) >> 20;
    return res;
}

int32_t PsxGte::check_ir(int idx, int64_t val, bool lm) {
    int32_t lo = lm ? 0 : -0x8000;
    if (val > 0x7FFF) {
        cr[31] |= (1u << (24 - (idx - 1)));
        return 0x7FFF;
    }
    if (val < lo) {
        cr[31] |= (1u << (24 - (idx - 1)));
        return lo;
    }
    return (int32_t)val;
}

uint8_t PsxGte::check_rgb(int idx, int32_t val) {
    if (val > 255) { cr[31] |= (1u << (21 - idx)); return 255; }
    if (val < 0)   { cr[31] |= (1u << (21 - idx)); return 0; }
    return (uint8_t)val;
}

void PsxGte::push_sz(uint16_t z) {
    dr[16] = dr[17]; dr[17] = dr[18]; dr[18] = dr[19]; dr[19] = z;
}

void PsxGte::push_sx(int32_t x) {
    if (x < -1024) { x = -1024; cr[31] |= (1u << 14); }
    else if (x > 1023) { x = 1023; cr[31] |= (1u << 14); }
    dr[12] = dr[13]; dr[13] = dr[14];
    dr[14] = (dr[14] & 0xFFFF0000u) | (uint16_t)(int16_t)x;
}

void PsxGte::push_sy(int32_t y) {
    if (y < -1024) { y = -1024; cr[31] |= (1u << 13); }
    else if (y > 1023) { y = 1023; cr[31] |= (1u << 13); }
    dr[14] = (dr[14] & 0x0000FFFFu) | ((uint32_t)(uint16_t)(int16_t)y << 16);
}

void PsxGte::push_rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t code) {
    dr[20] = dr[21];
    dr[21] = dr[22];
    dr[22] = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)code << 24);
}

void PsxGte::do_rtps(int v_idx, uint32_t cmd, bool set_mac0) {
    bool sf = (cmd & (1u << 19)) != 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int shift = sf ? 12 : 0;

    int32_t vx = s16(dr[v_idx * 2 + 0]);
    int32_t vy = s16_hi(dr[v_idx * 2 + 0]);
    int32_t vz = s16(dr[v_idx * 2 + 1]);

    int32_t r11 = s16(cr[0]), r12 = s16_hi(cr[0]), r13 = s16(cr[1]);
    int32_t r21 = s16_hi(cr[1]), r22 = s16(cr[2]), r23 = s16_hi(cr[2]);
    int32_t r31 = s16(cr[3]), r32 = s16_hi(cr[3]), r33 = s16(cr[4]);
    int64_t tx = (int64_t)(int32_t)cr[5] << 12;
    int64_t ty = (int64_t)(int32_t)cr[6] << 12;
    int64_t tz = (int64_t)(int32_t)cr[7] << 12;

    int64_t m1 = check_mac(1, tx + (int64_t)r11 * vx + (int64_t)r12 * vy + (int64_t)r13 * vz);
    int64_t m2 = check_mac(2, ty + (int64_t)r21 * vx + (int64_t)r22 * vy + (int64_t)r23 * vz);
    int64_t m3 = check_mac(3, tz + (int64_t)r31 * vx + (int64_t)r32 * vy + (int64_t)r33 * vz);

    const double vx_f = sf ? ((double)m1 * (1.0 / 4096.0)) : (double)m1;
    const double vy_f = sf ? ((double)m2 * (1.0 / 4096.0)) : (double)m2;
    const double vz_f = (double)m3 * (1.0 / 4096.0);

    // Monotonic far-Z compression when extended_draw_distance is active:
    // keeps close geometry (vz_f <= 8000) 100% bit-exact, while mapping distant
    // geometry (8000, 500000) smoothly into (8000, 19000) so otz < 1188 < 1250
    // (passes all MAIN.EXE far-clip checks and stays strictly in front of skybox).
    const bool ext_z = extended_draw_distance && sf && vz_f > 8000.0 && vz_f < 500000.0;
    int64_t sm1 = m1, sm2 = m2, sm3 = m3;
    if (ext_z) {
        const double d = vz_f - 8000.0;
        const double z_mapped = 8000.0 + 11000.0 * (d / (d + 24000.0));
        const double z_scale = z_mapped / vz_f;
        sm1 = (int64_t)((double)m1 * z_scale);
        sm2 = (int64_t)((double)m2 * z_scale);
        sm3 = (int64_t)((double)m3 * z_scale);
    }

    dr[25] = (uint32_t)(sm1 >> shift);
    dr[26] = (uint32_t)(sm2 >> shift);
    dr[27] = (uint32_t)(sm3 >> shift);

    dr[9]  = (uint32_t)check_ir(1, (int32_t)dr[25], lm);
    dr[10] = (uint32_t)check_ir(2, (int32_t)dr[26], lm);
    // IR3 checks against shifted MAC3
    int64_t z_ir = sm3 >> 12;
    if (z_ir > 0x7FFF || z_ir < -0x8000) cr[31] |= (1u << 22);
    dr[11] = (uint32_t)std::clamp((int32_t)(sm3 >> shift), lm ? 0 : -0x8000, 0x7FFF);

    int64_t sz_raw = sm3 >> 12;
    uint16_t sz;
    if (sz_raw < 0) { sz = 0; cr[31] |= (1u << 18); }
    else if (sz_raw > 0xFFFF) { sz = 0xFFFF; cr[31] |= (1u << 18); }
    else sz = (uint16_t)sz_raw;
    push_sz(sz);

    uint32_t h = cr[26] & 0xFFFFu;
    uint32_t ratio = gte_unr_divide(h, sz ? sz : 1u);
    if (sz * 2u <= h) { cr[31] |= (1u << 17); ratio = 0x1FFFFu; }

    int64_t ofx = (int64_t)(int32_t)cr[24];
    int64_t ofy = (int64_t)(int32_t)cr[25];
    int32_t sx = (int32_t)((ofx + (int64_t)(int32_t)dr[9] * (int64_t)ratio) >> 16);
    int32_t sy = (int32_t)((ofy + (int64_t)(int32_t)dr[10] * (int64_t)ratio) >> 16);

    push_sx(sx);
    push_sy(sy);

    // PGXP subpixel floating-point projection (stores TRUE unscaled eye-space vz_f).
    pgxp_sxy[0] = pgxp_sxy[1];
    pgxp_sxy[1] = pgxp_sxy[2];
    pgxp_sxy[2] = PgxpVert{};
    if (pgxp && pgxp->enabled) {
        const double chk_x = ext_z ? ((double)sm1 * (1.0 / 4096.0)) : vx_f;
        const double chk_y = ext_z ? ((double)sm2 * (1.0 / 4096.0)) : vy_f;
        const bool ir_ok = (!lm || (chk_x >= 0.0 && chk_y >= 0.0)) &&
                           (chk_x > -32767.0 && chk_x < 32767.0) &&
                           (chk_y > -32767.0 && chk_y < 32767.0);
        const double z_max = extended_draw_distance ? 500000.0 : 65535.0;
        const bool z_ok  = (h > 0u) && (vz_f > (double)h * 0.5 + 0.5) && (vz_f < z_max);
        const bool xy_ok = (sx > -1024 && sx < 1023 && sy > -1024 && sy < 1023);
        if (ir_ok && z_ok && xy_ok) {
            const double f_ofx = (double)(int32_t)cr[24] * (1.0 / 65536.0);
            const double f_ofy = (double)(int32_t)cr[25] * (1.0 / 65536.0);
            const double fx = f_ofx + (vx_f * (double)h) / vz_f;
            const double fy = f_ofy + (vy_f * (double)h) / vz_f;
            pgxp_sxy[2] = { (float)fx, (float)fy, (float)vz_f, dr[14] };
            pgxp->stat_rtps_valid++;
        }
    }

    if (set_mac0) {
        int64_t dqa = (int64_t)(int16_t)(cr[27] & 0xFFFFu);
        int64_t dqb = (int64_t)(int32_t)cr[28];
        if (extended_draw_distance && sf && dqa < 0 && dqb > 0x01000000LL && h > 0u && vz_f > 0.0) {
            const double h_dqa = (double)h * 65536.0 * (double)(-dqa);
            const double z_near_ext = (h_dqa / (double)dqb) * 1.35;
            const double z_far_ext  = (h_dqa / (double)(dqb - 0x01000000LL)) * 1.75;
            uint32_t ir0 = 0u;
            if (vz_f <= z_near_ext) {
                ir0 = 0u;
                cr[31] |= (1u << 12);
            } else if (vz_f >= z_far_ext) {
                ir0 = 0x1000u;
                cr[31] |= (1u << 12);
            } else {
                ir0 = (uint32_t)(4096.0 * (vz_f - z_near_ext) / (z_far_ext - z_near_ext));
            }
            dr[24] = ir0 << 12;
            dr[8] = ir0;
        } else {
            int64_t p = dqb + (int64_t)ratio * dqa;
            dr[24] = (uint32_t)p;
            int64_t ir0 = p >> 12;
            if (ir0 < 0) { ir0 = 0; cr[31] |= (1u << 12); }
            else if (ir0 > 0x1000) { ir0 = 0x1000; cr[31] |= (1u << 12); }
            dr[8] = (uint32_t)ir0;
        }
    }
}

void PsxGte::do_nclip() {
    int64_t sx0 = s16(dr[12]), sy0 = s16_hi(dr[12]);
    int64_t sx1 = s16(dr[13]), sy1 = s16_hi(dr[13]);
    int64_t sx2 = s16(dr[14]), sy2 = s16_hi(dr[14]);
    int64_t res = sx0 * (sy1 - sy2) + sx1 * (sy2 - sy0) + sx2 * (sy0 - sy1);
    if (res > 0x7FFFFFFFLL) cr[31] |= (1u << 16);
    if (res < -0x80000000LL) cr[31] |= (1u << 15);
    dr[24] = (uint32_t)res;
}

void PsxGte::do_avsz3() {
    int64_t zsf3 = (int64_t)(int16_t)(cr[29] & 0xFFFFu);
    int64_t res = zsf3 * ((int64_t)dr[17] + (int64_t)dr[18] + (int64_t)dr[19]);
    dr[24] = (uint32_t)res;
    int64_t otz = res >> 12;
    if (otz < 0) { otz = 0; cr[31] |= (1u << 18); }
    else if (otz > 0xFFFF) { otz = 0xFFFF; cr[31] |= (1u << 18); }
    dr[7] = (uint32_t)otz;
}

void PsxGte::do_avsz4() {
    int64_t zsf4 = (int64_t)(int16_t)(cr[30] & 0xFFFFu);
    int64_t res = zsf4 * ((int64_t)dr[16] + (int64_t)dr[17] + (int64_t)dr[18] + (int64_t)dr[19]);
    dr[24] = (uint32_t)res;
    int64_t otz = res >> 12;
    if (otz < 0) { otz = 0; cr[31] |= (1u << 18); }
    else if (otz > 0xFFFF) { otz = 0xFFFF; cr[31] |= (1u << 18); }
    dr[7] = (uint32_t)otz;
}

void PsxGte::do_op(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int32_t d1 = s16(cr[0]), d2 = s16(cr[2]), d3 = s16(cr[4]);
    int32_t ir1 = (int32_t)dr[9], ir2 = (int32_t)dr[10], ir3 = (int32_t)dr[11];
    int64_t m1 = ((int64_t)ir3 * d2 - (int64_t)ir2 * d3) >> shift;
    int64_t m2 = ((int64_t)ir1 * d3 - (int64_t)ir3 * d1) >> shift;
    int64_t m3 = ((int64_t)ir2 * d1 - (int64_t)ir1 * d2) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
}

void PsxGte::do_sqr(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int64_t i1 = (int32_t)dr[9], i2 = (int32_t)dr[10], i3 = (int32_t)dr[11];
    dr[25] = (uint32_t)((i1 * i1) >> shift);
    dr[26] = (uint32_t)((i2 * i2) >> shift);
    dr[27] = (uint32_t)((i3 * i3) >> shift);
    dr[9]  = (uint32_t)check_ir(1, (int32_t)dr[25], lm);
    dr[10] = (uint32_t)check_ir(2, (int32_t)dr[26], lm);
    dr[11] = (uint32_t)check_ir(3, (int32_t)dr[27], lm);
}

void PsxGte::do_mvmva(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    uint32_t mx = (cmd >> 17) & 3u;
    uint32_t v  = (cmd >> 15) & 3u;
    uint32_t cv = (cmd >> 13) & 3u;

    int32_t m[3][3] = {};
    if (mx < 3) {
        uint32_t b = mx * 8u;
        m[0][0] = s16(cr[b + 0]); m[0][1] = s16_hi(cr[b + 0]); m[0][2] = s16(cr[b + 1]);
        m[1][0] = s16_hi(cr[b + 1]); m[1][1] = s16(cr[b + 2]); m[1][2] = s16_hi(cr[b + 2]);
        m[2][0] = s16(cr[b + 3]); m[2][1] = s16_hi(cr[b + 3]); m[2][2] = s16(cr[b + 4]);
    }
    int32_t vx, vy, vz;
    if (v < 3) {
        vx = s16(dr[v * 2 + 0]); vy = s16_hi(dr[v * 2 + 0]); vz = s16(dr[v * 2 + 1]);
    } else {
        vx = (int32_t)dr[9]; vy = (int32_t)dr[10]; vz = (int32_t)dr[11];
    }
    int64_t tx = 0, ty = 0, tz = 0;
    if (cv == 0) { tx = (int64_t)(int32_t)cr[5] << 12; ty = (int64_t)(int32_t)cr[6] << 12; tz = (int64_t)(int32_t)cr[7] << 12; }
    else if (cv == 1) { tx = (int64_t)(int32_t)cr[13] << 12; ty = (int64_t)(int32_t)cr[14] << 12; tz = (int64_t)(int32_t)cr[15] << 12; }
    else if (cv == 2) { tx = (int64_t)(int32_t)cr[21] << 12; ty = (int64_t)(int32_t)cr[22] << 12; tz = (int64_t)(int32_t)cr[23] << 12; }

    int64_t m1 = check_mac(1, tx + (int64_t)m[0][0] * vx + (int64_t)m[0][1] * vy + (int64_t)m[0][2] * vz) >> shift;
    int64_t m2 = check_mac(2, ty + (int64_t)m[1][0] * vx + (int64_t)m[1][1] * vy + (int64_t)m[1][2] * vz) >> shift;
    int64_t m3 = check_mac(3, tz + (int64_t)m[2][0] * vx + (int64_t)m[2][1] * vy + (int64_t)m[2][2] * vz) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
}

void PsxGte::do_dpcs(uint32_t cmd, bool use_fifo) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    uint32_t src = use_fifo ? dr[20] : dr[6];
    int64_t r = (int64_t)(src & 0xFFu) << 16;
    int64_t g = (int64_t)((src >> 8) & 0xFFu) << 16;
    int64_t b = (int64_t)((src >> 16) & 0xFFu) << 16;
    int64_t fcr = (int64_t)(int32_t)cr[21] << 12;
    int64_t fcg = (int64_t)(int32_t)cr[22] << 12;
    int64_t fcb = (int64_t)(int32_t)cr[23] << 12;
    int64_t ir0 = (fog_intensity <= 0.0f) ? 0LL
                : (fog_intensity >= 1.0f) ? (int64_t)(int32_t)dr[8]
                : (int64_t)((float)(int32_t)dr[8] * fog_intensity);
    int32_t ir1 = check_ir(1, (fcr - r) >> shift, false);
    int32_t ir2 = check_ir(2, (fcg - g) >> shift, false);
    int32_t ir3 = check_ir(3, (fcb - b) >> shift, false);
    int64_t m1 = (r + ir0 * ir1) >> shift;
    int64_t m2 = (g + ir0 * ir2) >> shift;
    int64_t m3 = (b + ir0 * ir3) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
    push_rgb(check_rgb(0, (int32_t)(m1 >> 4)), check_rgb(1, (int32_t)(m2 >> 4)), check_rgb(2, (int32_t)(m3 >> 4)), (uint8_t)(dr[6] >> 24));
}

void PsxGte::do_intpl(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int64_t ir0 = (int32_t)dr[8];
    int64_t r = (int64_t)(int32_t)dr[9] << 12;
    int64_t g = (int64_t)(int32_t)dr[10] << 12;
    int64_t b = (int64_t)(int32_t)dr[11] << 12;
    int64_t fcr = (int64_t)(int32_t)cr[21] << 12;
    int64_t fcg = (int64_t)(int32_t)cr[22] << 12;
    int64_t fcb = (int64_t)(int32_t)cr[23] << 12;
    int64_t m1 = (r + ir0 * check_ir(1, (fcr - r) >> shift, false)) >> shift;
    int64_t m2 = (g + ir0 * check_ir(2, (fcg - g) >> shift, false)) >> shift;
    int64_t m3 = (b + ir0 * check_ir(3, (fcb - b) >> shift, false)) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
    push_rgb(check_rgb(0, (int32_t)(m1 >> 4)), check_rgb(1, (int32_t)(m2 >> 4)), check_rgb(2, (int32_t)(m3 >> 4)), (uint8_t)(dr[6] >> 24));
}

void PsxGte::do_nc(int v_idx, uint32_t cmd, bool do_dp, bool do_mod) {
    uint32_t m_cmd = (cmd & (1u << 19)) | (1u << 10) | (1u << 17) | ((uint32_t)v_idx << 15) | (3u << 13);
    do_mvmva(m_cmd);
    uint32_t l_cmd = (cmd & (1u << 19)) | (1u << 10) | (2u << 17) | (3u << 15) | (1u << 13);
    do_mvmva(l_cmd);
    if (do_mod) {
        if (do_dp) do_dcpl(cmd);
        else do_cc(cmd);
    } else {
        push_rgb(check_rgb(0, (int32_t)(dr[25] >> 4)),
                 check_rgb(1, (int32_t)(dr[26] >> 4)),
                 check_rgb(2, (int32_t)(dr[27] >> 4)),
                 (uint8_t)(dr[6] >> 24));
    }
}

void PsxGte::do_dcpl(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int64_t r = ((int64_t)(dr[6] & 0xFFu) << 4) * (int32_t)dr[9];
    int64_t g = ((int64_t)((dr[6] >> 8) & 0xFFu) << 4) * (int32_t)dr[10];
    int64_t b = ((int64_t)((dr[6] >> 16) & 0xFFu) << 4) * (int32_t)dr[11];
    int64_t fcr = (int64_t)(int32_t)cr[21] << 12;
    int64_t fcg = (int64_t)(int32_t)cr[22] << 12;
    int64_t fcb = (int64_t)(int32_t)cr[23] << 12;
    int64_t ir0 = (fog_intensity <= 0.0f) ? 0LL
                : (fog_intensity >= 1.0f) ? (int64_t)(int32_t)dr[8]
                : (int64_t)((float)(int32_t)dr[8] * fog_intensity);
    int64_t m1 = (r + ir0 * check_ir(1, (fcr - r) >> shift, false)) >> shift;
    int64_t m2 = (g + ir0 * check_ir(2, (fcg - g) >> shift, false)) >> shift;
    int64_t m3 = (b + ir0 * check_ir(3, (fcb - b) >> shift, false)) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
    push_rgb(check_rgb(0, (int32_t)(m1 >> 4)), check_rgb(1, (int32_t)(m2 >> 4)), check_rgb(2, (int32_t)(m3 >> 4)), (uint8_t)(dr[6] >> 24));
}

void PsxGte::do_cc(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int64_t m1 = (((int64_t)(dr[6] & 0xFFu) << 4) * (int32_t)dr[9]) >> shift;
    int64_t m2 = (((int64_t)((dr[6] >> 8) & 0xFFu) << 4) * (int32_t)dr[10]) >> shift;
    int64_t m3 = (((int64_t)((dr[6] >> 16) & 0xFFu) << 4) * (int32_t)dr[11]) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
    push_rgb(check_rgb(0, (int32_t)(m1 >> 4)), check_rgb(1, (int32_t)(m2 >> 4)), check_rgb(2, (int32_t)(m3 >> 4)), (uint8_t)(dr[6] >> 24));
}

void PsxGte::do_cdp(uint32_t cmd) {
    uint32_t l_cmd = (cmd & (1u << 19)) | (1u << 10) | (2u << 17) | (3u << 15) | (1u << 13);
    do_mvmva(l_cmd);
    do_dcpl(cmd);
}

void PsxGte::do_gpf(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int64_t ir0 = (int32_t)dr[8];
    int64_t m1 = (ir0 * (int32_t)dr[9]) >> shift;
    int64_t m2 = (ir0 * (int32_t)dr[10]) >> shift;
    int64_t m3 = (ir0 * (int32_t)dr[11]) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
    push_rgb(check_rgb(0, (int32_t)(m1 >> 4)), check_rgb(1, (int32_t)(m2 >> 4)), check_rgb(2, (int32_t)(m3 >> 4)), (uint8_t)(dr[6] >> 24));
}

void PsxGte::do_gpl(uint32_t cmd) {
    int shift = (cmd & (1u << 19)) ? 12 : 0;
    bool lm = (cmd & (1u << 10)) != 0;
    int64_t ir0 = (int32_t)dr[8];
    int64_t m1 = (((int64_t)(int32_t)dr[25] << shift) + ir0 * (int32_t)dr[9]) >> shift;
    int64_t m2 = (((int64_t)(int32_t)dr[26] << shift) + ir0 * (int32_t)dr[10]) >> shift;
    int64_t m3 = (((int64_t)(int32_t)dr[27] << shift) + ir0 * (int32_t)dr[11]) >> shift;
    dr[25] = (uint32_t)m1; dr[26] = (uint32_t)m2; dr[27] = (uint32_t)m3;
    dr[9]  = (uint32_t)check_ir(1, m1, lm);
    dr[10] = (uint32_t)check_ir(2, m2, lm);
    dr[11] = (uint32_t)check_ir(3, m3, lm);
    push_rgb(check_rgb(0, (int32_t)(m1 >> 4)), check_rgb(1, (int32_t)(m2 >> 4)), check_rgb(2, (int32_t)(m3 >> 4)), (uint8_t)(dr[6] >> 24));
}

void PsxGte::exec(uint32_t insn) {
    cr[31] = 0; // Reset FLAG
    uint32_t op = insn & 0x3Fu;
    switch (op) {
        case 0x01u: do_rtps(0, insn, true); break;
        case 0x06u: do_nclip(); break;
        case 0x0Cu: do_op(insn); break;
        case 0x10u: do_dpcs(insn, false); break;
        case 0x11u: do_intpl(insn); break;
        case 0x12u: do_mvmva(insn); break;
        case 0x13u: do_nc(0, insn, true, true); break;
        case 0x14u: do_cdp(insn); break;
        case 0x16u: do_nc(0, insn, true, true); do_nc(1, insn, true, true); do_nc(2, insn, true, true); break;
        case 0x1Bu: do_nc(0, insn, false, true); break;
        case 0x1Cu: do_cc(insn); break;
        case 0x1Eu: do_nc(0, insn, false, false); break;
        case 0x20u: do_nc(0, insn, false, false); do_nc(1, insn, false, false); do_nc(2, insn, false, false); break;
        case 0x28u: do_sqr(insn); break;
        case 0x29u: do_dcpl(insn); break;
        case 0x2Au: do_dpcs(insn, true); do_dpcs(insn, true); do_dpcs(insn, true); break;
        case 0x2Du: do_avsz3(); break;
        case 0x2Eu: do_avsz4(); break;
        case 0x30u:
            do_rtps(0, insn, false);
            do_rtps(1, insn, false);
            do_rtps(2, insn, true);
            break;
        case 0x3Du: do_gpf(insn); break;
        case 0x3Eu: do_gpl(insn); break;
        case 0x3Fu: do_nc(0, insn, false, true); do_nc(1, insn, false, true); do_nc(2, insn, false, true); break;
        default: break;
    }
}

uint32_t gte_read_data(PsxContext& ctx, uint32_t reg) {
    uint32_t val = ctx.gte ? ctx.gte->read_data(reg) : 0u;
    if (ctx.gte && ctx.pgxp && ctx.pgxp->enabled) {
        const uint32_t r = reg & 31u;
        if (r >= 12u && r <= 15u) {
            const uint32_t slot = (r == 15u) ? 2u : (r - 12u);
            const PgxpVert& pv = ctx.gte->pgxp_sxy[slot];
            if (pv.packed_xy == val) {
                ctx.pgxp->push_recent(pv);
            }
        }
    }
    return val;
}
uint32_t gte_read_ctrl(PsxContext& ctx, uint32_t reg) { return ctx.gte ? ctx.gte->read_ctrl(reg) : 0u; }
void gte_write_data(PsxContext& ctx, uint32_t reg, uint32_t val) { if (ctx.gte) ctx.gte->write_data(reg, val); }
void gte_write_ctrl(PsxContext& ctx, uint32_t reg, uint32_t val) { if (ctx.gte) ctx.gte->write_ctrl(reg, val); }
void gte_exec(PsxContext& ctx, uint32_t insn) { if (ctx.gte) ctx.gte->exec(insn); }

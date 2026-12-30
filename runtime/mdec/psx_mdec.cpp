#include "mdec/psx_mdec.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"

#include <algorithm>
#include <cstring>

// Maps zigzag scan index k -> raster block index (0..63).
static const uint8_t kZigZagToRaster[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

static inline int32_t clamp_i(int32_t v, int32_t lo, int32_t hi) {
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

static inline int32_t sign_ext10(uint16_t v) {
    v &= 0x3FFu;
    return (v & 0x200u) ? ((int32_t)v - 1024) : (int32_t)v;
}

void PsxMdec::reset() {
    std::memset(quant_lum, 0, sizeof(quant_lum));
    std::memset(quant_chr, 0, sizeof(quant_chr));
    std::memset(scale_table, 0, sizeof(scale_table));
    control = 0;
    cmd_words_remaining = 0;
    current_cmd = 0;
    output_depth = 0;
    output_signed = false;
    output_set_bit15 = false;
    enable_dma_in = false;
    enable_dma_out = false;
    in_fifo.clear();
    out_fifo.clear();
    out_pos = 0;
    param_idx = 0;
    macroblocks_decoded = 0;
}

void PsxMdec::write_ctrl(uint32_t val) {
    control = val;
    if (val & 0x80000000u) {
        reset();
        return;
    }
    enable_dma_in  = (val & (1u << 30)) != 0;
    enable_dma_out = (val & (1u << 29)) != 0;
}

uint32_t PsxMdec::read_status() const {
    uint32_t st = 0;
    if (out_pos >= out_fifo.size()) st |= (1u << 31); // Data out FIFO empty
    if (enable_dma_in)  st |= (1u << 28); // DMA0 req
    if (enable_dma_out && out_pos < out_fifo.size()) st |= (1u << 27); // DMA1 req
    if (cmd_words_remaining > 0) st |= (1u << 29); // Busy
    st |= ((uint32_t)output_depth & 3u) << 25;
    if (output_signed)    st |= (1u << 24);
    if (output_set_bit15) st |= (1u << 23);
    st |= (cmd_words_remaining > 0) ? ((cmd_words_remaining - 1u) & 0xFFFFu) : 0xFFFFu;
    return st;
}

void PsxMdec::write_cmd(uint32_t val) {
    if (cmd_words_remaining == 0) {
        current_cmd = (uint8_t)(val >> 29);
        output_depth = (uint8_t)((val >> 27) & 3u);
        output_signed = (val & (1u << 26)) != 0;
        output_set_bit15 = (val & (1u << 25)) != 0;
        param_idx = 0;

        if (current_cmd == 1) {
            cmd_words_remaining = val & 0xFFFFu;
            in_fifo.clear();
            out_fifo.clear();
            out_pos = 0;
        } else if (current_cmd == 2) {
            bool has_color = (val & 1u) != 0;
            cmd_words_remaining = has_color ? 32u : 16u;
        } else if (current_cmd == 3) {
            cmd_words_remaining = 32u;
        } else {
            cmd_words_remaining = 0;
        }
        return;
    }

    if (current_cmd == 1) {
        in_fifo.push_back((uint16_t)(val & 0xFFFFu));
        in_fifo.push_back((uint16_t)(val >> 16));
        cmd_words_remaining--;
        if (cmd_words_remaining == 0) {
            decode_stream();
        }
    } else if (current_cmd == 2) {
        if (param_idx < 16) {
            for (int i = 0; i < 4; ++i) quant_lum[param_idx * 4 + i] = (uint8_t)((val >> (i * 8)) & 0xFFu);
        } else if (param_idx < 32) {
            for (int i = 0; i < 4; ++i) quant_chr[(param_idx - 16) * 4 + i] = (uint8_t)((val >> (i * 8)) & 0xFFu);
        }
        param_idx++;
        cmd_words_remaining--;
    } else if (current_cmd == 3) {
        if (param_idx < 32) {
            scale_table[param_idx * 2 + 0] = (int16_t)(val & 0xFFFFu);
            scale_table[param_idx * 2 + 1] = (int16_t)(val >> 16);
        }
        param_idx++;
        cmd_words_remaining--;
    }
}

uint32_t PsxMdec::read_data() {
    if (out_pos + 4 <= out_fifo.size()) {
        uint32_t v = psx_le32_read(&out_fifo[out_pos]);
        out_pos += 4;
        return v;
    }
    return 0;
}

void PsxMdec::dma_in(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr) {
    (void)chcr;
    uint32_t bs = bcr & 0xFFFFu;
    uint32_t ba = (bcr >> 16) & 0xFFFFu;
    uint32_t words = (ba == 0) ? bs : bs * ba;
    uint32_t addr = madr & 0x001FFFFCu;
    for (uint32_t i = 0; i < words; ++i) {
        uint32_t w = psx_le32_read(&ctx.ram[addr]);
        write_cmd(w);
        addr = (addr + 4u) & 0x001FFFFCu;
    }
}

void PsxMdec::dma_out(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr) {
    (void)chcr;
    uint32_t bs = bcr & 0xFFFFu;
    uint32_t ba = (bcr >> 16) & 0xFFFFu;
    uint32_t words = (ba == 0) ? bs : bs * ba;
    uint32_t addr = madr & 0x001FFFFCu;
    for (uint32_t i = 0; i < words; ++i) {
        uint32_t w = read_data();
        psx_le32_write(&ctx.ram[addr], w);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_invalidate_word(addr >> 2);
        addr = (addr + 4u) & 0x001FFFFCu;
    }
}

bool PsxMdec::decode_block(const int16_t*, size_t& pos, int32_t out_blk[64], const uint8_t qt[64]) {
    std::memset(out_blk, 0, sizeof(int32_t) * 64);
    while (pos < in_fifo.size() && in_fifo[pos] == 0xFE00u) pos++;
    if (pos >= in_fifo.size()) return false;

    uint16_t n = in_fifo[pos++];
    int32_t q_scale = (n >> 10) & 0x3Fu;
    int32_t dc = (q_scale == 0) ? (sign_ext10(n) * 2) : (sign_ext10(n) * (int32_t)qt[0]);
    int32_t blk[64] = {};
    int k = 0;
    blk[0] = clamp_i(dc, -1024, 1023);

    while (pos < in_fifo.size()) {
        uint16_t hw = in_fifo[pos++];
        if (hw == 0xFE00u) break;
        k += (int)(hw >> 10) + 1;
        if (k >= 64) break;
        int32_t ac = sign_ext10(hw);
        int32_t val;
        if (q_scale == 0) {
            val = ac * 2;
        } else {
            val = (ac * (int32_t)qt[k] * q_scale + 4) / 8;
        }
        val = clamp_i(val, -1024, 1023);
        int dst = (q_scale == 0) ? k : (int)kZigZagToRaster[k];
        blk[dst] = val;
    }

    // Reorder properly for q_scale == 0 vs non-zero: PSX applies zigzag on AC except q_scale==0
    idct_core(blk, out_blk);
    return true;
}

void PsxMdec::idct_core(const int32_t in_blk[64], int32_t out_blk[64]) {
    int32_t tmp[64];
    for (int x = 0; x < 8; ++x) {
        for (int y = 0; y < 8; ++y) {
            int64_t sum = 0;
            for (int z = 0; z < 8; ++z) {
                sum += (int64_t)in_blk[y + z * 8] * (int64_t)scale_table[x + z * 8];
            }
            tmp[x + y * 8] = (int32_t)((sum + 0x4000) >> 15);
        }
    }
    for (int x = 0; x < 8; ++x) {
        for (int y = 0; y < 8; ++y) {
            int64_t sum = 0;
            for (int z = 0; z < 8; ++z) {
                sum += (int64_t)tmp[y + z * 8] * (int64_t)scale_table[x + z * 8];
            }
            out_blk[x + y * 8] = clamp_i((int32_t)((sum + 0x8000) >> 16), -128, 127);
        }
    }
}

void PsxMdec::emit_macroblock_mono(const int32_t lum[64]) {
    if (output_depth == 0) { // 4-bit
        for (int i = 0; i < 64; i += 2) {
            int32_t p0 = lum[i] + (output_signed ? 0 : 128);
            int32_t p1 = lum[i + 1] + (output_signed ? 0 : 128);
            uint8_t b = (uint8_t)(((p0 >> 4) & 0xFu) | (((p1 >> 4) & 0xFu) << 4));
            out_fifo.push_back(b);
        }
    } else { // 8-bit
        for (int i = 0; i < 64; ++i) {
            int32_t p = lum[i] + (output_signed ? 0 : 128);
            out_fifo.push_back((uint8_t)(p & 0xFF));
        }
    }
}

void PsxMdec::emit_macroblock_rgb(const int32_t lum[4][64], const int32_t cr[64], const int32_t cb[64]) {
    const int32_t bias = output_signed ? 0 : 128;
    const uint16_t stp = output_set_bit15 ? 0x8000u : 0x0000u;

    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            int b_idx = ((y >> 3) << 1) | (x >> 3);
            int ly = y & 7;
            int lx = x & 7;
            int32_t Y = lum[b_idx][lx + ly * 8];
            int32_t c_idx = (x >> 1) + (y >> 1) * 8;
            int32_t Cr = cr[c_idx];
            int32_t Cb = cb[c_idx];

            int32_t r = Y + ((359 * Cr) >> 8);
            int32_t g = Y - ((88 * Cb + 183 * Cr) >> 8);
            int32_t b = Y + ((454 * Cb) >> 8);

            r = clamp_i(r, -128, 127) + bias;
            g = clamp_i(g, -128, 127) + bias;
            b = clamp_i(b, -128, 127) + bias;

            if (output_depth == 2) { // 24-bit RGB888
                out_fifo.push_back((uint8_t)clamp_i(r, 0, 255));
                out_fifo.push_back((uint8_t)clamp_i(g, 0, 255));
                out_fifo.push_back((uint8_t)clamp_i(b, 0, 255));
            } else { // 15-bit RGB555
                uint16_t c = (uint16_t)(((clamp_i(r, 0, 255) >> 3) << 0) |
                                        ((clamp_i(g, 0, 255) >> 3) << 5) |
                                        ((clamp_i(b, 0, 255) >> 3) << 10) | stp);
                out_fifo.push_back((uint8_t)(c & 0xFFu));
                out_fifo.push_back((uint8_t)(c >> 8));
            }
        }
    }
    macroblocks_decoded++;
}

void PsxMdec::decode_stream() {
    size_t pos = 0;
    int32_t cr[64], cb[64], lum[4][64];

    while (pos < in_fifo.size()) {
        if (output_depth <= 1) {
            if (!decode_block(nullptr, pos, lum[0], quant_lum)) break;
            emit_macroblock_mono(lum[0]);
            macroblocks_decoded++;
        } else {
            if (!decode_block(nullptr, pos, cr, quant_chr)) break;
            if (!decode_block(nullptr, pos, cb, quant_chr)) break;
            if (!decode_block(nullptr, pos, lum[0], quant_lum)) break;
            if (!decode_block(nullptr, pos, lum[1], quant_lum)) break;
            if (!decode_block(nullptr, pos, lum[2], quant_lum)) break;
            if (!decode_block(nullptr, pos, lum[3], quant_lum)) break;
            emit_macroblock_rgb(lum, cr, cb);
        }
    }
    out_pos = 0;
}

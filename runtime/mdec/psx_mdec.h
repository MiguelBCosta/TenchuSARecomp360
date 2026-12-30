#pragma once

#include <cstdint>
#include <vector>

struct PsxContext;

struct PsxMdec {
    uint8_t quant_lum[64] = {};
    uint8_t quant_chr[64] = {};
    int16_t scale_table[64] = {};

    // Status register fields
    uint32_t control = 0;
    uint32_t cmd_words_remaining = 0;
    uint8_t  current_cmd = 0;
    uint8_t  output_depth = 0;  // 0=4b, 1=8b, 2=24b, 3=15b
    bool     output_signed = false;
    bool     output_set_bit15 = false;
    bool     enable_dma_in = false;
    bool     enable_dma_out = false;

    std::vector<uint16_t> in_fifo;
    std::vector<uint8_t>  out_fifo;
    size_t   out_pos = 0;
    uint32_t param_idx = 0;
    uint32_t param_buf[64] = {};

    uint64_t macroblocks_decoded = 0;

    void reset();
    void write_cmd(uint32_t val);
    void write_ctrl(uint32_t val);
    uint32_t read_data();
    uint32_t read_status() const;
    void dma_in(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr);
    void dma_out(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr);

private:
    void decode_stream();
    bool decode_block(const int16_t* quant_blk, size_t& pos, int32_t out_blk[64], const uint8_t qt[64]);
    void idct_core(const int32_t in_blk[64], int32_t out_blk[64]);
    void emit_macroblock_rgb(const int32_t lum[4][64], const int32_t cr[64], const int32_t cb[64]);
    void emit_macroblock_mono(const int32_t lum[64]);
};

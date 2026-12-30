#pragma once

#include <cstdint>
#include "gte/psx_pgxp.h"

struct PsxContext;

struct PsxGte {
    uint32_t dr[32] = {}; // Data registers
    uint32_t cr[32] = {}; // Control registers
    PgxpVert pgxp_sxy[3] = {}; // PGXP subpixel FIFO mirroring SXY0/SXY1/SXY2
    PsxPgxp* pgxp = nullptr;
    bool extended_draw_distance = false;
    float fog_intensity = 1.0f; // 0.0 = no fog, 1.0 = vanilla PS1 depth-cueing
    uint64_t stat_world_blocks_drawn = 0;

    void reset();
    uint32_t read_data(uint32_t reg) const;
    uint32_t read_ctrl(uint32_t reg) const;
    void write_data(uint32_t reg, uint32_t val);
    void write_ctrl(uint32_t reg, uint32_t val);
    void exec(uint32_t insn);

private:
    int64_t check_mac(int idx, int64_t val);
    int32_t check_ir(int idx, int64_t val, bool lm);
    uint8_t check_rgb(int idx, int32_t val);
    void push_sz(uint16_t z);
    void push_sx(int32_t x);
    void push_sy(int32_t y);
    void push_rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t code);
    void do_rtps(int v_idx, uint32_t cmd, bool set_mac0);
    void do_nclip();
    void do_avsz3();
    void do_avsz4();
    void do_op(uint32_t cmd);
    void do_sqr(uint32_t cmd);
    void do_mvmva(uint32_t cmd);
    void do_dpcs(uint32_t cmd, bool use_fifo);
    void do_intpl(uint32_t cmd);
    void do_nc(int v_idx, uint32_t cmd, bool do_dp, bool do_mod);
    void do_cdp(uint32_t cmd);
    void do_cc(uint32_t cmd);
    void do_dcpl(uint32_t cmd);
    void do_gpf(uint32_t cmd);
    void do_gpl(uint32_t cmd);
};

// Free functions called directly by recompiled MIPS code
uint32_t gte_read_data(PsxContext& ctx, uint32_t reg);
uint32_t gte_read_ctrl(PsxContext& ctx, uint32_t reg);
void gte_write_data(PsxContext& ctx, uint32_t reg, uint32_t val);
void gte_write_ctrl(PsxContext& ctx, uint32_t reg, uint32_t val);
void gte_exec(PsxContext& ctx, uint32_t insn);

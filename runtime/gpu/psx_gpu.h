#pragma once

#include <cstdint>
#include <vector>
#include "gpu/psx_hw_cmd.h"

struct PsxContext;
struct PsxPgxp;

struct PsxGpu {
    static constexpr uint32_t VRAM_W = 1024;
    static constexpr uint32_t VRAM_H = 512;

    // VRAM stored as host-endian RGB555 16-bit pixels (1 MB total).
    uint16_t vram[VRAM_W * VRAM_H] = {};

    // Display output RGBA8888 buffer
    std::vector<uint32_t> display_rgba;
    uint32_t display_w = 320;
    uint32_t display_h = 240;

    // GPUSTAT register (0x1F801814)
    uint32_t gpustat = 0x14802000u;
    uint32_t gpu_read = 0;

    // Drawing environment
    uint32_t texpage = 0;       // E1
    uint32_t tex_window = 0;    // E2
    int32_t draw_area_x1 = 0;   // E3
    int32_t draw_area_y1 = 0;
    int32_t draw_area_x2 = 1023;// E4
    int32_t draw_area_y2 = 511;
    int32_t draw_off_x = 0;     // E5
    int32_t draw_off_y = 0;
    bool set_mask_bit = false;  // E6
    bool check_mask_bit = false;
    bool tex_disable = false;

    // Display settings (GP1)
    bool display_disabled = true;
    bool interlace_field = false;
    uint32_t dma_dir = 0;
    int32_t disp_start_x = 0;
    int32_t disp_start_y = 0;
    int32_t disp_h_start = 0x260;
    int32_t disp_h_end = 0xC60;
    int32_t disp_v_start = 0x10;
    int32_t disp_v_end = 0x100;
    uint32_t disp_mode = 0; // GP1(08h)

    // GP0 command FIFO state
    uint32_t cmd_buf[16] = {};
    uint32_t cmd_addr[16] = {}; // source PS1 RAM physical address per word (0xFFFFFFFF if non-DMA)
    uint32_t cmd_len = 0;
    uint32_t cmd_expected = 0;
    uint8_t  cmd_op = 0;
    bool     polyline_active = false;
    bool     polyline_gouraud = false;
    bool     polyline_semi = false;
    uint32_t polyline_buf[4] = {};
    uint32_t polyline_count = 0;
    uint32_t polyline_expected = 0;

    // VRAM CPU transfer state (A0 / C0)
    enum class VramXfer : uint8_t { None, CpuToVram, VramToCpu };
    VramXfer xfer_mode = VramXfer::None;
    uint32_t xfer_x = 0, xfer_y = 0;
    uint32_t xfer_w = 0, xfer_h = 0;
    uint32_t xfer_cx = 0, xfer_cy = 0;

    // Frame stats
    uint64_t gp0_cmds = 0;
    uint64_t draw_prims = 0;
    uint64_t btn_img_mask = 0;     // rules whose exact (ix, iy, iw, ih) image is currently in VRAM
    uint64_t btn_clut_mask = 0;    // rules whose (cx, cy) CLUT is currently in VRAM
    uint64_t btn_stamped_mask = 0; // rules already stamped for their current (img, clut) pair
    uint64_t hd_ui_active_mask = 0; // HD UI sheets currently loaded verbatim in VRAM

    // Hardware GPU command capture & VRAM dirty tracking
    bool hw_capture_enabled = false;
    PsxPgxp* pgxp = nullptr;
    PsxHwSlot hw_slots[2];
    int32_t last_draw_slot = -1;
    uint32_t vram_gen = 1;
    uint32_t page_gen[32] = {};      // 16 cols x 2 rows of 64x256-halfword PS1 texture pages
    uint32_t clut_row_gen[512] = {}; // per-row CLUT dirty generation

    uint32_t active_hw_slot_for_y(int32_t y) const;
    void mark_vram_dirty(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    // Flags shown draw lists whose textures this write destroys (see PsxHwSlot::stale).
    void mark_stale_slots(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    void update_display_dims();
    void reset();

    // World-to-camera rotation (row major), captured each frame for TENCHU_MOD_3D_ITEMS.
    float view_rot[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    PsxHwCamera camera = {}; // latest camera of the world, for TENCHU_MOD_PBR
    void write_gp0(uint32_t val);
    void write_gp0_addr(uint32_t val, uint32_t ram_addr);
    void write_gp1(uint32_t val);
    uint32_t read_gpuread();
    uint32_t read_gpustat() const;
    void dma_write(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr);
    void render_display_rgba();

private:
    uint32_t select_draw_slot(int32_t prim_y) const;
    void prepare_hw_slot(uint32_t slot);
    void mark_display_vram_touched(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
    void exec_gp0(uint32_t op);
    void put_vram_pixel(uint32_t x, uint32_t y, uint16_t color);
    uint16_t get_vram_pixel(uint32_t x, uint32_t y) const;
    void blend_pixel(int32_t x, int32_t y, uint8_t r, uint8_t g, uint8_t b, bool semi, int stp_mode, bool mask_in);
    uint16_t sample_texel(uint32_t u, uint32_t v, uint32_t tpage, uint32_t clut) const;
    void draw_fill_rect();
    void draw_vram_copy();
    void draw_rect(uint8_t op);
    void draw_poly(uint8_t op);
    void draw_triangle(
        int32_t x0, int32_t y0, uint32_t c0, int32_t u0, int32_t v0,
        int32_t x1, int32_t y1, uint32_t c1, int32_t u1, int32_t v1,
        int32_t x2, int32_t y2, uint32_t c2, int32_t u2, int32_t v2,
        bool textured, bool gouraud, bool raw_tex, bool semi,
        uint32_t tpage, uint32_t clut);
    void draw_line(int32_t x0, int32_t y0, uint32_t c0, int32_t x1, int32_t y1, uint32_t c1, bool gouraud, bool semi);
};

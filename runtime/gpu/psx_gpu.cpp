#include "gpu/psx_gpu.h"
#ifndef ENABLE_XBOX_BUTTON_TEXTURES
#define ENABLE_XBOX_BUTTON_TEXTURES 1
#endif
#if ENABLE_XBOX_BUTTON_TEXTURES
#include "gpu/xbox_tex_patch.h"
#endif
#include "gpu/psx_hd_ui.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "gte/psx_pgxp.h"
#include "platform/pal.h"

#include <algorithm>
#include <cmath>
#include <cstring>

static inline int32_t sign_ext11(uint32_t v) {
    v &= 0x7FFu;
    return (v & 0x400u) ? ((int32_t)v - 2048) : (int32_t)v;
}

static inline uint16_t pack_rgb555(int32_t r, int32_t g, int32_t b, bool stp) {
    r = std::clamp(r, 0, 255) >> 3;
    g = std::clamp(g, 0, 255) >> 3;
    b = std::clamp(b, 0, 255) >> 3;
    return (uint16_t)(r | (g << 5) | (b << 10) | (stp ? 0x8000u : 0u));
}

static inline uint8_t rgb5_to_8(int v) {
    return (uint8_t)((v << 3) | (v >> 2));
}

static uint32_t gp0_param_count(uint8_t op) {
    if (op == 0x00 || op == 0x01 || op == 0x03 || op == 0x04) return 1;
    if (op == 0x02) return 3;
    if (op >= 0xE1 && op <= 0xE6) return 1;
    if (op == 0x80) return 4;
    if (op == 0xA0) return 3;
    if (op == 0xC0) return 3;
    if (op >= 0x20 && op <= 0x3F) {
        bool quad = (op & 0x08) != 0;
        bool tex  = (op & 0x04) != 0;
        bool gour = (op & 0x10) != 0;
        uint32_t verts = quad ? 4u : 3u;
        uint32_t per_v = 1u + (tex ? 1u : 0u) + (gour ? 1u : 0u);
        return 1u + verts * per_v - (gour ? 1u : 0u);
    }
    if (op >= 0x40 && op <= 0x5F) {
        if (op & 0x08) return 0; // Polyline (handled specially)
        bool gour = (op & 0x10) != 0;
        return gour ? 4u : 3u;
    }
    if (op >= 0x60 && op <= 0x7F) {
        uint32_t sz_mode = (op >> 3) & 3u;
        bool tex = (op & 0x04) != 0;
        return 1u + 1u + (tex ? 1u : 0u) + (sz_mode == 0 ? 1u : 0u);
    }
    return 1;
}

void PsxGpu::reset() {
    std::memset(vram, 0, sizeof(vram));
    display_rgba.assign(320 * 240, 0xFF000000u);
    display_w = 320;
    display_h = 240;
    gpustat = 0x14802000u;
    gpu_read = 0;
    texpage = 0;
    tex_window = 0;
    draw_area_x1 = 0;
    draw_area_y1 = 0;
    draw_area_x2 = 1023;
    draw_area_y2 = 511;
    draw_off_x = 0;
    draw_off_y = 0;
    set_mask_bit = false;
    check_mask_bit = false;
    tex_disable = false;
    display_disabled = true;
    dma_dir = 0;
    disp_start_x = 0;
    disp_start_y = 0;
    disp_h_start = 0x260;
    disp_h_end = 0xC60;
    disp_v_start = 0x10;
    disp_v_end = 0x100;
    disp_mode = 0;
    cmd_len = cmd_expected = 0;
    cmd_op = 0;
    for (int i = 0; i < 16; ++i) cmd_addr[i] = 0xFFFFFFFFu;
    polyline_active = false;
    xfer_mode = VramXfer::None;
    gp0_cmds = 0;
    draw_prims = 0;
#if ENABLE_XBOX_BUTTON_TEXTURES
    btn_img_mask = 0;
    btn_clut_mask = 0;
    btn_stamped_mask = 0;
#endif
    hd_ui_active_mask = 0;
    hw_slots[0].reset();
    hw_slots[1].reset();
    last_draw_slot = -1;
    vram_gen = 1;
    std::memset(page_gen, 0, sizeof(page_gen));
    std::memset(clut_row_gen, 0, sizeof(clut_row_gen));
}

void PsxGpu::mark_vram_dirty(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return;
    uint32_t g = ++vram_gen;
    uint32_t rows = (h >= VRAM_H) ? VRAM_H : h;
    uint32_t cols = (w >= VRAM_W) ? VRAM_W : w;

    for (uint32_t r = 0; r < rows; ++r) {
        clut_row_gen[(y + r) & 511u] = g;
    }

    uint32_t y0 = y & 511u;
    uint32_t y1 = y0 + rows - 1u;
    bool hit_row0 = (y0 < 256u) || (y1 >= 512u);
    bool hit_row1 = (y1 >= 256u);

    uint32_t tx0 = (x & 1023u) >> 6;
    uint32_t tx_cnt = ((x & 63u) + cols + 63u) >> 6;
    if (tx_cnt > 16u) tx_cnt = 16u;
    for (uint32_t i = 0; i < tx_cnt; ++i) {
        uint32_t tx = (tx0 + i) & 15u;
        if (hit_row0) page_gen[tx] = g;
        if (hit_row1) page_gen[16u + tx] = g;
    }
}

void PsxGpu::mark_stale_slots(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!hw_capture_enabled) return;
    for (PsxHwSlot& s : hw_slots) {
        if (s.presented && !s.stale && s.samples((int)x, (int)y, (int)w, (int)h)) s.stale = true;
    }
}

uint32_t PsxGpu::active_hw_slot_for_y(int32_t y) const {
    return ((disp_mode & 0x04u) == 0 && y >= 240) ? 1u : 0u;
}

uint32_t PsxGpu::select_draw_slot(int32_t prim_y) const {
    if (disp_mode & 0x04u) return 0u;
    int32_t ref_y = (draw_area_y1 >= 240) ? draw_area_y1 : draw_off_y;
    if (ref_y < 240 && draw_area_y2 >= 240) {
        ref_y = prim_y;
    }
    return (ref_y >= 240) ? 1u : 0u;
}

void PsxGpu::prepare_hw_slot(uint32_t slot) {
    slot &= 1u;
    PsxHwSlot& s = hw_slots[slot];
    const uint32_t disp_slot = active_hw_slot_for_y(disp_start_y);
    if (s.presented && slot != disp_slot) {
        s.prims.clear();
        s.stale = false;
        s.direct_vram_touched = false;
        s.presented = false;
    }
}

void PsxGpu::mark_display_vram_touched(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!hw_capture_enabled || w == 0 || h == 0) return;
    static const uint32_t kHRes[4] = { 256, 320, 512, 640 };
    uint32_t dw = (disp_mode & 0x40u) ? 368u : kHRes[disp_mode & 3u];
    uint32_t span = (disp_mode & 0x10u) ? ((dw * 3u + 1u) / 2u) : dw;
    uint32_t ux = x & 1023u;
    uint32_t sx = (uint32_t)disp_start_x & 1023u;
    // Only flag direct_vram_touched if transfer actually overlaps the displayed horizontal range.
    if (ux >= sx + span || ux + w <= sx) return;
    uint32_t y0 = y & 511u;
    uint32_t y1 = y0 + ((h >= VRAM_H) ? VRAM_H : h);
    auto mark_slot_dvr = [&](uint32_t s) {
        prepare_hw_slot(s);
        PsxHwSlot& sl = hw_slots[s];
        // If only full-screen/clear fills were recorded before the direct VRAM upload,
        // drop them so the stale clear fill cannot cover the newly uploaded video/backdrop.
        if (!sl.direct_vram_touched && !sl.prims.empty()) {
            bool all_fills = true;
            for (const auto& pr : sl.prims) {
                if ((pr.flags & PSX_HW_FILL) == 0u) { all_fills = false; break; }
            }
            if (all_fills) {
                sl.prims.clear();
                sl.stale = false;
            }
        }
        sl.direct_vram_touched = true;
    };
    if ((disp_mode & 0x04u) != 0) {
        mark_slot_dvr(0u);
        return;
    }
    if (y0 < 240u || y1 > 512u) {
        mark_slot_dvr(0u);
    }
    if (y1 > 240u && y0 < 480u) {
        mark_slot_dvr(1u);
    }
}

void PsxGpu::update_display_dims() {
    interlace_field = !interlace_field;
    static const uint32_t kHRes[4] = { 256, 320, 512, 640 };
    display_w = (disp_mode & 0x40u) ? 368u : kHRes[disp_mode & 3u];
    display_h = (disp_mode & 0x04u) ? 480u : 240u;
}

uint32_t PsxGpu::read_gpustat() const {
    uint32_t st = 0x1C000000u; // Ready cmd, ready DMA block, ready send VRAM
    st |= (texpage & 0x7FFu);
    if (set_mask_bit) st |= (1u << 11);
    if (check_mask_bit) st |= (1u << 12);
    st |= (1u << 13); // Interlace field
    if (tex_disable) st |= (1u << 15);
    st |= ((disp_mode & 0x07u) << 17); // hres1, vres
    if (disp_mode & 0x08u) st |= (1u << 20); // PAL
    if (disp_mode & 0x10u) st |= (1u << 21); // 24-bit
    if (disp_mode & 0x20u) {
        st |= (1u << 22); // interlace
        if (interlace_field) st |= 0x80000000u; // odd/even field bit 31
    }
    if (display_disabled) st |= (1u << 23);
    st |= ((dma_dir & 3u) << 29);
    if (disp_mode & 0x40u) st |= (1u << 16); // hres2
    return st;
}

uint32_t PsxGpu::read_gpuread() {
    if (xfer_mode == VramXfer::VramToCpu) {
        uint16_t p0 = get_vram_pixel(xfer_x + xfer_cx, xfer_y + xfer_cy);
        xfer_cx++;
        if (xfer_cx >= xfer_w) { xfer_cx = 0; xfer_cy++; }
        uint16_t p1 = 0;
        if (xfer_cy < xfer_h) {
            p1 = get_vram_pixel(xfer_x + xfer_cx, xfer_y + xfer_cy);
            xfer_cx++;
            if (xfer_cx >= xfer_w) { xfer_cx = 0; xfer_cy++; }
        }
        if (xfer_cy >= xfer_h) xfer_mode = VramXfer::None;
        gpu_read = (uint32_t)p0 | ((uint32_t)p1 << 16);
    }
    return gpu_read;
}

void PsxGpu::put_vram_pixel(uint32_t x, uint32_t y, uint16_t color) {
    vram[(y & 511u) * VRAM_W + (x & 1023u)] = color;
}

uint16_t PsxGpu::get_vram_pixel(uint32_t x, uint32_t y) const {
    return vram[(y & 511u) * VRAM_W + (x & 1023u)];
}

void PsxGpu::write_gp1(uint32_t val) {
    uint8_t op = (uint8_t)((val >> 24) & 0xFFu);
    switch (op) {
        case 0x00u: // Reset GPU
            cmd_len = cmd_expected = 0;
            polyline_active = false;
            xfer_mode = VramXfer::None;
            display_disabled = true;
            dma_dir = 0;
            disp_start_x = disp_start_y = 0;
            disp_mode = 0;
            texpage = 0;
            draw_area_x1 = draw_area_y1 = 0;
            draw_area_x2 = 1023;
            draw_area_y2 = 511;
            draw_off_x = draw_off_y = 0;
            break;
        case 0x01u: // Reset command buffer
            cmd_len = cmd_expected = 0;
            polyline_active = false;
            xfer_mode = VramXfer::None;
            break;
        case 0x02u: // Ack GPU IRQ
            break;
        case 0x03u: // Display Enable
            display_disabled = (val & 1u) != 0;
            break;
        case 0x04u: // DMA Direction
            dma_dir = val & 3u;
            break;
        case 0x05u: // Start of Display area
            disp_start_x = (int32_t)(val & 0x3FFu);
            disp_start_y = (int32_t)((val >> 10) & 0x1FFu);
            break;
        case 0x06u: // Horizontal Display range
            disp_h_start = (int32_t)(val & 0xFFFu);
            disp_h_end = (int32_t)((val >> 12) & 0xFFFu);
            break;
        case 0x07u: // Vertical Display range
            disp_v_start = (int32_t)(val & 0x3FFu);
            disp_v_end = (int32_t)((val >> 10) & 0x3FFu);
            break;
        case 0x08u: // Display Mode
            if ((disp_mode & 0x10u) != 0 && (val & 0x10u) == 0) {
                hw_slots[0].direct_vram_touched = false;
                hw_slots[1].direct_vram_touched = false;
            }
            disp_mode = val & 0xFFu;
            break;
        case 0x10u: { // Get GPU Info
            uint32_t info = val & 0x0Fu;
            if (info == 2) gpu_read = tex_window;
            else if (info == 3) gpu_read = (uint32_t)draw_area_x1 | ((uint32_t)draw_area_y1 << 10);
            else if (info == 4) gpu_read = (uint32_t)draw_area_x2 | ((uint32_t)draw_area_y2 << 10);
            else if (info == 5) gpu_read = (uint32_t)(draw_off_x & 0x7FF) | ((uint32_t)(draw_off_y & 0x7FF) << 11);
            else if (info == 7) gpu_read = 2; // GPU version 2
            break;
        }
        default:
            break;
    }
}

void PsxGpu::write_gp0(uint32_t val) {
    write_gp0_addr(val, 0xFFFFFFFFu);
}

void PsxGpu::write_gp0_addr(uint32_t val, uint32_t ram_addr) {
    gp0_cmds++;

    // Handle active CPU->VRAM data upload
    if (xfer_mode == VramXfer::CpuToVram) {
        uint16_t p0 = (uint16_t)(val & 0xFFFFu);
        uint16_t p1 = (uint16_t)(val >> 16);
        put_vram_pixel(xfer_x + xfer_cx, xfer_y + xfer_cy, p0);
        xfer_cx++;
        if (xfer_cx >= xfer_w) { xfer_cx = 0; xfer_cy++; }
        if (xfer_cy < xfer_h) {
            put_vram_pixel(xfer_x + xfer_cx, xfer_y + xfer_cy, p1);
            xfer_cx++;
            if (xfer_cx >= xfer_w) { xfer_cx = 0; xfer_cy++; }
        }
        if (xfer_cy >= xfer_h) {
            xfer_mode = VramXfer::None;
            mark_vram_dirty(xfer_x, xfer_y, xfer_w, xfer_h);
            mark_display_vram_touched(xfer_x, xfer_y, xfer_w, xfer_h);
            mark_stale_slots(xfer_x, xfer_y, xfer_w, xfer_h);
#if ENABLE_XBOX_BUTTON_TEXTURES
            xbox_tex_patch::on_vram_upload(*this, xfer_x, xfer_y, xfer_w, xfer_h);
#endif
#if ENABLE_HD_UI_TEXTURES
            psx_hd_ui::on_vram_upload(*this, xfer_x, xfer_y, xfer_w, xfer_h);
#endif
        }
        return;
    }

    // Handle active polyline
    if (polyline_active) {
        if ((val & 0xF000F000u) == 0x50005000u) {
            polyline_active = false;
            return;
        }
        polyline_buf[polyline_count++] = val;
        if (polyline_count >= polyline_expected) {
            if (polyline_gouraud) {
                int32_t x0 = sign_ext11(polyline_buf[0]) + draw_off_x;
                int32_t y0 = sign_ext11(polyline_buf[0] >> 16) + draw_off_y;
                uint32_t c0 = polyline_buf[1] & 0xFFFFFFu;
                int32_t x1 = sign_ext11(polyline_buf[2]) + draw_off_x;
                int32_t y1 = sign_ext11(polyline_buf[2] >> 16) + draw_off_y;
                uint32_t c1 = polyline_buf[3] & 0xFFFFFFu;
                draw_line(x0, y0, c0, x1, y1, c1, true, polyline_semi);
                polyline_buf[0] = polyline_buf[2];
                polyline_buf[1] = polyline_buf[3];
                polyline_count = 2;
            } else {
                int32_t x0 = sign_ext11(polyline_buf[1]) + draw_off_x;
                int32_t y0 = sign_ext11(polyline_buf[1] >> 16) + draw_off_y;
                uint32_t c0 = polyline_buf[0] & 0xFFFFFFu;
                int32_t x1 = sign_ext11(polyline_buf[2]) + draw_off_x;
                int32_t y1 = sign_ext11(polyline_buf[2] >> 16) + draw_off_y;
                draw_line(x0, y0, c0, x1, y1, c0, false, polyline_semi);
                polyline_buf[1] = polyline_buf[2];
                polyline_count = 2;
            }
        }
        return;
    }

    if (cmd_len == 0) {
        cmd_op = (uint8_t)((val >> 24) & 0xFFu);
        if (cmd_op >= 0x40 && cmd_op <= 0x5F && (cmd_op & 0x08)) {
            polyline_active = true;
            polyline_gouraud = (cmd_op & 0x10) != 0;
            polyline_semi = (cmd_op & 0x02) != 0;
            polyline_buf[0] = val;
            polyline_count = 1;
            polyline_expected = polyline_gouraud ? 4u : 3u;
            return;
        }
        cmd_expected = gp0_param_count(cmd_op);
    }

    if (cmd_len < 16) {
        cmd_addr[cmd_len] = ram_addr;
        cmd_buf[cmd_len++] = val;
    }
    if (cmd_len >= cmd_expected) {
        exec_gp0(cmd_op);
        cmd_len = 0;
        cmd_expected = 0;
    }
}

void PsxGpu::exec_gp0(uint32_t op) {
    if (op == 0x00 || op == 0x01 || op == 0x03 || op == 0x04) return;
    if (op == 0x02) { draw_fill_rect(); return; }
    if (op == 0x80) { draw_vram_copy(); return; }
    if (op == 0xA0) {
        xfer_x = cmd_buf[1] & 0x3FFu;
        xfer_y = (cmd_buf[1] >> 16) & 0x1FFu;
        xfer_w = cmd_buf[2] & 0xFFFFu;
        xfer_h = (cmd_buf[2] >> 16) & 0xFFFFu;
        if (xfer_w == 0) xfer_w = 1024;
        if (xfer_h == 0) xfer_h = 512;
        xfer_cx = xfer_cy = 0;
        xfer_mode = VramXfer::CpuToVram;
        return;
    }
    if (op == 0xC0) {
        xfer_x = cmd_buf[1] & 0x3FFu;
        xfer_y = (cmd_buf[1] >> 16) & 0x1FFu;
        xfer_w = cmd_buf[2] & 0xFFFFu;
        xfer_h = (cmd_buf[2] >> 16) & 0xFFFFu;
        if (xfer_w == 0) xfer_w = 1024;
        if (xfer_h == 0) xfer_h = 512;
        xfer_cx = xfer_cy = 0;
        xfer_mode = VramXfer::VramToCpu;
        return;
    }
    if (op >= 0x20 && op <= 0x3F) { draw_poly((uint8_t)op); return; }
    if (op >= 0x40 && op <= 0x5F) {
        bool gour = (op & 0x10) != 0;
        bool semi = (op & 0x02) != 0;
        if (gour) {
            draw_line(sign_ext11(cmd_buf[1]) + draw_off_x, sign_ext11(cmd_buf[1] >> 16) + draw_off_y, cmd_buf[0] & 0xFFFFFFu,
                      sign_ext11(cmd_buf[3]) + draw_off_x, sign_ext11(cmd_buf[3] >> 16) + draw_off_y, cmd_buf[2] & 0xFFFFFFu,
                      true, semi);
        } else {
            draw_line(sign_ext11(cmd_buf[1]) + draw_off_x, sign_ext11(cmd_buf[1] >> 16) + draw_off_y, cmd_buf[0] & 0xFFFFFFu,
                      sign_ext11(cmd_buf[2]) + draw_off_x, sign_ext11(cmd_buf[2] >> 16) + draw_off_y, cmd_buf[0] & 0xFFFFFFu,
                      false, semi);
        }
        return;
    }
    if (op >= 0x60 && op <= 0x7F) { draw_rect((uint8_t)op); return; }
    if (op == 0xE1) {
        texpage = cmd_buf[0] & 0x3FFFu;
        tex_disable = (cmd_buf[0] & (1u << 11)) != 0;
        return;
    }
    if (op == 0xE2) { tex_window = cmd_buf[0] & 0xFFFFFu; return; }
    if (op == 0xE3) {
        draw_area_x1 = (int32_t)(cmd_buf[0] & 0x3FFu);
        draw_area_y1 = (int32_t)((cmd_buf[0] >> 10) & 0x1FFu);
        if (hw_capture_enabled && draw_area_x1 < (int32_t)std::max(320u, display_w)) {
            uint32_t s = active_hw_slot_for_y(draw_area_y1);
            if ((int32_t)s != last_draw_slot) {
                prepare_hw_slot(s);
                if (hw_slots[s].prims.empty()) {
                    hw_slots[s].origin_y = (uint32_t)draw_area_y1;
                }
                last_draw_slot = (int32_t)s;
            }
        }
        return;
    }
    if (op == 0xE4) {
        draw_area_x2 = (int32_t)(cmd_buf[0] & 0x3FFu);
        draw_area_y2 = (int32_t)((cmd_buf[0] >> 10) & 0x1FFu);
        return;
    }
    if (op == 0xE5) {
        draw_off_x = sign_ext11(cmd_buf[0] & 0x7FFu);
        draw_off_y = sign_ext11((cmd_buf[0] >> 11) & 0x7FFu);
        return;
    }
    if (op == 0xE6) {
        set_mask_bit = (cmd_buf[0] & 1u) != 0;
        check_mask_bit = (cmd_buf[0] & 2u) != 0;
        return;
    }
}

void PsxGpu::draw_fill_rect() {
    uint32_t c = cmd_buf[0] & 0xFFFFFFu;
    uint8_t cr = (uint8_t)(c & 0xFFu);
    uint8_t cg = (uint8_t)((c >> 8) & 0xFFu);
    uint8_t cb = (uint8_t)((c >> 16) & 0xFFu);
    uint16_t p = pack_rgb555((int32_t)cr, (int32_t)cg, (int32_t)cb, false);
    uint32_t x0 = cmd_buf[1] & 0x3F0u;
    uint32_t y0 = (cmd_buf[1] >> 16) & 0x1FFu;
    uint32_t w = ((cmd_buf[2] & 0x3FFu) + 0x0Fu) & ~0x0Fu;
    uint32_t h = (cmd_buf[2] >> 16) & 0x1FFu;

    bool skip_cpu_fill = false;
    if (hw_capture_enabled && x0 < 512u && w > 0 && h > 0) {
        uint32_t slot = active_hw_slot_for_y((int32_t)y0);
        if (w >= 256u && h >= 200u) {
            hw_slots[slot].prims.clear();
            hw_slots[slot].stale = false;
            hw_slots[slot].direct_vram_touched = false;
            hw_slots[slot].presented = false;
            hw_slots[slot].origin_y = y0;
        } else {
            prepare_hw_slot(slot);
        }
        int16_t fx0 = (int16_t)x0;
        int16_t fy0 = (int16_t)y0;
        int16_t fx1 = (int16_t)(x0 + w);
        int16_t fy1 = (int16_t)(y0 + h);
        PsxHwPrim pr = {};
        pr.sc_x1 = fx0; pr.sc_y1 = fy0;
        pr.sc_x2 = (int16_t)(fx1 - 1); pr.sc_y2 = (int16_t)(fy1 - 1);
        pr.flags = PSX_HW_FILL;
        pr.v[0] = { fx0, fy0, cr, cg, cb, 0, 0, 0, (float)fx0, (float)fy0, 1.0f };
        pr.v[1] = { fx1, fy0, cr, cg, cb, 0, 0, 0, (float)fx1, (float)fy0, 1.0f };
        pr.v[2] = { fx0, fy1, cr, cg, cb, 0, 0, 0, (float)fx0, (float)fy1, 1.0f };
        hw_slots[slot].prims.push_back(pr);
        pr.v[0] = { fx1, fy0, cr, cg, cb, 0, 0, 0, (float)fx1, (float)fy0, 1.0f };
        pr.v[1] = { fx1, fy1, cr, cg, cb, 0, 0, 0, (float)fx1, (float)fy1, 1.0f };
        pr.v[2] = { fx0, fy1, cr, cg, cb, 0, 0, 0, (float)fx0, (float)fy1, 1.0f };
        hw_slots[slot].prims.push_back(pr);
        if ((x0 + w) <= 320u && (disp_mode & 0x10u) == 0) {
            skip_cpu_fill = true;
        }
    }

    if (!skip_cpu_fill) {
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                put_vram_pixel(x0 + x, y0 + y, p);
            }
        }
        mark_vram_dirty(x0, y0, w, h);
    }
    draw_prims++;
}

void PsxGpu::draw_vram_copy() {
    uint32_t sx = cmd_buf[1] & 0x3FFu;
    uint32_t sy = (cmd_buf[1] >> 16) & 0x1FFu;
    uint32_t dx = cmd_buf[2] & 0x3FFu;
    uint32_t dy = (cmd_buf[2] >> 16) & 0x1FFu;
    uint32_t w = cmd_buf[3] & 0xFFFFu;
    uint32_t h = (cmd_buf[3] >> 16) & 0xFFFFu;
    if (w == 0) w = 1024;
    if (h == 0) h = 512;
    if (sx == dx && sy == dy) return;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            put_vram_pixel(dx + x, dy + y, get_vram_pixel(sx + x, sy + y));
        }
    }
    mark_vram_dirty(dx, dy, w, h);
    mark_display_vram_touched(dx, dy, w, h);
    mark_stale_slots(dx, dy, w, h);
#if ENABLE_HD_UI_TEXTURES
    psx_hd_ui::on_vram_copy(*this, dx, dy, w, h);
#endif
}

void PsxGpu::blend_pixel(int32_t x, int32_t y, uint8_t r, uint8_t g, uint8_t b, bool semi, int stp_mode, bool mask_in) {
    if (x < draw_area_x1 || x > draw_area_x2 || y < draw_area_y1 || y > draw_area_y2) return;
    if (x < 0 || x >= (int32_t)VRAM_W || y < 0 || y >= (int32_t)VRAM_H) return;

    uint16_t dst = vram[y * VRAM_W + x];
    if (check_mask_bit && (dst & 0x8000u)) return;

    int32_t fr = r, fg = g, fb = b;
    if (semi) {
        int32_t br = rgb5_to_8(dst & 0x1F);
        int32_t bg = rgb5_to_8((dst >> 5) & 0x1F);
        int32_t bb = rgb5_to_8((dst >> 10) & 0x1F);
        switch (stp_mode & 3) {
            case 0: fr = (br + fr) >> 1; fg = (bg + fg) >> 1; fb = (bb + fb) >> 1; break;
            case 1: fr = br + fr;        fg = bg + fg;        fb = bb + fb;        break;
            case 2: fr = br - fr;        fg = bg - fg;        fb = bb - fb;        break;
            case 3: fr = br + (fr >> 2); fg = bg + (fg >> 2); fb = bb + (fb >> 2); break;
        }
    }
    vram[y * VRAM_W + x] = pack_rgb555(fr, fg, fb, mask_in || set_mask_bit);
}

uint16_t PsxGpu::sample_texel(uint32_t u, uint32_t v, uint32_t tpage, uint32_t clut) const {
    uint32_t mask_x = (tex_window & 0x1Fu) << 3;
    uint32_t mask_y = ((tex_window >> 5) & 0x1Fu) << 3;
    uint32_t off_x  = ((tex_window >> 10) & 0x1Fu) << 3;
    uint32_t off_y  = ((tex_window >> 15) & 0x1Fu) << 3;
    u = (u & ~mask_x) | (off_x & mask_x);
    v = (v & ~mask_y) | (off_y & mask_y);
    u &= 0xFFu;
    v &= 0xFFu;

    uint32_t tx = (tpage & 0x0Fu) * 64u;
    uint32_t ty = ((tpage >> 4) & 0x01u) * 256u;
    uint32_t depth = (tpage >> 7) & 3u;
    uint32_t cx = (clut & 0x3Fu) * 16u;
    uint32_t cy = (clut >> 6) & 0x1FFu;

    if (depth == 0) { // 4-bit CLUT
        uint16_t w = get_vram_pixel(tx + (u >> 2), ty + v);
        uint32_t idx = (w >> ((u & 3u) * 4u)) & 0xFu;
        return get_vram_pixel(cx + idx, cy);
    } else if (depth == 1) { // 8-bit CLUT
        uint16_t w = get_vram_pixel(tx + (u >> 1), ty + v);
        uint32_t idx = (u & 1u) ? (w >> 8) : (w & 0xFFu);
        return get_vram_pixel(cx + idx, cy);
    } else { // 15-bit direct
        return get_vram_pixel(tx + u, ty + v);
    }
}

void PsxGpu::draw_rect(uint8_t op) {
    bool tex  = (op & 0x04) != 0;
    bool semi = (op & 0x02) != 0;
    bool raw  = (op & 0x01) != 0;
    uint32_t sz_mode = (op >> 3) & 3u;

    uint32_t col = cmd_buf[0] & 0xFFFFFFu;
    int32_t x0 = sign_ext11(cmd_buf[1]) + draw_off_x;
    int32_t y0 = sign_ext11(cmd_buf[1] >> 16) + draw_off_y;
    int32_t idx = 2;
    uint32_t u0 = 0, v0 = 0, clut = 0;
    if (tex) {
        u0 = cmd_buf[idx] & 0xFFu;
        v0 = (cmd_buf[idx] >> 8) & 0xFFu;
        clut = (cmd_buf[idx] >> 16) & 0xFFFFu;
        idx++;
    }
    int32_t w = 0, h = 0;
    if (sz_mode == 0) { w = cmd_buf[idx] & 0x3FFu; h = (cmd_buf[idx] >> 16) & 0x1FFu; }
    else if (sz_mode == 1) { w = h = 1; }
    else if (sz_mode == 2) { w = h = 8; }
    else { w = h = 16; }

    int stp_mode = (int)((texpage >> 5) & 3u);
    int32_t cr = (int32_t)(col & 0xFFu);
    int32_t cg = (int32_t)((col >> 8) & 0xFFu);
    int32_t cb = (int32_t)((col >> 16) & 0xFFu);

    if (hw_capture_enabled && draw_area_x1 < (int32_t)std::max(320u, display_w)) {
        if (w > 0 && h > 0) {
            uint32_t slot = select_draw_slot(y0 + h / 2);
            prepare_hw_slot(slot);
            if (hw_slots[slot].prims.size() >= 32768u) {
                hw_slots[slot].prims.clear();
                hw_slots[slot].stale = false;
            }
            if (hw_slots[slot].prims.empty()) {
                hw_slots[slot].origin_y = (uint32_t)std::max(0, draw_area_y1);
            }
            uint8_t flags = (uint8_t)((tex ? (uint32_t)PSX_HW_TEXTURED : 0u) |
                                      (raw ? (uint32_t)PSX_HW_RAW_TEX : 0u) |
                                      (semi ? (uint32_t)PSX_HW_SEMI : 0u));
            PsxHwPrim pr = {};
            pr.sc_x1 = (int16_t)draw_area_x1; pr.sc_y1 = (int16_t)draw_area_y1;
            pr.sc_x2 = (int16_t)draw_area_x2; pr.sc_y2 = (int16_t)draw_area_y2;
            pr.tpage = (uint16_t)texpage;
            pr.clut = (uint16_t)clut;
            pr.tex_window = tex_window;
            pr.flags = flags;
            int16_t rx0 = (int16_t)x0, ry0 = (int16_t)y0;
            int16_t rx1 = (int16_t)(x0 + w), ry1 = (int16_t)(y0 + h);
            int16_t tu0 = (int16_t)u0, tv0 = (int16_t)v0;
            int16_t tu1 = (int16_t)(u0 + (uint32_t)w), tv1 = (int16_t)(v0 + (uint32_t)h);
            uint8_t rr = (uint8_t)cr, gg = (uint8_t)cg, bb = (uint8_t)cb;
            pr.v[0] = { rx0, ry0, rr, gg, bb, 0, tu0, tv0, (float)rx0, (float)ry0, 1.0f };
            pr.v[1] = { rx1, ry0, rr, gg, bb, 0, tu1, tv0, (float)rx1, (float)ry0, 1.0f };
            pr.v[2] = { rx0, ry1, rr, gg, bb, 0, tu0, tv1, (float)rx0, (float)ry1, 1.0f };
            hw_slots[slot].prims.push_back(pr);
            pr.v[0] = { rx1, ry0, rr, gg, bb, 0, tu1, tv0, (float)rx1, (float)ry0, 1.0f };
            pr.v[1] = { rx1, ry1, rr, gg, bb, 0, tu1, tv1, (float)rx1, (float)ry1, 1.0f };
            pr.v[2] = { rx0, ry1, rr, gg, bb, 0, tu0, tv1, (float)rx0, (float)ry1, 1.0f };
            hw_slots[slot].prims.push_back(pr);
        }
        draw_prims++;
        return;
    }

    for (int32_t dy = 0; dy < h; ++dy) {
        for (int32_t dx = 0; dx < w; ++dx) {
            if (tex) {
                uint16_t t = sample_texel(u0 + (uint32_t)dx, v0 + (uint32_t)dy, texpage, clut);
                if (t == 0) continue; // Transparent
                int32_t tr = rgb5_to_8(t & 0x1F);
                int32_t tg = rgb5_to_8((t >> 5) & 0x1F);
                int32_t tb = rgb5_to_8((t >> 10) & 0x1F);
                if (!raw) {
                    tr = (tr * cr) >> 7;
                    tg = (tg * cg) >> 7;
                    tb = (tb * cb) >> 7;
                }
                bool do_semi = semi && ((t & 0x8000u) != 0);
                blend_pixel(x0 + dx, y0 + dy, (uint8_t)std::clamp(tr, 0, 255),
                            (uint8_t)std::clamp(tg, 0, 255), (uint8_t)std::clamp(tb, 0, 255),
                            do_semi, stp_mode, (t & 0x8000u) != 0);
            } else {
                blend_pixel(x0 + dx, y0 + dy, (uint8_t)cr, (uint8_t)cg, (uint8_t)cb, semi, stp_mode, false);
            }
        }
    }
    draw_prims++;
}

void PsxGpu::draw_triangle(
    int32_t x0, int32_t y0, uint32_t c0, int32_t u0, int32_t v0,
    int32_t x1, int32_t y1, uint32_t c1, int32_t u1, int32_t v1,
    int32_t x2, int32_t y2, uint32_t c2, int32_t u2, int32_t v2,
    bool textured, bool gouraud, bool raw_tex, bool semi,
    uint32_t tpage, uint32_t clut)
{
    int64_t area = (int64_t)(x1 - x0) * (y2 - y0) - (int64_t)(x2 - x0) * (y1 - y0);
    if (area == 0) return;
    if (area < 0) {
        std::swap(x1, x2); std::swap(y1, y2); std::swap(c1, c2); std::swap(u1, u2); std::swap(v1, v2);
        area = -area;
    }

    int32_t minx = std::max({ draw_area_x1, std::min({ x0, x1, x2 }) });
    int32_t maxx = std::min({ draw_area_x2, std::max({ x0, x1, x2 }) });
    int32_t miny = std::max({ draw_area_y1, std::min({ y0, y1, y2 }) });
    int32_t maxy = std::min({ draw_area_y2, std::max({ y0, y1, y2 }) });
    if (minx > maxx || miny > maxy) return;
    // Sanity clip against huge degenerate triangles (>1024px)
    if (maxx - minx > 1024 || maxy - miny > 512) return;

    int32_t r0 = (int32_t)(c0 & 0xFFu), g0 = (int32_t)((c0 >> 8) & 0xFFu), b0 = (int32_t)((c0 >> 16) & 0xFFu);
    int32_t r1 = (int32_t)(c1 & 0xFFu), g1 = (int32_t)((c1 >> 8) & 0xFFu), b1 = (int32_t)((c1 >> 16) & 0xFFu);
    int32_t r2 = (int32_t)(c2 & 0xFFu), g2 = (int32_t)((c2 >> 8) & 0xFFu), b2 = (int32_t)((c2 >> 16) & 0xFFu);
    int stp_mode = (int)((tpage >> 5) & 3u);

    // PS1 top-left fill rule (Y-down screen coords, CW winding after area > 0 swap).
    // Prevents adjacent triangles/quads from double-drawing or sampling 1 texel outside UVs.
    auto is_top_left = [](int32_t ax, int32_t ay, int32_t bx, int32_t by) -> bool {
        return (ay == by && bx > ax) || (by < ay);
    };
    const int64_t bias0 = is_top_left(x1, y1, x2, y2) ? 0 : -1;
    const int64_t bias1 = is_top_left(x2, y2, x0, y0) ? 0 : -1;
    const int64_t bias2 = is_top_left(x0, y0, x1, y1) ? 0 : -1;

    for (int32_t y = miny; y <= maxy; ++y) {
        for (int32_t x = minx; x <= maxx; ++x) {
            int64_t w0 = (int64_t)(x1 - x) * (y2 - y) - (int64_t)(x2 - x) * (y1 - y);
            int64_t w1 = (int64_t)(x2 - x) * (y0 - y) - (int64_t)(x0 - x) * (y2 - y);
            int64_t w2 = area - w0 - w1;
            if (w0 + bias0 < 0 || w1 + bias1 < 0 || w2 + bias2 < 0) continue;

            int32_t cr, cg, cb;
            if (gouraud) {
                cr = (int32_t)((w0 * r0 + w1 * r1 + w2 * r2) / area);
                cg = (int32_t)((w0 * g0 + w1 * g1 + w2 * g2) / area);
                cb = (int32_t)((w0 * b0 + w1 * b1 + w2 * b2) / area);
            } else {
                cr = r0; cg = g0; cb = b0;
            }

            if (textured) {
                uint32_t u = (uint32_t)((w0 * u0 + w1 * u1 + w2 * u2) / area);
                uint32_t v = (uint32_t)((w0 * v0 + w1 * v1 + w2 * v2) / area);
                uint16_t t = sample_texel(u, v, tpage, clut);
                if (t == 0) continue;
                int32_t tr = rgb5_to_8(t & 0x1F);
                int32_t tg = rgb5_to_8((t >> 5) & 0x1F);
                int32_t tb = rgb5_to_8((t >> 10) & 0x1F);
                if (!raw_tex) {
                    tr = (tr * cr) >> 7;
                    tg = (tg * cg) >> 7;
                    tb = (tb * cb) >> 7;
                }
                bool do_semi = semi && ((t & 0x8000u) != 0);
                blend_pixel(x, y, (uint8_t)std::clamp(tr, 0, 255),
                            (uint8_t)std::clamp(tg, 0, 255), (uint8_t)std::clamp(tb, 0, 255),
                            do_semi, stp_mode, (t & 0x8000u) != 0);
            } else {
                blend_pixel(x, y, (uint8_t)std::clamp(cr, 0, 255),
                            (uint8_t)std::clamp(cg, 0, 255), (uint8_t)std::clamp(cb, 0, 255),
                            semi, stp_mode, false);
            }
        }
    }
    draw_prims++;
}

void PsxGpu::draw_poly(uint8_t op) {
    bool quad = (op & 0x08) != 0;
    bool tex  = (op & 0x04) != 0;
    bool gour = (op & 0x10) != 0;
    bool semi = (op & 0x02) != 0;
    bool raw  = (op & 0x01) != 0;

    int32_t vx[4] = {}, vy[4] = {}, vu[4] = {}, vv[4] = {};
    int32_t raw_sx[4] = {}, raw_sy[4] = {};
    uint32_t vc[4] = {};
    uint32_t xy_word[4] = {};
    uint32_t xy_addr[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    uint32_t clut = 0, tpage = texpage;

    uint32_t idx = 0;
    int count = quad ? 4 : 3;
    for (int i = 0; i < count; ++i) {
        if (i == 0 || gour) {
            vc[i] = cmd_buf[idx++] & 0xFFFFFFu;
        } else {
            vc[i] = vc[0];
        }
        xy_addr[i] = cmd_addr[idx];
        uint32_t xy = cmd_buf[idx++];
        xy_word[i] = xy;
        raw_sx[i] = sign_ext11(xy);
        raw_sy[i] = sign_ext11(xy >> 16);
        vx[i] = raw_sx[i] + draw_off_x;
        vy[i] = raw_sy[i] + draw_off_y;
        if (tex) {
            uint32_t uv = cmd_buf[idx++];
            vu[i] = (int32_t)(uv & 0xFFu);
            vv[i] = (int32_t)((uv >> 8) & 0xFFu);
            if (i == 0) clut = (uv >> 16) & 0xFFFFu;
            else if (i == 1) {
                tpage = (uv >> 16) & 0xFFFFu;
                texpage = (texpage & ~0x9FFu) | (tpage & 0x9FFu);
            }
        }
    }

    if (hw_capture_enabled && draw_area_x1 < (int32_t)std::max(320u, display_w)) {
        int32_t avg_y = (vy[0] + vy[1] + vy[2] + (quad ? vy[3] : 0)) / count;
        uint32_t slot = select_draw_slot(avg_y);
        prepare_hw_slot(slot);
        if (hw_slots[slot].prims.size() >= 32768u) {
            hw_slots[slot].prims.clear();
            hw_slots[slot].stale = false;
        }
        if (hw_slots[slot].prims.empty()) {
            hw_slots[slot].origin_y = (uint32_t)std::max(0, draw_area_y1);
        }

        // Validate PGXP subpixel coordinates + depth across ALL vertices of this polygon.
        PgxpVert pv[4];
        bool use_pgxp = false;
        if (pgxp && pgxp->enabled) {
            bool all_ok = true;
            float min_z = 1e30f, max_z = 0.0f;
            for (int i = 0; i < count; ++i) {
                if (!pgxp->lookup_ram(xy_addr[i], xy_word[i], pv[i]) ||
                    pv[i].z <= 1.0f || pv[i].z >= 500000.0f ||
                    std::fabs(pv[i].x - (float)raw_sx[i]) > 2.5f ||
                    std::fabs(pv[i].y - (float)raw_sy[i]) > 2.5f) {
                    all_ok = false;
                    break;
                }
                if (pv[i].z < min_z) min_z = pv[i].z;
                if (pv[i].z > max_z) max_z = pv[i].z;
            }
            if (all_ok && max_z <= min_z * 256.0f) {
                use_pgxp = true;
                pgxp->stat_poly_pgxp++;
            } else {
                pgxp->stat_poly_fallback++;
            }
        }

        uint8_t flags = (uint8_t)((tex ? (uint32_t)PSX_HW_TEXTURED : 0u) |
                                  (gour ? (uint32_t)PSX_HW_GOURAUD : 0u) |
                                  (raw ? (uint32_t)PSX_HW_RAW_TEX : 0u) |
                                  (semi ? (uint32_t)PSX_HW_SEMI : 0u) |
                                  (use_pgxp ? (uint32_t)PSX_HW_PGXP : 0u));
        auto make_v = [&](int i) -> PsxHwVert {
            return PsxHwVert{
                (int16_t)vx[i], (int16_t)vy[i],
                (uint8_t)(vc[i] & 0xFFu), (uint8_t)((vc[i] >> 8) & 0xFFu), (uint8_t)((vc[i] >> 16) & 0xFFu),
                0, (int16_t)vu[i], (int16_t)vv[i],
                use_pgxp ? (pv[i].x + (float)draw_off_x) : (float)vx[i],
                use_pgxp ? (pv[i].y + (float)draw_off_y) : (float)vy[i],
                use_pgxp ? pv[i].z : 1.0f
            };
        };
        PsxHwPrim pr = {};
        pr.sc_x1 = (int16_t)draw_area_x1; pr.sc_y1 = (int16_t)draw_area_y1;
        pr.sc_x2 = (int16_t)draw_area_x2; pr.sc_y2 = (int16_t)draw_area_y2;
        pr.tpage = (uint16_t)texpage;
        pr.clut = (uint16_t)clut;
        pr.tex_window = tex_window;
        pr.flags = flags;
        pr.v[0] = make_v(0);
        pr.v[1] = make_v(1);
        pr.v[2] = make_v(2);
        if (use_pgxp) hw_slots[slot].camera = camera; // what this list was drawn with
        hw_slots[slot].prims.push_back(pr);
        if (quad) {
            pr.v[0] = make_v(1);
            pr.v[1] = make_v(2);
            pr.v[2] = make_v(3);
            if (use_pgxp) hw_slots[slot].camera = camera; // what this list was drawn with
            hw_slots[slot].prims.push_back(pr);
        }
        draw_prims++;
        return;
    }

    draw_triangle(vx[0], vy[0], vc[0], vu[0], vv[0],
                  vx[1], vy[1], vc[1], vu[1], vv[1],
                  vx[2], vy[2], vc[2], vu[2], vv[2],
                  tex, gour, raw, semi, tpage, clut);
    if (quad) {
        draw_triangle(vx[1], vy[1], vc[1], vu[1], vv[1],
                      vx[2], vy[2], vc[2], vu[2], vv[2],
                      vx[3], vy[3], vc[3], vu[3], vv[3],
                      tex, gour, raw, semi, tpage, clut);
    }
}

void PsxGpu::draw_line(int32_t x0, int32_t y0, uint32_t c0, int32_t x1, int32_t y1, uint32_t c1, bool gouraud, bool semi) {
    if (hw_capture_enabled && draw_area_x1 < (int32_t)std::max(320u, display_w)) {
        uint32_t slot = select_draw_slot((y0 + y1) / 2);
        prepare_hw_slot(slot);
        if (hw_slots[slot].prims.size() >= 32768u) {
            hw_slots[slot].prims.clear();
            hw_slots[slot].stale = false;
        }
        if (hw_slots[slot].prims.empty()) {
            hw_slots[slot].origin_y = (uint32_t)std::max(0, draw_area_y1);
        }
        int32_t dx = x1 - x0;
        int32_t dy = y1 - y0;
        int32_t ox = (std::abs(dy) >= std::abs(dx)) ? 1 : 0;
        int32_t oy = (ox == 0) ? 1 : 0;
        uint8_t r0 = (uint8_t)(c0 & 0xFFu), g0 = (uint8_t)((c0 >> 8) & 0xFFu), b0 = (uint8_t)((c0 >> 16) & 0xFFu);
        uint8_t r1 = gouraud ? (uint8_t)(c1 & 0xFFu) : r0;
        uint8_t g1 = gouraud ? (uint8_t)((c1 >> 8) & 0xFFu) : g0;
        uint8_t b1 = gouraud ? (uint8_t)((c1 >> 16) & 0xFFu) : b0;
        PsxHwPrim pr = {};
        pr.sc_x1 = (int16_t)draw_area_x1; pr.sc_y1 = (int16_t)draw_area_y1;
        pr.sc_x2 = (int16_t)draw_area_x2; pr.sc_y2 = (int16_t)draw_area_y2;
        pr.tpage = (uint16_t)texpage;
        pr.tex_window = tex_window;
        pr.flags = (uint8_t)((gouraud ? (uint32_t)PSX_HW_GOURAUD : 0u) |
                             (semi ? (uint32_t)PSX_HW_SEMI : 0u));
        pr.v[0] = { (int16_t)x0, (int16_t)y0, r0, g0, b0, 0, 0, 0, (float)x0, (float)y0, 1.0f };
        pr.v[1] = { (int16_t)x1, (int16_t)y1, r1, g1, b1, 0, 0, 0, (float)x1, (float)y1, 1.0f };
        pr.v[2] = { (int16_t)(x0 + ox), (int16_t)(y0 + oy), r0, g0, b0, 0, 0, 0, (float)(x0 + ox), (float)(y0 + oy), 1.0f };
        hw_slots[slot].prims.push_back(pr);
        pr.v[0] = { (int16_t)x1, (int16_t)y1, r1, g1, b1, 0, 0, 0, (float)x1, (float)y1, 1.0f };
        pr.v[1] = { (int16_t)(x1 + ox), (int16_t)(y1 + oy), r1, g1, b1, 0, 0, 0, (float)(x1 + ox), (float)(y1 + oy), 1.0f };
        pr.v[2] = { (int16_t)(x0 + ox), (int16_t)(y0 + oy), r0, g0, b0, 0, 0, 0, (float)(x0 + ox), (float)(y0 + oy), 1.0f };
        hw_slots[slot].prims.push_back(pr);
        draw_prims++;
        return;
    }

    int32_t dx = std::abs(x1 - x0);
    int32_t dy = std::abs(y1 - y0);
    int32_t steps = std::max(dx, dy);
    if (steps == 0) {
        blend_pixel(x0, y0, (uint8_t)(c0 & 0xFF), (uint8_t)((c0 >> 8) & 0xFF), (uint8_t)((c0 >> 16) & 0xFF), semi, (int)((texpage >> 5) & 3), false);
        return;
    }
    if (steps > 1024) steps = 1024;
    int32_t r0 = (int32_t)(c0 & 0xFF), g0 = (int32_t)((c0 >> 8) & 0xFF), b0 = (int32_t)((c0 >> 16) & 0xFF);
    int32_t r1 = (int32_t)(c1 & 0xFF), g1 = (int32_t)((c1 >> 8) & 0xFF), b1 = (int32_t)((c1 >> 16) & 0xFF);
    for (int32_t i = 0; i <= steps; ++i) {
        int32_t x = x0 + (x1 - x0) * i / steps;
        int32_t y = y0 + (y1 - y0) * i / steps;
        uint8_t r = (uint8_t)(gouraud ? (r0 + (r1 - r0) * i / steps) : r0);
        uint8_t g = (uint8_t)(gouraud ? (g0 + (g1 - g0) * i / steps) : g0);
        uint8_t b = (uint8_t)(gouraud ? (b0 + (b1 - b0) * i / steps) : b0);
        blend_pixel(x, y, r, g, b, semi, (int)((texpage >> 5) & 3), false);
    }
    draw_prims++;
}

void PsxGpu::dma_write(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr) {
    uint32_t sync_mode = (chcr >> 9) & 3u;
    bool to_gpu = (chcr & 1u) != 0;
    // DMA addresses translate exactly as CPU ones do: the 8 MB mirrors of the 2 MB RAM (the
    // game's stack lives there) must not land in the extended packet memory.
    const uint32_t addr_mask = 0x007FFFFCu;
    auto at = [&](uint32_t a) {
        uint32_t off = 0;
        psx_ram_map(a & addr_mask, ctx.ext_ram_enabled, off);
        return off;
    };

    if (sync_mode == 2) { // Linked-list (Ordering Table)
        uint32_t addr = madr & addr_mask;
        int guard = 0;
        while (guard++ < 131072) {
            uint32_t header = psx_le32_read(&ctx.ram[at(addr)]);
            uint32_t count = header >> 24;
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t waddr = at(addr + 4u + i * 4u);
                uint32_t w = psx_le32_read(&ctx.ram[waddr]);
                write_gp0_addr(w, waddr);
            }
            if ((header & 0x00800000u) != 0) break;
            addr = header & addr_mask;
            if (addr == 0x00FFFFFFu) break;
        }
    } else { // Block transfer
        uint32_t bs = bcr & 0xFFFFu;
        uint32_t ba = (bcr >> 16) & 0xFFFFu;
        uint32_t words = (ba == 0) ? bs : bs * ba;
        uint32_t addr = madr & addr_mask;
        for (uint32_t i = 0; i < words; ++i) {
            if (to_gpu) {
                write_gp0_addr(psx_le32_read(&ctx.ram[at(addr)]), at(addr));
            } else {
                psx_le32_write(&ctx.ram[at(addr)], read_gpuread());
                if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_invalidate_word(at(addr) >> 2);
            }
            addr = (addr + 4u) & addr_mask;
        }
    }
}

void PsxGpu::render_display_rgba() {
    update_display_dims();
    uint32_t w = display_w;
    uint32_t h = display_h;
    bool is_24bit = (disp_mode & 0x10u) != 0;

    display_rgba.resize(w * h);

    if (display_disabled) {
        std::fill(display_rgba.begin(), display_rgba.end(), 0xFF000000u);
        return;
    }

    // Read VRAM either in 15-bit RGB555 or 24-bit packed RGB888 (used by .STR FMVs!)
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t vy = ((uint32_t)disp_start_y + y) & 511u;
        if (is_24bit) {
            const uint8_t* row_bytes = reinterpret_cast<const uint8_t*>(&vram[vy * VRAM_W]);
            // Note: VRAM is host-endian uint16_t; extract exact LE byte stream for 24-bit mode
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t byte_off = (uint32_t)disp_start_x * 2u + x * 3u;
                auto get_b = [&](uint32_t bo) -> uint8_t {
                    uint32_t px = (bo >> 1) & 1023u;
                    uint16_t hw = vram[vy * VRAM_W + px];
                    return (bo & 1u) ? (uint8_t)(hw >> 8) : (uint8_t)(hw & 0xFFu);
                };
                (void)row_bytes;
                uint8_t r = get_b(byte_off + 0);
                uint8_t g = get_b(byte_off + 1);
                uint8_t b = get_b(byte_off + 2);
                display_rgba[y * w + x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            }
        } else {
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t vx = ((uint32_t)disp_start_x + x) & 1023u;
                uint16_t p = vram[vy * VRAM_W + vx];
                uint8_t r = rgb5_to_8(p & 0x1F);
                uint8_t g = rgb5_to_8((p >> 5) & 0x1F);
                uint8_t b = rgb5_to_8((p >> 10) & 0x1F);
                display_rgba[y * w + x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            }
        }
    }
}

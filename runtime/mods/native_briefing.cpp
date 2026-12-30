// Holds the mission briefing until the player confirms. The stage loads in an instant here, so
// the objectives would otherwise flash by. Runs when the game's stage load returns, with the
// briefing still on screen.
#include "mods/tenchu_enhancements.h"

#include "cpu/psx_context.h"
#include "cpu/psx_io.h"
#include "gpu/psx_gpu.h"
#include "mod_main.h"
#include "platform/pal.h"


namespace {

// 5x7 glyphs for the one message, one byte per row, bit 4 = leftmost pixel.
struct Glyph {
    char c;
    uint8_t rows[7];
};
const Glyph kGlyphs[] = {
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'c', { 0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E } },
    { 'e', { 0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E } },
    { 'i', { 0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E } },
    { 'n', { 0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11 } },
    { 'o', { 0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E } },
    { 'r', { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10 } },
    { 's', { 0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E } },
    { 't', { 0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06 } },
    { 'u', { 0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D } },
};

// Flat rectangle on the displayed picture (GP0 0x60).
void rect(PsxGpu& gpu, int x, int y, int w, int h, uint32_t bgr) {
    gpu.write_gp0(0x60000000u | bgr);
    gpu.write_gp0(((uint32_t)y << 16) | (uint32_t)x);
    gpu.write_gp0(((uint32_t)h << 16) | (uint32_t)w);
}

void set_area(PsxGpu& gpu, int x1, int y1, int x2, int y2, int ox, int oy) {
    gpu.write_gp0(0xE3000000u | ((uint32_t)y1 << 10) | (uint32_t)x1);
    gpu.write_gp0(0xE4000000u | ((uint32_t)y2 << 10) | (uint32_t)x2);
    gpu.write_gp0(0xE5000000u | (((uint32_t)oy & 0x7FFu) << 11) | ((uint32_t)ox & 0x7FFu));
}

// The Xbox renderer draws its own glossy A button over the small letter drawn underneath.
void add_quad(PsxGpu& gpu, uint16_t what, int x, int y, int w, int h) {
    if (!gpu.hw_capture_enabled) return;
    PsxHwSlot& slot = gpu.hw_slots[gpu.active_hw_slot_for_y(gpu.disp_start_y)];
    PsxHwPrim p = {};
    p.flags = PSX_HW_TEXTURED | PSX_HW_BADGE;
    p.clut = what; // 0 = the A button, 5 = the prompt in the HD font (mod)
    p.sc_x1 = (int16_t)gpu.disp_start_x;
    p.sc_y1 = (int16_t)gpu.disp_start_y;
    p.sc_x2 = (int16_t)(gpu.disp_start_x + 319);
    p.sc_y2 = (int16_t)(gpu.disp_start_y + 239);
    const int left = gpu.disp_start_x + x, top = gpu.disp_start_y + y;
    const int corner[2][3][2] = { { { 0, 0 }, { 1, 0 }, { 0, 1 } }, { { 1, 0 }, { 0, 1 }, { 1, 1 } } };
    for (const auto& tri : corner) {
        for (int i = 0; i < 3; ++i) {
            p.v[i].x = (int16_t)(left + tri[i][0] * w);
            p.v[i].y = (int16_t)(top + tri[i][1] * h);
            p.v[i].u = (uint8_t)tri[i][0];
            p.v[i].v = (uint8_t)tri[i][1];
        }
        slot.prims.push_back(p);
    }
}

void draw_prompt(PsxGpu& gpu) {
    const int ax1 = gpu.draw_area_x1, ay1 = gpu.draw_area_y1, ax2 = gpu.draw_area_x2, ay2 = gpu.draw_area_y2;
    const int ox = gpu.draw_off_x, oy = gpu.draw_off_y;
    const int left = gpu.disp_start_x, top = gpu.disp_start_y;
    set_area(gpu, left, top, left + 319, top + 239, left, top);

    static const char kText[] = "Press A to continue";
    constexpr int kButtonAt = 6; // index of the A, drawn as the button
    const int width = (int)(sizeof(kText) - 1) * 6 - 1;
    int x = 244 - width / 2; // centred under the logo, where "Now Loading" appears
    const int y = 219;
    for (const char* p = kText; *p; ++p, x += 6) {
        for (const Glyph& g : kGlyphs) {
            if (g.c != *p) continue;
            for (int row = 0; row < 7; ++row) {
                for (int col = 0; col < 5; ++col) {
                    if (g.rows[row] & (0x10 >> col)) rect(gpu, x + col, y + row, 1, 1, 0xC8E8FFu);
                }
            }
        }
    }
    const int start = 244 - width / 2;
#if TENCHU_MOD_HD_TEXT
    add_quad(gpu, 5, start - 2, y - 3, 117, 13); // psx_hd_ui::kPromptW x kPromptH
#endif
    add_quad(gpu, 0, start + kButtonAt * 6 - 4, y - 3, 13, 13);
    set_area(gpu, ax1, ay1, ax2, ay2, ox, oy);
}

// Waits for a fresh press and its release, so the confirmation does not also act in the stage.
void wait_for_confirm(PsxContext& ctx) {
    bool was_down = true, pressed = false;
    while (!ctx.stop_requested) {
        ctx.r[4] = 0;
        mod_main::fn_8007A248(ctx); // VSync(0)
        if (ctx.need_unwind()) return;
        const bool down = (ctx.pad->buttons & PSX_BTN_CROSS) != 0;
        if (pressed && !down) return;
        if (down && !was_down) pressed = true;
        was_down = down;
    }
}

} // namespace

bool tenchu_briefing_hook(PsxContext& ctx) {
    static bool inside = false; // the original re-enters this hook
    if (inside || !ctx.gpu || !ctx.pad) return false;
    inside = true;
    mod_main::fn_800399F4(ctx); // load the stage
    inside = false;
    if (ctx.need_unwind()) return true;

    const uint32_t result = ctx.r[2], ra = ctx.r[31];
    draw_prompt(*ctx.gpu);
    wait_for_confirm(ctx);
    ctx.r[2] = result;
    ctx.r[31] = ra;
    return true;
}

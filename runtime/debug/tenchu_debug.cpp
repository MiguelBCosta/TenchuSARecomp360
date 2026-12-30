#include "debug/tenchu_debug.h"

#if TENCHU_DEBUG_MENU

#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "cpu/psx_io.h"
#include "gpu/psx_gpu.h"
#include "platform/pal.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kPlayerPtrAddr = 0x80088044u;   // player actor pointer
constexpr uint32_t kActorTable    = 0x800BC410u;   // active actor pointers
constexpr uint32_t kNumActorsAddr = 0x800953CCu;   // int16 actor count
constexpr uint16_t kOpenCombo     = PSX_BTN_L1 | PSX_BTN_R1 | PSX_BTN_SELECT;

struct DebugState {
    bool open = false;
    bool immortal = false;
    bool one_hit = false;
    int  cursor = 0;
    uint16_t prev_raw = 0;
    uint32_t serial = 0;       // bumped on every visible state change (forces a redraw)
    int16_t max_hp = 100;
};
DebugState g;

constexpr int kItemCount = 4; // IMMORTAL, ONE HIT KILL, ALL ITEMS, CLOSE

// Inventory inside the player actor: one count byte per item, in icon order
// (0 = grappling hook, 255 = endless).
constexpr uint32_t kItemCountsOffset = 0xB4u;
constexpr int kItemKinds = 20;


bool valid_ptr(uint32_t a) {
    if (a == 0u) return false;
    const uint32_t seg = a >> 29;
    if (seg != 0u && seg != 4u && seg != 5u) return false;
    return (a & 0x1FFFFFFFu) < 0x00200000u;
}

void give_all_items(PsxContext& ctx) {
    const uint32_t player = psx_read32(ctx, kPlayerPtrAddr);
    if (!valid_ptr(player)) return;
    for (int i = 1; i < kItemKinds; ++i) psx_write8(ctx, player + kItemCountsOffset + (uint32_t)i, 20u);
    pal_log("[DEBUG] all items granted\n");
}

void apply_cheats(PsxContext& ctx) {
    if (!g.immortal && !g.one_hit) return;
    const uint32_t player = psx_read32(ctx, kPlayerPtrAddr);
    if (!valid_ptr(player)) return;

    if (g.immortal) {
        const int16_t hp = (int16_t)psx_read16(ctx, player + 8u);
        if (hp > g.max_hp && hp < 1000) g.max_hp = hp;
        if (hp > 0 && hp < g.max_hp) psx_write16(ctx, player + 8u, (uint16_t)g.max_hp);
    }
    if (g.one_hit) {
        int32_t n = (int32_t)(int16_t)psx_read16(ctx, kNumActorsAddr);
        if (n < 0) n = 0;
        if (n > 40) n = 40;
        for (int32_t i = 0; i < n; ++i) {
            const uint32_t a = psx_read32(ctx, kActorTable + (uint32_t)i * 4u);
            if (a == player || !valid_ptr(a)) continue;
            const int16_t type = (int16_t)psx_read16(ctx, a + 2u);
            const int16_t hp = (int16_t)psx_read16(ctx, a + 8u);
            if (type == 0x11) continue;
            if (hp > 1) psx_write16(ctx, a + 8u, 1u);
        }
    }
}

// ---- 5x7 font (rows top->bottom, 5 bits each, MSB = left column) ----------------------
struct Glyph { char c; uint8_t rows[7]; };
const Glyph kFont[] = {
    {'A',{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}}, {'B',{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C',{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}}, {'D',{0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}},
    {'E',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}}, {'F',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
    {'G',{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}}, {'H',{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'I',{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}}, {'J',{0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
    {'K',{0x11,0x12,0x14,0x18,0x14,0x12,0x11}}, {'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M',{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}}, {'N',{0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O',{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'P',{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
    {'Q',{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}}, {'R',{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'S',{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}}, {'T',{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U',{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'V',{0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'W',{0x11,0x11,0x11,0x15,0x15,0x15,0x0A}}, {'X',{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
    {'Y',{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}}, {'Z',{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
    {'0',{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}}, {'1',{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
    {'2',{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}}, {'3',{0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
    {'4',{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}}, {'5',{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6',{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}}, {'7',{0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8',{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}}, {'9',{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {':',{0x00,0x04,0x00,0x00,0x00,0x04,0x00}}, {'-',{0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {'/',{0x01,0x01,0x02,0x04,0x08,0x10,0x10}}, {'+',{0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
    {'>',{0x10,0x08,0x04,0x02,0x04,0x08,0x10}}, {'.',{0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
};

const Glyph* find_glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (const Glyph& gl : kFont) if (gl.c == c) return &gl;
    return nullptr;
}

struct Overlay {
    PsxGpu& gpu;
    std::vector<PsxHwPrim>& out;
    int ox, oy; // VRAM origin of the visible display area
    int sc;     // pixel scale

    void rect(int x, int y, int w, int h, uint8_t r, uint8_t gr, uint8_t b, bool semi) {
        if (w <= 0 || h <= 0) return;
        PsxHwPrim p = {};
        p.sc_x1 = (int16_t)ox; p.sc_y1 = (int16_t)oy;
        p.sc_x2 = (int16_t)(ox + (int)gpu.display_w - 1);
        p.sc_y2 = (int16_t)(oy + (int)gpu.display_h - 1);
        p.flags = semi ? (uint8_t)PSX_HW_SEMI : 0u;
        p.tpage = 0; // semi mode 0 = 0.5*B + 0.5*F
        const int16_t x0 = (int16_t)(ox + x), y0 = (int16_t)(oy + y);
        const int16_t x1 = (int16_t)(x0 + w), y1 = (int16_t)(y0 + h);
        const int16_t xs[4] = { x0, x1, x0, x1 };
        const int16_t ys[4] = { y0, y0, y1, y1 };
        const int tri[2][3] = { {0, 1, 2}, {1, 3, 2} };
        for (int t = 0; t < 2; ++t) {
            PsxHwPrim q = p;
            for (int i = 0; i < 3; ++i) {
                q.v[i].x = xs[tri[t][i]]; q.v[i].y = ys[tri[t][i]];
                q.v[i].r = r; q.v[i].g = gr; q.v[i].b = b;
            }
            out.push_back(q);
        }
    }

    void text(int x, int y, const char* s, uint8_t r, uint8_t gr, uint8_t b) {
        for (; *s; ++s, x += 6 * sc) {
            const Glyph* gl = find_glyph(*s);
            if (!gl) continue;
            for (int row = 0; row < 7; ++row) {
                int col = 0;
                while (col < 5) { // merge horizontal runs
                    if (!((gl->rows[row] >> (4 - col)) & 1)) { ++col; continue; }
                    int run = 0;
                    while (col + run < 5 && ((gl->rows[row] >> (4 - (col + run))) & 1)) ++run;
                    rect(x + col * sc, y + row * sc, run * sc, sc, r, gr, b, false);
                    col += run;
                }
            }
        }
    }
};

} // namespace

void tenchu_debug_update(PsxContext& ctx) {
    if (!ctx.pad) return;
    const uint16_t raw = ctx.pad->buttons;
    const uint16_t pressed = (uint16_t)(raw & ~g.prev_raw);
    const uint32_t old_serial = g.serial;
    g.prev_raw = raw;

    if ((raw & kOpenCombo) == kOpenCombo && (pressed & kOpenCombo) != 0) {
        g.open = !g.open;
        g.cursor = 0;
        g.serial++;
    } else if (g.open) {
        if (pressed & PSX_BTN_UP)   { g.cursor = (g.cursor + kItemCount - 1) % kItemCount; g.serial++; }
        if (pressed & PSX_BTN_DOWN) { g.cursor = (g.cursor + 1) % kItemCount; g.serial++; }
        if (pressed & PSX_BTN_CROSS) {
            if (g.cursor == 0) g.immortal = !g.immortal;
            else if (g.cursor == 1) g.one_hit = !g.one_hit;
            else if (g.cursor == 2) give_all_items(ctx);
            else g.open = false;
            g.serial++;
        }
        if (pressed & (PSX_BTN_CIRCLE | PSX_BTN_START)) { g.open = false; g.serial++; }
    }

    if (g.serial != old_serial) { // log state changes only, not every VBlank
        const uint32_t pl = psx_read32(ctx, kPlayerPtrAddr);
        pal_log("[DEBUG] open=%d immortal=%d onehit=%d player_hp=%d\n", g.open, g.immortal, g.one_hit, valid_ptr(pl) ? (int)(int16_t)psx_read16(ctx, pl + 8u) : -1);
    }

    if (g.open) ctx.pad->buttons = 0; // menu owns the pad: the game sees no input
    apply_cheats(ctx);
}

size_t tenchu_debug_overlay_push(PsxContext& ctx) {
    PsxGpu* gpu = ctx.gpu;
    if (!gpu || !gpu->hw_capture_enabled || gpu->display_disabled) return kNoOverlay;
    if (!g.open && !g.immortal && !g.one_hit) return kNoOverlay;

    const uint32_t slot_idx = gpu->active_hw_slot_for_y(gpu->disp_start_y);
    PsxHwSlot& slot = gpu->hw_slots[slot_idx];
    const size_t saved = slot.prims.size();

    Overlay o{ *gpu, slot.prims, gpu->disp_start_x, gpu->disp_start_y,
               (gpu->display_w >= 512u) ? 2 : 1 };
    const int sc = o.sc;
    const int cw = 6 * sc, lh = 10 * sc;

    if (!g.open) {
        // Small status tag in the top-left corner while cheats are active.
        char tag[40];
        std::snprintf(tag, sizeof(tag), "DBG%s%s", g.immortal ? " GOD" : "", g.one_hit ? " OHK" : "");
        const int w = (int)std::strlen(tag) * cw + 4 * sc;
        o.rect(2 * sc, 2 * sc, w, 9 * sc, 0, 0, 0, true);
        o.text(4 * sc, 3 * sc, tag, 255, 220, 60);
    } else {
        const int pw = 34 * cw, ph = 8 * lh + 6 * sc;
        const int px = ((int)gpu->display_w - pw) / 2;
        const int py = ((int)gpu->display_h - ph) / 2;
        o.rect(px, py, pw, ph, 0, 0, 0, true);
        o.rect(px, py, pw, 2 * sc, 255, 220, 60, false);
        o.text(px + 4 * sc, py + 4 * sc, "DEBUG MENU", 255, 220, 60);

        const char* names[kItemCount] = { "IMORTAL", "MATAR COM 1 HIT", "LIBERAR TODOS OS ITENS", "FECHAR" };
        const bool on[kItemCount] = { g.immortal, g.one_hit, false, false };
        for (int i = 0; i < kItemCount; ++i) {
            const int y = py + 4 * sc + (2 + i) * lh;
            const bool sel = (i == g.cursor);
            if (sel) o.rect(px + 2 * sc, y - sc, pw - 4 * sc, lh - sc, 60, 60, 160, false);
            char line[48];
            if (i < 2) std::snprintf(line, sizeof(line), "%s%s: %s", sel ? "> " : "  ", names[i], on[i] ? "ON" : "OFF");
            else       std::snprintf(line, sizeof(line), "%s%s", sel ? "> " : "  ", names[i]);
            if (i < 2 && on[i]) o.text(px + 4 * sc, y, line, 90, 255, 90);
            else                o.text(px + 4 * sc, y, line, 255, 255, 255);
        }
        o.text(px + 4 * sc, py + 4 * sc + 7 * lh, "CIMA/BAIXO  X:ALTERNAR  O:FECHAR", 170, 170, 170);
    }

    // Degenerate prims so frame de-duplication (prim-count signature) sees every state change.
    const int pad_n = 1 + (int)(g.serial & 1u);
    for (int i = 0; i < pad_n; ++i) {
        PsxHwPrim d = {};
        d.sc_x1 = d.sc_x2 = (int16_t)o.ox; d.sc_y1 = d.sc_y2 = (int16_t)o.oy;
        slot.prims.push_back(d);
    }
    return saved;
}

void tenchu_debug_overlay_pop(PsxContext& ctx, size_t saved_count) {
    PsxGpu* gpu = ctx.gpu;
    if (!gpu || saved_count == kNoOverlay) return;
    const uint32_t slot_idx = gpu->active_hw_slot_for_y(gpu->disp_start_y);
    PsxHwSlot& slot = gpu->hw_slots[slot_idx];
    if (slot.prims.size() > saved_count) slot.prims.resize(saved_count);
}

#endif // TENCHU_DEBUG_MENU


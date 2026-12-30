// Replaces Sony's controller library (libpad), which the game links into SLUS, MENU, MAIN and
// ENDING and which talked to the serial port byte by byte, about 60 accesses per frame. The
// host already reads the controller; these functions only hand it to the game.
//
// Port 1 answers as a digital pad with a DualShock's two motors, port 2 is empty. The game
// then writes its own vibration every frame into the buffer it hands to PadSetAct.
#include "mods/tenchu_enhancements.h"

#include "bios/psx_bios.h"
#include "cpu/psx_context.h"
#include "cpu/psx_io.h"
#include "cpu/psx_mem.h"

namespace {

struct PadLibrary {
    uint32_t start, stop, get_state, info_mode, set_act_align, set_main_mode, set_act, init_direct;
};

const PadLibrary kSlus = { 0x80040FF4u, 0x80041014u, 0x80041080u, 0x80041140u,
                           0x800413B4u, 0x800413ECu, 0x80041434u, 0x80042FA4u };
const PadLibrary kMenu = { 0x8004C1C8u, 0x8004C1E8u, 0x8004C254u, 0x8004C314u,
                           0x8004C588u, 0x8004C5C0u, 0x8004C608u, 0x8004E178u };
const PadLibrary kMain = { 0x80081BE8u, 0x80081C08u, 0x80081C74u, 0x80081D34u,
                           0x80081FA8u, 0x80081FE0u, 0x80082028u, 0x80083CC8u };
const PadLibrary kEnding = { 0x80043D08u, 0x80043D28u, 0x80043D94u, 0x80043E54u,
                             0x800440C8u, 0x80044100u, 0x80044148u, 0x80045CB8u };

constexpr uint32_t kBufferBytes = 34u;      // one controller buffer, as the library defines it
constexpr uint32_t kStateFindDigital = 2u;  // PadStateFindCTP1
constexpr uint32_t kStateNone = 0u;         // PadStateDiscon
constexpr uint32_t kInfoModeCurExID = 2u;   // PadInfoMode term asked before choosing the motor format
constexpr uint32_t kDualShockExId = 7u;

bool hook(PsxContext& ctx, uint32_t addr, const PadLibrary& lib) {
    PsxBios* bios = ctx.bios;
    if (!bios) return false;
    if (addr == lib.init_direct) { // PadInitDirect(port1 buffer, port2 buffer)
        bios->pad_buf1 = ctx.r[4];
        bios->pad_buf2 = ctx.r[5];
        bios->pad_len1 = bios->pad_len2 = kBufferBytes;
        bios->pad_started = false;
        if (ctx.pad) ctx.pad->act_addr = 0;
        for (uint32_t i = 0; i < kBufferBytes; ++i) {
            psx_write8(ctx, bios->pad_buf1 + i, i == 0 ? 0xFFu : 0u);
            psx_write8(ctx, bios->pad_buf2 + i, i == 0 ? 0xFFu : 0u);
        }
    } else if (addr == lib.start) {
        bios->pad_started = true;
        bios->update_pad_buffers(ctx);
    } else if (addr == lib.stop) {
        bios->pad_started = false;
        if (ctx.pad) ctx.pad->act_addr = 0;
    } else if (addr == lib.get_state) {
        ctx.r[2] = (ctx.r[4] == 0u) ? kStateFindDigital : kStateNone;
        if (ctx.r[4] == 0u && ctx.pad) ctx.pad->polled_frame = ctx.frame_count;
    } else if (addr == lib.info_mode) {
        ctx.r[2] = (ctx.r[4] == 0u && ctx.r[5] == kInfoModeCurExID) ? kDualShockExId : 0u;
    } else if (addr == lib.set_act) { // PadSetAct(port, motor bytes, length)
        if (ctx.r[4] == 0u && ctx.r[6] >= 2u && ctx.pad) ctx.pad->act_addr = ctx.r[5];
        ctx.r[2] = 0u;
    } else if (addr == lib.set_main_mode || addr == lib.set_act_align) {
        ctx.r[2] = 0u; // no analog mode; the motor order is always small, large
    } else {
        return false;
    }
    return true;
}

} // namespace

bool tenchu_pad_slus_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kSlus); }
bool tenchu_pad_menu_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMenu); }
bool tenchu_pad_main_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMain); }
bool tenchu_pad_ending_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kEnding); }

// Replaces the game's XA music and voice routines (play, stop and the per-frame update) with a
// player that reads the sectors straight from the disc files: no CD-ROM commands involved.
// The game's own state block is kept up to date, so the rest of the game sees no difference.
#include "mods/tenchu_enhancements.h"

#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "mod_ending.h"
#include "mod_main.h"
#include "mod_menu.h"
#include "mod_slus.h"
#include "platform/pal.h"
#include "spu/psx_spu.h"

#include <string>

namespace {

struct XaModule {
    uint32_t play, stop, update;       // hooked routines
    uint32_t state;                    // the game's XA state block
    void (*set_cd_mix)(PsxContext&);   // SsSetSerialAttr(serial, attribute, on)
    void (*set_cd_volume)(PsxContext&); // SsSetSerialVol(serial, left, right)
    void (*vsync_callback)(PsxContext&);
};

const XaModule kSlus = { 0x80016AE4u, 0x80016C4Cu, 0x800168F8u, 0x80043B84u,
                         &mod_slus::fn_80024024, &mod_slus::fn_80025A84, &mod_slus::fn_80039064 };
const XaModule kMenu = { 0x8001712Cu, 0x80017294u, 0x80016F40u, 0x8004ED98u,
                         &mod_menu::fn_8002FEE8, &mod_menu::fn_80031948, &mod_menu::fn_80044298 };
const XaModule kEnding = { 0x80016FE8u, 0x80017150u, 0x80016DFCu, 0x80046898u,
                          &mod_ending::fn_80026D38, &mod_ending::fn_80028798, &mod_ending::fn_8003BD78 };
const XaModule kMain = { 0x8004EA84u, 0x8004EBE8u, 0x8004E89Cu, 0x8008C970u,
                         &mod_main::fn_8006CD48, &mod_main::fn_8006E308, &mod_main::fn_8007A508 };

// Offsets in the state block.
enum : uint32_t { kStart = 0, kPosition = 4, kEnd = 8, kLoop = 12, kPollCount = 14, kDriveStatus = 16,
                  kVolL = 17, kVolR = 18, kReady = 19, kPending = 20 };
constexpr uint8_t kPendingPlay = 0x1Bu, kStatusReading = 0x22u;

void call(PsxContext& ctx, void (*fn)(PsxContext&), uint32_t a0, uint32_t a1, uint32_t a2) {
    const uint32_t ra = ctx.r[31];
    ctx.r[4] = a0;
    ctx.r[5] = a1;
    ctx.r[6] = a2;
    fn(ctx);
    ctx.r[31] = ra;
}

// CdPosToInt on a CdlLOC (BCD minute, second, sector) in game memory.
int32_t pos_to_int(PsxContext& ctx, uint32_t loc) {
    auto bcd = [&](uint32_t a) { const uint8_t v = psx_read8(ctx, a); return (int32_t)((v >> 4) * 10 + (v & 15)); };
    return (bcd(loc) * 60 + bcd(loc + 1u)) * 75 + bcd(loc + 2u) - 150;
}

uint32_t mute(PsxContext& ctx, const XaModule& m) {
    call(ctx, m.set_cd_mix, 0, 0, 1);
    call(ctx, m.set_cd_volume, 0, 0, 0);
    ctx.spu->stop_stream();
    return 0;
}

void stop(PsxContext& ctx, const XaModule& m) {
    if (!(psx_read8(ctx, m.state + kReady) & 1u)) return;
    mute(ctx, m);
    call(ctx, m.vsync_callback, 0, 0, 0);
    psx_write32(ctx, m.state + kPosition, 0xFFFFFFFEu);
    psx_write8(ctx, m.state + kDriveStatus, 0);
}

// play(r4 = file name, r5 = start offset, r6 = length, r7 = channel, stack arg = repeat)
void play(PsxContext& ctx, const XaModule& m) {
    const uint32_t name_at = ctx.r[4], offset_at = ctx.r[5], length_at = ctx.r[6], channel = ctx.r[7];
    const uint32_t repeat = psx_read32(ctx, ctx.r[29] + 16u);
    ctx.r[2] = 0;
    if (!(psx_read8(ctx, m.state + kReady) & 1u)) return;
    stop(ctx, m);

    std::string name;
    for (uint32_t i = 0; i < 64u; ++i) {
        const char c = (char)psx_read8(ctx, name_at + i);
        if (!c) break;
        name += c;
    }
    uint32_t lba = 0, size = 0;
    if (!ctx.cdrom->find_iso_file(name, lba, size)) {
        pal_log("[XA] file not found: %s\n", name.c_str());
        return;
    }
    int32_t start = (int32_t)lba + 150;
    const int32_t end = start + (length_at ? pos_to_int(ctx, length_at) : (int32_t)(size >> 11));
    if (offset_at) start += pos_to_int(ctx, offset_at);

    psx_write16(ctx, m.state + kLoop, (uint16_t)repeat);
    psx_write32(ctx, m.state + kStart, (uint32_t)start);
    psx_write32(ctx, m.state + kEnd, (uint32_t)end);
    psx_write8(ctx, m.state + kPending, kPendingPlay);
    psx_write16(ctx, m.state + kPollCount, 0);
    psx_write8(ctx, m.state + kDriveStatus, 0);
    ctx.spu->set_stream_channel((uint8_t)channel);
    call(ctx, m.vsync_callback, m.update, 0, 0);
    pal_log("[XA] play %s channel=%u sectors %d..%d repeat=%u\n", name.c_str(), channel, start, end, repeat);
    ctx.r[2] = 1;
}

void update(PsxContext& ctx, const XaModule& m) {
    const uint32_t s = m.state;
    if (psx_read8(ctx, s + kPending) == kPendingPlay) {
        ctx.spu->start_stream(psx_read32(ctx, s + kStart));
        psx_write8(ctx, s + kPending, 0);
        call(ctx, m.set_cd_mix, 0, 0, 1);
        call(ctx, m.set_cd_volume, 0, psx_read8(ctx, s + kVolL), psx_read8(ctx, s + kVolR));
        return;
    }
    const uint16_t polls = (uint16_t)(psx_read16(ctx, s + kPollCount) + 1u);
    psx_write16(ctx, s + kPollCount, polls);
    if ((int16_t)polls < 10) return;
    psx_write16(ctx, s + kPollCount, 0);
    if (!ctx.spu->stream_active()) return;

    const int32_t pos = (int32_t)ctx.spu->stream_position();
    psx_write32(ctx, s + kPosition, (uint32_t)pos);
    psx_write8(ctx, s + kDriveStatus, kStatusReading);
    if ((int32_t)psx_read32(ctx, s + kEnd) < pos || pos < (int32_t)psx_read32(ctx, s + kStart) - 300) {
        if ((int16_t)psx_read16(ctx, s + kLoop) == 1) {
            psx_write8(ctx, s + kPending, kPendingPlay);
        } else {
            mute(ctx, m);
        }
        psx_write8(ctx, s + kDriveStatus, 0);
    }
}

bool hook(PsxContext& ctx, uint32_t addr, const XaModule& m) {
    if (!ctx.cdrom || !ctx.spu) return false;
    if (addr == m.play) play(ctx, m);
    else if (addr == m.stop) stop(ctx, m);
    else if (addr == m.update) update(ctx, m);
    else return false;
    return true;
}

} // namespace

bool tenchu_xa_slus_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kSlus); }
bool tenchu_xa_menu_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMenu); }
bool tenchu_xa_main_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMain); }
bool tenchu_xa_ending_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kEnding); }

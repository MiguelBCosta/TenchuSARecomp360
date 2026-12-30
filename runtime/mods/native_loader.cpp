// Replaces the game's own "read bytes from the CD" routine with a direct copy from the disc
// (image or extracted folder). The original drives the CD-ROM sector by sector at double speed:
//   load(r4 = destination, r5 = first sector, r6 = offset into it, r7 = length)
#include "mods/tenchu_enhancements.h"

#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "gte/psx_pgxp.h"

static bool native_load(PsxContext& ctx) {
    if (!ctx.native_loading || !ctx.cdrom) return false;
    const uint32_t dest = ctx.r[4], lba = ctx.r[5], offset = ctx.r[6];
    const int32_t length = (int32_t)ctx.r[7];
    if (length <= 0) return false;
    const uint32_t phys = dest & 0x1FFFFFFFu;
    if (phys >= 0x00200000u || (uint32_t)length > 0x00200000u - phys) return false; // not main RAM

    if (!ctx.cdrom->read_file_bytes(lba, offset, &ctx.ram[phys], (uint32_t)length)) return false;
    if (ctx.pgxp && ctx.pgxp->enabled) {
        for (uint32_t w = phys >> 2; w <= (phys + (uint32_t)length - 1u) >> 2; ++w) ctx.pgxp->on_ram_invalidate_word(w);
    }
    ctx.native_bytes_loaded += (uint32_t)length;
    ctx.r[2] = 1u;
    return true;
}

bool tenchu_slus_hook(PsxContext& ctx, uint32_t addr) {
    if (addr == 0x80019838u) return native_load(ctx);
    return tenchu_xa_slus_hook(ctx, addr) || tenchu_video_slus_hook(ctx, addr);
}
bool tenchu_menu_hook(PsxContext& ctx, uint32_t addr) {
    if (addr == 0x8002574Cu) return native_load(ctx);
    return tenchu_xa_menu_hook(ctx, addr) || tenchu_video_menu_hook(ctx, addr);
}
bool tenchu_native_loader_hook(PsxContext& ctx, uint32_t addr) { return addr == 0x8005D6F4u && native_load(ctx); }

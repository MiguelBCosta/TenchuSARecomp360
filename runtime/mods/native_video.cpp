// Replaces the movie streaming library (StSetStream / StGetNext / StFreeRing) with frames read
// straight from the disc files. The game still decodes and shows each frame with its own code;
// only where the frames come from changes. One movie plays at a time.
#include "mods/tenchu_enhancements.h"

#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "mod_ending.h"
#include "mod_menu.h"
#include "mod_slus.h"
#include "platform/pal.h"
#include "spu/psx_spu.h"

#include <cstring>

namespace {

struct VideoModule {
    uint32_t open, next_frame, free_frame; // hooked routines
    uint32_t ring_ptr_gp;                  // gp offset of the game's ring buffer pointer
    void (*decode_reset)(PsxContext&);     // DecDCTReset
    void (*decode_callback)(PsxContext&);  // DecDCToutCallback
};

const VideoModule kSlus = { 0x800177C4u, 0x8001E0E4u, 0x8001DFF4u, 208u, &mod_slus::fn_8003DA04,
                            &mod_slus::fn_8003DCA0 };
const VideoModule kMenu = { 0x80017DF0u, 0x80029F98u, 0x80029EA8u, 340u, &mod_menu::fn_80048BC8,
                            &mod_menu::fn_80048E64 };

const VideoModule kEnding = { 0x80017D08u, 0x80020DE8u, 0x80020CF8u, 300u, &mod_ending::fn_80040718,
                              &mod_ending::fn_800409B4 };

constexpr uint32_t kRingBytes = 0x10000u;   // what the game allocates for the ring
constexpr uint32_t kHeaderAt = 0xFF00u;     // frame header kept at the end of it
constexpr uint32_t kChunkBytes = 2016u;     // video data per sector, after a 32-byte header
constexpr uint64_t kCyclesPerSector = 225792u; // double speed drive: 150 sectors per second

struct Movie {
    uint32_t lba = 0;       // next sector to read
    uint32_t sectors = 0;   // sectors consumed since the movie started
    uint64_t began = 0;     // cycle counter at the start
    uint32_t chunks = 0;    // chunks of the current frame collected so far
    bool open = false;
} movie;

uint32_t le16(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }

void open_movie(PsxContext& ctx, const VideoModule& m) {
    const uint32_t loc = ctx.r[4], callback = ctx.r[5], ra = ctx.r[31];
    ctx.r[4] = 0;
    m.decode_reset(ctx);
    ctx.r[4] = callback;
    m.decode_callback(ctx);
    ctx.r[31] = ra;

    auto bcd = [&](uint32_t a) { const uint8_t v = psx_read8(ctx, a); return (uint32_t)((v >> 4) * 10 + (v & 15)); };
    movie = Movie{};
    movie.lba = (bcd(loc) * 60u + bcd(loc + 1u)) * 75u + bcd(loc + 2u) - 150u;
    movie.began = ctx.cycles;
    movie.open = true;
    pal_log("[VIDEO] open at sector %u\n", movie.lba);
    ctx.r[2] = 0;
}

// StGetNext(data_out, header_out): 0 when a whole frame is ready, 1 when the game should ask again.
uint32_t next_frame(PsxContext& ctx, const VideoModule& m) {
    if (!movie.open) return 1;
    const uint32_t data_out = ctx.r[4], header_out = ctx.r[5];
    const uint32_t ring = psx_read32(ctx, ctx.r[28] + m.ring_ptr_gp);
    const uint64_t available = (ctx.cycles - movie.began) / kCyclesPerSector; // what the drive would have delivered

    while (movie.sectors < available) {
        uint8_t sector[2352];
        if (!ctx.cdrom->read_raw_sector(movie.lba, sector)) return 1;
        ++movie.lba;
        ++movie.sectors;
        const uint8_t* sub = sector + 16; // file, channel, submode, coding
        if ((sub[2] & 0x44u) == 0x44u) {  // the movie's sound
            if (ctx.spu) ctx.spu->push_xa_sector(sub, sector + 24);
            continue;
        }
        const uint8_t* h = sector + 24;
        if (le16(h) != 0x0160u) continue; // not a video sector
        const uint32_t chunk = le16(h + 4), count = le16(h + 6);
        if (chunk == 0) movie.chunks = 0;
        if (chunk != movie.chunks || count == 0 || (chunk + 1u) * kChunkBytes > kHeaderAt) {
            movie.chunks = 0; // lost or oversized frame: wait for the next one
            continue;
        }
        for (uint32_t i = 0; i < kChunkBytes; ++i) psx_write8(ctx, ring + chunk * kChunkBytes + i, h[32 + i]);
        if (++movie.chunks < count) continue;

        movie.chunks = 0;
        for (uint32_t i = 0; i < 32u; ++i) psx_write8(ctx, ring + kHeaderAt + i, h[i]);
        psx_write32(ctx, data_out, ring);
        psx_write32(ctx, header_out, ring + kHeaderAt);
        return 0;
    }
    return 1;
}

bool hook(PsxContext& ctx, uint32_t addr, const VideoModule& m) {
    if (!ctx.cdrom) return false;
    if (addr == m.open) open_movie(ctx, m);
    else if (addr == m.next_frame) ctx.r[2] = next_frame(ctx, m);
    else if (addr == m.free_frame) ctx.r[2] = 0;
    else return false;
    return true;
}

} // namespace

static_assert(kHeaderAt + 32u <= kRingBytes, "frame header must fit in the ring");

bool tenchu_video_slus_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kSlus); }
bool tenchu_video_menu_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMenu); }
bool tenchu_video_ending_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kEnding); }

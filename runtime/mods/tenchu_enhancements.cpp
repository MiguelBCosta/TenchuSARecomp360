#include "mods/tenchu_enhancements.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "gte/psx_gte.h"
#include "gpu/psx_gpu.h"
#include "mod_main.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

static inline int32_t s16_lo(uint32_t v) { return (int32_t)(int16_t)(v & 0xFFFFu); }
static inline int32_t s16_hi(uint32_t v) { return (int32_t)(int16_t)(v >> 16); }

static inline int32_t clamp_i32_double(double v) {
    if (v >= 2147483647.0) return 2147483647;
    if (v <= -2147483648.0) return -2147483647 - 1;
    return (int32_t)v;
}

// Accepts KUSEG (0x00xxxxxx), KSEG0 (0x80xxxxxx), and KSEG1 (0xA0xxxxxx) PS1 RAM pointers.
// MAIN.EXE allocates terrain/wall/floor blocks in KSEG1 (0xA0xxxxxx) while props live in KSEG0.
static inline bool is_valid_psx_ram_ptr(uint32_t addr) {
    if (addr == 0u) return false;
    const uint32_t seg = addr >> 29;
    if (seg != 0u && seg != 4u && seg != 5u) return false;
    return (addr & 0x1FFFFFFFu) < 0x00400000u;
}

static bool sphere_cull_float(PsxContext& ctx, int32_t bx, int32_t by, int32_t bz, int32_t radius,
                              double& out_ez) {
    const int32_t cam_x = (int32_t)psx_read32(ctx, 0x1F800038u);
    const int32_t cam_y = (int32_t)psx_read32(ctx, 0x1F80003Cu);
    const int32_t cam_z = (int32_t)psx_read32(ctx, 0x1F800040u);

    const double dx = (double)bx - (double)cam_x;
    const double dy = (double)by - (double)cam_y;
    const double dz = (double)bz - (double)cam_z;

    const PsxGte& gte = *ctx.gte;
    const double m00 = (double)s16_lo(gte.cr[0]);
    const double m01 = (double)s16_hi(gte.cr[0]);
    const double m02 = (double)s16_lo(gte.cr[1]);
    const double m10 = (double)s16_hi(gte.cr[1]);
    const double m11 = (double)s16_lo(gte.cr[2]);
    const double m12 = (double)s16_hi(gte.cr[2]);
    const double m20 = (double)s16_lo(gte.cr[3]);
    const double m21 = (double)s16_hi(gte.cr[3]);
    const double m22 = (double)s16_lo(gte.cr[4]);

    const double inv4096 = 1.0 / 4096.0;
    const double ex = (m00 * dx + m01 * dy + m02 * dz) * inv4096;
    const double ey = (m10 * dx + m11 * dy + m12 * dz) * inv4096;
    const double ez = (m20 * dx + m21 * dy + m22 * dz) * inv4096;

    psx_write32(ctx, 0x1F800000u, (uint32_t)clamp_i32_double(ex));
    psx_write32(ctx, 0x1F800004u, (uint32_t)clamp_i32_double(ey));
    psx_write32(ctx, 0x1F800008u, (uint32_t)clamp_i32_double(ez));
    out_ez = ez;

    const double r = (double)radius;
    const double ez_near = ez + r;
    if (ez_near < 151.0) return false;
    const double far_limit = (gte.fog_intensity >= 0.99f) ? 65000.0 : 250000.0;
    if (ez - r >= far_limit) return false;

    // Match fn_8003AC1C's screen-space frustum test:
    //   |ex| * 300 / ez_near <= r * 300 / ez_near + 160
    //   |ey| * 300 / ez_near <= r * 300 / ez_near + 120
    const double sx = std::fabs(ex) * 300.0 / ez_near;
    const double sy = std::fabs(ey) * 300.0 / ez_near;
    const double sr = r * 300.0 / ez_near;
    if (sx > 160.0 + sr) return false;
    if (sy > 120.0 + sr) return false;
    return true;
}

struct VisibleBlock {
    uint32_t obj;
    double dist;
};

static bool hook_world_block_loop(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    // Respect the game's world-render disable flag.
    if ((int16_t)psx_read16(ctx, 0x8009535Cu) == 1) {
        return true;
    }

    // Save MIPS callee-saved registers + stack/return pointers.
    uint32_t saved_r16_23[8];
    for (int i = 0; i < 8; ++i) saved_r16_23[i] = ctx.r[16 + i];
    const uint32_t saved_sp = ctx.r[29];
    const uint32_t saved_fp = ctx.r[30];
    const uint32_t saved_ra = ctx.r[31];

    auto restore_regs = [&]() {
        for (int i = 0; i < 8; ++i) ctx.r[16 + i] = saved_r16_23[i];
        ctx.r[29] = saved_sp;
        ctx.r[30] = saved_fp;
        ctx.r[31] = saved_ra;
    };

    // Load camera rotation matrix into GTE cr[0..4].
    ctx.r[4] = 0x800C4128u;
    ctx.r[31] = saved_ra;
    mod_main::fn_80076608(ctx);
    if (ctx.need_unwind()) { restore_regs(); return true; }
#if TENCHU_MOD_3D_ITEMS
    if (ctx.gpu) { // camera rotation now in GTE cr[0..4] (4.12 fixed point)
        const uint32_t* cr = ctx.gte->cr;
        const int32_t m[9] = { s16_lo(cr[0]), s16_hi(cr[0]), s16_lo(cr[1]), s16_hi(cr[1]), s16_lo(cr[2]),
                               s16_hi(cr[2]), s16_lo(cr[3]), s16_hi(cr[3]), s16_lo(cr[4]) };
        for (int i = 0; i < 9; ++i) ctx.gpu->view_rot[i] = (float)m[i] * (1.0f / 4096.0f);
    }
#endif

#if TENCHU_MOD_PBR
    if (ctx.gpu) { // rotation from the GTE, eye position from the camera struct
        const uint32_t* cr = ctx.gte->cr;
        const int32_t m[9] = { s16_lo(cr[0]), s16_hi(cr[0]), s16_lo(cr[1]), s16_hi(cr[1]), s16_lo(cr[2]),
                               s16_hi(cr[2]), s16_lo(cr[3]), s16_hi(cr[3]), s16_lo(cr[4]) };
        PsxHwCamera& cam = ctx.gpu->camera;
        for (int i = 0; i < 9; ++i) cam.rot[i] = (float)m[i] * (1.0f / 4096.0f);
        for (int i = 0; i < 3; ++i) cam.pos[i] = (float)(int32_t)psx_read32(ctx, 0x800B5CD8u + i * 4u);
        const uint32_t h = cr[26] & 0xFFFFu;
        cam.h = h ? (float)h : 300.0f;
        cam.valid = true;
    }
#endif

    // Copy camera/world struct (8 words) from 0x800B5CD8 to scratchpad 0x1F800038.
    for (uint32_t i = 0; i < 8u; ++i) {
        uint32_t w = psx_read32(ctx, 0x800B5CD8u + i * 4u);
        psx_write32(ctx, 0x1F800038u + i * 4u, w);
    }

    // Gather all visible world blocks across all 512 buckets of the 8x8x8 spatial hash.
    static std::vector<VisibleBlock> s_blocks;
    s_blocks.clear();
    if (s_blocks.capacity() < 1024u) s_blocks.reserve(1024u);

    constexpr uint32_t kHashBase = 0x8008BD30u;
    uint32_t total_nodes = 0;
    for (uint32_t b = 0; b < 512u && total_nodes < 4096u && s_blocks.size() < 4096u; ++b) {
        uint32_t node = psx_read32(ctx, kHashBase + b * 4u);
        uint32_t chain_guard = 0;
        while (is_valid_psx_ram_ptr(node) && chain_guard++ < 512u && total_nodes < 4096u) {
            total_nodes++;
            const uint32_t obj = psx_read32(ctx, node + 4u);
            if (is_valid_psx_ram_ptr(obj)) {
                const int32_t radius = (int32_t)(int16_t)psx_read16(ctx, node + 8u);
                const int32_t y_off  = (int32_t)(int16_t)psx_read16(ctx, node + 10u);
                const int32_t bx = (int32_t)psx_read32(ctx, obj + 24u);
                const int32_t by = (int32_t)psx_read32(ctx, obj + 28u) + y_off;
                const int32_t bz = (int32_t)psx_read32(ctx, obj + 32u);
                double ez = 0.0;
                if (sphere_cull_float(ctx, bx, by, bz, radius, ez)) {
                    s_blocks.push_back({ obj, ez - (double)radius });
                }
            }
            node = psx_read32(ctx, node + 0u);
        }
    }

    // Deduplicate blocks appearing across multiple spatial hash buckets, keeping nearest dist.
    std::sort(s_blocks.begin(), s_blocks.end(), [](const VisibleBlock& a, const VisibleBlock& b) {
        return (a.obj != b.obj) ? (a.obj < b.obj) : (a.dist < b.dist);
    });
    size_t uniq = 0;
    for (size_t i = 0; i < s_blocks.size(); ++i) {
        if (uniq == 0 || s_blocks[i].obj != s_blocks[uniq - 1u].obj) {
            s_blocks[uniq++] = s_blocks[i];
        }
    }
    s_blocks.resize(uniq);

    // Draw nearest blocks first (matches Tenchu's painter/budget priority without a 100-block cap).
    std::sort(s_blocks.begin(), s_blocks.end(), [](const VisibleBlock& a, const VisibleBlock& b) {
        return a.dist < b.dist;
    });

    // Packet cursor & ordering tables.
    ctx.r[31] = saved_ra;
    mod_main::fn_80064048(ctx);
    if (ctx.need_unwind()) { restore_regs(); return true; }
    const uint32_t pkt_start = ctx.r[2];

    const uint32_t ot_ptr = psx_read32(ctx, 0x80095B08u);
    psx_write32(ctx, 0x8005B38Cu, 0x20u);

    // Prepare ot_close (20-byte copy of ot_ptr with word[1] += 220) safely on the PS1 stack.
    const uint32_t ot_close_addr = (saved_sp - 64u) & ~3u;
    for (uint32_t i = 0; i < 5u; ++i) {
        uint32_t w = psx_read32(ctx, ot_ptr + i * 4u);
        if (i == 1u) w += 220u;
        psx_write32(ctx, ot_close_addr + i * 4u, w);
    }
    ctx.r[29] = ot_close_addr - 32u;

    const uint32_t pkt_budget = ctx.ext_ram_enabled ? 900000u : 25600u;

    for (size_t i = 0; i < s_blocks.size(); ++i) {
        const VisibleBlock& blk = s_blocks[i];

        const uint32_t cur_pkt = psx_read32(ctx, 0x800C4180u);
        if ((cur_pkt - pkt_start) >= pkt_budget) break;

        ctx.r[4] = blk.obj;
        ctx.r[5] = 0x1F800000u;
        ctx.r[31] = saved_ra;
        mod_main::fn_80064978(ctx);
        if (ctx.need_unwind()) break;

        ctx.r[4] = 0x1F800000u;
        ctx.r[31] = saved_ra;
        mod_main::fn_80063244(ctx);
        if (ctx.need_unwind()) break;

        // Match vanilla bucket-0 cutoff: ((ez - radius) >> 8) - 11 <= 0  <=>  dist < 3072.
        if (blk.dist < 3072.0) {
            ctx.r[4] = blk.obj + 80u;
            ctx.r[5] = ot_close_addr;
            ctx.r[6] = 2u;
            ctx.r[7] = 0x1F800000u;
            ctx.r[31] = saved_ra;
            mod_main::fn_80066C38(ctx);
        } else {
            ctx.r[4] = blk.obj + 80u;
            ctx.r[5] = ot_ptr;
            ctx.r[6] = 0u;
            ctx.r[31] = saved_ra;
            mod_main::fn_8005B3A0(ctx);
        }
        if (ctx.need_unwind()) break;
        ctx.gte->stat_world_blocks_drawn++;
    }

    restore_regs();
    return true;
}

static uint16_t compute_rel_yaw_psx(PsxContext& ctx, double dx, double dz, uint16_t actor_yaw) {
    // Scale (-dx, -dz) into [-16384, 16384] so PS1 ratan2 never overflows int32_t.
    double adx = std::fabs(dx);
    double adz = std::fabs(dz);
    double m = (adx > adz) ? adx : adz;
    int32_t sx = (int32_t)(-dx);
    int32_t sz = (int32_t)(-dz);
    if (m > 16384.0) {
        const double sc = 16384.0 / m;
        sx = (int32_t)(-dx * sc);
        sz = (int32_t)(-dz * sc);
    }

    uint32_t saved_r16_23[8];
    for (int i = 0; i < 8; ++i) saved_r16_23[i] = ctx.r[16 + i];
    const uint32_t saved_sp = ctx.r[29];
    const uint32_t saved_fp = ctx.r[30];
    const uint32_t saved_ra = ctx.r[31];

    ctx.r[4] = (uint32_t)sx;
    ctx.r[5] = (uint32_t)sz;
    ctx.r[31] = saved_ra;
    mod_main::fn_80079FD8(ctx);
    const uint32_t ang = ctx.r[2];

    for (int i = 0; i < 8; ++i) ctx.r[16 + i] = saved_r16_23[i];
    ctx.r[29] = saved_sp;
    ctx.r[30] = saved_fp;
    ctx.r[31] = saved_ra;

    const int32_t diff = (int32_t)(int16_t)(ang - (uint32_t)actor_yaw);
    int32_t rel = diff;
    if (diff >= 2049) rel = 4096 - diff;
    else if (diff < -2047) rel = diff + 4096;
    return (uint16_t)(int16_t)rel;
}

static bool hook_enemy_vision_dist(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    const uint32_t actor = ctx.r[4];
    const uint32_t out_dist_ptr = ctx.r[5];
    const uint32_t out_angle_ptr = ctx.r[6];
    if (!is_valid_psx_ram_ptr(actor)) return false;

    const uint32_t target = psx_read32(ctx, actor + 116u);
    const uint32_t apos = psx_read32(ctx, actor + 56u);
    if (!is_valid_psx_ram_ptr(target) || !is_valid_psx_ram_ptr(apos)) return false;

    const double dx = (double)(int32_t)psx_read32(ctx, target + 24u) - (double)(int32_t)psx_read32(ctx, apos + 0u);
    const double dz = (double)(int32_t)psx_read32(ctx, target + 32u) - (double)(int32_t)psx_read32(ctx, apos + 8u);
    const double dist = std::sqrt(dx * dx + dz * dz);
    if (dist <= 25000.0) return false; // 100% bit-exact vanilla vision, raycasts & Ki meter

    psx_write32(ctx, out_dist_ptr, (uint32_t)clamp_i32_double(dist));
    const uint32_t rot_ptr = psx_read32(ctx, actor + 60u);
    const uint16_t yaw = is_valid_psx_ram_ptr(rot_ptr) ? psx_read16(ctx, rot_ptr + 2u) : 0u;
    psx_write16(ctx, out_angle_ptr, compute_rel_yaw_psx(ctx, dx, dz, yaw));

    int32_t part_id = 0;
    const uint32_t model = psx_read32(ctx, actor + 88u);
    if (is_valid_psx_ram_ptr(model)) {
        const uint32_t parts = psx_read32(ctx, model + 104u);
        if (is_valid_psx_ram_ptr(parts)) {
            const uint32_t part0 = psx_read32(ctx, parts + 0u);
            if (is_valid_psx_ram_ptr(part0)) {
                part_id = (int32_t)(int16_t)psx_read16(ctx, part0 + 88u);
            }
        }
    }
    const uint32_t frame_ctr = psx_read32(ctx, 0x80095358u);
    if (((frame_ctr + (uint32_t)part_id) & 0x1Fu) != 0u) {
        ctx.r[2] = 0u;
    } else {
        ctx.r[2] = 0xFFFFFFFEu; // -2: out of vision range
    }
    return true;
}

static bool hook_actor_target_dist(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    const uint32_t actor = ctx.r[4];
    const uint32_t out_angle_ptr = ctx.r[5];
    if (!is_valid_psx_ram_ptr(actor)) return false;

    const uint32_t target = psx_read32(ctx, actor + 116u);
    const uint32_t apos = psx_read32(ctx, actor + 56u);
    if (!is_valid_psx_ram_ptr(target) || !is_valid_psx_ram_ptr(apos)) return false;

    const double dx = (double)(int32_t)psx_read32(ctx, target + 24u) - (double)(int32_t)psx_read32(ctx, apos + 0u);
    const double dz = (double)(int32_t)psx_read32(ctx, target + 32u) - (double)(int32_t)psx_read32(ctx, apos + 8u);
    if (std::fabs(dx) <= 30000.0 && std::fabs(dz) <= 30000.0) return false;

    const uint32_t rot_ptr = psx_read32(ctx, actor + 60u);
    const uint16_t yaw = is_valid_psx_ram_ptr(rot_ptr) ? psx_read16(ctx, rot_ptr + 2u) : 0u;
    psx_write16(ctx, out_angle_ptr, compute_rel_yaw_psx(ctx, dx, dz, yaw));
    ctx.r[2] = (uint32_t)clamp_i32_double(std::sqrt(dx * dx + dz * dz));
    return true;
}

static bool hook_find_nearest_actor(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    const uint32_t src = ctx.r[4];
    const int32_t max_range = (int32_t)(int16_t)ctx.r[5];
    if (!is_valid_psx_ram_ptr(src) || psx_read32(ctx, src + 36u) != 0u) {
        ctx.r[2] = 0u;
        return true;
    }

    int32_t num = (int32_t)(int16_t)psx_read16(ctx, ctx.r[28] + 140u);
    if (num < 0) num = 0;
    if (num > 40) num = 40;
    const uint32_t spos = psx_read32(ctx, src + 56u);
    if (!is_valid_psx_ram_ptr(spos)) {
        ctx.r[2] = 0u;
        return true;
    }
    const double sx = (double)(int32_t)psx_read32(ctx, spos + 0u);
    const double sz = (double)(int32_t)psx_read32(ctx, spos + 8u);

    int32_t best_dist = 20000;
    uint32_t best_actor = 0u;
    constexpr uint32_t kActorTable = 0x800BC410u;
    for (int32_t i = 0; i < num; ++i) {
        const uint32_t a = psx_read32(ctx, kActorTable + (uint32_t)i * 4u);
        if (a == src || !is_valid_psx_ram_ptr(a)) continue;
        if ((int16_t)psx_read16(ctx, a + 2u) == 0x11) continue;
        if ((psx_read16(ctx, a + 4u) & 0x0080u) != 0u) continue;
        if ((psx_read16(ctx, a + 0u) & 0x00F0u) == 0x0090u) continue;
        if ((int16_t)psx_read16(ctx, a + 8u) < 0) continue;

        const uint32_t apos = psx_read32(ctx, a + 56u);
        if (!is_valid_psx_ram_ptr(apos)) continue;
        const double dx = (double)(int32_t)psx_read32(ctx, apos + 0u) - sx;
        const double dz = (double)(int32_t)psx_read32(ctx, apos + 8u) - sz;
        const int32_t dist = clamp_i32_double(std::sqrt(dx * dx + dz * dz));
        if (dist < max_range && dist < best_dist) {
            best_dist = dist;
            best_actor = a;
        }
    }

    ctx.r[2] = best_actor;
    return true;
}

static bool hook_corpse_discovery(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    const uint32_t corpse = ctx.r[4];
    if (!is_valid_psx_ram_ptr(corpse)) return false;
    if ((psx_read16(ctx, corpse + 4u) & 0x0010u) != 0u) return false;

    const int32_t num = (int32_t)(int16_t)psx_read16(ctx, 0x800953CCu);
    if (num <= 0) return false;

    const int32_t next_idx = ((int32_t)(int16_t)(psx_read16(ctx, ctx.r[28] + 846u) + 1u)) % num;
    const uint32_t guard = psx_read32(ctx, 0x800BC410u + (uint32_t)next_idx * 4u);
    if (is_valid_psx_ram_ptr(guard)) {
        const uint32_t cpos = psx_read32(ctx, corpse + 56u);
        const uint32_t gpos = psx_read32(ctx, guard + 56u);
        if (is_valid_psx_ram_ptr(cpos) && is_valid_psx_ram_ptr(gpos)) {
            const double dx = (double)(int32_t)psx_read32(ctx, cpos + 0u) - (double)(int32_t)psx_read32(ctx, gpos + 0u);
            const double dz = (double)(int32_t)psx_read32(ctx, cpos + 8u) - (double)(int32_t)psx_read32(ctx, gpos + 8u);
            if (std::fabs(dx) > 25000.0 || std::fabs(dz) > 25000.0) {
                psx_write16(ctx, ctx.r[28] + 846u, (uint16_t)next_idx);
                return true;
            }
        }
    }
    return false;
}

static bool hook_npc_proximity_ai(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    const uint32_t actor = psx_read32(ctx, ctx.r[28] + 828u);
    if (!is_valid_psx_ram_ptr(actor)) return false;
    const uint32_t target = psx_read32(ctx, actor + 116u);
    if (!is_valid_psx_ram_ptr(target)) return false;
    const uint32_t player = psx_read32(ctx, 0x8009590Cu);
    const uint32_t apos = psx_read32(ctx, actor + 56u);
    const uint32_t ppos = is_valid_psx_ram_ptr(player) ? psx_read32(ctx, player + 56u) : 0u;
    if (!is_valid_psx_ram_ptr(apos) || !is_valid_psx_ram_ptr(ppos)) return false;

    const double ax = (double)(int32_t)psx_read32(ctx, apos + 0u);
    const double az = (double)(int32_t)psx_read32(ctx, apos + 8u);
    const double pdx = (double)(int32_t)psx_read32(ctx, ppos + 0u) - ax;
    const double pdz = (double)(int32_t)psx_read32(ctx, ppos + 8u) - az;
    const double tdx = (double)(int32_t)psx_read32(ctx, target + 24u) - ax;
    const double tdz = (double)(int32_t)psx_read32(ctx, target + 32u) - az;

    if (std::fabs(pdx) <= 30000.0 && std::fabs(pdz) <= 30000.0 &&
        std::fabs(tdx) <= 30000.0 && std::fabs(tdz) <= 30000.0) {
        return false; // 100% vanilla
    }

    if (std::sqrt(pdx * pdx + pdz * pdz) >= 4001.0 &&
        std::sqrt(tdx * tdx + tdz * tdz) >= 4000.0) {
        psx_write16(ctx, ctx.r[28] + 838u, 0xFFFFu);

        // Scale (tdx, tdz) down into [-16384, 16384] so fn_8002B1A4's heading computation never overflows.
        double adx = std::fabs(tdx);
        double adz = std::fabs(tdz);
        double m = (adx > adz) ? adx : adz;
        int32_t sx = (int32_t)tdx;
        int32_t sz = (int32_t)tdz;
        if (m > 16384.0) {
            const double sc = 16384.0 / m;
            sx = (int32_t)(tdx * sc);
            sz = (int32_t)(tdz * sc);
        }

        uint32_t saved_r16_23[8];
        for (int i = 0; i < 8; ++i) saved_r16_23[i] = ctx.r[16 + i];
        const uint32_t saved_sp = ctx.r[29];
        const uint32_t saved_fp = ctx.r[30];
        const uint32_t saved_ra = ctx.r[31];

        ctx.r[4] = (uint32_t)sx;
        ctx.r[5] = (uint32_t)sz;
        ctx.r[31] = saved_ra;
        mod_main::fn_8002B1A4(ctx);
        const uint32_t res = (uint32_t)(int32_t)(int16_t)ctx.r[2];

        for (int i = 0; i < 8; ++i) ctx.r[16 + i] = saved_r16_23[i];
        ctx.r[29] = saved_sp;
        ctx.r[30] = saved_fp;
        ctx.r[31] = saved_ra;
        ctx.r[2] = res;
        return true;
    }

    return false;
}

static bool hook_enemy_sleep_manager(PsxContext& ctx) {
    if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;

    // Respect cutscene / world-disable flag (same check as vanilla fn_8003AE24).
    if ((int16_t)psx_read16(ctx, 0x8009535Cu) != 0) {
        return true;
    }

    const uint32_t player = psx_read32(ctx, 0x80088044u);
    if (!is_valid_psx_ram_ptr(player)) return true;
    const uint32_t ppos = psx_read32(ctx, player + 56u);
    if (!is_valid_psx_ram_ptr(ppos)) return true;
    const int32_t px = (int32_t)psx_read32(ctx, ppos + 0u);
    const int32_t py = (int32_t)psx_read32(ctx, ppos + 4u);
    const int32_t pz = (int32_t)psx_read32(ctx, ppos + 8u);

    int32_t num_actors = (int32_t)(int16_t)psx_read16(ctx, 0x800953CCu);
    if (num_actors < 0) num_actors = 0;
    if (num_actors > 40) num_actors = 40;

    // Keep active enemies within a fog-veiled bubble (zero visible spawn-in,
    // zero distant patrol desync, and bounded CPU cost on real Xbox 360).
    constexpr int32_t kMaxActiveEnemies = 16;
    constexpr double kWakeRadius = 36000.0;
    constexpr double kSleepRadius = 39000.0;
    constexpr double kMaxDy = 20000.0;
    constexpr uint32_t kActorTable = 0x800BC410u;
    const uint32_t mission_idx = psx_read32(ctx, ctx.r[28] + 1076u);
    psx_write16(ctx, ctx.r[28] + 2140u, (uint16_t)kMaxActiveEnemies);

    // Pass 1: count active non-player actors and sleep idle regular guards past kSleepRadius.
    int32_t active_count = 0;
    for (int32_t i = 0; i < num_actors; ++i) {
        const uint32_t actor = psx_read32(ctx, kActorTable + (uint32_t)i * 4u);
        if (actor == player || !is_valid_psx_ram_ptr(actor)) continue;
        const uint16_t flags = psx_read16(ctx, actor + 4u);
        if ((flags & 0x0080u) != 0u) continue;

        const uint16_t actor_id = psx_read16(ctx, actor + 0u);
        const bool is_item = ((actor_id & 0xFFF0u) == 0x00A0u); // pickups (0xA1/0xA2/...)
        const int16_t actor_type = (int16_t)psx_read16(ctx, actor + 2u);
        const int16_t hp = (int16_t)psx_read16(ctx, actor + 8u);
        const bool protected_actor =
            ((actor_id & 0x00F0u) == 0x0080u) || // boss
            (actor_id == 0x00A9u) ||             // Decoy / Shadow Clone item
            (mission_idx == 8u) ||               // Mission 9 special rules
            ((flags & 0x0023u) != 0u) ||         // alerted / combat / special
            (actor_type == 0x11) ||              // corpse / special actor
            (hp <= 0);

        const uint32_t apos = psx_read32(ctx, actor + 56u);
        bool out_of_range = false;
        if (!protected_actor && is_valid_psx_ram_ptr(apos)) {
            const double dx = (double)(int32_t)psx_read32(ctx, apos + 0u) - (double)px;
            const double dy = (double)(int32_t)psx_read32(ctx, apos + 4u) - (double)py;
            const double dz = (double)(int32_t)psx_read32(ctx, apos + 8u) - (double)pz;
            const double dist = std::sqrt(dx * dx + dz * dz);
            const double ady = std::fabs(dy);
            if (dist > kSleepRadius || ady >= kMaxDy) {
                out_of_range = true;
            }
        }

        if (out_of_range) {
            psx_write16(ctx, actor + 4u, (uint16_t)(flags | 0x0080u));
            const uint32_t model = psx_read32(ctx, actor + 88u);
            if (is_valid_psx_ram_ptr(model)) {
                const uint32_t parts = psx_read32(ctx, model + 104u);
                if (is_valid_psx_ram_ptr(parts)) {
                    const uint32_t part0 = psx_read32(ctx, parts + 0u);
                    if (is_valid_psx_ram_ptr(part0)) {
                        const uint16_t pflags = psx_read16(ctx, part0 + 90u);
                        psx_write16(ctx, part0 + 90u, (uint16_t)(pflags & ~0x4000u));
                    }
                }
            }
        } else if (!is_item) {
            active_count++;
        }
    }

    // Pass 2: collect sleeping candidates inside kWakeRadius and wake nearest-first.
    struct WakeCand {
        uint32_t actor;
        uint16_t flags;
        double dist;
    };
    WakeCand cands[40];
    int cand_n = 0;

    for (int32_t i = 0; i < num_actors; ++i) {
        const uint32_t actor = psx_read32(ctx, kActorTable + (uint32_t)i * 4u);
        if (actor == player || !is_valid_psx_ram_ptr(actor)) continue;
        const uint16_t flags = psx_read16(ctx, actor + 4u);
        if ((flags & 0x0080u) == 0u) continue;
        if ((flags & 0x0002u) != 0u) continue; // scripted/cutscene-hidden actor
        const uint16_t actor_id = psx_read16(ctx, actor + 0u);
        if (actor_id == 0x00A9u) continue; // Decoy / Shadow Clone item
        const bool is_item = ((actor_id & 0xFFF0u) == 0x00A0u);

        const uint32_t apos = psx_read32(ctx, actor + 56u);
        if (!is_valid_psx_ram_ptr(apos)) continue;
        const double dx = (double)(int32_t)psx_read32(ctx, apos + 0u) - (double)px;
        const double dy = (double)(int32_t)psx_read32(ctx, apos + 4u) - (double)py;
        const double dz = (double)(int32_t)psx_read32(ctx, apos + 8u) - (double)pz;
        const double ady = std::fabs(dy);
        if (ady >= kMaxDy) continue;
        const double dist = std::sqrt(dx * dx + dz * dz);
        // Items wake with the same fog-veiled radius (no pop-in; walls occlude them through
        // the PGXP depth buffer) and are not capped by the enemy count.
        if (dist <= kWakeRadius && cand_n < 40) {
            cands[cand_n++] = { actor, flags, is_item ? (dist - 1.0e6) : dist };
        }
    }

    std::sort(cands, cands + cand_n, [](const WakeCand& a, const WakeCand& b) {
        return a.dist < b.dist;
    });

    for (int i = 0; i < cand_n; ++i) {
        const uint32_t actor = cands[i].actor;
        const uint16_t flags = cands[i].flags;
        const bool is_item = cands[i].dist < -5.0e5;
        if (!is_item && active_count >= kMaxActiveEnemies) continue;
        // Exact wake sequence from vanilla fn_8003AE24 L_8003B0F0.
        psx_write16(ctx, actor + 4u, (uint16_t)(flags & ~0x0080u));
        const uint32_t model = psx_read32(ctx, actor + 88u);
        if (is_valid_psx_ram_ptr(model)) {
            const uint32_t parts = psx_read32(ctx, model + 104u);
            if (is_valid_psx_ram_ptr(parts)) {
                const uint32_t part0 = psx_read32(ctx, parts + 0u);
                if (is_valid_psx_ram_ptr(part0)) {
                    const uint16_t pflags = psx_read16(ctx, part0 + 90u);
                    psx_write16(ctx, part0 + 90u, (uint16_t)(pflags | 0x4000u));
                }
            }
        }
        if (!is_item) active_count++;
    }

    psx_write16(ctx, ctx.r[28] + 2138u, (uint16_t)active_count);
    return true;
}

bool tenchu_main_hook(PsxContext& ctx, uint32_t addr) {
    if (tenchu_native_loader_hook(ctx, addr)) return true;
    if (tenchu_xa_main_hook(ctx, addr)) return true;
    if (tenchu_libcd_main_hook(ctx, addr)) return true;
    if (tenchu_pad_main_hook(ctx, addr)) return true;
    if (addr == 0x800399F4u) return tenchu_briefing_hook(ctx);

    if (addr == 0x80064038u) {
        // GsSetWorkBase: redirect double-buffered 64 KB packet buffers into 1 MB slots in ext RAM.
        if (ctx.ext_ram_enabled) {
            const uint32_t phys = ctx.r[4] & 0x1FFFFFFFu;
            if (phys == 0x00095C98u) {
                ctx.r[4] = (ctx.r[4] & 0xE0000000u) | 0x00200000u;
            } else if (phys == 0x000A5C98u) {
                ctx.r[4] = (ctx.r[4] & 0xE0000000u) | 0x00300000u;
            }
        }
        return false;
    }

    if (addr == 0x8003AC1Cu) {
        if (!ctx.gte || !ctx.gte->extended_draw_distance) return false;
        double ez = 0.0;
        const bool vis = sphere_cull_float(
            ctx,
            (int32_t)ctx.r[4],
            (int32_t)ctx.r[5],
            (int32_t)ctx.r[6],
            (int32_t)ctx.r[7],
            ez);
        ctx.r[2] = vis ? 1u : 0u;
        return true;
    }

    if (addr == 0x80028484u) {
        return hook_enemy_vision_dist(ctx);
    }

    if (addr == 0x800290C8u) {
        return hook_actor_target_dist(ctx);
    }

    if (addr == 0x80029198u) {
        return hook_find_nearest_actor(ctx);
    }

    if (addr == 0x8002B4CCu) {
        return hook_corpse_discovery(ctx);
    }

    if (addr == 0x8002BD10u) {
        return hook_npc_proximity_ai(ctx);
    }

    if (addr == 0x8003AE24u) {
        return hook_enemy_sleep_manager(ctx);
    }

    if (addr == 0x8003B3E4u) {
        return hook_world_block_loop(ctx);
    }

    return false;
}

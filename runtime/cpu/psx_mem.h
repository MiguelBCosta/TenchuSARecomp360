#pragma once

#include <cstdint>
#include "cpu/psx_context.h"
#include "gte/psx_pgxp.h"

// Endian-safe Little-Endian memory primitives.
// On Big-Endian PowerPC (Xbox 360 Xenon), GCC compiles __builtin_bswap16/32
// directly into single-cycle lhbrx / lwbrx / sthbrx / stwbrx instructions.
// On PC x64, compile with -DPSX_SIMULATE_BIG_ENDIAN=1 to verify Big-Endian paths.

#if (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__) || \
    defined(__BIG_ENDIAN__) || defined(_XBOX) || defined(PSX_BIG_ENDIAN)
#define PSX_HOST_BIG_ENDIAN 1
#else
#define PSX_HOST_BIG_ENDIAN 0
#endif

static inline uint16_t psx_le16_read(const uint8_t* p) {
#if defined(PSX_SIMULATE_BIG_ENDIAN) && PSX_SIMULATE_BIG_ENDIAN
    // Exercise byte-assembly/swap path identical to Big-Endian hosts.
    uint16_t be = (uint16_t)((uint16_t)p[0] << 8) | (uint16_t)p[1];
    return (uint16_t)((be >> 8) | (be << 8));
#elif PSX_HOST_BIG_ENDIAN
    uint16_t v;
    __builtin_memcpy(&v, p, 2);
    return __builtin_bswap16(v);
#else
    uint16_t v;
    __builtin_memcpy(&v, p, 2);
    return v;
#endif
}

static inline uint32_t psx_le32_read(const uint8_t* p) {
#if defined(PSX_SIMULATE_BIG_ENDIAN) && PSX_SIMULATE_BIG_ENDIAN
    uint32_t be = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                  ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return __builtin_bswap32(be);
#elif PSX_HOST_BIG_ENDIAN
    uint32_t v;
    __builtin_memcpy(&v, p, 4);
    return __builtin_bswap32(v);
#else
    uint32_t v;
    __builtin_memcpy(&v, p, 4);
    return v;
#endif
}

static inline void psx_le16_write(uint8_t* p, uint16_t val) {
#if defined(PSX_SIMULATE_BIG_ENDIAN) && PSX_SIMULATE_BIG_ENDIAN
    uint16_t be = (uint16_t)((val >> 8) | (val << 8));
    p[0] = (uint8_t)(be >> 8);
    p[1] = (uint8_t)(be & 0xFFu);
#elif PSX_HOST_BIG_ENDIAN
    uint16_t v = __builtin_bswap16(val);
    __builtin_memcpy(p, &v, 2);
#else
    __builtin_memcpy(p, &val, 2);
#endif
}

static inline void psx_le32_write(uint8_t* p, uint32_t val) {
#if defined(PSX_SIMULATE_BIG_ENDIAN) && PSX_SIMULATE_BIG_ENDIAN
    uint32_t be = __builtin_bswap32(val);
    p[0] = (uint8_t)(be >> 24);
    p[1] = (uint8_t)((be >> 16) & 0xFFu);
    p[2] = (uint8_t)((be >> 8) & 0xFFu);
    p[3] = (uint8_t)(be & 0xFFu);
#elif PSX_HOST_BIG_ENDIAN
    uint32_t v = __builtin_bswap32(val);
    __builtin_memcpy(p, &v, 4);
#else
    __builtin_memcpy(p, &val, 4);
#endif
}

static inline uint32_t psx_phys_addr(uint32_t vaddr) {
    // KSEG0/KSEG1 -> physical; KUSEG unchanged.
    if (vaddr >= 0x80000000u && vaddr < 0xC0000000u) {
        return vaddr & 0x1FFFFFFFu;
    }
    return vaddr;
}

uint8_t  psx_mmio_read8(PsxContext& ctx, uint32_t phys);
uint16_t psx_mmio_read16(PsxContext& ctx, uint32_t phys);
uint32_t psx_mmio_read32(PsxContext& ctx, uint32_t phys);
void     psx_mmio_write8(PsxContext& ctx, uint32_t phys, uint8_t val);
void     psx_mmio_write16(PsxContext& ctx, uint32_t phys, uint16_t val);
void     psx_mmio_write32(PsxContext& ctx, uint32_t phys, uint32_t val);

static inline bool psx_ram_map(uint32_t phys, bool ext, uint32_t& out_off) {
    if (phys < 0x00400000u) {
        if (ext && phys >= 0x00200000u) {
            out_off = phys; // 0x00200000..0x003FFFFF: extended GPU packet buffers (2..4 MB)
        } else {
            out_off = phys & 0x001FFFFFu; // 0x000000..0x001FFFFF: 2 MB PS1 RAM
        }
        return true;
    }
    if (phys < 0x00800000u) {
        // 0x00400000..0x007FFFFF: preserve PS1 2 MB RAM mirror (used by SLUS 8 MB top stack/heap!)
        out_off = phys & 0x001FFFFFu;
        return true;
    }
    return false;
}

static inline uint8_t psx_read8(PsxContext& ctx, uint32_t vaddr) {
    const uint32_t phys = psx_phys_addr(vaddr);
    uint32_t off = 0;
    if (psx_ram_map(phys, ctx.ext_ram_enabled, off)) {
        return ctx.ram[off];
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        return ctx.scratchpad[phys & 0x3FFu];
    }
    if (phys >= 0x1F801000u && phys < 0x1F803000u) {
        return psx_mmio_read8(ctx, phys);
    }
    return 0;
}

static inline uint16_t psx_read16(PsxContext& ctx, uint32_t vaddr) {
    const uint32_t phys = psx_phys_addr(vaddr);
    uint32_t off = 0;
    if (psx_ram_map(phys, ctx.ext_ram_enabled, off)) {
        return psx_le16_read(&ctx.ram[off & ~1u]);
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        return psx_le16_read(&ctx.scratchpad[phys & 0x3FEu]);
    }
    if (phys >= 0x1F801000u && phys < 0x1F803000u) {
        return psx_mmio_read16(ctx, phys);
    }
    return 0;
}

static inline uint32_t psx_read32(PsxContext& ctx, uint32_t vaddr) {
    const uint32_t phys = psx_phys_addr(vaddr);
    uint32_t off = 0;
    if (psx_ram_map(phys, ctx.ext_ram_enabled, off)) {
        const uint32_t w = off & ~3u;
        const uint32_t v = psx_le32_read(&ctx.ram[w]);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_read32(w >> 2, v);
        return v;
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        const uint32_t w = (phys & 0x3FCu);
        const uint32_t v = psx_le32_read(&ctx.scratchpad[w]);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_scratch_read32(w >> 2, v);
        return v;
    }
    if (phys >= 0x1F801000u && phys < 0x1F803000u) {
        return psx_mmio_read32(ctx, phys);
    }
    return 0;
}

static inline void psx_write8(PsxContext& ctx, uint32_t vaddr, uint8_t val) {
    // COP0 SR bit 16 = Isolate Cache (IsC). Ignore RAM writes while isolated!
    if ((ctx.cop0[12] & 0x00010000u) != 0u) return;
    const uint32_t phys = psx_phys_addr(vaddr);
    uint32_t off = 0;
    if (psx_ram_map(phys, ctx.ext_ram_enabled, off)) {
        ctx.ram[off] = val;
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_invalidate_word(off >> 2);
        return;
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        const uint32_t a = phys & 0x3FFu;
        ctx.scratchpad[a] = val;
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_scratch_invalidate_word(a >> 2);
        return;
    }
    if (phys >= 0x1F801000u && phys < 0x1F803000u) {
        psx_mmio_write8(ctx, phys, val);
    }
}

static inline void psx_write16(PsxContext& ctx, uint32_t vaddr, uint16_t val) {
    if ((ctx.cop0[12] & 0x00010000u) != 0u) return;
    const uint32_t phys = psx_phys_addr(vaddr);
    uint32_t off = 0;
    if (psx_ram_map(phys, ctx.ext_ram_enabled, off)) {
        const uint32_t a = off & ~1u;
        psx_le16_write(&ctx.ram[a], val);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_invalidate_word(a >> 2);
        return;
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        const uint32_t a = phys & 0x3FEu;
        psx_le16_write(&ctx.scratchpad[a], val);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_scratch_invalidate_word(a >> 2);
        return;
    }
    if (phys >= 0x1F801000u && phys < 0x1F803000u) {
        psx_mmio_write16(ctx, phys, val);
    }
}

static inline void psx_write32(PsxContext& ctx, uint32_t vaddr, uint32_t val) {
    if ((ctx.cop0[12] & 0x00010000u) != 0u) return;
    const uint32_t phys = psx_phys_addr(vaddr);
    uint32_t off = 0;
    if (psx_ram_map(phys, ctx.ext_ram_enabled, off)) {
        const uint32_t w = off & ~3u;
        psx_le32_write(&ctx.ram[w], val);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_write32(w >> 2, val);
        return;
    }
    if (phys >= 0x1F800000u && phys < 0x1F800400u) {
        const uint32_t w = phys & 0x3FCu;
        psx_le32_write(&ctx.scratchpad[w], val);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_scratch_write32(w >> 2, val);
        return;
    }
    if (phys >= 0x1F801000u && phys < 0x1F803000u) {
        psx_mmio_write32(ctx, phys, val);
    }
}

// MIPS unaligned loads/stores (Little-Endian R3000A semantics)
static inline uint32_t psx_lwl(PsxContext& ctx, uint32_t addr, uint32_t cur_rt) {
    const uint32_t aligned = addr & ~3u;
    const uint32_t word = psx_read32(ctx, aligned);
    switch (addr & 3u) {
        case 0: return (cur_rt & 0x00FFFFFFu) | (word << 24);
        case 1: return (cur_rt & 0x0000FFFFu) | (word << 16);
        case 2: return (cur_rt & 0x000000FFu) | (word << 8);
        default: return word;
    }
}

static inline uint32_t psx_lwr(PsxContext& ctx, uint32_t addr, uint32_t cur_rt) {
    const uint32_t aligned = addr & ~3u;
    const uint32_t word = psx_read32(ctx, aligned);
    switch (addr & 3u) {
        case 0: return word;
        case 1: return (cur_rt & 0xFF000000u) | (word >> 8);
        case 2: return (cur_rt & 0xFFFF0000u) | (word >> 16);
        default: return (cur_rt & 0xFFFFFF00u) | (word >> 24);
    }
}

static inline void psx_swl(PsxContext& ctx, uint32_t addr, uint32_t val) {
    const uint32_t aligned = addr & ~3u;
    const uint32_t cur = psx_read32(ctx, aligned);
    uint32_t out;
    switch (addr & 3u) {
        case 0: out = (cur & 0xFFFFFF00u) | (val >> 24); break;
        case 1: out = (cur & 0xFFFF0000u) | (val >> 16); break;
        case 2: out = (cur & 0xFF000000u) | (val >> 8);  break;
        default: out = val; break;
    }
    psx_write32(ctx, aligned, out);
}

static inline void psx_swr(PsxContext& ctx, uint32_t addr, uint32_t val) {
    const uint32_t aligned = addr & ~3u;
    const uint32_t cur = psx_read32(ctx, aligned);
    uint32_t out;
    switch (addr & 3u) {
        case 0: out = val; break;
        case 1: out = (cur & 0x000000FFu) | (val << 8);  break;
        case 2: out = (cur & 0x0000FFFFu) | (val << 16); break;
        default: out = (cur & 0x00FFFFFFu) | (val << 24); break;
    }
    psx_write32(ctx, aligned, out);
}

// Exact MIPS R3000A multiply/divide helpers (no C++ UB on divide by zero!)
static inline void mips_mult(PsxContext& ctx, int32_t a, int32_t b) {
    const int64_t r = (int64_t)a * (int64_t)b;
    ctx.lo = (uint32_t)(r & 0xFFFFFFFFu);
    ctx.hi = (uint32_t)((uint64_t)r >> 32);
}

static inline void mips_multu(PsxContext& ctx, uint32_t a, uint32_t b) {
    const uint64_t r = (uint64_t)a * (uint64_t)b;
    ctx.lo = (uint32_t)(r & 0xFFFFFFFFu);
    ctx.hi = (uint32_t)(r >> 32);
}

static inline void mips_div(PsxContext& ctx, int32_t a, int32_t b) {
    if (b == 0) {
        ctx.lo = (a >= 0) ? 0xFFFFFFFFu : 1u;
        ctx.hi = (uint32_t)a;
    } else if (a == (int32_t)0x80000000u && b == -1) {
        ctx.lo = 0x80000000u;
        ctx.hi = 0u;
    } else {
        ctx.lo = (uint32_t)(a / b);
        ctx.hi = (uint32_t)(a % b);
    }
}

static inline void mips_divu(PsxContext& ctx, uint32_t a, uint32_t b) {
    if (b == 0) {
        ctx.lo = 0xFFFFFFFFu;
        ctx.hi = a;
    } else {
        ctx.lo = a / b;
        ctx.hi = a % b;
    }
}

void psx_mtc0(PsxContext& ctx, uint32_t reg, uint32_t val);
void psx_rfe(PsxContext& ctx);
void psx_syscall(PsxContext& ctx, uint32_t pc);
void psx_break(PsxContext& ctx, uint32_t pc, uint32_t code);
void psx_unknown(PsxContext& ctx, uint32_t pc, uint32_t word);

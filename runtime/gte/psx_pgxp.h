#pragma once

#include <cstdint>
#include <vector>

struct PgxpVert {
    float x = 0.0f;
    float y = 0.0f;
    float z = 1.0f;
    uint32_t packed_xy = 0x80008000u; // sentinel (-32768, -32768): impossible from PS1 GTE
};

// Tracks subpixel floating-point projected coordinates (fx, fy) and eye-space depth (fz)
// produced by the PS1 GTE across RAM, Scratchpad, and CPU load/store copies without
// modifying any integer PS1 registers or generated recompiled C++ code.
struct PsxPgxp {
    static constexpr uint32_t kInvalidPacked = 0x80008000u;
    static constexpr uint32_t kRamWords = 1024u * 1024u; // 4 MB (2 MB PS1 + 2 MB ext RAM) = 1,048,576 words
    static constexpr uint32_t kScratchWords = 256u;     // 1 KB Scratchpad = 256 words
    static constexpr uint32_t kRecentSize = 8u;
    static constexpr uint32_t kRecentWindow = 32u;

    struct RecentEntry {
        PgxpVert v;
        uint32_t expire_tick = 0;
    };

    bool enabled = false;

    std::vector<PgxpVert> ram_verts;                   // allocated lazily on set_enabled(true)
    uint32_t ram_valid_bits[kRamWords / 32u] = {};     // 64 KB L2-friendly bitmap
    PgxpVert scratch_verts[kScratchWords] = {};        // 4 KB
    uint32_t scratch_valid_bits[kScratchWords / 32u] = {};

    RecentEntry recent[kRecentSize] = {};
    uint32_t recent_head = 0;
    uint32_t write_tick = 0;
    uint32_t active_recent_until = 0;

    // Telemetry counters
    uint64_t stat_rtps_valid = 0;
    uint64_t stat_poly_pgxp = 0;
    uint64_t stat_poly_fallback = 0;

    void set_enabled(bool en);
    void reset();

    inline void push_recent(const PgxpVert& v) {
        if (v.packed_xy == kInvalidPacked) return;
        recent[recent_head & (kRecentSize - 1u)] = { v, write_tick + kRecentWindow };
        recent_head++;
        active_recent_until = write_tick + kRecentWindow;
    }

    inline void on_ram_read32(uint32_t word_idx, uint32_t val) {
        word_idx &= (kRamWords - 1u);
        if ((ram_valid_bits[word_idx >> 5] & (1u << (word_idx & 31u))) == 0u) return;
        const PgxpVert& e = ram_verts[word_idx];
        if (e.packed_xy == val) {
            push_recent(e);
        }
    }

    inline void on_ram_write32(uint32_t word_idx, uint32_t val) {
        word_idx &= (kRamWords - 1u);
        const uint32_t tick = ++write_tick;
        if (tick <= active_recent_until) {
            for (uint32_t k = 1; k <= kRecentSize; ++k) {
                const RecentEntry& re = recent[(recent_head - k) & (kRecentSize - 1u)];
                if (re.v.packed_xy == val && tick <= re.expire_tick) {
                    ram_verts[word_idx] = re.v;
                    ram_valid_bits[word_idx >> 5] |= (1u << (word_idx & 31u));
                    return;
                }
            }
        }
        ram_valid_bits[word_idx >> 5] &= ~(1u << (word_idx & 31u));
    }

    inline void on_ram_invalidate_word(uint32_t word_idx) {
        word_idx &= (kRamWords - 1u);
        ram_valid_bits[word_idx >> 5] &= ~(1u << (word_idx & 31u));
    }

    inline void on_scratch_read32(uint32_t word_idx, uint32_t val) {
        word_idx &= (kScratchWords - 1u);
        if ((scratch_valid_bits[word_idx >> 5] & (1u << (word_idx & 31u))) == 0u) return;
        const PgxpVert& e = scratch_verts[word_idx];
        if (e.packed_xy == val) {
            push_recent(e);
        }
    }

    inline void on_scratch_write32(uint32_t word_idx, uint32_t val) {
        word_idx &= (kScratchWords - 1u);
        const uint32_t tick = ++write_tick;
        if (tick <= active_recent_until) {
            for (uint32_t k = 1; k <= kRecentSize; ++k) {
                const RecentEntry& re = recent[(recent_head - k) & (kRecentSize - 1u)];
                if (re.v.packed_xy == val && tick <= re.expire_tick) {
                    scratch_verts[word_idx] = re.v;
                    scratch_valid_bits[word_idx >> 5] |= (1u << (word_idx & 31u));
                    return;
                }
            }
        }
        scratch_valid_bits[word_idx >> 5] &= ~(1u << (word_idx & 31u));
    }

    inline void on_scratch_invalidate_word(uint32_t word_idx) {
        word_idx &= (kScratchWords - 1u);
        scratch_valid_bits[word_idx >> 5] &= ~(1u << (word_idx & 31u));
    }

    inline bool lookup_ram(uint32_t phys_addr, uint32_t expected_packed_xy, PgxpVert& out) const {
        if (!enabled || phys_addr == 0xFFFFFFFFu) return false;
        const uint32_t w = (phys_addr < 0x00400000u)
                               ? ((phys_addr & 0x003FFFFCu) >> 2)
                               : ((phys_addr & 0x001FFFFCu) >> 2);
        if ((ram_valid_bits[w >> 5] & (1u << (w & 31u))) == 0u) return false;
        const PgxpVert& e = ram_verts[w];
        if (e.packed_xy != expected_packed_xy) return false;
        out = e;
        return true;
    }
};

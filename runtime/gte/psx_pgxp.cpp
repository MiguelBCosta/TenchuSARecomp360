#include "gte/psx_pgxp.h"

#include <cstring>

void PsxPgxp::set_enabled(bool en) {
    enabled = en;
    if (en && ram_verts.empty()) {
        ram_verts.resize(kRamWords);
    }
    reset();
}

void PsxPgxp::reset() {
    std::memset(ram_valid_bits, 0, sizeof(ram_valid_bits));
    std::memset(scratch_valid_bits, 0, sizeof(scratch_valid_bits));
    for (uint32_t i = 0; i < kScratchWords; ++i) {
        scratch_verts[i] = PgxpVert{};
    }
    for (uint32_t i = 0; i < kRecentSize; ++i) {
        recent[i] = RecentEntry{};
    }
    recent_head = 0;
    write_tick = 0;
    active_recent_until = 0;
    stat_rtps_valid = 0;
    stat_poly_pgxp = 0;
    stat_poly_fallback = 0;
}

#pragma once

#include <cstdint>
#include <vector>

// Compact platform-independent PS1 draw primitive recorded by PsxGpu when
// hardware GPU capture is enabled (e.g., Xbox 360 Xenos 720p renderer).
struct PsxHwVert {
    int16_t x, y;
    uint8_t r, g, b;
    uint8_t pad;
    int16_t u, v; // signed/extended so textured rects with u0+w > 255 wrap cleanly
    float fx, fy, fz; // PGXP subpixel screen coords + eye-space depth (valid when PSX_HW_PGXP set)
};

enum PsxHwPrimFlags : uint8_t {
    PSX_HW_TEXTURED = 1u << 0,
    PSX_HW_GOURAUD  = 1u << 1,
    PSX_HW_RAW_TEX  = 1u << 2,
    PSX_HW_SEMI     = 1u << 3,
    PSX_HW_FILL     = 1u << 4, // GP0(0x02) unclipped fill rect
    PSX_HW_BADGE    = 1u << 7, // Xbox button badge: clut = icon, u/v = quad corner (0 or 1)
    PSX_HW_PGXP     = 1u << 5, // vertex fx/fy/fz carry verified PGXP precision data
};

struct PsxHwPrim {
    PsxHwVert v[3];
    int16_t sc_x1, sc_y1, sc_x2, sc_y2; // draw area clip box (VRAM coords, inclusive)
    uint16_t tpage;
    uint16_t clut;
    uint32_t tex_window;
    uint8_t flags;
};

// Depth-buffer value (0..1, LESS_EQUAL) for a PGXP vertex at eye-space depth view_z.
// The rasterizer interpolates this value linearly in screen space, where only 1/z is
// linear. Storing z itself made large walls/floors record a depth farther than real in
// their interior, so objects behind them passed the depth test.
static constexpr float kPsxHwDepthNear = 64.0f; // PGXP vertices are always beyond H/2 (150)
inline float psx_hw_depth_ndc(float view_z) {
    return view_z > kPsxHwDepthNear ? 1.0f - kPsxHwDepthNear / view_z : 0.0f;
}

// Item icons (and other screen-space billboards) are projected at a fixed depth equal
// to the GTE's H (300): only their size tells the distance, so that depth is meaningless.
inline bool psx_hw_is_flat_sprite(const PsxHwPrim& p) {
    if ((p.flags & PSX_HW_PGXP) == 0u) return false;
    for (int i = 0; i < 3; ++i) {
        if (p.v[i].fz < 299.5f || p.v[i].fz > 300.5f) return false;
    }
    return true;
}

// The game's camera while it drew the world (lighting mod).
struct PsxHwCamera {
    float rot[9];  // world to view, row major
    float pos[3];  // world position of the eye
    float h;       // projection distance
    bool valid;
};

struct PsxHwSlot {
    PsxHwCamera camera = {};
    std::vector<PsxHwPrim> prims;
    uint32_t origin_y = 0;
    bool direct_vram_touched = false;
    bool presented = false;
    // A texture or palette this list samples was overwritten after it was shown. Drawing it
    // again would produce garbage; the console's framebuffer still held the finished picture.
    bool stale = false;

    // True if a VRAM write to (x, y, w, h) changes texels or palette entries the list reads.
    bool samples(int x, int y, int w, int h) const {
        auto hits = [&](int ax, int ay, int aw, int ah) { return ax < x + w && x < ax + aw && ay < y + h && y < ay + ah; };
        for (const PsxHwPrim& p : prims) {
            if ((p.flags & PSX_HW_TEXTURED) == 0u || (p.flags & PSX_HW_FILL) != 0u) continue;
            const int depth = (p.tpage >> 7) & 3; // 0: 4-bit, 1: 8-bit, 2/3: 16-bit
            const int per_word = depth == 0 ? 4 : depth == 1 ? 2 : 1;
            int u0 = p.v[0].u, u1 = u0, v0 = p.v[0].v, v1 = v0;
            for (int i = 1; i < 3; ++i) {
                if (p.v[i].u < u0) u0 = p.v[i].u;
                if (p.v[i].u > u1) u1 = p.v[i].u;
                if (p.v[i].v < v0) v0 = p.v[i].v;
                if (p.v[i].v > v1) v1 = p.v[i].v;
            }
            const int px = (p.tpage & 15) * 64 + u0 / per_word, py = ((p.tpage >> 4) & 1) * 256 + v0;
            if (hits(px, py, (u1 - u0) / per_word + 1, v1 - v0 + 1)) return true;
            if (depth < 2 && hits((p.clut & 63) * 16, (p.clut >> 6) & 511, depth == 0 ? 16 : 256, 1)) return true;
        }
        return false;
    }

    void reset() {
        prims.clear();
        origin_y = 0;
        direct_vram_touched = false;
        presented = false;
        stale = false;
    }
};

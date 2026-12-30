// Optional mod (TENCHU_MOD_3D_ITEMS): draw each pickup as a small 3D model in place of
// the game's flat 24x24 icon.
//
// The model takes the icon's screen rectangle and its place in the painter order, so
// walls cover it exactly as they cover the original icon. It needs no depth buffer:
// back faces are culled and the rest are emitted far to near.
#pragma once

#include "gpu/psx_gpu.h"

#include <algorithm>
#include <cmath>

namespace items_3d {

struct Tri {
    float x[3], y[3]; // VRAM pixel coordinates, sub-pixel
    uint8_t r[3], g[3], b[3]; // Gouraud colours
    float depth;      // larger = farther (only used for ordering)
};

struct Material { uint8_t r, g, b; float gloss, bias; };
struct Vert { float x, y, z, nx, ny, nz; };
struct Face { uint16_t a, b, c, mat; float nx, ny, nz; };


struct Model {
    uint32_t clut_hash; // identifies the icon's palette wherever it is in VRAM
    uint8_t u, v;       // the icon's origin in its texture page
    float cx, cy;       // centre of the model within the icon rectangle
    const Vert* verts;
    const Face* faces;
    int face_count;
};

#include "mods/items_3d_data.inc" // modelled by tools/blender_items.py

// FNV-1a over the icon's 16-colour palette.
inline uint32_t clut_hash(const PsxGpu& gpu, uint16_t clut) {
    const uint32_t x = (clut & 0x3Fu) * 16u, y = (clut >> 6) & 0x1FFu;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < 16u; ++i) {
        const uint16_t c = gpu.vram[y * PsxGpu::VRAM_W + ((x + i) & 1023u)];
        h = (h ^ (c & 0xFFu)) * 16777619u;
        h = (h ^ (c >> 8)) * 16777619u;
    }
    return h;
}

// The inventory row along the bottom of the 320x240 game screen (it grows to the left
// from the bottom-right corner as more kinds of item are carried). Icon tops: 200..204.
inline bool is_hud_slot(int screen_x, int screen_y) {
    (void)screen_x;
    return screen_y >= 198 && screen_y <= 208;
}

// Finds the pickup icon this triangle draws. Returns 0 to leave it as is, 1 for the first
// half of the icon's quad (draw `model` instead), 2 for the second half (skip).
// On the ground an icon is a flat sprite; in the inventory it is either that or a plain
// 2D sprite. Elsewhere (item selection menu) the original icon stays.
inline int icon_half(const PsxGpu& gpu, const PsxHwPrim& p, const Model*& model) {
    if ((p.flags & PSX_HW_TEXTURED) == 0 || ((p.tpage >> 7) & 3u) != 0u) return 0;
    if (!psx_hw_is_flat_sprite(p) && !is_hud_slot(p.v[0].x - gpu.disp_start_x, p.v[0].y - gpu.disp_start_y)) return 0;
    int u0 = p.v[0].u, u1 = u0, v0 = p.v[0].v, v1 = v0;
    for (int i = 1; i < 3; ++i) {
        u0 = std::min<int>(u0, p.v[i].u); u1 = std::max<int>(u1, p.v[i].u);
        v0 = std::min<int>(v0, p.v[i].v); v1 = std::max<int>(v1, p.v[i].v);
    }
    if (u1 - u0 < 23 || u1 - u0 > 24 || v1 - v0 < 23 || v1 - v0 > 24) return 0;
    model = nullptr;
    uint32_t hash = 0;
    for (const Model& m : kModels) {
        if (m.u != u0 || m.v != v0) continue;
        if (hash == 0) hash = clut_hash(gpu, p.clut);
        if (m.clut_hash == hash) { model = &m; break; }
    }
    if (!model) return 0;
    for (int i = 0; i < 3; ++i) {
        if (p.v[i].u == u0 && p.v[i].v == v0) return 1;
    }
    return 2;
}

namespace detail {

struct V3 { float x, y, z; };

// Camera basis for one item: the game's rotation, turned so that the ray from the
// camera to the item's screen position (focal length 300) becomes the view axis.
inline void item_view(const float (&cam)[9], float sx, float sy, float (&out)[9]) {
    auto norm = [](float* v) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 1e-6f) { v[0] /= l; v[1] /= l; v[2] /= l; }
        return l > 1e-6f;
    };
    float f[3] = { sx / 300.0f, sy / 300.0f, 1.0f };
    norm(f);
    float r[3] = { f[2], 0.0f, -f[0] };                       // right = down x forward
    norm(r);
    const float d[3] = { f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0] };
    const float* axis[3] = { r, d, f };
    for (int row = 0; row < 3; ++row) {
        float* o = &out[row * 3];
        for (int col = 0; col < 3; ++col) {
            o[col] = axis[row][0] * cam[col] + axis[row][1] * cam[3 + col] + axis[row][2] * cam[6 + col];
        }
        if (!norm(o)) { o[0] = o[1] = o[2] = 0.0f; o[row] = 1.0f; }
    }
}

} // namespace detail

// Poses a model over the icon rectangle, oriented in the world. (sx, sy): icon
// centre relative to the screen centre. Back faces are dropped and the rest ordered
// far to near. Returns the triangle count.
inline int build_model(const Model& model, float left, float top, float w, float h, const float (&cam)[9], float sx, float sy,
                        Tri (&out)[kMaxTris]) {
    float m[9];
    detail::item_view(cam, sx, sy, m);
    const float cx = left + model.cx * w, cy = top + model.cy * h;

    // Light fixed in the world, from above and to one side.
    static constexpr float kLight[3] = { -0.42f, -0.62f, -0.66f };
    // Half vector for the highlight: between the light and the direction to the camera.
    float hv[3] = { kLight[0] - m[6], kLight[1] - m[7], kLight[2] - m[8] };
    const float hl = std::sqrt(hv[0] * hv[0] + hv[1] * hv[1] + hv[2] * hv[2]);
    if (hl > 1e-6f) { hv[0] /= hl; hv[1] /= hl; hv[2] /= hl; }

    int n = 0;
    for (int fi = 0; fi < model.face_count; ++fi) {
        const Face& f = model.faces[fi];
        if (m[6] * f.nx + m[7] * f.ny + m[8] * f.nz >= 0.0f) continue; // facing away
        const Material& mat = kMats[f.mat];
        const uint16_t idx[3] = { f.a, f.b, f.c };
        Tri& t = out[n++];
        t.depth = -3.0f * mat.bias; // decals and trim win against the surface under them
        for (int i = 0; i < 3; ++i) {
            const Vert& v = model.verts[idx[i]];
            t.x[i] = cx + (m[0] * v.x + m[1] * v.y + m[2] * v.z) * w;
            t.y[i] = cy + (m[3] * v.x + m[4] * v.y + m[5] * v.z) * h;
            t.depth += m[6] * v.x + m[7] * v.y + m[8] * v.z;

            const float lit = std::max(0.0f, v.nx * kLight[0] + v.ny * kLight[1] + v.nz * kLight[2]);
            const float fill = std::max(0.0f, v.ny) * 0.12f; // faint bounce light from below
            float sp = std::max(0.0f, v.nx * hv[0] + v.ny * hv[1] + v.nz * hv[2]);
            sp *= sp; sp *= sp; sp *= sp; sp *= sp; // ^16
            // Night lantern mood: warm key light, cool shadows, a faint cold rim.
            float edge = 1.0f + (m[6] * v.nx + m[7] * v.ny + m[8] * v.nz); // 0 facing the camera, 1 at the silhouette
            edge = std::min(1.0f, std::max(0.0f, edge));
            const float rim = edge * edge * edge * 46.0f;
            const float shine = 180.0f * mat.gloss * sp;
            auto shade = [&](uint8_t base, float ambient, float key, float warm, float cold) {
                return (uint8_t)std::min(255.0f, (float)base * (ambient + key * lit + fill) + shine * warm + rim * cold);
            };
            t.r[i] = shade(mat.r, 0.44f, 0.82f, 1.00f, 0.55f);
            t.g[i] = shade(mat.g, 0.47f, 0.72f, 0.92f, 0.75f);
            t.b[i] = shade(mat.b, 0.55f, 0.58f, 0.76f, 1.00f);
        }
    }
    std::stable_sort(out, out + n, [](const Tri& a, const Tri& c) { return a.depth > c.depth; });
    return n;
}

// The inventory: same model, always seen from the front and slightly above.
inline int build_model_hud(const Model& model, float left, float top, float w, float h, Tri (&out)[kMaxTris]) {
    static constexpr float kFront[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.955f, -0.296f, 0.0f, 0.296f, 0.955f };
    return build_model(model, left, top, w, h, kFront, 0.0f, 0.0f, out);
}

} // namespace items_3d

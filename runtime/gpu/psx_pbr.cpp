#include "gpu/psx_pbr.h"

#include <cmath>
#include <cstdio>

namespace psx_pbr {
namespace {

inline Vec3 sub(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 add(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 mul(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline Vec3 unit(Vec3 a) {
    const float l = std::sqrt(dot(a, a));
    return l > 1e-12f ? mul(a, 1.0f / l) : Vec3{ 0.0f, 0.0f, 0.0f };
}

inline Vec3 rotate(const float r[9], Vec3 v) {
    return { r[0] * v.x + r[1] * v.y + r[2] * v.z, r[3] * v.x + r[4] * v.y + r[5] * v.z, r[6] * v.x + r[7] * v.y + r[8] * v.z };
}

} // namespace

bool load_lights(const char* path, std::vector<Light>& out) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    out.clear();
    char line[128];
    while (std::fgets(line, sizeof(line), f)) {
        Light l = { { 0, 0, 0 }, 9000.0f };
        if (line[0] == '#') continue;
        if (std::sscanf(line, "%f %f %f %f", &l.pos.x, &l.pos.y, &l.pos.z, &l.radius) >= 3 && l.radius > 0.0f) out.push_back(l);
    }
    std::fclose(f);
    return true;
}

Frame make_frame(const PsxHwCamera& camera, const std::vector<Light>& lights) {
    Frame frame = {};
    frame.moon = unit(rotate(camera.rot, unit({ 0.35f, -0.85f, -0.40f }))); // high in the sky (y points down)
    const Vec3 eye = { camera.pos[0], camera.pos[1], camera.pos[2] };
    const Vec3 focus = { 0.0f, 0.0f, 3500.0f }; // about where the player stands
    float best[kLanterns] = { 1e30f, 1e30f, 1e30f };
    for (const Light& l : lights) {
        const Vec3 view = rotate(camera.rot, sub(l.pos, eye));
        const Vec3 d = sub(view, focus);
        const float score = dot(d, d) / (l.radius * l.radius);
        for (int i = 0; i < kLanterns; ++i) {
            if (score >= best[i]) continue;
            for (int k = kLanterns - 1; k > i; --k) {
                best[k] = best[k - 1];
                frame.lantern[k] = frame.lantern[k - 1];
                frame.radius[k] = frame.radius[k - 1];
            }
            best[i] = score;
            frame.lantern[i] = view;
            frame.radius[i] = l.radius;
            break;
        }
    }
    return frame;
}

bool light_triangle(const Frame& frame, const Vec3 p[3], const float u[3], const float v[3], VertexLight out[3]) {
    const Vec3 e1 = sub(p[1], p[0]), e2 = sub(p[2], p[0]);
    const float du1 = u[1] - u[0], dv1 = v[1] - v[0], du2 = u[2] - u[0], dv2 = v[2] - v[0];
    const float det = du1 * dv2 - du2 * dv1;
    Vec3 n = unit(cross(e1, e2));
    if (std::fabs(det) < 1e-9f || dot(n, n) < 0.5f) return false;
    if (dot(n, p[0]) > 0.0f) n = mul(n, -1.0f); // the side that is seen faces the camera
    // the directions in space along which u and v grow, made square to the normal
    Vec3 t = mul(sub(mul(e1, dv2), mul(e2, dv1)), 1.0f / det);
    Vec3 b = mul(sub(mul(e2, du1), mul(e1, du2)), 1.0f / det);
    t = unit(sub(t, mul(n, dot(n, t))));
    b = sub(b, mul(n, dot(n, b)));
    b = unit(sub(b, mul(t, dot(t, b))));
    auto tangent = [&](Vec3 d, float w, float o[4]) {
        o[0] = dot(d, t);
        o[1] = dot(d, b);
        o[2] = dot(d, n);
        o[3] = w;
    };
    for (int k = 0; k < 3; ++k) {
        const Vec3 to_eye = unit(mul(p[k], -1.0f));
        for (int i = 0; i < kLanterns; ++i) {
            Vec3 d = { 0.0f, 0.0f, 0.0f };
            float reach = 0.0f;
            if (frame.radius[i] > 0.0f) {
                const Vec3 away = sub(frame.lantern[i], p[k]);
                const float q = dot(away, away) / (frame.radius[i] * frame.radius[i]);
                reach = q < 1.0f ? (1.0f - q) * (1.0f - q) : 0.0f;
                d = unit(away);
            }
            tangent(d, reach, out[k].lantern[i]);
            if (i < 2) tangent(unit(add(d, to_eye)), 0.0f, out[k].half_vector[i]);
        }
        tangent(frame.moon, 1.0f, out[k].moon);
    }
    return true;
}

void normal_from_picture(const uint32_t* argb, int w, int h, float strength, std::vector<uint32_t>& out) {
    std::vector<float> height((size_t)w * h);
    for (int i = 0; i < w * h; ++i) {
        const uint32_t p = argb[i];
        height[i] = (0.299f * ((p >> 16) & 255u) + 0.587f * ((p >> 8) & 255u) + 0.114f * (p & 255u)) / 255.0f;
    }
    auto at = [&](int x, int y) { // edges repeat: the tiles of a wall sit side by side
        x = x < 0 ? 0 : x >= w ? w - 1 : x;
        y = y < 0 ? 0 : y >= h ? h - 1 : y;
        return height[(size_t)y * w + x];
    };
    out.resize((size_t)w * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float dx = (at(x + 1, y - 1) + 2 * at(x + 1, y) + at(x + 1, y + 1) - at(x - 1, y - 1) - 2 * at(x - 1, y) - at(x - 1, y + 1)) / 4.0f;
            const float dy = (at(x - 1, y + 1) + 2 * at(x, y + 1) + at(x + 1, y + 1) - at(x - 1, y - 1) - 2 * at(x, y - 1) - at(x + 1, y - 1)) / 4.0f;
            const Vec3 n = unit({ -dx * strength, -dy * strength, 1.0f });
            auto byte = [](float v) { return (uint32_t)(v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v + 0.5f); };
            out[(size_t)y * w + x] = (byte(40.0f + 110.0f * height[(size_t)y * w + x]) << 24) |
                                     (byte((n.x * 0.5f + 0.5f) * 255.0f) << 16) |
                                     (byte((n.y * 0.5f + 0.5f) * 255.0f) << 8) | byte((n.z * 0.5f + 0.5f) * 255.0f);
        }
    }
}

} // namespace psx_pbr

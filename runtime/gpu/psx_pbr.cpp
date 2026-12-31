#include "gpu/psx_pbr.h"

#include <cmath>
#include <cstdio>
#include <cstring>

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

bool load_settings(const char* path, Settings& out) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    out = Settings();
    char line[128], name[16];
    while (std::fgets(line, sizeof(line), f)) {
        float v[3] = { 0, 0, 0 };
        if (line[0] == '#') continue;
        const int n = std::sscanf(line, "%15s %f %f %f", name, &v[0], &v[1], &v[2]) - 1;
        if (n < 1) continue;
        float* colour = !std::strcmp(name, "ambiente") ? out.ambient : !std::strcmp(name, "lanterna") ? out.lantern
                        : !std::strcmp(name, "lua") ? out.moon : nullptr;
        if (colour) {
            if (n == 3) for (int i = 0; i < 3; ++i) colour[i] = v[i];
        } else if (!std::strcmp(name, "alcance") && v[0] > 0.0f) out.range = v[0];
        else if (!std::strcmp(name, "relevo") && v[0] >= 0.0f) out.relief = v[0];
        else if (!std::strcmp(name, "brilho") && v[0] >= 0.0f) out.shine = v[0];
        else if (!std::strcmp(name, "chama") && v[0] >= 0.0f) out.flame = v[0];
    }
    std::fclose(f);
    return true;
}

namespace {

// A candle: two slow swells and a quick shiver, in its own time for each lantern.
float candle(double seconds, uint32_t seed, float amount) {
    auto unit01 = [](uint32_t v) {
        v = (v ^ 61u) ^ (v >> 16);
        v *= 9u;
        v ^= v >> 4;
        v *= 0x27d4eb2du;
        return (float)((v ^ (v >> 15)) & 0xFFFFu) / 65535.0f;
    };
    const double a = 6.2831853 * unit01(seed), b = 6.2831853 * unit01(seed + 1u);
    const float shiver = 2.0f * unit01(seed * 1000u + (uint32_t)(seconds * 12.0)) - 1.0f;
    return 1.0f + amount * (0.09f * (float)std::sin(seconds * 10.0 + a) + 0.06f * (float)std::sin(seconds * 25.7 + b) + 0.05f * shiver);
}

} // namespace

Frame make_frame(const PsxHwCamera& camera, const std::vector<Light>& lights, float range, double seconds, float flame) {
    Frame frame = {};
    frame.moon = unit(rotate(camera.rot, unit({ 0.35f, -0.85f, -0.40f }))); // high in the sky (y points down)
    const Vec3 eye = { camera.pos[0], camera.pos[1], camera.pos[2] };
    const Vec3 focus = { 0.0f, 0.0f, 3500.0f }; // about where the player stands
    float best[kLanterns + 1] = { 1e30f, 1e30f, 1e30f, 1e30f }; // one more than is used
    uint32_t seed[kLanterns] = { 0, 0, 0 };                     // where each one stands, for its flame
    for (const Light& l : lights) {
        const Vec3 view = rotate(camera.rot, sub(l.pos, eye));
        const Vec3 d = sub(view, focus);
        const float score = dot(d, d) / (l.radius * l.radius);
        for (int i = 0; i <= kLanterns; ++i) {
            if (score >= best[i]) continue;
            for (int k = kLanterns; k > i; --k) best[k] = best[k - 1];
            for (int k = kLanterns - 1; k > i; --k) {
                frame.lantern[k] = frame.lantern[k - 1];
                frame.radius[k] = frame.radius[k - 1];
                seed[k] = seed[k - 1];
            }
            best[i] = score;
            if (i < kLanterns) {
                frame.lantern[i] = view;
                frame.radius[i] = l.radius * range;
                seed[i] = (uint32_t)(int32_t)l.pos.x * 73856093u ^ (uint32_t)(int32_t)l.pos.z * 19349663u;
            }
            break;
        }
    }
    for (int i = 0; i < kLanterns; ++i) frame.weight[i] = 1.0f;
    // As the next lantern comes to rank with the last one, the last one dims to nothing.
    if (best[kLanterns] < 1e30f) {
        const float margin = (best[kLanterns] - best[kLanterns - 1]) / (best[kLanterns] * 0.35f + 1e-6f);
        frame.weight[kLanterns - 1] = margin < 0.0f ? 0.0f : margin > 1.0f ? 1.0f : margin;
    }
    for (int i = 0; i < kLanterns; ++i) {
        frame.flicker[i] = candle(seconds, seed[i], flame);
        frame.weight[i] *= frame.flicker[i];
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
                reach = q < 1.0f ? (1.0f - q) * (1.0f - q) * frame.weight[i] : 0.0f;
                d = unit(away);
            }
            tangent(d, reach, out[k].lantern[i]);
            if (i < 2) tangent(unit(add(d, to_eye)), 0.0f, out[k].half_vector[i]);
        }
        tangent(frame.moon, 1.0f, out[k].moon);
    }
    return true;
}

namespace {

inline int clampi(int v, int hi) { return v < 0 ? 0 : v >= hi ? hi - 1 : v; }
inline float luma(uint32_t p) { return (0.299f * ((p >> 16) & 255u) + 0.587f * ((p >> 8) & 255u) + 0.114f * (p & 255u)) / 255.0f; }

struct Plane { // a height field; its edges repeat, as tiles of a wall sit side by side
    int w, h;
    std::vector<float> v;
    float at(int x, int y) const { return v[(size_t)clampi(y, h) * w + clampi(x, w)]; }
};

// Average of the (2r+1) neighbours along x and/or y, edges repeating. One pass along each
// direction with a running sum: the cost does not grow with the radius.
Plane blur(const Plane& in, int rx, int ry) {
    Plane out = in;
    std::vector<float> line;
    auto pass = [&](int radius, int lines, int length, int across, int along) {
        if (radius <= 0) return;
        line.resize((size_t)length);
        for (int l = 0; l < lines; ++l) {
            float* first = &out.v[(size_t)l * across];
            for (int i = 0; i < length; ++i) line[i] = first[(size_t)i * along];
            double sum = 0.0;
            for (int k = -radius; k <= radius; ++k) sum += line[clampi(k, length)];
            for (int i = 0; i < length; ++i) {
                first[(size_t)i * along] = (float)(sum / (2 * radius + 1));
                sum += line[clampi(i + radius + 1, length)] - line[clampi(i - radius, length)];
            }
        }
    };
    pass(rx, in.h, in.w, in.w, 1);
    pass(ry, in.w, in.h, 1, in.w);
    return out;
}

// How much the brightness changes across (x) and down (y) the picture.
void grain(const uint32_t* argb, int w, int h, float& across, float& down) {
    across = down = 0.0f;
    for (int y = 0; y < h - 1; ++y) {
        for (int x = 0; x < w - 1; ++x) {
            const float a = luma(argb[y * w + x]);
            across += std::fabs(luma(argb[y * w + x + 1]) - a);
            down += std::fabs(luma(argb[(y + 1) * w + x]) - a);
        }
    }
}

} // namespace

const char* material_name(Material m) {
    return m == Material::Stone ? "stone" : m == Material::Wood ? "wood" : m == Material::Ground ? "ground" : "smooth";
}

Material classify(const uint32_t* argb, int w, int h) {
    float r = 0, g = 0, b = 0, l = 0, l2 = 0;
    for (int i = 0; i < w * h; ++i) {
        r += (argb[i] >> 16) & 255u;
        g += (argb[i] >> 8) & 255u;
        b += argb[i] & 255u;
        const float v = luma(argb[i]);
        l += v;
        l2 += v * v;
    }
    const float n = (float)(w * h);
    r /= n; g /= n; b /= n; l /= n;
    const float spread = std::sqrt(l2 / n - l * l > 0.0f ? l2 / n - l * l : 0.0f);
    const float hi = r > g ? (r > b ? r : b) : (g > b ? g : b), lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
    const float saturation = hi > 0.0f ? (hi - lo) / hi : 0.0f;
    float across, down;
    grain(argb, w, h, across, down);
    const bool lined = across > down * 1.45f || down > across * 1.45f;
    if (l > 0.68f) return Material::Smooth;                          // plaster, paper windows
    if (r >= g && g >= b && saturation > 0.16f) {
        if (l > 0.42f) return Material::Smooth;                      // straw mats, gilded screens
        return lined ? Material::Wood : Material::Ground;            // boards, or earth
    }
    if (saturation < 0.17f) return lined && spread < 0.17f ? Material::Wood : Material::Stone;
    return Material::Ground;                                         // moss, grass, water
}

void normal_from_picture(const uint32_t* argb, int w, int h, float relief, std::vector<uint32_t>& out, int& out_w, int& out_h) {
    const Material material = classify(argb, w, h);
    const int scale = (w <= 64 && h <= 64) ? 2 : 1;
    out_w = w * scale;
    out_h = h * scale;
    Plane height = { out_w, out_h, std::vector<float>((size_t)out_w * out_h) };
    for (int y = 0; y < out_h; ++y) { // enlarged smoothly: the original's pixels must not show as steps
        const float fy = (y + 0.5f) / scale - 0.5f;
        const int y0 = (int)std::floor(fy);
        const float ty = fy - y0;
        for (int x = 0; x < out_w; ++x) {
            const float fx = (x + 0.5f) / scale - 0.5f;
            const int x0 = (int)std::floor(fx);
            const float tx = fx - x0;
            auto src = [&](int i, int j) { return luma(argb[clampi(j, h) * w + clampi(i, w)]); };
            height.v[(size_t)y * out_w + x] = (src(x0, y0) * (1 - tx) + src(x0 + 1, y0) * tx) * (1 - ty) +
                                              (src(x0, y0 + 1) * (1 - tx) + src(x0 + 1, y0 + 1) * tx) * ty;
        }
    }
    float strength = 1.6f, shine = 0.10f, keep_x = 1.0f, keep_y = 1.0f;
    // The distances below are in texels of a PS1 picture. A larger replacement spreads the same
    // features over more texels, so they are measured in proportion and their slopes made up.
    const int big = (w > h ? w : h) > 64 ? (w > h ? w : h) / 64 : 1;
    Plane shape;
    if (material == Material::Stone) {
        // the faces of the stones stay even; what is darker than its surroundings is a joint
        shape = blur(height, big, big);
        const Plane around = blur(height, 4 * scale * big, 4 * scale * big);
        for (size_t i = 0; i < shape.v.size(); ++i) {
            const float joint = around.v[i] - shape.v[i];
            if (joint > 0.02f) shape.v[i] -= (joint - 0.02f) * 1.4f;
        }
        strength = 3.6f;
        shine = 0.30f;
    } else if (material == Material::Wood) {
        float across, down;
        grain(argb, w, h, across, down);
        const bool vertical = across > down; // boards standing up change across the picture
        shape = blur(height, vertical ? 0 : 3 * scale * big, vertical ? 3 * scale * big : 0); // follow the grain
        const Plane around = blur(shape, vertical ? 3 * scale * big : 0, vertical ? 0 : 3 * scale * big);
        for (size_t i = 0; i < shape.v.size(); ++i) {
            const float gap = around.v[i] - shape.v[i];
            if (gap > 0.008f) shape.v[i] -= (gap - 0.008f) * 3.5f; // the seams between boards
        }
        strength = 6.5f;
        shine = 0.45f;
        (vertical ? keep_y : keep_x) = 0.25f;
    } else if (material == Material::Ground) {
        shape = blur(height, big, big);
        strength = 2.4f;
        shine = 0.06f;
    } else {
        shape = blur(height, 2 * big, 2 * big);
        strength = 0.6f;
        shine = 0.05f;
    }
    strength *= relief * (float)(scale * big);
    out.resize((size_t)out_w * out_h);
    for (int y = 0; y < out_h; ++y) {
        for (int x = 0; x < out_w; ++x) {
            auto at = [&](int i, int j) { return shape.at(x + i, y + j); };
            const float dx = (at(1, -1) + 2 * at(1, 0) + at(1, 1) - at(-1, -1) - 2 * at(-1, 0) - at(-1, 1)) / 8.0f;
            const float dy = (at(-1, 1) + 2 * at(0, 1) + at(1, 1) - at(-1, -1) - 2 * at(0, -1) - at(1, -1)) / 8.0f;
            const Vec3 n = unit({ -dx * strength * keep_x * 2.0f, -dy * strength * keep_y * 2.0f, 1.0f });
            auto byte = [](float v) { return (uint32_t)(v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v + 0.5f); };
            out[(size_t)y * out_w + x] = (byte(255.0f * shine * (0.5f + height.at(x, y))) << 24) |
                                         (byte((n.x * 0.5f + 0.5f) * 255.0f) << 16) |
                                         (byte((n.y * 0.5f + 0.5f) * 255.0f) << 8) | byte((n.z * 0.5f + 0.5f) * 255.0f);
        }
    }
}

} // namespace psx_pbr

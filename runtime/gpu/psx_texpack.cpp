#include "gpu/psx_texpack.h"

#include <cstdio>

namespace psx_texpack {
namespace {

constexpr uint64_t kFnvStart = 1469598103934665603ull, kFnvPrime = 1099511628211ull;

inline void mix(uint64_t& h, uint32_t value) { // value: 16 bits, fed byte by byte
    h = (h ^ (value & 0xFFu)) * kFnvPrime;
    h = (h ^ ((value >> 8) & 0xFFu)) * kFnvPrime;
}

inline int depth_of(uint16_t tpage) {
    const int d = (tpage >> 7) & 3;
    return d > 2 ? 2 : d;
}

// The stored value of texel (u, v): a palette index, or a colour for 16-bit textures.
inline uint16_t texel(const uint16_t* vram, int page_x, int page_y, int depth, int u, int v) {
    const int per_word = depth == 0 ? 4 : depth == 1 ? 2 : 1;
    const uint16_t word = vram[((page_y + v) & 511) * 1024 + ((page_x + u / per_word) & 1023)];
    if (depth == 0) return (uint16_t)((word >> ((u & 3) * 4)) & 0xF);
    if (depth == 1) return (uint16_t)((word >> ((u & 1) * 8)) & 0xFF);
    return word;
}

inline uint16_t palette_entry(const uint16_t* vram, uint16_t clut, int index) {
    return vram[((clut >> 6) & 511) * 1024 + (((clut & 63) * 16 + index) & 1023)];
}

inline uint32_t to_argb(uint16_t p) {
    if (p == 0) return 0u;
    const uint32_t r = ((p & 31u) << 3) | ((p & 31u) >> 2);
    const uint32_t g = (((p >> 5) & 31u) << 3) | (((p >> 5) & 31u) >> 2);
    const uint32_t b = (((p >> 10) & 31u) << 3) | (((p >> 10) & 31u) >> 2);
    return ((p & 0x8000u) ? 0x80000000u : 0xFF000000u) | (r << 16) | (g << 8) | b;
}

} // namespace

bool rect_from_uv(uint16_t tpage, uint16_t clut, int umin, int vmin, int umax, int vmax, Rect& out) {
    const int du = umax - umin, dv = vmax - vmin;
    const int w = (du % 8) == 0 ? du : du + 1, h = (dv % 8) == 0 ? dv : dv + 1;
    if (w < 8 || h < 8 || umin < 0 || vmin < 0 || umin + w > 256 || vmin + h > 256) return false;
    out = { tpage, clut, umin, vmin, w, h };
    return true;
}

Hash hash_rect(const uint16_t* vram, const Rect& r) {
    const int depth = depth_of(r.tpage);
    const int px = (r.tpage & 15) * 64, py = ((r.tpage >> 4) & 1) * 256;
    Hash hash = { kFnvStart, 0 };
    mix(hash.texels, (uint32_t)depth);
    mix(hash.texels, (uint32_t)r.w);
    mix(hash.texels, (uint32_t)r.h);
    for (int v = 0; v < r.h; ++v) {
        for (int u = 0; u < r.w; ++u) mix(hash.texels, texel(vram, px, py, depth, r.u0 + u, r.v0 + v));
    }
    if (depth < 2) {
        hash.palette = kFnvStart;
        const int colours = depth == 0 ? 16 : 256;
        for (int i = 0; i < colours; ++i) mix(hash.palette, palette_entry(vram, r.clut, i));
    }
    return hash;
}

void decode_rect(const uint16_t* vram, const Rect& r, std::vector<uint32_t>& argb) {
    const int depth = depth_of(r.tpage);
    const int px = (r.tpage & 15) * 64, py = ((r.tpage >> 4) & 1) * 256;
    argb.resize((size_t)r.w * r.h);
    for (int v = 0; v < r.h; ++v) {
        for (int u = 0; u < r.w; ++u) {
            const uint16_t t = texel(vram, px, py, depth, r.u0 + u, r.v0 + v);
            argb[(size_t)v * r.w + u] = to_argb(depth < 2 ? palette_entry(vram, r.clut, t) : t);
        }
    }
}

bool write_tga(const char* path, int w, int h, const uint32_t* argb) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint8_t header[18] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                 (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h, (uint8_t)(h >> 8), 32, 0x28 };
    bool ok = std::fwrite(header, 1, sizeof(header), f) == sizeof(header);
    std::vector<uint8_t> row((size_t)w * 4);
    for (int y = 0; y < h && ok; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint32_t p = argb[(size_t)y * w + x];
            row[x * 4 + 0] = (uint8_t)p;
            row[x * 4 + 1] = (uint8_t)(p >> 8);
            row[x * 4 + 2] = (uint8_t)(p >> 16);
            row[x * 4 + 3] = (uint8_t)(p >> 24);
        }
        ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
    std::fclose(f);
    return ok;
}

bool read_tga(const char* path, int& w, int& h, std::vector<uint32_t>& argb) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    uint8_t head[18];
    bool ok = std::fread(head, 1, sizeof(head), f) == sizeof(head);
    const int type = ok ? head[2] : 0, bits = ok ? head[16] : 0;
    w = ok ? head[12] | (head[13] << 8) : 0;
    h = ok ? head[14] | (head[15] << 8) : 0;
    ok = ok && head[1] == 0 && (type == 2 || type == 10) && (bits == 24 || bits == 32) && w > 0 && h > 0 && w <= 1024 && h <= 1024;
    if (ok && head[0]) ok = std::fseek(f, head[0], SEEK_CUR) == 0;
    if (ok) {
        const int bytes = bits / 8;
        const size_t total = (size_t)w * h;
        argb.resize(total);
        auto pixel = [&](uint32_t& out) {
            uint8_t p[4] = { 0, 0, 0, 0xFF };
            if (std::fread(p, 1, (size_t)bytes, f) != (size_t)bytes) return false;
            out = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            return true;
        };
        for (size_t i = 0; i < total && ok;) {
            size_t count = 1;
            bool run = false;
            if (type == 10) {
                const int packet = std::fgetc(f);
                if (packet < 0) { ok = false; break; }
                count = (size_t)(packet & 127) + 1;
                run = (packet & 128) != 0;
            }
            if (i + count > total) { ok = false; break; }
            uint32_t value = 0;
            if (run) ok = pixel(value);
            for (size_t k = 0; k < count && ok; ++k) {
                if (!run) ok = pixel(value);
                argb[i++] = value;
            }
        }
        if (ok && !(head[17] & 0x20)) { // rows stored bottom up
            for (int y = 0; y < h / 2; ++y) {
                for (int x = 0; x < w; ++x) {
                    const uint32_t t = argb[(size_t)y * w + x];
                    argb[(size_t)y * w + x] = argb[(size_t)(h - 1 - y) * w + x];
                    argb[(size_t)(h - 1 - y) * w + x] = t;
                }
            }
        }
    }
    std::fclose(f);
    return ok;
}

} // namespace psx_texpack

#pragma once

// Texture pack mod: recognises a piece of a PS1 texture page by what it holds, so that it can
// be saved to a file and replaced by another one. Platform independent.

#include <cstdint>
#include <vector>

namespace psx_texpack {

// A rectangle of a texture page, as one primitive samples it.
struct Rect {
    uint16_t tpage; // only the page position and colour depth bits are used
    uint16_t clut;  // ignored for 16-bit textures
    int u0, v0, w, h;
};

struct Hash {
    uint64_t texels;  // palette indices (or the colours themselves for 16-bit textures)
    uint64_t palette; // the colours the indices stand for; 0 for 16-bit textures
};

// The rectangle covered by the texture coordinates of a primitive. Polygons name the last
// texel (0..63) and rectangles the one after it (0..64): both give a size of 64. Returns false
// for pieces too small to replace or reaching outside the page.
bool rect_from_uv(uint16_t tpage, uint16_t clut, int umin, int vmin, int umax, int vmax, Rect& out);

// `vram` is the 1024x512 video memory.
Hash hash_rect(const uint16_t* vram, const Rect& r);

// ARGB, with the PS1 transparency as alpha: 0 transparent, 0x80 semi-transparent, 0xFF solid.
void decode_rect(const uint16_t* vram, const Rect& r, std::vector<uint32_t>& argb);

// 32-bit uncompressed TGA.
bool write_tga(const char* path, int w, int h, const uint32_t* argb);
// Reads 24 or 32-bit true colour TGA, plain or run-length encoded, up to 1024x1024.
bool read_tga(const char* path, int& w, int& h, std::vector<uint32_t>& argb);

} // namespace psx_texpack

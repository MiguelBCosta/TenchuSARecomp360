#pragma once

// Experimental lighting mod: a normal map for each texture and a few lights placed in the
// world, computed from what the PS1 game hands over. Platform independent.
//
// View space is the GTE's: x right, y down, z into the screen, in world units.

#include <cstdint>
#include <vector>

#include "gpu/psx_hw_cmd.h"

namespace psx_pbr {

struct Vec3 {
    float x, y, z;
};

static constexpr int kLanterns = 3;

struct Light {
    Vec3 pos;     // world position
    float radius; // reaches nothing farther than this
};

// The lights of one frame, already in view space.
struct Frame {
    Vec3 lantern[kLanterns];
    float radius[kLanterns]; // 0: no lantern
    Vec3 moon;               // unit direction towards it
};

// Lines "x y z [radius]" in world units; '#' starts a comment.
bool load_lights(const char* path, std::vector<Light>& out);

// Picks the lanterns that matter most to what the camera looks at.
Frame make_frame(const PsxHwCamera& camera, const std::vector<Light>& lights);

// What the pixel shader takes per vertex, in the tangent space of the triangle: xyz is the
// direction towards a light and w how much of it arrives.
struct VertexLight {
    float lantern[kLanterns][4];
    float moon[4];
    float half_vector[2][4]; // for the highlights of the first two lanterns
};

// p: view-space corners; u, v: their texture coordinates. False for degenerate triangles.
bool light_triangle(const Frame& frame, const Vec3 p[3], const float u[3], const float v[3], VertexLight out[3]);

// Normal map taken from the brightness of a picture (ARGB). Red and green hold the slope
// along +u and +v, blue the outward part, alpha how shiny the texel is.
void normal_from_picture(const uint32_t* argb, int w, int h, float strength, std::vector<uint32_t>& out);

} // namespace psx_pbr

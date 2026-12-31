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

// Values that can be changed without building again (mods/pbr/ajustes.txt).
struct Settings {
    float ambient[3] = { 0.72f, 0.72f, 0.78f };
    float lantern[3] = { 1.45f, 0.82f, 0.36f };
    float moon[3] = { 0.20f, 0.29f, 0.52f };
    float range = 1.3f;  // multiplies the reach of every lantern
    float relief = 1.0f; // multiplies the depth of the normal maps
    float shine = 1.0f;  // multiplies the highlights
    float flame = 1.0f;  // how much the lanterns flicker (0: steady)
};

// Lines "name value [value value]": ambiente, lanterna, lua (three colours), alcance, relevo,
// brilho, chama (one number). Missing lines keep their values; '#' starts a comment.
bool load_settings(const char* path, Settings& out);

// The lights of one frame, already in view space.
struct Frame {
    Vec3 lantern[kLanterns];
    float radius[kLanterns]; // 0: no lantern
    float weight[kLanterns]; // the last one fades out before another takes its place
    float flicker[kLanterns]; // brightness of each flame at this instant, about 1
    Vec3 moon;               // unit direction towards it
};

// Lines "x y z [radius]" in world units; '#' starts a comment.
bool load_lights(const char* path, std::vector<Light>& out);

// Picks the lanterns that matter most to what the camera looks at.
Frame make_frame(const PsxHwCamera& camera, const std::vector<Light>& lights, float range = 1.0f, double seconds = 0.0,
                 float flame = 0.0f);

// What the pixel shader takes per vertex, in the tangent space of the triangle: xyz is the
// direction towards a light and w how much of it arrives.
struct VertexLight {
    float lantern[kLanterns][4];
    float moon[4];
    float half_vector[2][4]; // for the highlights of the first two lanterns
};

// p: view-space corners; u, v: their texture coordinates. False for degenerate triangles.
bool light_triangle(const Frame& frame, const Vec3 p[3], const float u[3], const float v[3], VertexLight out[3]);

// What a texture looks like it is made of, judged from its colours and its grain.
enum class Material { Smooth, Stone, Wood, Ground };
const char* material_name(Material m);
Material classify(const uint32_t* argb, int w, int h);

// Normal map made from a picture (ARGB), shaped by its material: deep joints for stone, relief
// across the grain for wood, little on plaster and paper. Red and green hold the slope along
// +u and +v, blue the outward part, alpha how shiny the texel is. The map is larger than the
// picture (out_w x out_h) so that the slopes are smooth. `relief` scales the depth.
void normal_from_picture(const uint32_t* argb, int w, int h, float relief, std::vector<uint32_t>& out, int& out_w, int& out_h);

} // namespace psx_pbr

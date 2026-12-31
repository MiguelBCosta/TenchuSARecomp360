#include "platform/xbox360/xenos_psx_renderer.h"

#if defined(__XSDK__) || defined(TARGET_XBOX360)

#include "gpu/psx_gpu.h"
#include "gpu/psx_hd_ui.h"
#include "gpu/xbox_tex_patch.h"
#if TENCHU_MOD_3D_ITEMS
#include "mods/items_3d.h"
#endif
#include "platform/pal.h"
#include "platform/xbox360/xenos_psx_shaders.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <vector>
#if TENCHU_MOD_TEXTURE_PACK
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#endif

struct PsxXenosVertex {
    float x, y, z, w;
    float r, g, b, a;
    float u, v;
};
static_assert(sizeof(PsxXenosVertex) == 40, "PsxXenosVertex must be 40 bytes");

static constexpr uint32_t kMaxVertsPerBlock = XenosPsxRenderer::kBlockBytes / sizeof(PsxXenosVertex);
static constexpr uint32_t kMaxBatches = 8192;
static constexpr int32_t kHdTexBase = 1000;
static constexpr int32_t kHdBadgeTexId = kHdTexBase + (int32_t)psx_hd_ui::kSheetCount;
static constexpr int32_t kHdBriefingTexId = kHdBadgeTexId + 1;
static constexpr int32_t kHdScreenTexId = kHdBriefingTexId + 1; // menu words
static constexpr int32_t kHdDigitsTexId = kHdScreenTexId + 1;
static constexpr int32_t kHdHeadingTexId = kHdDigitsTexId + 1;
static constexpr int32_t kHdBeamTexId = kHdHeadingTexId + 1;
static constexpr int32_t kHdCustomBgTexId = kHdBeamTexId + 1; // two: replacement backgrounds in mods/
#if TENCHU_MOD_HD_TEXT // the counts only exist with the mod
static constexpr int32_t kHdStageTexId = kHdCustomBgTexId + psx_hd_ui::kBackgroundCount; // stage selection pictures
static constexpr int32_t kHdItemTexId = kHdStageTexId + (int32_t)psx_hd_ui::kStageArtCount; // one per item description
#endif

#if TENCHU_MOD_TEXTURE_PACK
static constexpr int32_t kPackTexBase = 100000; // above every other texture id
static constexpr uint32_t kPackBudgetUs = 4000; // new textures prepared per frame, about this long
static constexpr int32_t kPackLater = -2;       // not prepared yet: the frame has had its share
static constexpr uint32_t kPackRects = 8192;    // remembered pieces of texture pages (power of two)
#if TENCHU_MOD_PBR
static constexpr uint32_t kPackTextures = 2048; // every scenery piece gets a normal map
static constexpr uint32_t kPbrBlockBytes = 6u * 1024u * 1024u;
struct PbrVertex {
    float x, y, z, w;
    float r, g, b, a;
    float u, v;
    psx_pbr::VertexLight light;
};
static_assert(sizeof(PbrVertex) == 136, "PbrVertex must be 136 bytes");
#else
static constexpr uint32_t kPackTextures = 384;  // replacement textures kept loaded
#endif
#endif

struct DrawBatch {
    uint32_t first_vert;
    uint32_t vert_count;
    int32_t tex_idx;       // -1 = untextured, 0..63 = PS1 cache, >=1000 = HD UI/badge
    int16_t sc_x, sc_y;    // target pixel scissor
    int16_t sc_w, sc_h;
    uint8_t blend_mode;    // 0=opaque, 1..4=STP 0..3, 5=HD alpha, 6=HD add, 7=HD sub
    uint8_t alpha_mode;    // 0=(0.1,2.0), 1=(0.75,2.0), 2=(0.1,0.75), 3=(0.004,2.0)
    uint8_t depth_mode;    // 0=off, 1=test+write, 2=test only (PGXP 3D geometry only)
    uint8_t lit;           // 1: vertices are in the lit buffer, drawn with the lighting shaders
};

// Scratch staging buffers (never on stack).
alignas(16) static uint32_t g_tex_stage[256 * 256];
alignas(16) static uint32_t g_fb_stage[640 * 480];
alignas(16) static uint32_t g_hd_stage[512 * 512];
static DrawBatch g_batches[kMaxBatches];
static uint32_t g_used_tex_indices[XenosPsxRenderer::kTexCacheSlots];

static inline uint32_t ps1_to_argb_flag(uint16_t p, uint8_t& out_flag) {
    if (p == 0) {
        out_flag = 0;
        return 0x00000000u;
    }
    uint32_t r = ((uint32_t)(p & 0x1Fu) << 3) | ((uint32_t)(p & 0x1Fu) >> 2);
    uint32_t g = ((uint32_t)((p >> 5) & 0x1Fu) << 3) | ((uint32_t)((p >> 5) & 0x1Fu) >> 2);
    uint32_t b = ((uint32_t)((p >> 10) & 0x1Fu) << 3) | ((uint32_t)((p >> 10) & 0x1Fu) >> 2);
    if (p & 0x8000u) {
        out_flag = 2;
        return (0x80u << 24) | (r << 16) | (g << 8) | b;
    }
    out_flag = 1;
    return (0xFFu << 24) | (r << 16) | (g << 8) | b;
}

static inline uint16_t read_vram_hw(const PsxGpu& gpu, uint32_t x, uint32_t y) {
    return gpu.vram[(y & 511u) * PsxGpu::VRAM_W + (x & 1023u)];
}

static void decode_psx_page_256(const PsxGpu& gpu, uint16_t tpage, uint16_t clut, uint32_t tex_window,
                                uint32_t* out_argb, bool& out_has_stp0, bool& out_has_stp1) {
    const uint32_t tx = (tpage & 0x0Fu) * 64u;
    const uint32_t ty = ((tpage >> 4) & 0x01u) * 256u;
    const uint32_t depth = (tpage >> 7) & 3u;
    const uint32_t cx = (clut & 0x3Fu) * 16u;
    const uint32_t cy = (clut >> 6) & 0x1FFu;

    const uint32_t mask_x = (tex_window & 0x1Fu) << 3;
    const uint32_t mask_y = ((tex_window >> 5) & 0x1Fu) << 3;
    const uint32_t off_x  = ((tex_window >> 10) & 0x1Fu) << 3;
    const uint32_t off_y  = ((tex_window >> 15) & 0x1Fu) << 3;
    const bool has_win = (mask_x != 0 || mask_y != 0);

    uint32_t clut_argb[256];
    uint8_t clut_flags[256];
    if (depth == 0) {
        const uint16_t* clut_row = &gpu.vram[(cy & 511u) * PsxGpu::VRAM_W];
        for (uint32_t i = 0; i < 16u; ++i) {
            clut_argb[i] = ps1_to_argb_flag(clut_row[(cx + i) & 1023u], clut_flags[i]);
        }
    } else if (depth == 1) {
        const uint16_t* clut_row = &gpu.vram[(cy & 511u) * PsxGpu::VRAM_W];
        for (uint32_t i = 0; i < 256u; ++i) {
            clut_argb[i] = ps1_to_argb_flag(clut_row[(cx + i) & 1023u], clut_flags[i]);
        }
    }

    // Track whether STP0 (bit 0) / STP1 (bit 1) actually appear in decoded pixels branchlessly.
    uint32_t stp_mask = 0u;

    if (!has_win && depth == 0) {
        for (uint32_t v = 0; v < 256u; ++v) {
            uint32_t* dst = out_argb + v * 256u;
            const uint16_t* vram_row = &gpu.vram[((ty + v) & 511u) * PsxGpu::VRAM_W];
            for (uint32_t u4 = 0; u4 < 64u; ++u4) {
                const uint16_t hw = vram_row[(tx + u4) & 1023u];
                const uint32_t i0 = hw & 0xFu;
                const uint32_t i1 = (hw >> 4) & 0xFu;
                const uint32_t i2 = (hw >> 8) & 0xFu;
                const uint32_t i3 = hw >> 12;
                dst[0] = clut_argb[i0];
                dst[1] = clut_argb[i1];
                dst[2] = clut_argb[i2];
                dst[3] = clut_argb[i3];
                stp_mask |= clut_flags[i0] | clut_flags[i1] | clut_flags[i2] | clut_flags[i3];
                dst += 4;
            }
        }
    } else if (!has_win && depth == 1) {
        for (uint32_t v = 0; v < 256u; ++v) {
            uint32_t* dst = out_argb + v * 256u;
            const uint16_t* vram_row = &gpu.vram[((ty + v) & 511u) * PsxGpu::VRAM_W];
            for (uint32_t u2 = 0; u2 < 128u; ++u2) {
                const uint16_t hw = vram_row[(tx + u2) & 1023u];
                const uint32_t i0 = hw & 0xFFu;
                const uint32_t i1 = hw >> 8;
                dst[0] = clut_argb[i0];
                dst[1] = clut_argb[i1];
                stp_mask |= clut_flags[i0] | clut_flags[i1];
                dst += 2;
            }
        }
    } else {
        for (uint32_t v = 0; v < 256u; ++v) {
            uint32_t sv = has_win ? ((v & ~mask_y) | (off_y & mask_y)) : v;
            sv &= 0xFFu;
            const uint32_t row_off = v * 256u;
            const uint32_t vy = (ty + sv) & 511u;
            const uint16_t* vram_row = &gpu.vram[vy * PsxGpu::VRAM_W];

            if (depth == 0) {
                for (uint32_t u = 0; u < 256u; ++u) {
                    uint32_t su = has_win ? ((u & ~mask_x) | (off_x & mask_x)) : u;
                    uint16_t hw = vram_row[(tx + ((su & 0xFFu) >> 2)) & 1023u];
                    uint32_t idx = (hw >> ((su & 3u) * 4u)) & 0xFu;
                    out_argb[row_off + u] = clut_argb[idx];
                    stp_mask |= clut_flags[idx];
                }
            } else if (depth == 1) {
                for (uint32_t u = 0; u < 256u; ++u) {
                    uint32_t su = has_win ? ((u & ~mask_x) | (off_x & mask_x)) : u;
                    uint16_t hw = vram_row[(tx + ((su & 0xFFu) >> 1)) & 1023u];
                    uint32_t idx = (su & 1u) ? (hw >> 8) : (hw & 0xFFu);
                    out_argb[row_off + u] = clut_argb[idx];
                    stp_mask |= clut_flags[idx];
                }
            } else {
                for (uint32_t u = 0; u < 256u; ++u) {
                    uint32_t su = has_win ? ((u & ~mask_x) | (off_x & mask_x)) : u;
                    uint16_t hw = vram_row[(tx + (su & 0xFFu)) & 1023u];
                    uint8_t fl = 0;
                    out_argb[row_off + u] = ps1_to_argb_flag(hw, fl);
                    stp_mask |= fl;
                }
            }
        }
    }

    out_has_stp0 = (stp_mask & 1u) != 0;
    out_has_stp1 = (stp_mask & 2u) != 0;
}

static inline uint32_t hash_tex_key(uint16_t key_tpage, uint16_t key_clut, uint32_t tex_window) {
    uint32_t h = (uint32_t)key_tpage | ((uint32_t)key_clut << 16);
    h ^= tex_window * 0x9E3779B1u;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h & (XenosPsxRenderer::kTexHashBuckets - 1u);
}

bool XenosPsxRenderer::init(uint32_t disp_w, uint32_t disp_h) {
    if (ready_) return true;
    disp_w_ = disp_w;
    disp_h_ = disp_h;

    static const XsdkVertexElement kUntexLayout[] = {
        { .usage = XSDK_USAGE_POSITION, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 0 },
        { .usage = XSDK_USAGE_COLOR,    .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 16 },
    };
    static const XsdkVertexElement kTexLayout[] = {
        { .usage = XSDK_USAGE_POSITION, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 0 },
        { .usage = XSDK_USAGE_COLOR,    .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 16 },
        { .usage = XSDK_USAGE_TEXCOORD, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 32 },
    };
    static const uint32_t kStride = sizeof(PsxXenosVertex);

    NTSTATUS st = xsdk_shader_load(&untex_vs_, psx_untex_vs_container, sizeof(psx_untex_vs_container));
    if (NT_SUCCESS(st)) st = xsdk_shader_load(&untex_ps_, psx_untex_ps_container, sizeof(psx_untex_ps_container));
    if (NT_SUCCESS(st)) st = xsdk_shader_set_vertex_layout(&untex_vs_, kUntexLayout, 2, &kStride);
    if (NT_SUCCESS(st)) st = xsdk_shader_load(&tex_vs_, psx_tex_vs_container, sizeof(psx_tex_vs_container));
    if (NT_SUCCESS(st)) st = xsdk_shader_load(&tex_ps_, psx_tex_ps_container, sizeof(psx_tex_ps_container));
    if (NT_SUCCESS(st)) st = xsdk_shader_set_vertex_layout(&tex_vs_, kTexLayout, 3, &kStride);
    if (!NT_SUCCESS(st)) {
        pal_log("[X360 HW] Failed to load Xenos shaders: 0x%08X\n", (unsigned)st);
        shutdown();
        return false;
    }

    vring_ = xsdk_gpu_alloc(kRingBlocks * kBlockBytes);
    if (!vring_) {
        pal_log("[X360 HW] Failed to allocate vertex ring (%u bytes)\n",
                (unsigned)(kRingBlocks * kBlockBytes));
        shutdown();
        return false;
    }
    vring_addr_ = xsdk_gpu_address(vring_);

    idx_buf_ = xsdk_gpu_alloc(kMaxVertsPerBlock * sizeof(uint32_t));
    if (!idx_buf_) {
        pal_log("[X360 HW] Failed to allocate identity index buffer (%u bytes)\n",
                (unsigned)(kMaxVertsPerBlock * sizeof(uint32_t)));
        shutdown();
        return false;
    }
    idx_buf_addr_ = xsdk_gpu_address(idx_buf_);
    for (uint32_t i = 0; i < kMaxVertsPerBlock; ++i) {
        idx_buf_[i] = i;
    }
    __asm__ volatile("sync" ::: "memory");
    xsdk_gpu_invalidate(idx_buf_addr_, kMaxVertsPerBlock * sizeof(uint32_t));

    for (uint32_t i = 0; i < kTexHashBuckets; ++i) {
        tex_hash_[i] = -1;
    }

    for (uint32_t i = 0; i < 2; ++i) {
        st = xsdk_texture_create(&fallback_tex_[i], XSDK_FORMAT_A8R8G8B8, kFallbackW, kFallbackH, 1, true);
        if (!NT_SUCCESS(st)) {
            pal_log("[X360 HW] Failed to allocate fallback texture %u: 0x%08X\n", (unsigned)i, (unsigned)st);
            shutdown();
            return false;
        }
        fallback_ready_[i] = true;
    }

    XsdkRaster rast = {};
    rast.cull = XSDK_CULL_NONE;
    rast.fill = XSDK_FILL_SOLID;
    xsdk_gpu_raster_state(&raster_none_, &rast);

    XsdkDepthStencil ds = {};
    ds.depth_test = false;
    ds.depth_write = false;
    xsdk_gpu_depth_stencil_state(&ds_off_, &ds);

    // Depth buffer for PGXP 3D geometry (opaque writes, semi-transparent tests only).
    XsdkDepthStencil dsw = {};
    dsw.depth_test = true;
    dsw.depth_write = true;
    dsw.depth_compare = XSDK_COMPARE_LESS_EQUAL;
    xsdk_gpu_depth_stencil_state(&ds_test_write_, &dsw);

    XsdkDepthStencil dsr = {};
    dsr.depth_test = true;
    dsr.depth_write = false;
    dsr.depth_compare = XSDK_COMPARE_LESS_EQUAL;
    xsdk_gpu_depth_stencil_state(&ds_test_only_, &dsr);
    xsdk_gpu_set_depth_clear(1.0f, 0);

    auto make_blend = [](XsdkBlendState& out, uint32_t cs, uint32_t cd, uint32_t op) {
        XsdkBlend b = {};
        b.color_source = cs;
        b.color_dest = cd;
        b.color_op = op;
        b.alpha_source = XSDK_BLEND_ONE;
        b.alpha_dest = XSDK_BLEND_ZERO;
        b.alpha_op = XSDK_BLEND_OP_ADD;
        b.write_mask = XSDK_WRITE_ALL;
        xsdk_gpu_blend_state(&out, &b);
    };
    make_blend(blend_opaque_, XSDK_BLEND_ONE, XSDK_BLEND_ZERO, XSDK_BLEND_OP_ADD);
    make_blend(blend_stp_[0], XSDK_BLEND_CONSTANT_COLOR, XSDK_BLEND_CONSTANT_COLOR, XSDK_BLEND_OP_ADD); // 0.5B + 0.5F
    make_blend(blend_stp_[1], XSDK_BLEND_ONE, XSDK_BLEND_ONE, XSDK_BLEND_OP_ADD);                        // B + F
    make_blend(blend_stp_[2], XSDK_BLEND_ONE, XSDK_BLEND_ONE, XSDK_BLEND_OP_REVERSE_SUBTRACT);           // B - F
    make_blend(blend_stp_[3], XSDK_BLEND_CONSTANT_COLOR, XSDK_BLEND_ONE, XSDK_BLEND_OP_ADD);             // B + 0.25F
    make_blend(blend_hd_alpha_, XSDK_BLEND_SRC_ALPHA, XSDK_BLEND_ONE_MINUS_SRC_ALPHA, XSDK_BLEND_OP_ADD);
    make_blend(blend_hd_add_,   XSDK_BLEND_SRC_ALPHA, XSDK_BLEND_ONE, XSDK_BLEND_OP_ADD);
    make_blend(blend_hd_sub_,   XSDK_BLEND_SRC_ALPHA, XSDK_BLEND_ONE, XSDK_BLEND_OP_REVERSE_SUBTRACT);

    XsdkSampler sp = {};
    sp.mag_filter = XSDK_FILTER_POINT;
    sp.min_filter = XSDK_FILTER_POINT;
    sp.mip_filter = XSDK_FILTER_POINT;
    sp.address_u = XSDK_ADDRESS_WRAP;
    sp.address_v = XSDK_ADDRESS_WRAP;
    sp.address_w = XSDK_ADDRESS_CLAMP;
    xsdk_texture_sampler_state(&sampler_point_, &sp);

    XsdkSampler sl = {};
    sl.mag_filter = XSDK_FILTER_LINEAR;
    sl.min_filter = XSDK_FILTER_LINEAR;
    sl.mip_filter = XSDK_FILTER_POINT;
    sl.address_u = XSDK_ADDRESS_CLAMP;
    sl.address_v = XSDK_ADDRESS_CLAMP;
    sl.address_w = XSDK_ADDRESS_CLAMP;
    xsdk_texture_sampler_state(&sampler_linear_, &sl);

#if ENABLE_HD_UI_TEXTURES
    if (NT_SUCCESS(xsdk_texture_create(&hd_badges_tex_, XSDK_FORMAT_A8R8G8B8, 256, 64, 1, true))) {
        psx_hd_ui::synthesize_badges_atlas(g_hd_stage);
        xsdk_texture_upload(&hd_badges_tex_, 0, g_hd_stage, 256u * 4u);
        xsdk_gpu_invalidate(hd_badges_tex_.address, hd_badges_tex_.size_bytes);
        hd_badges_ready_ = true;
    }
#endif

#if TENCHU_MOD_TEXTURE_PACK
    pack_init();
#endif
    ready_ = true;
    pal_log("[X360 HW] Xenos 720p renderer ready (%ux%u, 4:3 centered, %u tex cache slots, HD UI=%d)\n",
            (unsigned)disp_w_, (unsigned)disp_h_, (unsigned)kTexCacheSlots, hd_badges_ready_ ? 1 : 0);
    return true;
}

void XenosPsxRenderer::shutdown() {
#if TENCHU_MOD_TEXTURE_PACK
    pack_shutdown();
#endif
    if (vring_) {
        (void)xsdk_gpu_wait(xsdk_gpu_fence(), 500);
    }
    for (uint32_t i = 0; i < psx_hd_ui::kSheetCount; ++i) {
        if (hd_sheets_[i].ready) {
            xsdk_texture_free(&hd_sheets_[i].tex);
            hd_sheets_[i].ready = false;
        }
    }
#if TENCHU_MOD_HD_TEXT
    for (uint32_t i = 0; i < psx_hd_ui::kItemHelpCount; ++i) {
        if (item_ready_[i]) {
            xsdk_texture_free(&item_tex_[i]);
            item_ready_[i] = false;
        }
    }
    if (screen_tex_ready_) {
        xsdk_texture_free(&screen_tex_);
        screen_tex_ready_ = false;
        screen_built_ = nullptr;
    }
    for (int i = 0; i < psx_hd_ui::kBackgroundCount; ++i) {
        if (custom_bg_ready_[i]) {
            xsdk_texture_free(&custom_bg_tex_[i]);
            custom_bg_ready_[i] = false;
        }
    }
    for (uint32_t i = 0; i < psx_hd_ui::kStageArtCount; ++i) {
        if (stage_ready_[i]) {
            xsdk_texture_free(&stage_tex_[i]);
            stage_ready_[i] = false;
        }
    }
    if (beam_ready_) {
        xsdk_texture_free(&beam_tex_);
        beam_ready_ = false;
    }
    if (heading_ready_) {
        xsdk_texture_free(&heading_tex_);
        heading_ready_ = false;
    }
    if (digits_ready_) {
        xsdk_texture_free(&digits_tex_);
        digits_ready_ = false;
    }
    if (briefing_tex_ready_) {
        xsdk_texture_free(&briefing_tex_);
        briefing_tex_ready_ = false;
        briefing_built_ = nullptr;
    }
#endif
    if (hd_badges_ready_) {
        xsdk_texture_free(&hd_badges_tex_);
        hd_badges_ready_ = false;
    }
    for (uint32_t i = 0; i < kTexCacheSlots; ++i) {
        if (tex_cache_[i].allocated) {
            xsdk_texture_free(&tex_cache_[i].tex);
            tex_cache_[i].allocated = false;
            tex_cache_[i].valid = false;
        }
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (fallback_ready_[i]) {
            xsdk_texture_free(&fallback_tex_[i]);
            fallback_ready_[i] = false;
        }
    }
    if (idx_buf_) {
        xsdk_gpu_free(idx_buf_);
        idx_buf_ = nullptr;
        idx_buf_addr_ = 0;
    }
    if (vring_) {
        xsdk_gpu_free(vring_);
        vring_ = nullptr;
        vring_addr_ = 0;
    }
    if (tex_ps_.microcode) xsdk_shader_free(&tex_ps_);
    if (tex_vs_.microcode) xsdk_shader_free(&tex_vs_);
    if (untex_ps_.microcode) xsdk_shader_free(&untex_ps_);
    if (untex_vs_.microcode) xsdk_shader_free(&untex_vs_);
    ready_ = false;
}

void XenosPsxRenderer::rebuild_tex_hash() {
    for (uint32_t i = 0; i < kTexHashBuckets; ++i) {
        tex_hash_[i] = -1;
    }
    for (uint32_t i = 0; i < kTexCacheSlots; ++i) {
        const TexEntry& e = tex_cache_[i];
        if (!e.valid) continue;
        uint32_t h = hash_tex_key(e.tpage_key, e.clut, e.tex_window);
        while (tex_hash_[h] >= 0) {
            h = (h + 1u) & (kTexHashBuckets - 1u);
        }
        tex_hash_[h] = (int16_t)i;
    }
}

int32_t XenosPsxRenderer::get_or_upload_tex(const PsxGpu& gpu, uint16_t tpage, uint16_t clut,
                                            uint32_t tex_window, PsxXenosStats& stats) {
    const uint16_t key_tpage = (uint16_t)(tpage & 0x19Fu);
    const uint32_t tx = key_tpage & 0x0Fu;
    const uint32_t ty = (key_tpage >> 4) & 0x01u;
    const uint32_t depth = (key_tpage >> 7) & 3u;
    const uint32_t span = (depth == 0) ? 1u : (depth == 1) ? 2u : 4u;
    const uint32_t cy = (clut >> 6) & 0x1FFu;
    const uint16_t key_clut = (depth < 2) ? clut : 0u;

    uint32_t cur_pgen[4] = {};
    for (uint32_t i = 0; i < span; ++i) {
        cur_pgen[i] = gpu.page_gen[ty * 16u + ((tx + i) & 15u)];
    }
    const uint32_t cur_cgen = (depth < 2) ? gpu.clut_row_gen[cy] : 0u;

    // The list being drawn lost its textures in video memory (PsxHwSlot::stale): reuse the
    // newest copy already uploaded instead of reading what has replaced them.
    if (hold_textures_) {
        int32_t best = -1;
        uint32_t h2 = hash_tex_key(key_tpage, key_clut, tex_window);
        for (uint32_t probe = 0; probe < kTexHashBuckets; ++probe) {
            const int16_t idx = tex_hash_[h2];
            if (idx < 0) break;
            const TexEntry& e = tex_cache_[idx];
            if (e.valid && e.tpage_key == key_tpage && e.clut == key_clut && e.tex_window == tex_window &&
                (best < 0 || e.last_used > tex_cache_[best].last_used)) {
                best = idx;
            }
            h2 = (h2 + 1u) & (kTexHashBuckets - 1u);
        }
        if (best >= 0) {
            tex_cache_[best].last_used = ++use_counter_;
            tex_cache_[best].last_frame_used = render_gen_;
            stats.tex_hits++;
            return best;
        }
    }

    int32_t hit_slot = -1;
    uint32_t h = hash_tex_key(key_tpage, key_clut, tex_window);
    for (uint32_t probe = 0; probe < kTexHashBuckets; ++probe) {
        const int16_t idx = tex_hash_[h];
        if (idx < 0) break;
        TexEntry& e = tex_cache_[idx];
        if (e.valid && e.tpage_key == key_tpage && e.clut == key_clut && e.tex_window == tex_window) {
            bool match = (e.clut_gen_snap == cur_cgen);
            for (uint32_t s = 0; s < span && match; ++s) {
                if (e.page_gen_snap[s] != cur_pgen[s]) match = false;
            }
            if (match) {
                e.last_used = ++use_counter_;
                e.last_frame_used = render_gen_;
                stats.tex_hits++;
                return (int32_t)idx;
            }
            // Key matched but VRAM/CLUT content changed: reuse this exact slot if not bound this
            // frame. Otherwise keep probing: a newer copy of this key may sit further along.
            if (e.last_frame_used != render_gen_) {
                hit_slot = (int32_t)idx;
                break;
            }
        }
        h = (h + 1u) & (kTexHashBuckets - 1u);
    }

    int32_t victim_idx = hit_slot;
    bool need_rebuild = false;
    if (victim_idx < 0) {
        // First prefer an unallocated slot, then oldest LRU slot not used in the current frame.
        int32_t lru_any = 0;
        uint32_t lru_any_age = 0xFFFFFFFFu;
        int32_t lru_safe = -1;
        uint32_t lru_safe_age = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < kTexCacheSlots; ++i) {
            const TexEntry& e = tex_cache_[i];
            if (!e.allocated) {
                victim_idx = (int32_t)i;
                break;
            }
            if (e.last_frame_used != render_gen_ && e.last_used < lru_safe_age) {
                lru_safe_age = e.last_used;
                lru_safe = (int32_t)i;
            }
            if (e.last_used < lru_any_age) {
                lru_any_age = e.last_used;
                lru_any = (int32_t)i;
            }
        }
        if (victim_idx < 0) {
            if (lru_safe >= 0) {
                victim_idx = lru_safe;
            } else {
                return -1; // All 512 slots are bound in this frame; never clobber mid-frame.
            }
            need_rebuild = tex_cache_[victim_idx].valid;
            (void)lru_any;
        }
    }

    TexEntry& dst = tex_cache_[victim_idx];
    if (!dst.allocated) {
        if (!NT_SUCCESS(xsdk_texture_create(&dst.tex, XSDK_FORMAT_A8R8G8B8, kTexSize, kTexSize, 1, true))) {
            return -1;
        }
        dst.allocated = true;
    } else if (dst.last_fence != 0 && !xsdk_gpu_fence_done(dst.last_fence)) {
        (void)xsdk_gpu_wait(dst.last_fence, 200);
    }

    decode_psx_page_256(gpu, key_tpage, key_clut, tex_window, g_tex_stage, dst.has_stp0, dst.has_stp1);
    xsdk_texture_upload(&dst.tex, 0, g_tex_stage, kTexSize * 4u);
    xsdk_gpu_invalidate(dst.tex.address, dst.tex.size_bytes);

    dst.valid = true;
    dst.tpage_key = key_tpage;
    dst.clut = key_clut;
    dst.tex_window = tex_window;
    for (uint32_t s = 0; s < 4; ++s) dst.page_gen_snap[s] = cur_pgen[s];
    dst.clut_gen_snap = cur_cgen;
    dst.last_used = ++use_counter_;
    dst.last_frame_used = render_gen_;

    if (need_rebuild) {
        rebuild_tex_hash();
    } else if (hit_slot < 0) {
        uint32_t ins = hash_tex_key(key_tpage, key_clut, tex_window);
        while (tex_hash_[ins] >= 0) {
            ins = (ins + 1u) & (kTexHashBuckets - 1u);
        }
        tex_hash_[ins] = (int16_t)victim_idx;
    }

    stats.tex_uploads++;
    return victim_idx;
}

#if TENCHU_MOD_TEXTURE_PACK
static uint64_t pack_clock_us() {
    struct timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

// What preparing new textures costs, reported while it is happening.
void XenosPsxRenderer::pack_report() {
    if (pack_frame_count_ > 0u) {
        pack_total_count_ += pack_frame_count_;
        pack_total_us_ += pack_frame_us_;
        pack_frames_++;
        if (pack_frame_us_ > pack_worst_us_) pack_worst_us_ = pack_frame_us_;
        pack_frame_count_ = 0u;
        pack_frame_us_ = 0u;
    }
    if (pack_total_count_ != pack_logged_count_ && (render_gen_ % 120u) == 0u) {
        pack_logged_count_ = pack_total_count_;
        pal_log("[MOD] textures prepared: %u in %u frames, %u ms in all, worst frame %u ms\n", (unsigned)pack_total_count_,
                (unsigned)pack_frames_, (unsigned)(pack_total_us_ / 1000u), (unsigned)(pack_worst_us_ / 1000u));
    }
}

// pack_resolve, counting what a texture seen for the first time costs.
int32_t XenosPsxRenderer::pack_timed(const PsxGpu& gpu, const psx_texpack::Rect& rect) {
    const size_t known = pack_known_.size();
    const uint64_t start = pack_clock_us();
    const int32_t slot = pack_resolve(gpu, rect);
    if (pack_known_.size() != known) {
        pack_frame_count_++;
        pack_frame_us_ += (uint32_t)(pack_clock_us() - start);
    }
    return slot;
}

void XenosPsxRenderer::pack_init() {
    pack_rects_.assign(kPackRects, PackRect());
    pack_textures_.reserve(kPackTextures);
#if TENCHU_MOD_PBR
    static const uint32_t kPbrStride = sizeof(PbrVertex);
    static const XsdkVertexElement kPbrLayout[] = {
        { .usage = XSDK_USAGE_POSITION, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 0 },
        { .usage = XSDK_USAGE_COLOR, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 16 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 0, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 32 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 1, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 40 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 2, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 56 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 3, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 72 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 4, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 88 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 5, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 104 },
        { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 6, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 120 },
    };
    NTSTATUS st = xsdk_shader_load(&pbr_vs_, psx_pbr_vs_container, sizeof(psx_pbr_vs_container));
    if (NT_SUCCESS(st)) st = xsdk_shader_load(&pbr_ps_, psx_pbr_ps_container, sizeof(psx_pbr_ps_container));
    if (NT_SUCCESS(st)) st = xsdk_shader_set_vertex_layout(&pbr_vs_, kPbrLayout, 9, &kPbrStride);
    pbr_ring_ = NT_SUCCESS(st) ? xsdk_gpu_alloc(kRingBlocks * kPbrBlockBytes) : nullptr;
    pbr_ring_addr_ = pbr_ring_ ? xsdk_gpu_address(pbr_ring_) : 0u;
    const bool have_lights = psx_pbr::load_lights("game:\\mods\\pbr\\luzes.txt", pbr_lights_);
    pal_log("[MOD] lighting: %s, %u lantern positions%s\n", pbr_ring_ ? "ready" : "unavailable",
            (unsigned)pbr_lights_.size(), have_lights ? "" : " (no mods/pbr/luzes.txt)");
    pbr_adjust_ = psx_pbr::load_settings("game:\\mods\\pbr\\ajustes.txt", pbr_settings_);
    if (pbr_adjust_) pal_log("[MOD] lighting: mods/pbr/ajustes.txt loaded\n");
#endif
    // Capturing is asked for by creating mods/texturas/capturar.txt
    if (FILE* f = std::fopen("game:\\mods\\texturas\\capturar.txt", "rb")) {
        std::fclose(f);
        static const char* const kDirs[] = { "game:\\mods\\texturas\\capturadas", "hdd:\\TenchuRecomp\\texturas" };
        (void)mkdir("hdd:\\TenchuRecomp", 0777);
        for (const char* dir : kDirs) {
            (void)mkdir(dir, 0777);
            const std::string probe = std::string(dir) + "\\lista.txt";
            if (FILE* p = std::fopen(probe.c_str(), "ab")) {
                std::fclose(p);
                pack_capture_dir_ = dir;
                break;
            }
        }
        pal_log("[MOD] texture capture: %s\n", pack_capture_dir_.empty() ? "no writable folder" : pack_capture_dir_.c_str());
    }
}

void XenosPsxRenderer::pack_shutdown() {
    for (PackTexture& t : pack_textures_) {
        xsdk_texture_free(&t.tex);
#if TENCHU_MOD_PBR
        xsdk_texture_free(&t.normal);
#endif
    }
#if TENCHU_MOD_PBR
    if (pbr_ring_) xsdk_gpu_free(pbr_ring_);
    pbr_ring_ = nullptr;
#endif
    pack_textures_.clear();
    pack_known_.clear();
    pack_rects_.clear();
}

// The replacement of one piece of texture, loading (and saving, when capturing) it the first time.
int32_t XenosPsxRenderer::pack_resolve(const PsxGpu& gpu, const psx_texpack::Rect& rect) {
    const psx_texpack::Hash hash = psx_texpack::hash_rect(gpu.vram, rect);
    const uint64_t key = hash.texels ^ (hash.palette * 0x9E3779B97F4A7C15ull);
    const auto found = pack_known_.find(key);
    if (found != pack_known_.end()) return found->second;
    // Preparing takes milliseconds. A stage brings hundreds of textures at once, so they are
    // spread over frames; until its turn a surface is drawn as the game has it.
    if (pack_frame_us_ >= kPackBudgetUs) return kPackLater;

    char texels[17], name[40], path[128];
    std::snprintf(texels, sizeof(texels), "%08x%08x", (unsigned)(hash.texels >> 32), (unsigned)hash.texels);
    std::snprintf(name, sizeof(name), "%s_%08x", texels, (unsigned)(hash.palette ^ (hash.palette >> 32)));
    std::vector<uint32_t> argb;
    if (!pack_capture_dir_.empty()) {
        psx_texpack::decode_rect(gpu.vram, rect, argb);
        std::snprintf(path, sizeof(path), "%s\\%s.tga", pack_capture_dir_.c_str(), name);
        if (psx_texpack::write_tga(path, rect.w, rect.h, argb.data())) {
            const std::string list = pack_capture_dir_ + "\\lista.txt";
            if (FILE* f = std::fopen(list.c_str(), "ab")) {
                std::fprintf(f, "%s %dx%d page %04x palette %04x at %d,%d\n", name, rect.w, rect.h,
                             (unsigned)rect.tpage, (unsigned)rect.clut, rect.u0, rect.v0);
                std::fclose(f);
            }
        }
    }

    // This palette's own file first, then one that serves every palette of the picture.
    int w = 0, h = 0;
    std::snprintf(path, sizeof(path), "game:\\mods\\texturas\\%s.tga", name);
    bool loaded = psx_texpack::read_tga(path, w, h, argb);
    if (!loaded) {
        std::snprintf(path, sizeof(path), "game:\\mods\\texturas\\%s.tga", texels);
        loaded = psx_texpack::read_tga(path, w, h, argb);
    }
    int32_t slot = -1;
#if TENCHU_MOD_PBR
    const bool replaced = loaded;
    // Only scenery is lit: a small piece with no replacement needs nothing.
    if (!loaded && pbr_ring_ && rect.w >= 32 && rect.h >= 32) { // the original, enlarged without smoothing to a size the console takes
        std::vector<uint32_t> source;
        psx_texpack::decode_rect(gpu.vram, rect, source);
        w = h = 32;
        while (w < rect.w) w *= 2;
        while (h < rect.h) h *= 2;
        argb.resize((size_t)w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) argb[(size_t)y * w + x] = source[(size_t)(y * rect.h / h) * rect.w + x * rect.w / w];
        loaded = true;
    }
#endif
    const bool sizes_ok = w >= 8 && h >= 8 && (w & (w - 1)) == 0 && (h & (h - 1)) == 0;
    if (loaded && !sizes_ok) pal_log("[MOD] %s: width and height must be powers of two\n", path);
    if (loaded && sizes_ok && pack_textures_.size() < kPackTextures) {
        PackTexture t = {};
        if (NT_SUCCESS(xsdk_texture_create(&t.tex, XSDK_FORMAT_A8R8G8B8, (uint32_t)w, (uint32_t)h, 1, true))) {
            for (const uint32_t p : argb) {
                const uint32_t a = p >> 24;
                if (a >= 0xC0u) t.has_stp0 = true;
                else if (a >= 0x40u) t.has_stp1 = true;
            }
            xsdk_texture_upload(&t.tex, 0, argb.data(), (uint32_t)w * 4u);
            xsdk_gpu_invalidate(t.tex.address, t.tex.size_bytes);
#if TENCHU_MOD_PBR
            t.replaced = replaced;
            t.scenery = rect.w >= 32 && rect.h >= 32; // walls, floors, roofs; characters use small pieces
            std::vector<uint32_t> normal;
            int nw = 0, nh = 0;
            std::snprintf(path, sizeof(path), "game:\\mods\\pbr\\%s_n.tga", texels);
            if (!psx_texpack::read_tga(path, nw, nh, normal) || nw < 32 || nh < 32 || (nw & (nw - 1)) || (nh & (nh - 1))) {
                psx_pbr::normal_from_picture(argb.data(), w, h, pbr_settings_.relief, normal, nw, nh);
                for (uint32_t& p : normal) { // alpha: how shiny the texel is
                    const float shine = (float)(p >> 24) * pbr_settings_.shine;
                    p = (p & 0x00FFFFFFu) | ((uint32_t)(shine > 255.0f ? 255.0f : shine) << 24);
                }
            }
            if (!NT_SUCCESS(xsdk_texture_create(&t.normal, XSDK_FORMAT_A8R8G8B8, (uint32_t)nw, (uint32_t)nh, 1, true))) {
                xsdk_texture_free(&t.tex);
                pack_known_[key] = -1;
                return -1;
            }
            xsdk_texture_upload(&t.normal, 0, normal.data(), (uint32_t)nw * 4u);
            xsdk_gpu_invalidate(t.normal.address, t.normal.size_bytes);
#endif
            slot = (int32_t)pack_textures_.size();
            pack_textures_.push_back(t);
        }
    }
    pack_known_[key] = slot;
    return slot;
}

// Hashing is repeated only when the video memory behind a piece has been written to.
int32_t XenosPsxRenderer::pack_lookup(const PsxGpu& gpu, const psx_texpack::Rect& rect) {
    const uint32_t depth = (rect.tpage >> 7) & 3u;
    const uint32_t tx = rect.tpage & 15u, ty = (rect.tpage >> 4) & 1u;
    const uint32_t span = depth == 0 ? 1u : depth == 1 ? 2u : 4u;
    const uint32_t clut = depth < 2 ? rect.clut : 0u;
    const uint64_t key = (uint64_t)(rect.tpage & 0x19Fu) | ((uint64_t)clut << 9) | ((uint64_t)rect.u0 << 25) |
                         ((uint64_t)rect.v0 << 33) | ((uint64_t)rect.w << 41) | ((uint64_t)rect.h << 50) | (1ull << 63);
    uint32_t gens = depth < 2 ? gpu.clut_row_gen[(rect.clut >> 6) & 511u] : 0u;
    for (uint32_t i = 0; i < span; ++i) gens = gens * 1000003u + gpu.page_gen[ty * 16u + ((tx + i) & 15u)];

    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (kPackRects - 1u);
    for (uint32_t probe = 0; probe < 32u; ++probe, h = (h + 1u) & (kPackRects - 1u)) {
        PackRect& r = pack_rects_[h];
        if (r.key == key) {
            // While an old list is redrawn (hold_textures_) video memory may hold something else.
            if (r.gens != gens && !hold_textures_) {
                r.gens = gens;
                r.slot = pack_timed(gpu, rect);
                if (r.slot == kPackLater) {
                    r.gens = gens - 1u; // ask again next frame
                    r.slot = -1;
                }
            }
            return r.slot;
        }
        if (r.key == 0) break;
    }
    if (hold_textures_) return -1;
    PackRect& r = pack_rects_[h]; // a free place, or the last one looked at
    r.key = key;
    r.gens = gens;
    r.slot = pack_timed(gpu, rect);
    if (r.slot == kPackLater) {
        r.gens = gens - 1u;
        r.slot = -1;
    }
    return r.slot;
}
#endif

#if TENCHU_MOD_HD_TEXT
// Old pictures stay in video memory after their screen is gone, so each place is asked about on
// its own: the picture being drawn decides, never the first one found.
bool XenosPsxRenderer::ensure_screen_words(const PsxGpu& gpu, uint32_t vram_x, uint32_t vram_y, uint16_t clut) {
    const int place = vram_y == 0u ? (vram_x == 512u ? 0 : 1) : (vram_x == 704u ? 2 : 3);
    // While an old list is redrawn (hold_textures_) video memory may hold something else.
    if (!hold_textures_ && screen_gen_[place] != gpu.vram_gen) {
        screen_gen_[place] = gpu.vram_gen;
        screen_found_[place] = psx_hd_ui::find_screen_text(gpu, vram_x, vram_y);
    }
    const psx_hd_ui::ScreenText* found = screen_found_[place];
    if (!found || !psx_hd_ui::screen_text_is(*found, vram_x, vram_y, clut)) return false;
    const int which = psx_hd_ui::screen_background_index(*found);
    if (found != screen_built_) {
        if (!screen_tex_ready_) {
            if (!NT_SUCCESS(xsdk_texture_create(&screen_tex_, XSDK_FORMAT_A8R8G8B8, psx_hd_ui::kBriefingW,
                                                psx_hd_ui::kBriefingTexH, 1, true))) {
                return false;
            }
            screen_tex_ready_ = true;
        }
        std::vector<uint32_t> stage(psx_hd_ui::kBriefingW * psx_hd_ui::kBriefingTexH);
        psx_hd_ui::synthesize_screen_text(gpu, *found, stage.data(), !load_custom_background(which));
        xsdk_texture_upload(&screen_tex_, 0, stage.data(), psx_hd_ui::kBriefingW * 4u);
        xsdk_gpu_invalidate(screen_tex_.address, screen_tex_.size_bytes);
        screen_built_ = found;
    }
    screen_shown_ = found;
    custom_bg_shown_ = custom_bg_ready_[which] ? which : -1;
    return true;
}

// Replacement pictures made with tools/make_background.py and kept next to the .xex:
// 0 = item selection, 1 = character selection. 1024x768, bytes in A, R, G, B order.
bool XenosPsxRenderer::load_custom_background(int which) {
    if (custom_bg_ready_[which]) return true;
    char intro[64] = {};
    if (which >= 3) std::snprintf(intro, sizeof(intro), "game:\\mods\\intro\\st%03d.raw", psx_hd_ui::intro_picture_number(which));
    FILE* f = std::fopen(which == 0 ? "game:\\mods\\fundo_itens.raw" : which == 1 ? "game:\\mods\\fundo_personagem.raw"
                         : which == 2 ? "game:\\mods\\fundo_mapa.raw" : intro, "rb");
    if (!f) return false;
    std::vector<uint32_t> stage(psx_hd_ui::kBriefingW * psx_hd_ui::kBriefingTexH, 0xFF000000u);
    const size_t want = (size_t)psx_hd_ui::kBriefingW * psx_hd_ui::kBriefingH;
    const size_t got = std::fread(stage.data(), sizeof(uint32_t), want, f);
    std::fclose(f);
    if (got != want) return false;
    XsdkTexture& tex = custom_bg_tex_[which];
    if (!NT_SUCCESS(xsdk_texture_create(&tex, XSDK_FORMAT_A8R8G8B8, psx_hd_ui::kBriefingW,
                                        psx_hd_ui::kBriefingTexH, 1, true))) {
        return false;
    }
    xsdk_texture_upload(&tex, 0, stage.data(), psx_hd_ui::kBriefingW * 4u);
    xsdk_gpu_invalidate(tex.address, tex.size_bytes);
    pal_log("[MOD] custom background %d loaded\n", which);
    custom_bg_ready_[which] = true;
    return true;
}

// A replacement picture for the stage selection: content_w x content_h pixels, A, R, G, B.
bool XenosPsxRenderer::load_custom_picture(const char* path, const psx_hd_ui::StageArtInfo& info, uint32_t* out) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    bool whole = true;
    for (uint32_t y = 0; y < info.content_h && whole; ++y) {
        whole = std::fread(out + (size_t)y * info.tex_w, sizeof(uint32_t), info.content_w, f) == info.content_w;
    }
    std::fclose(f);
    if (whole) pal_log("[MOD] %s loaded\n", path);
    return whole;
}

int XenosPsxRenderer::ensure_stage_art(const PsxGpu& gpu, int slot) {
    // While an old list is redrawn (hold_textures_) video memory may hold something else.
    if (hold_textures_ || stage_gen_[slot] == gpu.vram_gen) return stage_shown_[slot];
    stage_gen_[slot] = gpu.vram_gen;
    const int art = psx_hd_ui::stage_art_identify(gpu, slot);
    stage_shown_[slot] = art;
    if (art < 0 || stage_ready_[art]) return art;
    const int photo = psx_hd_ui::stage_art_photo(art);
    const psx_hd_ui::StageArtInfo info = psx_hd_ui::stage_art_info(art);
    std::vector<uint32_t> stage((size_t)info.tex_w * info.tex_h);
    const int text = psx_hd_ui::stage_art_intro_text(art);
    if (text) {
        char path[64];
        std::snprintf(path, sizeof(path), "game:\\mods\\intro\\texto%03d.raw", text);
        if (!load_custom_picture(path, info, stage.data())) return stage_shown_[slot] = -1;
    } else if (photo) { // without a replacement picture the game's own photo stays
        char path[64];
        std::snprintf(path, sizeof(path), "game:\\mods\\fases\\fase%02d.raw", photo);
        if (!load_custom_picture(path, info, stage.data())) return stage_shown_[slot] = -1;
    } else if (!psx_hd_ui::stage_art_is_scroll(art) ||
               !load_custom_picture("game:\\mods\\fundo_pergaminho.raw", info, stage.data())) {
        psx_hd_ui::synthesize_stage_art(gpu, art, stage.data());
    }
    XsdkTexture& tex = stage_tex_[art];
    if (!NT_SUCCESS(xsdk_texture_create(&tex, XSDK_FORMAT_A8R8G8B8, info.tex_w, info.tex_h, 1, true))) {
        return stage_shown_[slot] = -1;
    }
    xsdk_texture_upload(&tex, 0, stage.data(), info.tex_w * 4u);
    xsdk_gpu_invalidate(tex.address, tex.size_bytes);
    stage_ready_[art] = true;
    return art;
}

bool XenosPsxRenderer::ensure_beam(const PsxGpu& gpu) {
    if (hold_textures_ || beam_gen_ == gpu.vram_gen) return beam_shown_;
    beam_gen_ = gpu.vram_gen;
    beam_shown_ = psx_hd_ui::beam_loaded(gpu);
    if (beam_shown_ && !beam_ready_) {
        if (!NT_SUCCESS(xsdk_texture_create(&beam_tex_, XSDK_FORMAT_A8R8G8B8, psx_hd_ui::kBeamW, psx_hd_ui::kBeamH, 1, true))) {
            return beam_shown_ = false;
        }
        std::vector<uint32_t> stage(psx_hd_ui::kBeamW * psx_hd_ui::kBeamH);
        psx_hd_ui::synthesize_beam(gpu, stage.data());
        xsdk_texture_upload(&beam_tex_, 0, stage.data(), psx_hd_ui::kBeamW * 4u);
        xsdk_gpu_invalidate(beam_tex_.address, beam_tex_.size_bytes);
        beam_ready_ = true;
    }
    return beam_shown_;
}

bool XenosPsxRenderer::ensure_heading(const PsxGpu& gpu) {
    if (hold_textures_ || heading_gen_ == gpu.vram_gen) return heading_shown_;
    heading_gen_ = gpu.vram_gen;
    heading_shown_ = psx_hd_ui::heading_loaded(gpu);
    if (heading_shown_ && !heading_ready_) {
        if (!NT_SUCCESS(xsdk_texture_create(&heading_tex_, XSDK_FORMAT_A8R8G8B8, psx_hd_ui::kHeadingW,
                                            psx_hd_ui::kHeadingH, 1, true))) {
            return heading_shown_ = false;
        }
        std::vector<uint32_t> stage(psx_hd_ui::kHeadingW * psx_hd_ui::kHeadingH);
        psx_hd_ui::synthesize_heading(gpu, stage.data());
        xsdk_texture_upload(&heading_tex_, 0, stage.data(), psx_hd_ui::kHeadingW * 4u);
        xsdk_gpu_invalidate(heading_tex_.address, heading_tex_.size_bytes);
        heading_ready_ = true;
    }
    return heading_shown_;
}

bool XenosPsxRenderer::ensure_digits(const PsxGpu& gpu) {
    if (hold_textures_ || digits_gen_ == gpu.vram_gen) return digits_shown_;
    digits_gen_ = gpu.vram_gen;
    digits_shown_ = psx_hd_ui::digits_loaded(gpu);
    if (digits_shown_ && !digits_ready_) {
        if (!NT_SUCCESS(xsdk_texture_create(&digits_tex_, XSDK_FORMAT_A8R8G8B8, psx_hd_ui::kDigitsW,
                                            psx_hd_ui::kDigitsH, 1, true))) {
            return digits_shown_ = false;
        }
        std::vector<uint32_t> stage(psx_hd_ui::kDigitsW * psx_hd_ui::kDigitsH);
        psx_hd_ui::synthesize_digits(gpu, stage.data());
        xsdk_texture_upload(&digits_tex_, 0, stage.data(), psx_hd_ui::kDigitsW * 4u);
        xsdk_gpu_invalidate(digits_tex_.address, digits_tex_.size_bytes);
        digits_ready_ = true;
    }
    return digits_shown_;
}

int XenosPsxRenderer::ensure_item_help(const PsxGpu& gpu) {
    // While an old list is redrawn (hold_textures_) video memory may hold something else.
    if (hold_textures_ || item_gen_ == gpu.vram_gen) return item_shown_;
    item_gen_ = gpu.vram_gen;
    item_shown_ = psx_hd_ui::find_item_help(gpu);
    if (item_shown_ >= 0 && !item_ready_[item_shown_]) {
        XsdkTexture& tex = item_tex_[item_shown_];
        if (!NT_SUCCESS(xsdk_texture_create(&tex, XSDK_FORMAT_A8R8G8B8, psx_hd_ui::kItemHelpW,
                                            psx_hd_ui::kItemHelpH, 1, true))) {
            return item_shown_ = -1;
        }
        std::vector<uint32_t> stage(psx_hd_ui::kItemHelpW * psx_hd_ui::kItemHelpH);
        psx_hd_ui::synthesize_item_help(gpu, item_shown_, stage.data());
        xsdk_texture_upload(&tex, 0, stage.data(), psx_hd_ui::kItemHelpW * 4u);
        xsdk_gpu_invalidate(tex.address, tex.size_bytes);
        item_ready_[item_shown_] = true;
    }
    return item_shown_;
}

bool XenosPsxRenderer::ensure_briefing(const PsxGpu& gpu) {
    // While an old list is redrawn (hold_textures_) video memory no longer holds the picture.
    if (hold_textures_ || briefing_gen_ == gpu.vram_gen) return briefing_shown_;
    briefing_gen_ = gpu.vram_gen;
    const psx_hd_ui::Briefing* briefing = psx_hd_ui::find_briefing(gpu);
    briefing_shown_ = false;
    if (!briefing) return false;
    if (briefing != briefing_built_) {
        if (!briefing_tex_ready_) {
            if (!NT_SUCCESS(xsdk_texture_create(&briefing_tex_, XSDK_FORMAT_A8R8G8B8, 1024, 1024, 1, true))) return false;
            briefing_tex_ready_ = true;
        }
        std::vector<uint32_t> stage(1024u * 1024u, 0xFF000000u);
        psx_hd_ui::synthesize_briefing(gpu, *briefing, stage.data());
        xsdk_texture_upload(&briefing_tex_, 0, stage.data(), 1024u * 4u);
        xsdk_gpu_invalidate(briefing_tex_.address, briefing_tex_.size_bytes);
        briefing_built_ = briefing;
    }
    briefing_shown_ = true;
    return true;
}
#endif

bool XenosPsxRenderer::ensure_hd_sheet(uint32_t sheet_id) {
#if ENABLE_HD_UI_TEXTURES
    if (sheet_id >= psx_hd_ui::kSheetCount) return false;
    HdTexSlot& s = hd_sheets_[sheet_id];
    if (s.ready) return true;
    const psx_hd_ui::HdUiSheetDef& def = psx_hd_ui::get_sheet_def(sheet_id);
    if (!NT_SUCCESS(xsdk_texture_create(&s.tex, XSDK_FORMAT_A8R8G8B8, def.hd_w, def.hd_h, 1, true))) {
        return false;
    }
    psx_hd_ui::synthesize_sheet(sheet_id, g_hd_stage);
    xsdk_texture_upload(&s.tex, 0, g_hd_stage, (uint32_t)def.hd_w * 4u);
    xsdk_gpu_invalidate(s.tex.address, s.tex.size_bytes);
    s.ready = true;
    return true;
#else
    (void)sheet_id;
    return false;
#endif
}

void XenosPsxRenderer::draw_black_clear() {
    volatile uint32_t* base = vring_;
    (void)base;
    // Small dedicated clear emitted into the start of the active block by caller.
}

void XenosPsxRenderer::render_frame(PsxGpu& gpu, uint32_t resolve_addr, uint32_t frame_idx,
                                    PsxXenosStats* out_stats) {
    PsxXenosStats stats = {};
    if (!ready_) return;
    if (++render_gen_ == 0u) render_gen_ = 1u;
#if TENCHU_MOD_TEXTURE_PACK
    pack_report();
#endif

    const uint32_t blk = frame_idx % kRingBlocks;
    if (block_fence_[blk] != 0) {
        (void)xsdk_gpu_wait(block_fence_[blk], 200);
        block_fence_[blk] = 0;
    }

    volatile uint32_t* blk_ptr = vring_ + (blk * (kBlockBytes / 4u));
    const uint32_t blk_addr = vring_addr_ + (blk * kBlockBytes);
    PsxXenosVertex* vout = reinterpret_cast<PsxXenosVertex*>(const_cast<uint32_t*>(blk_ptr));

    // Set 1280x720 EDRAM target, full viewport/scissor, and default pipeline states
    xsdk_gpu_set_target(disp_w_, disp_h_);
    xsdk_gpu_set_viewport(0.0f, 0.0f, (float)disp_w_, (float)disp_h_, 0.0f, 1.0f);
    xsdk_gpu_set_scissor(0, 0, disp_w_, disp_h_);
    xsdk_gpu_set_raster(&raster_none_);
    xsdk_gpu_set_depth_stencil(&ds_off_);
    xsdk_gpu_set_blend(&blend_opaque_);

    // Clear full 1280x720 target to opaque black (guarantees clean pillarboxes)
    vout[0] = { -1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    vout[1] = {  1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    vout[2] = { -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    vout[3] = {  1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    vout[4] = {  1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    vout[5] = { -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    uint32_t vcount = 6;

    if (gpu.display_disabled) {
        xsdk_gpu_invalidate(blk_addr, vcount * sizeof(PsxXenosVertex));
        xsdk_gpu_set_vertices(0, blk_addr, vcount * sizeof(PsxXenosVertex));
        xsdk_gpu_set_shaders(&untex_vs_, &untex_ps_);
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 6);
        xsdk_gpu_resolve(resolve_addr, disp_w_, disp_h_, 0xFF000000u);
        block_fence_[blk] = xsdk_gpu_fence();
        if (out_stats) *out_stats = stats;
        return;
    }

    gpu.update_display_dims();
    const uint32_t psx_w = std::max(1u, gpu.display_w);
    const uint32_t psx_h = std::max(1u, gpu.display_h);
    const bool is_24bit = (gpu.disp_mode & 0x10u) != 0;
    const uint32_t disp_slot = gpu.active_hw_slot_for_y(gpu.disp_start_y);
    PsxHwSlot& slot = gpu.hw_slots[disp_slot];
    hold_textures_ = slot.stale;

    // 4:3 centered viewport inside 1280x720 (960x720 @ x=160)
    uint32_t vp_w = (disp_h_ * 4u) / 3u;
    uint32_t vp_h = disp_h_;
    if (vp_w > disp_w_) {
        vp_w = disp_w_;
        vp_h = (disp_w_ * 3u) / 4u;
    }
    const uint32_t vp_x = (disp_w_ - vp_w) / 2u;
    const uint32_t vp_y = (disp_h_ - vp_h) / 2u;

    const bool pure_fallback = is_24bit || slot.prims.empty();
    const bool vram_backdrop = !pure_fallback && slot.direct_vram_touched;
    const bool need_vram_tex = pure_fallback || vram_backdrop;
    static const float kFallbackAlpha[4] = { 0.0f, 2.0f, 0.0f, 0.0f };
    uint32_t used_tex_count = 0;

    auto stage_vram_backdrop_quad = [&]() {
        gpu.render_display_rgba();
        const uint32_t uw = std::min(psx_w, kFallbackW);
        const uint32_t uh = std::min(psx_h, kFallbackH);
        const uint32_t fslot = frame_idx & 1u;
        if (fallback_fence_[fslot] != 0) {
            (void)xsdk_gpu_wait(fallback_fence_[fslot], 200);
            fallback_fence_[fslot] = 0;
        }
        for (uint32_t y = 0; y < uh; ++y) {
            std::memcpy(g_fb_stage + y * kFallbackW,
                        gpu.display_rgba.data() + y * gpu.display_w,
                        uw * sizeof(uint32_t));
        }
        xsdk_texture_upload_rows(&fallback_tex_[fslot], 0, 0, uh, g_fb_stage, kFallbackW * 4u);
        xsdk_gpu_invalidate(fallback_tex_[fslot].address, fallback_tex_[fslot].size_bytes);

        const float u1 = ((float)uw - 0.5f) / (float)kFallbackW;
        const float v1 = ((float)uh - 0.5f) / (float)kFallbackH;
        const float u0 = 0.5f / (float)kFallbackW;
        const float v0 = 0.5f / (float)kFallbackH;
        vout[6]  = { -1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u0, v0 };
        vout[7]  = {  1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u1, v0 };
        vout[8]  = { -1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u0, v1 };
        vout[9]  = {  1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u1, v0 };
        vout[10] = {  1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u1, v1 };
        vout[11] = { -1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, u0, v1 };
        vcount = 12;
    };

    if (pure_fallback) {
        stats.used_fallback = true;
        stats.fallback_reason = is_24bit ? 1u : (slot.direct_vram_touched ? 3u : 2u);
        stage_vram_backdrop_quad();

        __asm__ volatile("sync" ::: "memory");
        xsdk_gpu_invalidate(blk_addr, vcount * sizeof(PsxXenosVertex));
        xsdk_gpu_set_vertices(0, blk_addr, vcount * sizeof(PsxXenosVertex));
        xsdk_gpu_set_shaders(&untex_vs_, &untex_ps_);
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 6);

        xsdk_gpu_set_viewport((float)vp_x, (float)vp_y, (float)vp_w, (float)vp_h, 0.0f, 1.0f);
        xsdk_gpu_set_scissor(vp_x, vp_y, vp_w, vp_h);
        xsdk_gpu_set_shaders(&tex_vs_, &tex_ps_);
        xsdk_gpu_set_texture(0, &fallback_tex_[frame_idx & 1u], &sampler_linear_);
        xsdk_gpu_set_pixel_constants(0, kFallbackAlpha, 1);
        xsdk_gpu_set_vertices(0, blk_addr + 6u * sizeof(PsxXenosVertex), 6u * sizeof(PsxXenosVertex));
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 6);
        stats.prims = 2;
        stats.batches = 1;
    } else {
        if (vram_backdrop) {
            // 16-bit direct-VRAM frame (e.g. TRAINING.STR) with HW overlay primitives (subtitles/fades).
            stats.used_fallback = true;
            stats.fallback_reason = 3u;
            stage_vram_backdrop_quad();
        }
        const int32_t disp_oy = gpu.disp_start_y;
        const float origin_x = (float)gpu.disp_start_x;
        const float origin_y = (float)disp_oy;
        const float inv_w = 2.0f / (float)psx_w;
        const float inv_h = 2.0f / (float)psx_h;
        const float sx_scale = (float)vp_w / (float)psx_w;
        const float sy_scale = (float)vp_h / (float)psx_h;

        uint32_t batch_count = 0;
        bool tex_used[kTexCacheSlots] = {};
#if TENCHU_MOD_TEXTURE_PACK
#endif
#if TENCHU_MOD_PBR
        const psx_pbr::VertexLight* lit = nullptr; // set while pushing a primitive the lights reach
        PbrVertex* const pbr_out = reinterpret_cast<PbrVertex*>(const_cast<uint32_t*>(pbr_ring_ + blk * (kPbrBlockBytes / 4u)));
        const uint32_t pbr_addr = pbr_ring_addr_ + blk * kPbrBlockBytes;
        uint32_t pcount = 0;
        const PsxHwCamera& camera = slot.camera;
        // ajustes.txt is read again now and then, so that it can be tuned while the game runs
        if (pbr_adjust_ && (render_gen_ % 120u) == 0u) psx_pbr::load_settings("game:\\mods\\pbr\\ajustes.txt", pbr_settings_);
        const psx_pbr::Frame lights = psx_pbr::make_frame(camera, pbr_lights_, pbr_settings_.range,
                                                          (double)pack_clock_us() * 1e-6, pbr_settings_.flame);
        const float view_cx = (float)gpu.disp_start_x + 0.5f * (float)psx_w, view_cy = (float)disp_oy + 0.5f * (float)psx_h;
#endif

        auto push_tri_batch = [&](const PsxHwPrim& pr, int32_t tex_idx, uint8_t blend_mode,
                                  uint8_t alpha_mode, bool raw_tex, uint8_t depth_mode) {
            uint32_t first = vcount;
            uint8_t is_lit = 0u;
#if TENCHU_MOD_PBR
            if (lit) {
                if (pcount + 3u > kPbrBlockBytes / sizeof(PbrVertex)) return;
                first = pcount;
                is_lit = 1u;
            } else
#endif
            if (vcount + 3u > kMaxVertsPerBlock) return;
            int32_t sx0 = (int32_t)vp_x + (int32_t)((float)(pr.sc_x1 - gpu.disp_start_x) * sx_scale);
            int32_t sy0 = (int32_t)vp_y + (int32_t)((float)(pr.sc_y1 - disp_oy) * sy_scale);
            int32_t sx1 = (int32_t)vp_x + (int32_t)((float)(pr.sc_x2 + 1 - gpu.disp_start_x) * sx_scale + 0.5f);
            int32_t sy1 = (int32_t)vp_y + (int32_t)((float)(pr.sc_y2 + 1 - disp_oy) * sy_scale + 0.5f);
            sx0 = std::max((int32_t)vp_x, sx0);
            sy0 = std::max((int32_t)vp_y, sy0);
            sx1 = std::min((int32_t)(vp_x + vp_w), sx1);
            sy1 = std::min((int32_t)(vp_y + vp_h), sy1);
            if (sx1 <= sx0 || sy1 <= sy0) return;

            const int16_t scx = (int16_t)sx0;
            const int16_t scy = (int16_t)sy0;
            const int16_t scw = (int16_t)(sx1 - sx0);
            const int16_t sch = (int16_t)(sy1 - sy0);

            // Semi-transparent prims (shadows) lie on the surface they decorate.
            const bool decal = depth_mode == 2u;
            // Flat sprites (item icons) keep the game's painter order, as without a depth
            // buffer: their fixed depth would otherwise hide the walls drawn after them.
            if (psx_hw_is_flat_sprite(pr)) depth_mode = 0u;

            if (batch_count > 0) {
                DrawBatch& prev = g_batches[batch_count - 1u];
                if (prev.tex_idx == tex_idx &&
                    prev.blend_mode == blend_mode &&
                    prev.alpha_mode == alpha_mode &&
                    prev.depth_mode == depth_mode && prev.lit == is_lit &&
                    prev.sc_x == scx && prev.sc_y == scy &&
                    prev.sc_w == scw && prev.sc_h == sch) {
                    prev.vert_count += 3u;
                } else {
                    if (batch_count >= kMaxBatches) return;
                    g_batches[batch_count++] = { first, 3u, tex_idx, scx, scy, scw, sch, blend_mode, alpha_mode, depth_mode, is_lit };
                }
            } else {
                g_batches[batch_count++] = { first, 3u, tex_idx, scx, scy, scw, sch, blend_mode, alpha_mode, depth_mode, is_lit };
            }

            const float uv_norm = 1.0f / 256.0f;
            const bool use_pgxp = (pr.flags & PSX_HW_PGXP) != 0u;
#if TENCHU_MOD_PBR
            // A lantern's paper is a small replaced piece standing where a light is: it flickers with it.
            float flame = 1.0f;
            if (!lit && use_pgxp && camera.valid && tex_idx >= kPackTexBase && pack_textures_[tex_idx - kPackTexBase].replaced &&
                !pack_textures_[tex_idx - kPackTexBase].scenery) {
                psx_pbr::Vec3 mid = { 0.0f, 0.0f, 0.0f };
                for (int i = 0; i < 3; ++i) {
                    const float z = pr.v[i].fz;
                    mid.x += (pr.v[i].fx - view_cx) * z / camera.h / 3.0f;
                    mid.y += (pr.v[i].fy - view_cy) * z / camera.h / 3.0f;
                    mid.z += z / 3.0f;
                }
                for (int i = 0; i < psx_pbr::kLanterns; ++i) {
                    const float dx = mid.x - lights.lantern[i].x, dy = mid.y - lights.lantern[i].y, dz = mid.z - lights.lantern[i].z;
                    if (lights.radius[i] > 0.0f && dx * dx + dy * dy + dz * dz < 700.0f * 700.0f) {
                        flame = 1.0f + (lights.flicker[i] - 1.0f) * 0.6f;
                        break;
                    }
                }
            }
#endif
            // Atlas edge bleed guard: pages are shared atlases, so point-sampling at/over a
            // triangle's UV bounds (float error, perspective extrapolation, WRAP) fetches a
            // neighbouring texture. Inset the UV extremes by a tiny amount.
            int32_t umin = pr.v[0].u, umax = pr.v[0].u, vmin = pr.v[0].v, vmax = pr.v[0].v;
            for (int i = 1; i < 3; ++i) {
                umin = std::min<int32_t>(umin, pr.v[i].u); umax = std::max<int32_t>(umax, pr.v[i].u);
                vmin = std::min<int32_t>(vmin, pr.v[i].v); vmax = std::max<int32_t>(vmax, pr.v[i].v);
            }
#if TENCHU_MOD_TEXTURE_PACK
            const float uv_eps = (tex_idx >= 0 && tex_idx < kPackTexBase) ? 0.03f : 0.0f;
#else
            const float uv_eps = (tex_idx >= 0) ? 0.03f : 0.0f;
#endif
            for (int i = 0; i < 3; ++i) {
                const PsxHwVert& pv = pr.v[i];
                float uf = (float)pv.u, vf = (float)pv.v;
                if (umax > umin) { if ((int32_t)pv.u == umax) uf -= uv_eps; else if ((int32_t)pv.u == umin) uf += uv_eps; }
                if (vmax > vmin) { if ((int32_t)pv.v == vmax) vf -= uv_eps; else if ((int32_t)pv.v == vmin) vf += uv_eps; }
                const float sx_f = use_pgxp ? pv.fx : (float)pv.x;
                const float sy_f = use_pgxp ? pv.fy : (float)pv.y;
                const float nx = (sx_f - origin_x) * inv_w - 1.0f;
                const float ny = 1.0f - (sy_f - origin_y) * inv_h;
                const float depth_f = pv.fz * (1.0f / 256.0f); // PGXP eye-space depth
                const float w_clip = use_pgxp ? std::clamp(depth_f, 0.01f, 2048.0f) : 1.0f;
                const float x_clip = nx * w_clip;
                const float y_clip = ny * w_clip;
                // Pull decals slightly toward the camera to avoid z-fighting.
                const float depth_bias = decal ? 0.996f : 1.0f;
                const float z_ndc = use_pgxp ? psx_hw_depth_ndc(pv.fz * depth_bias) : 0.5f;
                const float z_clip = z_ndc * w_clip;
                float cr, cg, cb;
                if (tex_idx >= 0) {
                    if (raw_tex) { cr = 1.0f; cg = 1.0f; cb = 1.0f; }
                    else {
                        cr = (float)pv.r * (1.0f / 128.0f);
                        cg = (float)pv.g * (1.0f / 128.0f);
                        cb = (float)pv.b * (1.0f / 128.0f);
                    }
                } else {
                    cr = (float)pv.r * (1.0f / 255.0f);
                    cg = (float)pv.g * (1.0f / 255.0f);
                    cb = (float)pv.b * (1.0f / 255.0f);
                }
                float out_u = uf * uv_norm, out_v = vf * uv_norm;
#if TENCHU_MOD_TEXTURE_PACK
                if (tex_idx >= kPackTexBase) { // the whole replacement covers just this piece of the page
                    out_u = (float)(pv.u - umin) / (float)std::max(umax - umin, 1);
                    out_v = (float)(pv.v - vmin) / (float)std::max(vmax - vmin, 1);
                }
#endif
#if TENCHU_MOD_PBR
                cr *= flame;
                cg *= flame;
                cb *= flame;
                if (lit) {
                    PbrVertex& o = pbr_out[pcount++];
                    o = { x_clip, y_clip, z_clip, w_clip, cr, cg, cb, 1.0f, out_u, out_v, lit[i] };
                    continue;
                }
#endif
                vout[vcount++] = { x_clip, y_clip, z_clip, w_clip, cr, cg, cb, 1.0f, out_u, out_v };
            }
            stats.prims++;
        };

        auto push_hd_tri = [&](const PsxHwPrim& pr, int32_t tex_idx, uint8_t blend_mode,
                               const PsxXenosVertex& v0, const PsxXenosVertex& v1, const PsxXenosVertex& v2) {
            if (vcount + 3u > kMaxVertsPerBlock) return;
            int32_t sx0 = (int32_t)vp_x + (int32_t)((float)(pr.sc_x1 - gpu.disp_start_x) * sx_scale);
            int32_t sy0 = (int32_t)vp_y + (int32_t)((float)(pr.sc_y1 - disp_oy) * sy_scale);
            int32_t sx1 = (int32_t)vp_x + (int32_t)((float)(pr.sc_x2 + 1 - gpu.disp_start_x) * sx_scale + 0.5f);
            int32_t sy1 = (int32_t)vp_y + (int32_t)((float)(pr.sc_y2 + 1 - disp_oy) * sy_scale + 0.5f);
            sx0 = std::max((int32_t)vp_x, sx0);
            sy0 = std::max((int32_t)vp_y, sy0);
            sx1 = std::min((int32_t)(vp_x + vp_w), sx1);
            sy1 = std::min((int32_t)(vp_y + vp_h), sy1);
            if (sx1 <= sx0 || sy1 <= sy0) return;

            const int16_t scx = (int16_t)sx0;
            const int16_t scy = (int16_t)sy0;
            const int16_t scw = (int16_t)(sx1 - sx0);
            const int16_t sch = (int16_t)(sy1 - sy0);

            if (batch_count > 0) {
                DrawBatch& prev = g_batches[batch_count - 1u];
                if (prev.tex_idx == tex_idx &&
                    prev.blend_mode == blend_mode &&
                    prev.alpha_mode == 3u &&
                    prev.depth_mode == 0u &&
                    prev.sc_x == scx && prev.sc_y == scy &&
                    prev.sc_w == scw && prev.sc_h == sch) {
                    prev.vert_count += 3u;
                } else {
                    if (batch_count >= kMaxBatches) return;
                    g_batches[batch_count++] = { vcount, 3u, tex_idx, scx, scy, scw, sch, blend_mode, 3u, 0u };
                }
            } else {
                g_batches[batch_count++] = { vcount, 3u, tex_idx, scx, scy, scw, sch, blend_mode, 3u, 0u };
            }
            vout[vcount++] = v0;
            vout[vcount++] = v1;
            vout[vcount++] = v2;
            stats.prims++;
        };

        auto emit_ps1_prim = [&](const PsxHwPrim& pr) -> bool {
            const bool textured = (pr.flags & PSX_HW_TEXTURED) != 0;
            const bool raw_tex  = (pr.flags & PSX_HW_RAW_TEX) != 0;
            const bool semi     = (pr.flags & PSX_HW_SEMI) != 0;
            const uint8_t stp_m = (uint8_t)(((pr.tpage >> 5) & 3u) + 1u); // 1..4

            const bool pgxp_3d = (pr.flags & PSX_HW_PGXP) != 0u;
            const uint8_t dtest = pgxp_3d ? 2u : 0u;
            const uint8_t dwrite = pgxp_3d ? 1u : 0u;

            if (!textured) {
                if (pgxp_3d) stats.pgxp_prims++;
                push_tri_batch(pr, -1, semi ? stp_m : 0u, 0u, false, semi ? dtest : dwrite);
                return false;
            }

#if ENABLE_HD_UI_TEXTURES
#if TENCHU_MOD_HD_TEXT
            if ((pr.flags & PSX_HW_BADGE) != 0u && pr.clut == 5u) { // confirm prompt in the HD font
                if (!briefing_shown_) return true; // no HD briefing: the small text stays
                PsxXenosVertex hv[3];
                for (int i = 0; i < 3; ++i) {
                    const PsxHwVert& pv = pr.v[i];
                    const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                    const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                    const float scale = (float)psx_hd_ui::kBriefingW / 320.0f;
                    const float bu = (float)pv.u * (float)psx_hd_ui::kPromptW * scale / 1024.0f;
                    const float bv = ((float)psx_hd_ui::kPromptRow + (float)pv.v * (float)psx_hd_ui::kPromptH * scale) / 1024.0f;
                    hv[i] = { nx, ny, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, bu, bv };
                }
                push_hd_tri(pr, kHdBriefingTexId, 5u, hv[0], hv[1], hv[2]);
                stats.hd_prims++;
                return true;
            }
#endif
            if ((pr.flags & PSX_HW_BADGE) != 0u) { // button badge placed by native code
                if (!hd_badges_ready_ || pr.clut >= 5u) return true;
                PsxXenosVertex hv[3];
                for (int i = 0; i < 3; ++i) {
                    const PsxHwVert& pv = pr.v[i];
                    const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                    const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                    const float bu = (float)((pr.clut + pv.u) * 48u) / 256.0f;
                    const float bv = (float)pv.v * (48.0f / 64.0f);
                    hv[i] = { nx, ny, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, bu, bv };
                }
                push_hd_tri(pr, kHdBadgeTexId, 5u, hv[0], hv[1], hv[2]);
                stats.hd_badges++;
                return true;
            }
#if TENCHU_MOD_HD_TEXT
            // Mission briefing picture: draw the HD version over the same area.
            if ((pr.flags & PSX_HW_TEXTURED) != 0u && ((pr.tpage >> 7) & 3u) == 1u &&
                pr.clut == (uint16_t)((480u << 6) | (640u >> 4))) {
                int ix[3], iy[3];
                bool inside = true;
                for (int i = 0; i < 3; ++i) {
                    ix[i] = (int)(pr.tpage & 15u) * 128 + pr.v[i].u - 1280;
                    iy[i] = (int)((pr.tpage >> 4) & 1u) * 256 + pr.v[i].v;
                    inside = inside && ix[i] >= 0 && ix[i] <= 320 && iy[i] >= 0 && iy[i] <= 240;
                }
                if (inside && ensure_briefing(gpu)) {
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        const float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        const float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        const float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, 1.0f, (float)ix[i] / 320.0f,
                                  (float)iy[i] / 240.0f * (float)psx_hd_ui::kBriefingH / 1024.0f };
                    }
                    push_hd_tri(pr, kHdBriefingTexId, 5u, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
            // Menu digits (4-bit sheet at (384,360), palette at (384,373)).
            if ((pr.tpage & 0x19Fu) == 0x16u && pr.clut == (uint16_t)((373u << 6) | (384u >> 4))) {
                bool inside = true;
                for (int i = 0; i < 3; ++i) inside = inside && pr.v[i].u <= 156 && pr.v[i].v >= 104 && pr.v[i].v <= 116;
                if (inside && ensure_digits(gpu)) {
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        const float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        const float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        const float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, 1.0f, (float)pv.u * 4.0f / (float)psx_hd_ui::kDigitsW,
                                  (float)(pv.v - 104) * 4.0f / (float)psx_hd_ui::kDigitsH };
                    }
                    push_hd_tri(pr, kHdDigitsTexId, 5u, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
            // "CHARACTER" heading (4-bit sprite at (320,64), palette at (320,256)).
            if ((pr.tpage & 0x19Fu) == 0x05u && pr.clut == (uint16_t)((256u << 6) | (320u >> 4))) {
                bool inside = true;
                for (int i = 0; i < 3; ++i) inside = inside && pr.v[i].u <= 128 && pr.v[i].v >= 64 && pr.v[i].v <= 96;
                if (inside && ensure_heading(gpu)) {
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        const float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        const float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        const float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, 1.0f, (float)pv.u / 128.0f, (float)(pv.v - 64) / 32.0f };
                    }
                    push_hd_tri(pr, kHdHeadingTexId, 5u, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
            // Spotlight over the chosen character (8-bit, 176x208 at (672,0), palette (512,255)).
            if ((pr.tpage & 0x19Fu) == 0x8Au && pr.clut == (uint16_t)((255u << 6) | (512u >> 4))) {
                bool inside = true;
                for (int i = 0; i < 3; ++i) inside = inside && pr.v[i].u >= 64 && pr.v[i].u <= 240 && pr.v[i].v <= 208;
                if (inside && ensure_beam(gpu)) {
                    uint8_t bm = 5u;
                    float va = 1.0f;
                    if (semi) { // same mapping as the other HD sheets
                        const uint32_t sm = (pr.tpage >> 5) & 3u;
                        if (sm == 0u) va = 0.5f;
                        else if (sm == 1u) bm = 6u;
                        else if (sm == 2u) bm = 7u;
                        else { bm = 6u; va = 0.25f; }
                    }
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        const float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        const float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        const float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, va, (float)(pv.u - 64) * 4.0f / (float)psx_hd_ui::kBeamW,
                                  (float)pv.v * 4.0f / (float)psx_hd_ui::kBeamH };
                    }
                    push_hd_tri(pr, kHdBeamTexId, bm, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
            // Stage selection: scroll, stage name and rank, each recognised by its place and palette.
            {
                int tx[3], ty[3], width = 1, height = 1, slot = -1;
                for (int i = 0; i < 3; ++i) {
                    const int s_i = psx_hd_ui::stage_art_slot(pr.tpage, pr.clut, pr.v[i].u, pr.v[i].v, tx[i], ty[i],
                                                              width, height);
                    if (s_i < 0 || (i > 0 && s_i != slot)) { slot = -1; break; }
                    slot = s_i;
                }
                const int art = slot >= 0 ? ensure_stage_art(gpu, slot) : -1;
                if (art >= 0) {
                    const psx_hd_ui::StageArtInfo info = psx_hd_ui::stage_art_info(art);
                    if (psx_hd_ui::stage_art_intro_text(art)) { // each text has its own size
                        width = (int)info.content_w / 3;
                        height = (int)info.content_h / 3;
                    }
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        const float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        const float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        const float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, 1.0f,
                                  (float)tx[i] / (float)width * (float)info.content_w / (float)info.tex_w,
                                  (float)ty[i] / (float)height * (float)info.content_h / (float)info.tex_h };
                    }
                    uint8_t bm = 5u;
                    if (semi) { // same mapping as the other HD sheets
                        const uint32_t sm = (pr.tpage >> 5) & 3u;
                        if (sm == 1u || sm == 3u) bm = 6u;
                        else if (sm == 2u) bm = 7u;
                        const float va = sm == 0u ? 0.5f : sm == 3u ? 0.25f : 1.0f;
                        for (PsxXenosVertex& v : hv) v.a = va;
                    }
                    push_hd_tri(pr, kHdStageTexId + art, bm, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
            // Item description picture, 4-bit at (640,256) with its palette at (640,306).
            if ((pr.tpage & 0x19Fu) == 0x1Au && pr.clut == (uint16_t)((306u << 6) | (640u >> 4))) {
                int ix[3], iy[3];
                bool inside = true;
                for (int i = 0; i < 3; ++i) {
                    ix[i] = pr.v[i].u;
                    iy[i] = pr.v[i].v;
                    inside = inside && ix[i] <= 244 && iy[i] <= 32;
                }
                const int item = inside ? ensure_item_help(gpu) : -1;
                if (item >= 0) {
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        const float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        const float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        const float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, 1.0f, (float)ix[i] / 256.0f, (float)iy[i] / 32.0f };
                    }
                    push_hd_tri(pr, kHdItemTexId + item, 5u, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
#endif
            if (gpu.hd_ui_active_mask != 0) {
                int32_t hd_id = psx_hd_ui::match_prim(gpu.hd_ui_active_mask, pr);
                if (hd_id >= 0 && ensure_hd_sheet((uint32_t)hd_id)) {
                    const psx_hd_ui::HdUiSheetDef& def = psx_hd_ui::get_sheet_def((uint32_t)hd_id);
                    const float u_max = (float)def.content_w / (float)def.hd_w;
                    const float v_max = (float)def.content_h / (float)def.hd_h;
                    const float u_scale = u_max / (float)def.pw;
                    const float v_scale = v_max / (float)def.ph;
                    float tr = 1.0f, tg = 1.0f, tb = 1.0f;
                    if (def.flags & psx_hd_ui::HD_FLAG_CLUT_TINT) {
                        psx_hd_ui::sample_clut_tint(gpu, pr.clut, tr, tg, tb);
                    }
                    uint8_t bm = 5u;
                    float va = 1.0f;
                    if (semi && (def.flags & psx_hd_ui::HD_FLAG_FORCE_OPAQUE) == 0u) {
                        uint32_t sm = (pr.tpage >> 5) & 3u;
                        if (sm == 0u)      { bm = 5u; va = 0.5f; }
                        else if (sm == 1u) { bm = 6u; va = 1.0f; }
                        else if (sm == 2u) { bm = 7u; va = 1.0f; }
                        else               { bm = 6u; va = 0.25f; }
                    }
                    PsxXenosVertex hv[3];
                    for (int i = 0; i < 3; ++i) {
                        const PsxHwVert& pv = pr.v[i];
                        const float nx = ((float)pv.x - origin_x) * inv_w - 1.0f;
                        const float ny = 1.0f - ((float)pv.y - origin_y) * inv_h;
                        float cr = raw_tex ? 1.0f : (float)pv.r * (1.0f / 128.0f);
                        float cg = raw_tex ? 1.0f : (float)pv.g * (1.0f / 128.0f);
                        float cb = raw_tex ? 1.0f : (float)pv.b * (1.0f / 128.0f);
                        cr *= tr; cg *= tg; cb *= tb;
                        float hu = std::clamp(((float)pv.u - (float)def.u0) * u_scale, 0.0f, u_max);
                        float hv_t = std::clamp(((float)pv.v - (float)def.v0) * v_scale, 0.0f, v_max);
                        hv[i] = { nx, ny, 0.0f, 1.0f, cr, cg, cb, va, hu, hv_t };
                    }
                    push_hd_tri(pr, kHdTexBase + hd_id, bm, hv[0], hv[1], hv[2]);
                    stats.hd_prims++;
                    return true;
                }
            }
#endif

#if TENCHU_MOD_3D_ITEMS
            const items_3d::Model* item = nullptr;
            if (const int half = items_3d::icon_half(gpu, pr, item)) {
                if (half == 1) {
                    float x0 = pr.v[0].fx, x1 = x0, y0 = pr.v[0].fy, y1 = y0;
                    for (int i = 1; i < 3; ++i) {
                        x0 = std::min(x0, pr.v[i].fx); x1 = std::max(x1, pr.v[i].fx);
                        y0 = std::min(y0, pr.v[i].fy); y1 = std::max(y1, pr.v[i].fy);
                    }
                    static items_3d::Tri mesh[items_3d::kMaxTris];
                    const bool hud = items_3d::is_hud_slot((int)x0 - gpu.disp_start_x, (int)y0 - disp_oy);
                    const int n = hud ? items_3d::build_model_hud(*item, x0, y0, x1 - x0, y1 - y0, mesh)
                                      : items_3d::build_model(*item, x0, y0, x1 - x0, y1 - y0, gpu.view_rot,
                        0.5f * (x0 + x1) - (float)gpu.disp_start_x - 0.5f * (float)psx_w,
                        0.5f * (y0 + y1) - (float)disp_oy - 0.5f * (float)psx_h, mesh);
                    for (int t = 0; t < n; ++t) {
                        PsxHwPrim m = pr;
                        m.flags = PSX_HW_PGXP; // keeps sub-pixel coordinates
                        for (int i = 0; i < 3; ++i) {
                            PsxHwVert& v = m.v[i];
                            v.fx = mesh[t].x[i]; v.fy = mesh[t].y[i]; v.fz = 300.0f;
                            v.r = mesh[t].r[i]; v.g = mesh[t].g[i]; v.b = mesh[t].b[i];
                        }
                        push_tri_batch(m, -1, 0u, 0u, false, 0u);
                    }
                }
                return false;
            }
#endif

            int32_t tidx = get_or_upload_tex(gpu, pr.tpage, pr.clut, pr.tex_window, stats);
            if (tidx < 0) return false;
            if (!tex_used[tidx]) {
                tex_used[tidx] = true;
                g_used_tex_indices[used_tex_count++] = (uint32_t)tidx;
            }
            bool has_stp0 = tex_cache_[tidx].has_stp0, has_stp1 = tex_cache_[tidx].has_stp1;
#if TENCHU_MOD_TEXTURE_PACK
            psx_texpack::Rect piece;
            // Only the 3D world: menus and pictures are drawn in 2D as many small tiles.
            if ((pr.flags & PSX_HW_PGXP) != 0u && pr.tex_window == 0u && psx_texpack::rect_from_uv(pr.tpage, pr.clut,
                    std::min({ pr.v[0].u, pr.v[1].u, pr.v[2].u }), std::min({ pr.v[0].v, pr.v[1].v, pr.v[2].v }),
                    std::max({ pr.v[0].u, pr.v[1].u, pr.v[2].u }), std::max({ pr.v[0].v, pr.v[1].v, pr.v[2].v }), piece)) {
                const int32_t slot = pack_lookup(gpu, piece);
                if (slot >= 0) {
                    tidx = kPackTexBase + slot;
                    has_stp0 = pack_textures_[slot].has_stp0;
                    has_stp1 = pack_textures_[slot].has_stp1;
                }
            }
#endif
            if ((pr.flags & PSX_HW_PGXP) != 0u) stats.pgxp_prims++;
#if TENCHU_MOD_PBR
            psx_pbr::VertexLight corners[3];
            lit = nullptr;
            // Solid world surfaces only: shadows, sprites and menus stay as the game drew them.
            if (tidx >= kPackTexBase && pack_textures_[tidx - kPackTexBase].scenery && !semi && camera.valid && !psx_hw_is_flat_sprite(pr)) {
                psx_pbr::Vec3 p[3];
                float tu[3], tv[3];
                for (int i = 0; i < 3; ++i) {
                    const float z = pr.v[i].fz;
                    p[i] = { (pr.v[i].fx - view_cx) * z / camera.h, (pr.v[i].fy - view_cy) * z / camera.h, z };
                    tu[i] = (float)pr.v[i].u;
                    tv[i] = (float)pr.v[i].v;
                }
                if (psx_pbr::light_triangle(lights, p, tu, tv, corners)) lit = corners;
            }
#endif
            if (semi && has_stp0 && has_stp1) {
                push_tri_batch(pr, tidx, 0u, 1u, raw_tex, dwrite);   // opaque pixels (a=1.0)
                push_tri_batch(pr, tidx, stp_m, 2u, raw_tex, dtest); // semi-trans pixels (a=0.5)
            } else if (semi && has_stp1 && !has_stp0) {
                push_tri_batch(pr, tidx, stp_m, 0u, raw_tex, dtest);
            } else if (semi) {
                push_tri_batch(pr, tidx, 0u, 0u, raw_tex, dtest);
            } else {
                push_tri_batch(pr, tidx, 0u, 0u, raw_tex, dwrite);
            }
#if TENCHU_MOD_PBR
            lit = nullptr;
#endif
            return false;
        };

        // Badges wait until the picture they belong to is complete: backgrounds are drawn as
        // many tiles, and the tiles after the one holding the icon would cover part of it.
        struct PendingBadge {
            const PsxHwPrim* prim;
            PsxXenosVertex q[4];
        };
        PendingBadge pending[8];
        uint32_t pending_count = 0;
        auto flush_badges = [&]() {
#if ENABLE_HD_UI_TEXTURES
            for (uint32_t i = 0; i < pending_count; ++i) {
                const PendingBadge& b = pending[i];
                push_hd_tri(*b.prim, kHdBadgeTexId, 5u, b.q[0], b.q[1], b.q[2]);
                push_hd_tri(*b.prim, kHdBadgeTexId, 5u, b.q[1], b.q[2], b.q[3]);
                stats.hd_badges++;
            }
#endif
            pending_count = 0;
        };

#if TENCHU_MOD_HD_TEXT
        // Menu words painted into a background are written again once all its tiles are down.
        const PsxHwPrim* words_prim = nullptr;
        PsxXenosVertex words_quad[4];
        auto flush_words = [&]() {
            if (!words_prim) return;
            if (custom_bg_shown_ >= 0) { // the whole picture is replaced before the words go on
                push_hd_tri(*words_prim, kHdCustomBgTexId + custom_bg_shown_, 5u, words_quad[0], words_quad[1], words_quad[2]);
                push_hd_tri(*words_prim, kHdCustomBgTexId + custom_bg_shown_, 5u, words_quad[1], words_quad[3], words_quad[2]);
            }
            push_hd_tri(*words_prim, kHdScreenTexId, 5u, words_quad[0], words_quad[1], words_quad[2]);
            push_hd_tri(*words_prim, kHdScreenTexId, 5u, words_quad[1], words_quad[3], words_quad[2]);
            stats.hd_prims++;
            words_prim = nullptr;
        };
        auto note_background = [&](const PsxHwPrim& pr) {
            if (words_prim || (pr.flags & PSX_HW_TEXTURED) == 0u || ((pr.tpage >> 7) & 3u) != 1u) return;
            // Which picture does this tile come from? (top-left vertex, in VRAM words/rows)
            const uint32_t px = (uint32_t)(pr.tpage & 15u) * 64u, py = (uint32_t)((pr.tpage >> 4) & 1u) * 256u;
            const uint32_t vx = px + pr.v[0].u / 2u;
            uint32_t bg_x = 0u;
            if (py == 256u && vx >= 704u && vx < 864u && ensure_screen_words(gpu, 704u, py, pr.clut)) bg_x = 704u;
            else if (py == 0u && vx >= 512u && vx < 672u && ensure_screen_words(gpu, 512u, py, pr.clut)) bg_x = 512u;
            else if (py == 0u && vx >= 640u && vx < 960u && ensure_screen_words(gpu, 640u, py, pr.clut)) bg_x = 640u;
            else if (py == 256u && vx >= 640u && vx < 800u && ensure_screen_words(gpu, 640u, py, pr.clut)) bg_x = 640u;
            if (!bg_x) return;
            // The background is drawn 1:1, so one vertex places the whole picture.
            const float ox = (float)pr.v[0].x - (float)((int)(px - bg_x) * 2 + pr.v[0].u);
            const float oy = (float)pr.v[0].y - (float)pr.v[0].v;
            const bool raw = (pr.flags & PSX_HW_RAW_TEX) != 0;
            const float cr = raw ? 1.0f : (float)pr.v[0].r * (1.0f / 128.0f);
            const float cg = raw ? 1.0f : (float)pr.v[0].g * (1.0f / 128.0f);
            const float cb = raw ? 1.0f : (float)pr.v[0].b * (1.0f / 128.0f);
            const float vmax = (float)psx_hd_ui::kBriefingH / (float)psx_hd_ui::kBriefingTexH;
            for (int i = 0; i < 4; ++i) {
                const float x = ox + ((i & 1) ? (float)psx_hd_ui::screen_picture_width(*screen_shown_) : 0.0f), y = oy + ((i & 2) ? 240.0f : 0.0f);
                words_quad[i] = { (x - origin_x) * inv_w - 1.0f, 1.0f - (y - origin_y) * inv_h, 0.0f, 1.0f, cr, cg, cb,
                                  1.0f, (i & 1) ? 1.0f : 0.0f, (i & 2) ? vmax : 0.0f };
            }
            words_prim = &pr;
        };
#endif

        auto maybe_emit_glossy_badges = [&](const PsxHwPrim& p0, const PsxHwPrim& p1) {
#if ENABLE_HD_UI_TEXTURES && ENABLE_XBOX_BUTTON_TEXTURES
            if (!hd_badges_ready_ || gpu.btn_stamped_mask == 0) return;
            if ((p0.flags & PSX_HW_TEXTURED) == 0 || ((p0.tpage >> 7) & 3u) != 1u) return;

            int32_t x0 = p0.v[0].x, x1 = p0.v[0].x, y0 = p0.v[0].y, y1 = p0.v[0].y;
            int32_t u0 = p0.v[0].u, u1 = p0.v[0].u, v0 = p0.v[0].v, v1 = p0.v[0].v;
            auto expand = [&](const PsxHwVert& pv) {
                if (pv.x < x0) x0 = pv.x;
                if (pv.x > x1) x1 = pv.x;
                if (pv.y < y0) y0 = pv.y;
                if (pv.y > y1) y1 = pv.y;
                if (pv.u < u0) u0 = pv.u;
                if (pv.u > u1) u1 = pv.u;
                if (pv.v < v0) v0 = pv.v;
                if (pv.v > v1) v1 = pv.v;
            };
            for (int i = 0; i < 3; ++i) { expand(p0.v[i]); expand(p1.v[i]); }
            if (x1 <= x0 || y1 <= y0 || u1 <= u0 || v1 <= v0) return;

            const uint32_t page_px_x = (uint32_t)(p0.tpage & 0x0Fu) * 128u; // 8bpp: 128 px per tpage col
            const uint32_t page_px_y = (uint32_t)((p0.tpage >> 4) & 1u) * 256u;
            const bool raw_tex = (p0.flags & PSX_HW_RAW_TEX) != 0;
            const float cr = raw_tex ? 1.0f : std::clamp((float)p0.v[0].r * (1.0f / 128.0f), 0.0f, 1.0f);
            const float cg = raw_tex ? 1.0f : std::clamp((float)p0.v[0].g * (1.0f / 128.0f), 0.0f, 1.0f);
            const float cb = raw_tex ? 1.0f : std::clamp((float)p0.v[0].b * (1.0f / 128.0f), 0.0f, 1.0f);
            const float sx_uv = (float)(x1 - x0) / (float)(u1 - u0);
            const float sy_uv = (float)(y1 - y0) / (float)(v1 - v0);

            for (uint32_t ri = 0; ri < xbox_tex_patch::kButtonRuleCount; ++ri) {
                if ((gpu.btn_stamped_mask & (1ULL << ri)) == 0) continue;
                const xbox_tex_patch::ButtonRule& r = xbox_tex_patch::kButtonRules[ri];
                if (r.bpp != 1u || r.opaque != 1u) continue;
                uint16_t rule_clut = (uint16_t)((r.cx >> 4) | (r.cy << 6));
                if (p0.clut != rule_clut) continue;
                int32_t qx0 = (int32_t)page_px_x + u0 - (int32_t)(r.ix * 2u);
                int32_t qy0 = (int32_t)page_px_y + v0 - (int32_t)r.iy;
                int32_t qx1 = qx0 + (u1 - u0);
                int32_t qy1 = qy0 + (v1 - v0);
                for (uint32_t pi = 0; pi < r.patch_count; ++pi) {
                    const xbox_tex_patch::ButtonPatch& bp = xbox_tex_patch::kButtonPatches[r.patch_start + pi];
                    if (bp.icon >= 5u) continue;
                    int32_t cx_b = (int32_t)bp.bx + 6;
                    int32_t cy_b = (int32_t)bp.by + 6;
                    if (cx_b < qx0 || cx_b >= qx1 || cy_b < qy0 || cy_b >= qy1) continue;
                    float bx0 = (float)x0 + ((float)bp.bx - 0.5f - (float)qx0) * sx_uv;
                    float by0 = (float)y0 + ((float)bp.by - 0.5f - (float)qy0) * sy_uv;
                    float bx1 = (float)x0 + ((float)bp.bx + 12.5f - (float)qx0) * sx_uv;
                    float by1 = (float)y0 + ((float)bp.by + 12.5f - (float)qy0) * sy_uv;
                    // Round on screen whatever the pixel shape (640-wide screens have narrow
                    // pixels); the right edge stays put so the label is not covered.
                    if (psx_w > 320u) { // the labels sit closer together on these screens
                        const float trim = (by1 - by0) * 0.06f;
                        by0 += trim;
                        by1 -= trim;
                    }
                    bx0 = bx1 - (by1 - by0) * 0.75f * (float)psx_w / (float)psx_h;
                    float nx0 = (bx0 - origin_x) * inv_w - 1.0f;
                    float nx1 = (bx1 - origin_x) * inv_w - 1.0f;
                    float ny0 = 1.0f - (by0 - origin_y) * inv_h;
                    float ny1 = 1.0f - (by1 - origin_y) * inv_h;
                    float bu0 = (float)(bp.icon * 48u) / 256.0f;
                    float bu1 = (float)((bp.icon + 1u) * 48u) / 256.0f;
                    float bv0 = 0.0f;
                    float bv1 = 48.0f / 64.0f;
                    PsxXenosVertex q0 = { nx0, ny0, 0.0f, 1.0f, cr, cg, cb, 1.0f, bu0, bv0 };
                    PsxXenosVertex q1 = { nx1, ny0, 0.0f, 1.0f, cr, cg, cb, 1.0f, bu1, bv0 };
                    PsxXenosVertex q2 = { nx0, ny1, 0.0f, 1.0f, cr, cg, cb, 1.0f, bu0, bv1 };
                    PsxXenosVertex q3 = { nx1, ny1, 0.0f, 1.0f, cr, cg, cb, 1.0f, bu1, bv1 };
                    if (pending_count < 8u) pending[pending_count++] = { &p0, { q0, q1, q2, q3 } };
                }
            }
#else
            (void)p0; (void)p1;
#endif
        };

        const size_t nprims = slot.prims.size();
        for (size_t pi = 0; pi < nprims; ++pi) {
            const PsxHwPrim& pr = slot.prims[pi];
            if (vram_backdrop && (pr.flags & PSX_HW_FILL) != 0u) {
                const int32_t fw = pr.sc_x2 - pr.sc_x1 + 1;
                const int32_t fh = pr.sc_y2 - pr.sc_y1 + 1;
                if (fw >= 256 && fh >= 200) continue;
            }
#if TENCHU_MOD_HD_TEXT
            if (words_prim && ((pr.flags & PSX_HW_TEXTURED) == 0u || pr.clut != words_prim->clut)) flush_words();
            note_background(pr);
#endif
            if (pending_count != 0u && ((pr.flags & PSX_HW_TEXTURED) == 0u || pr.clut != pending[0].prim->clut)) {
                flush_badges(); // the background is finished: whatever follows goes on top
            }
            bool hd0 = emit_ps1_prim(pr);
            if (!hd0 && pi + 1u < nprims) {
                const PsxHwPrim& p1 = slot.prims[pi + 1u];
                // The second half of a quad shares the diagonal: polygons are split (0,1,2)(1,2,3),
                // rectangles and sprites (0,1,2)(1,3,2).
                auto same = [](const PsxHwVert& a, const PsxHwVert& b) { return a.x == b.x && a.y == b.y; };
                const bool same_diag = same(pr.v[1], p1.v[0]) && (same(pr.v[2], p1.v[1]) || same(pr.v[2], p1.v[2]));
                if (same_diag &&
                    (pr.flags & PSX_HW_TEXTURED) != 0 &&
                    ((pr.tpage >> 7) & 3u) == 1u &&
                    p1.tpage == pr.tpage && p1.clut == pr.clut && p1.flags == pr.flags &&
                    p1.sc_x1 == pr.sc_x1 && p1.sc_y1 == pr.sc_y1 &&
                    p1.sc_x2 == pr.sc_x2 && p1.sc_y2 == pr.sc_y2) {
                    bool hd1 = emit_ps1_prim(p1);
                    if (!hd1) maybe_emit_glossy_badges(pr, p1);
                    pi++;
                }
            }
        }
#if TENCHU_MOD_HD_TEXT
        flush_words();
#endif
        flush_badges();

        // Flush full-screen black clear first (bind vertex stream ONCE for the whole frame!)
        auto draw_indexed_range = [&](uint32_t first_vert, uint32_t vert_count) {
            constexpr uint32_t kMaxChunk = 65532u;
            uint32_t pos = first_vert;
            uint32_t rem = vert_count;
            while (rem > 0u) {
                const uint32_t take = (rem > kMaxChunk) ? kMaxChunk : rem;
                xsdk_gpu_draw_indexed(XSDK_PRIMITIVE_TRIANGLE_LIST,
                                      idx_buf_addr_ + pos * sizeof(uint32_t),
                                      take, true);
                pos += take;
                rem -= take;
            }
        };

        __asm__ volatile("sync" ::: "memory");
        xsdk_gpu_invalidate(blk_addr, vcount * sizeof(PsxXenosVertex));
        xsdk_gpu_set_vertices(0, blk_addr, vcount * sizeof(PsxXenosVertex));
        xsdk_gpu_set_shaders(&untex_vs_, &untex_ps_);
        xsdk_gpu_set_blend(&blend_opaque_);
        draw_indexed_range(0u, 6u);

        // Replay all PS1 primitive batches in 4:3 centered 720p viewport
        xsdk_gpu_set_viewport((float)vp_x, (float)vp_y, (float)vp_w, (float)vp_h, 0.0f, 1.0f);

        if (vram_backdrop) {
            // Draw the 16-bit direct-VRAM video/backdrop layer beneath the HW overlay batches.
            xsdk_gpu_set_scissor(vp_x, vp_y, vp_w, vp_h);
            xsdk_gpu_set_shaders(&tex_vs_, &tex_ps_);
            xsdk_gpu_set_texture(0, &fallback_tex_[frame_idx & 1u], &sampler_linear_);
            xsdk_gpu_set_pixel_constants(0, kFallbackAlpha, 1);
            draw_indexed_range(6u, 6u);
            stats.prims += 2;
        }

        static const float kAlphaThresh[4][4] = {
            { 0.1f,   2.0f,  0.0f, 0.0f }, // normal (kill a == 0)
            { 0.75f,  2.0f,  0.0f, 0.0f }, // opaque pass (keep a == 1.0)
            { 0.1f,   0.75f, 0.0f, 0.0f }, // semi-trans pass (keep a == 0.5)
            { 0.004f, 2.0f,  0.0f, 0.0f }, // HD smooth 8-bit alpha (kill only near-zero)
        };
        static const float kBlendHalf[4]    = { 0.5f,  0.5f,  0.5f,  1.0f };
        static const float kBlendQuarter[4] = { 0.25f, 0.25f, 0.25f, 1.0f };

        int32_t cur_is_tex = -1;
        int32_t cur_tex = -2;
        uint8_t cur_blend = 255;
        uint8_t cur_alpha = 255;
        uint8_t cur_depth = 0;
        int16_t cur_scx = -1, cur_scy = -1, cur_scw = -1, cur_sch = -1;

#if TENCHU_MOD_PBR
        uint8_t cur_lit = 0;
        if (pcount) {
            const float kAmbient[4] = { pbr_settings_.ambient[0], pbr_settings_.ambient[1], pbr_settings_.ambient[2], 0.0f };
            const float kLantern[4] = { pbr_settings_.lantern[0], pbr_settings_.lantern[1], pbr_settings_.lantern[2], 0.0f };
            const float kMoon[4] = { pbr_settings_.moon[0], pbr_settings_.moon[1], pbr_settings_.moon[2], 0.0f };
            static const float kUnpack[4] = { 2.0f, -1.0f, 0.0f, 0.0f };
            xsdk_gpu_set_pixel_constants(1, kAmbient, 1);
            xsdk_gpu_set_pixel_constants(2, kLantern, 1);
            xsdk_gpu_set_pixel_constants(3, kMoon, 1);
            xsdk_gpu_set_pixel_constants(5, kUnpack, 1);
            __asm__ volatile("sync" ::: "memory");
            xsdk_gpu_invalidate(pbr_addr, pcount * sizeof(PbrVertex));
        }
#endif

        for (uint32_t bi = 0; bi < batch_count; ++bi) {
            const DrawBatch& b = g_batches[bi];
#if TENCHU_MOD_PBR
            if (b.lit != cur_lit) { // the two kinds of vertex live in different buffers
                if (b.lit) xsdk_gpu_set_vertices(0, pbr_addr, pcount * sizeof(PbrVertex));
                else xsdk_gpu_set_vertices(0, blk_addr, vcount * sizeof(PsxXenosVertex));
                cur_lit = b.lit;
                cur_is_tex = -1;
            }
#endif
            const int32_t is_tex = (b.tex_idx >= 0) ? 1 : 0;
            if (is_tex != cur_is_tex) {
#if TENCHU_MOD_PBR
                if (b.lit) xsdk_gpu_set_shaders(&pbr_vs_, &pbr_ps_);
                else
#endif
                if (is_tex) xsdk_gpu_set_shaders(&tex_vs_, &tex_ps_);
                else        xsdk_gpu_set_shaders(&untex_vs_, &untex_ps_);
                cur_is_tex = is_tex;
                cur_tex = -2;
                cur_alpha = 255;
            }
            if (is_tex && b.tex_idx != cur_tex) {
#if TENCHU_MOD_TEXTURE_PACK
                if (b.tex_idx >= kPackTexBase) {
#if TENCHU_MOD_PBR
                    const PackTexture& t = pack_textures_[b.tex_idx - kPackTexBase];
                    xsdk_gpu_set_texture(0, &t.tex, t.replaced ? &sampler_linear_ : &sampler_point_);
                    xsdk_gpu_set_texture(1, &t.normal, &sampler_linear_);
#else
                    xsdk_gpu_set_texture(0, &pack_textures_[b.tex_idx - kPackTexBase].tex, &sampler_linear_);
#endif
                } else
#endif
                if (b.tex_idx == kHdBadgeTexId) {
                    xsdk_gpu_set_texture(0, &hd_badges_tex_, &sampler_linear_);
#if TENCHU_MOD_HD_TEXT
                } else if (b.tex_idx >= kHdItemTexId) {
                    xsdk_gpu_set_texture(0, &item_tex_[b.tex_idx - kHdItemTexId], &sampler_linear_);
                } else if (b.tex_idx == kHdScreenTexId) {
                    xsdk_gpu_set_texture(0, &screen_tex_, &sampler_linear_);
                } else if (b.tex_idx >= kHdStageTexId && b.tex_idx < kHdItemTexId) {
                    xsdk_gpu_set_texture(0, &stage_tex_[b.tex_idx - kHdStageTexId], &sampler_linear_);
                } else if (b.tex_idx >= kHdCustomBgTexId && b.tex_idx < kHdStageTexId) {
                    xsdk_gpu_set_texture(0, &custom_bg_tex_[b.tex_idx - kHdCustomBgTexId], &sampler_linear_);
                } else if (b.tex_idx == kHdBeamTexId) {
                    xsdk_gpu_set_texture(0, &beam_tex_, &sampler_linear_);
                } else if (b.tex_idx == kHdHeadingTexId) {
                    xsdk_gpu_set_texture(0, &heading_tex_, &sampler_linear_);
                } else if (b.tex_idx == kHdDigitsTexId) {
                    xsdk_gpu_set_texture(0, &digits_tex_, &sampler_linear_);
                } else if (b.tex_idx == kHdBriefingTexId) {
                    xsdk_gpu_set_texture(0, &briefing_tex_, &sampler_linear_);
#endif
                } else if (b.tex_idx >= kHdTexBase) {
                    xsdk_gpu_set_texture(0, &hd_sheets_[b.tex_idx - kHdTexBase].tex, &sampler_linear_);
                } else {
                    xsdk_gpu_set_texture(0, &tex_cache_[b.tex_idx].tex, &sampler_point_);
                }
                cur_tex = b.tex_idx;
            }
            if (is_tex && b.alpha_mode != cur_alpha) {
                xsdk_gpu_set_pixel_constants(0, kAlphaThresh[b.alpha_mode], 1);
                cur_alpha = b.alpha_mode;
            }
            if (b.blend_mode != cur_blend) {
                if (b.blend_mode == 0) {
                    xsdk_gpu_set_blend(&blend_opaque_);
                } else if (b.blend_mode == 5) {
                    xsdk_gpu_set_blend(&blend_hd_alpha_);
                } else if (b.blend_mode == 6) {
                    xsdk_gpu_set_blend(&blend_hd_add_);
                } else if (b.blend_mode == 7) {
                    xsdk_gpu_set_blend(&blend_hd_sub_);
                } else {
                    const uint32_t sm = b.blend_mode - 1u;
                    xsdk_gpu_set_blend(&blend_stp_[sm]);
                    if (sm == 0)      xsdk_gpu_set_blend_constants(kBlendHalf);
                    else if (sm == 3) xsdk_gpu_set_blend_constants(kBlendQuarter);
                }
                cur_blend = b.blend_mode;
            }
            if (b.depth_mode != cur_depth) {
                if (b.depth_mode == 1u)      xsdk_gpu_set_depth_stencil(&ds_test_write_);
                else if (b.depth_mode == 2u) xsdk_gpu_set_depth_stencil(&ds_test_only_);
                else                         xsdk_gpu_set_depth_stencil(&ds_off_);
                cur_depth = b.depth_mode;
            }
            if (b.sc_x != cur_scx || b.sc_y != cur_scy || b.sc_w != cur_scw || b.sc_h != cur_sch) {
                xsdk_gpu_set_scissor((uint32_t)b.sc_x, (uint32_t)b.sc_y, (uint32_t)b.sc_w, (uint32_t)b.sc_h);
                cur_scx = b.sc_x; cur_scy = b.sc_y; cur_scw = b.sc_w; cur_sch = b.sc_h;
            }
            draw_indexed_range(b.first_vert, b.vert_count);
        }
        stats.batches = batch_count;
    }

    xsdk_gpu_resolve(resolve_addr, disp_w_, disp_h_, 0xFF000000u);
    const uint32_t f = xsdk_gpu_fence();
    block_fence_[blk] = f;
    if (need_vram_tex) {
        fallback_fence_[frame_idx & 1u] = f;
    }
    for (uint32_t i = 0; i < used_tex_count; ++i) {
        tex_cache_[g_used_tex_indices[i]].last_fence = f;
    }
    slot.presented = true;

    if (out_stats) *out_stats = stats;
}

#endif

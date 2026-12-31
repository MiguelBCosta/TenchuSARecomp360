#pragma once

#include <cstdint>

struct PsxGpu;

#if defined(__XSDK__) || defined(TARGET_XBOX360)
#include <xsdk/gpu.h>
#include <xsdk/shader.h>
#include <xsdk/texture.h>
#include "gpu/psx_hd_ui.h"
#if TENCHU_MOD_TEXTURE_PACK
#include <string>
#include <unordered_map>
#include <vector>
#include "gpu/psx_texpack.h"
#endif
#if TENCHU_MOD_PBR
#include "gpu/psx_pbr.h"
#endif

struct PsxXenosStats {
    uint32_t prims = 0;
    uint32_t batches = 0;
    uint32_t tex_hits = 0;
    uint32_t tex_uploads = 0;
    uint32_t hd_prims = 0;
    uint32_t hd_badges = 0;
    uint32_t pgxp_prims = 0;
    bool used_fallback = false;
    uint8_t fallback_reason = 0; // 0=none, 1=24bit, 2=empty, 3=direct_vram
};

class XenosPsxRenderer {
public:
    static constexpr uint32_t kTexCacheSlots = 512;
    static constexpr uint32_t kTexHashBuckets = 1024;
    static constexpr uint32_t kTexSize = 256;
    static constexpr uint32_t kFallbackW = 640;
    static constexpr uint32_t kFallbackH = 480;
    static constexpr uint32_t kRingBlocks = 4;
    bool hold_textures_ = false; // drawing a list whose textures were overwritten

    static constexpr uint32_t kBlockBytes = 4u * 1024u * 1024u; // 4 MB/block: full-map draw distance + 3D items

    bool init(uint32_t disp_w, uint32_t disp_h);
    void shutdown();
    bool is_ready() const { return ready_; }

    // Renders the active PS1 frame into Xenos EDRAM and resolves into resolve_addr (tiled BGRA/ARGB 720p).
    void render_frame(PsxGpu& gpu, uint32_t resolve_addr, uint32_t frame_idx, PsxXenosStats* out_stats = nullptr);

private:
    struct TexEntry {
        bool allocated = false;
        bool valid = false;
        bool has_stp0 = false;
        bool has_stp1 = false;
        uint16_t tpage_key = 0;
        uint16_t clut = 0;
        uint32_t tex_window = 0;
        uint32_t page_gen_snap[4] = {};
        uint32_t clut_gen_snap = 0;
        uint32_t last_used = 0;
        uint32_t last_frame_used = 0;
        uint32_t last_fence = 0;
        XsdkTexture tex = {};
    };

    struct HdTexSlot {
        bool ready = false;
        XsdkTexture tex = {};
    };

    int32_t get_or_upload_tex(const PsxGpu& gpu, uint16_t tpage, uint16_t clut, uint32_t tex_window,
                              PsxXenosStats& stats);
    void rebuild_tex_hash();
    bool ensure_hd_sheet(uint32_t sheet_id);
    void draw_black_clear();
    void draw_fallback_quad(const PsxGpu& gpu, uint32_t slot_idx);

    bool ready_ = false;
    uint32_t disp_w_ = 1280;
    uint32_t disp_h_ = 720;
    uint32_t use_counter_ = 1;
    uint32_t render_gen_ = 0;

    XsdkShader untex_vs_ = {};
    XsdkShader untex_ps_ = {};
    XsdkShader tex_vs_ = {};
    XsdkShader tex_ps_ = {};

    XsdkRasterState raster_none_ = {};
    XsdkDepthStencilState ds_off_ = {};
    XsdkDepthStencilState ds_test_write_ = {};
    XsdkDepthStencilState ds_test_only_ = {};
    XsdkBlendState blend_opaque_ = {};
    XsdkBlendState blend_stp_[4] = {};
    XsdkBlendState blend_hd_alpha_ = {};
    XsdkBlendState blend_hd_add_ = {};
    XsdkBlendState blend_hd_sub_ = {};
    XsdkSamplerState sampler_point_ = {};
    XsdkSamplerState sampler_linear_ = {};

    volatile uint32_t* vring_ = nullptr;
    uint32_t vring_addr_ = 0;
    uint32_t block_fence_[kRingBlocks] = {};

    volatile uint32_t* idx_buf_ = nullptr;
    uint32_t idx_buf_addr_ = 0;

    XsdkTexture fallback_tex_[2] = {};
    uint32_t fallback_fence_[2] = {};
    bool fallback_ready_[2] = { false, false };

    TexEntry tex_cache_[kTexCacheSlots] = {};
    int16_t tex_hash_[kTexHashBuckets] = {};
    HdTexSlot hd_sheets_[psx_hd_ui::kSheetCount] = {};
#if TENCHU_MOD_TEXTURE_PACK
    struct PackRect { uint64_t key = 0; uint32_t gens = 0; int32_t slot = -1; };
    struct PackTexture {
        XsdkTexture tex = {};
        bool has_stp0 = false;
        bool has_stp1 = false;
#if TENCHU_MOD_PBR
        XsdkTexture normal = {};
        bool replaced = false; // a file of the user's, filtered smoothly
        bool scenery = false;  // large enough to be lit
#endif
    };
#if TENCHU_MOD_PBR
    XsdkShader pbr_vs_ = {};
    XsdkShader pbr_ps_ = {};
    volatile uint32_t* pbr_ring_ = nullptr;
    uint32_t pbr_ring_addr_ = 0;
    std::vector<psx_pbr::Light> pbr_lights_;
    psx_pbr::Settings pbr_settings_;
    bool pbr_adjust_ = false; // mods/pbr/ajustes.txt exists
#endif
    void pack_init();
    void pack_shutdown();
    void pack_report();
    uint32_t pack_frame_count_ = 0, pack_frame_us_ = 0; // pieces prepared in this frame
    uint32_t pack_total_count_ = 0, pack_logged_count_ = 0, pack_frames_ = 0, pack_worst_us_ = 0;
    uint64_t pack_total_us_ = 0;
    int32_t pack_lookup(const PsxGpu& gpu, const psx_texpack::Rect& rect); // replacement, or -1
    int32_t pack_resolve(const PsxGpu& gpu, const psx_texpack::Rect& rect);
    int32_t pack_timed(const PsxGpu& gpu, const psx_texpack::Rect& rect);
    std::vector<PackRect> pack_rects_;
    std::vector<PackTexture> pack_textures_;
    std::unordered_map<uint64_t, int32_t> pack_known_; // picture hash -> replacement, or -1
    std::string pack_capture_dir_;                     // empty unless capturing
#endif
    XsdkTexture hd_badges_tex_ = {};
    bool hd_badges_ready_ = false;
#if TENCHU_MOD_HD_TEXT
    bool ensure_briefing(const PsxGpu& gpu);
    int ensure_item_help(const PsxGpu& gpu); // index of the description on screen, or -1
    bool ensure_screen_words(const PsxGpu& gpu, uint32_t vram_x, uint32_t vram_y, uint16_t clut);
    bool ensure_digits(const PsxGpu& gpu);
    bool ensure_heading(const PsxGpu& gpu);
    bool ensure_beam(const PsxGpu& gpu);
    int ensure_stage_art(const PsxGpu& gpu, int slot); // entry on screen, or -1
    bool load_custom_picture(const char* path, const psx_hd_ui::StageArtInfo& info, uint32_t* out);
    XsdkTexture stage_tex_[psx_hd_ui::kStageArtCount] = {};
    bool stage_ready_[psx_hd_ui::kStageArtCount] = {};
    uint32_t stage_gen_[psx_hd_ui::kArtSlotCount] = {};
    int stage_shown_[psx_hd_ui::kArtSlotCount] = {}; // meaningful once its generation was read
    XsdkTexture beam_tex_ = {};
    bool beam_ready_ = false;
    bool beam_shown_ = false;
    uint32_t beam_gen_ = 0;
    bool load_custom_background(int which);
    XsdkTexture custom_bg_tex_[psx_hd_ui::kBackgroundCount] = {};
    bool custom_bg_ready_[psx_hd_ui::kBackgroundCount] = {};
    int custom_bg_shown_ = -1;
    XsdkTexture heading_tex_ = {};
    bool heading_ready_ = false;
    bool heading_shown_ = false;
    uint32_t heading_gen_ = 0;
    XsdkTexture screen_tex_ = {};
    bool screen_tex_ready_ = false;
    uint32_t screen_gen_[4] = {};
    const psx_hd_ui::ScreenText* screen_found_[4] = {};
    const psx_hd_ui::ScreenText* screen_shown_ = nullptr;
    const psx_hd_ui::ScreenText* screen_built_ = nullptr;
    XsdkTexture digits_tex_ = {};
    bool digits_ready_ = false;
    bool digits_shown_ = false;
    uint32_t digits_gen_ = 0;
    XsdkTexture item_tex_[psx_hd_ui::kItemHelpCount] = {};
    bool item_ready_[psx_hd_ui::kItemHelpCount] = {};
    uint32_t item_gen_ = 0;
    int item_shown_ = -1;
    XsdkTexture briefing_tex_ = {};
    bool briefing_tex_ready_ = false;
    bool briefing_shown_ = false;
    uint32_t briefing_gen_ = 0;
    const psx_hd_ui::Briefing* briefing_built_ = nullptr;
#endif
};
#endif

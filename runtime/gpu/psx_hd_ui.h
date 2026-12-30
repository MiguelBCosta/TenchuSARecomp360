#pragma once

#include <cstdint>
#include "gpu/psx_hw_cmd.h"

struct PsxGpu;

#ifndef ENABLE_HD_UI_TEXTURES
#define ENABLE_HD_UI_TEXTURES 1
#endif

namespace psx_hd_ui {

enum SheetId : uint32_t {
    SHEET_FONT322 = 0,
    SHEET_MENU_OPTS,
    SHEET_MENU_SELEXIT,
    SHEET_MENU_OKCANC,
    SHEET_MENU_NORM_OFF,
    SHEET_MENU_LANG,
    SHEET_MENU_CTRL_DEF,
    SHEET_MENU_CTRL_LBL,
    SHEET_MENU_LOADSAVE,
    SHEET_MENU_MUSFX,
    SHEET_MENU_PLAYMFX,
    SHEET_MENU_DIGITS,
    SHEET_MENU_LEVELS,
    SHEET_MENU_LAYOUT,
    SHEET_MENU_HDR1,
    SHEET_MENU_HDR2,
    SHEET_TTL_SEL,
    SHEET_TTL_UNSEL,
    SHEET_TTL_COPY_L,
    SHEET_TTL_COPY_R,
    SHEET_MBUTTON,
    SHEET_XTOSEL,
    SHEET_GOVER_PROMPT,
    kSheetCount
};

enum HdSheetFlags : uint32_t {
    HD_FLAG_NONE         = 0u,
    HD_FLAG_FORCE_OPAQUE = 1u << 0, // PS1 CLUT has stp=0: always blend opaque with SRC_ALPHA
    HD_FLAG_CLUT_TINT    = 1u << 1, // Grayscale mask: tint by brightest non-zero entry of active CLUT
};

struct HdUiSheetDef {
    uint32_t id;
    const char* name;
    uint16_t ix, iy, iw, ih; // exact PS1 VRAM TIM halfword rect
    uint16_t tpage_key;      // tpage & 0x19F
    uint16_t u0, v0;         // top-left UV inside tpage
    uint16_t pw, ph;         // pixel width/height inside tpage
    uint16_t req_clut_y;     // 0xFFFF = match any CLUT y
    uint16_t hd_w, hd_h;     // synthesized Xenos texture dimensions (power-of-two)
    uint16_t content_w, content_h; // active content region inside hd_w x hd_h
    uint32_t flags;
};

const HdUiSheetDef& get_sheet_def(uint32_t sheet_id);

// Track exact GP0(0xA0) VRAM uploads and invalidations for all HD UI sheets.
void on_vram_upload(PsxGpu& gpu, uint32_t xfer_x, uint32_t xfer_y, uint32_t xfer_w, uint32_t xfer_h);
void on_vram_copy(PsxGpu& gpu, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

// Return SheetId (0..kSheetCount-1) if primitive matches an active HD UI sheet, or -1 otherwise.
int32_t match_prim(uint64_t active_mask, const PsxHwPrim& pr);

// Synthesize an HD UI sheet into out_argb (must hold at least def.hd_w * def.hd_h uint32_t ARGB pixels).
void synthesize_sheet(uint32_t sheet_id, uint32_t* out_argb);

#if TENCHU_MOD_HD_TEXT
// Mod: mission briefings with their lines redrawn in a high resolution font.
// Returns the briefing currently in video memory (640,0), or nullptr if it has no HD text.
struct Briefing;
const Briefing* find_briefing(const PsxGpu& gpu);
// Fills a kBriefingW x kBriefingTexH ARGB texture: the picture (the top kBriefingH rows: the
// original title art, smoothed, and the lines) and below it the strip with the confirm prompt.
static constexpr uint32_t kBriefingW = 1024u, kBriefingH = 768u, kBriefingTexH = 1024u;
// Item descriptions (@95_ITEMHELP.ARC, 244x32 4-bit at VRAM (640,256)): the name's own art,
// smoothed, and the sentence in the high resolution face. Texture of kItemHelpW x kItemHelpH.
static constexpr uint32_t kItemHelpCount = 21u, kItemHelpW = 1024u, kItemHelpH = 128u;
int find_item_help(const PsxGpu& gpu); // the description in video memory, or -1
void synthesize_item_help(const PsxGpu& gpu, int index, uint32_t* out_argb);
// Words painted into menu backgrounds (item and character selection). The overlay is a
// transparent picture: it only covers the original lettering and writes it again.
struct ScreenText;
const ScreenText* find_screen_text(const PsxGpu& gpu, uint32_t vram_x, uint32_t vram_y);
bool screen_text_is(const ScreenText& screen, uint32_t vram_x, uint32_t vram_y, uint16_t clut);
// Texture of kBriefingW x kBriefingTexH; the picture is its top kBriefingH rows.
// `erase` covers the original lettering first; pass false over a replacement background.
void synthesize_screen_text(const PsxGpu& gpu, const ScreenText& screen, uint32_t* out_argb, bool erase = true);
// 0 item selection, 1 character selection, 2 stage map, 3..12 the stage introductions;
// the picture's width in screen units.
static constexpr int kBackgroundCount = 13;
int screen_background_index(const ScreenText& screen);
int intro_picture_number(int index); // the game's number of the introduction at index 3..12
int screen_picture_width(const ScreenText& screen);
// The "CHARACTER" heading (128x32 4-bit sprite at VRAM (320,64), palette at (320,256)).
static constexpr uint32_t kHeadingW = 1024u, kHeadingH = 256u;
bool heading_loaded(const PsxGpu& gpu);
void synthesize_heading(const PsxGpu& gpu, uint32_t* out_argb);
// The spotlight over the chosen character (176x208 8-bit at VRAM (672,0), palette (512,255)).
static constexpr uint32_t kBeamW = 1024u, kBeamH = 1024u; // the picture is its top-left 704x832
bool beam_loaded(const PsxGpu& gpu);
void synthesize_beam(const PsxGpu& gpu, uint32_t* out_argb);
// Stage selection: the scroll, the stage names, and the rank titles (same lettering, smoothed).
static constexpr uint32_t kStageArtCount = 42u;
struct StageArtInfo { uint32_t tex_w, tex_h, content_w, content_h; };
// Which picture does a primitive with this page and palette sample? Returns the slot (or -1),
// the position of texel (u, v) inside it and its size in texels.
int stage_art_slot(uint16_t tpage, uint16_t clut, int u, int v, int& tx, int& ty, int& width, int& height);
int stage_art_identify(const PsxGpu& gpu, int slot); // entry now in video memory, or -1
StageArtInfo stage_art_info(int entry);
bool stage_art_is_scroll(int entry);
static constexpr int kArtSlotCount = 10;
int stage_art_intro_text(int entry); // the introduction whose text this is (from a file), else 0
int stage_art_photo(int entry); // 1..10 for a stage photo (only replaced from a file), else 0
void synthesize_stage_art(const PsxGpu& gpu, int entry, uint32_t* out_argb);
// The menu digits "0123456789-:/" (@95_NUMBER.TIM, 12x12 cells at VRAM (384,360)).
static constexpr uint32_t kDigitsW = 1024u, kDigitsH = 64u;
bool digits_loaded(const PsxGpu& gpu);
void synthesize_digits(const PsxGpu& gpu, uint32_t* out_argb);
// Prompt strip, at kPromptRow of the texture; its size in PS1 screen pixels.
static constexpr uint32_t kPromptRow = 800u, kPromptW = 117u, kPromptH = 13u;
void synthesize_briefing(const PsxGpu& gpu, const Briefing& briefing, uint32_t* out_argb);
#endif

// Synthesize the 256x64 glossy Xbox 360 jewel badge atlas (5 badges packed horizontally at x = icon * 48).
void synthesize_badges_atlas(uint32_t* out_argb);

// Sample the brightest non-zero RGB entry from a 16-color PS1 CLUT (returns 1,1,1 if none).
void sample_clut_tint(const PsxGpu& gpu, uint16_t clut, float& out_r, float& out_g, float& out_b);

} // namespace psx_hd_ui

#pragma once

#include <cstdint>
#include <string>
#include <vector>

// PS1 Controller button bitmask (active LOW in hardware; we store active HIGH here).
enum PsxButton : uint16_t {
    PSX_BTN_SELECT   = 1u << 0,
    PSX_BTN_L3       = 1u << 1,
    PSX_BTN_R3       = 1u << 2,
    PSX_BTN_START    = 1u << 3,
    PSX_BTN_UP       = 1u << 4,
    PSX_BTN_RIGHT    = 1u << 5,
    PSX_BTN_DOWN     = 1u << 6,
    PSX_BTN_LEFT     = 1u << 7,
    PSX_BTN_L2       = 1u << 8,
    PSX_BTN_R2       = 1u << 9,
    PSX_BTN_L1       = 1u << 10,
    PSX_BTN_R1       = 1u << 11,
    PSX_BTN_TRIANGLE = 1u << 12,
    PSX_BTN_CIRCLE   = 1u << 13,
    PSX_BTN_CROSS    = 1u << 14,
    PSX_BTN_SQUARE   = 1u << 15,
};

struct PsxInputState {
    uint16_t buttons = 0; // Active HIGH mask of PsxButton
    uint8_t lx = 128;
    uint8_t ly = 128;
    uint8_t rx = 128;
    uint8_t ry = 128;
};

struct PsxScriptedPress {
    uint32_t start_frame = 0;
    uint32_t end_frame = 0;
    uint16_t button_mask = 0;
};

struct PsxPal {
    bool headless = false;
    bool quit_requested = false;
    std::string dump_dir;
    uint32_t dump_interval = 30;
    bool dump_hd = false;
    uint32_t width = 640;
    uint32_t height = 480;
    std::vector<PsxScriptedPress> scripted_presses;
    void* platform_data = nullptr;
};

struct PsxGpu;

bool pal_init(PsxPal& pal, const char* title, uint32_t win_w, uint32_t win_h);
void pal_shutdown(PsxPal& pal);
void pal_present_frame(PsxPal& pal, const uint32_t* rgba, uint32_t w, uint32_t h, uint32_t frame_idx);
void pal_present_gpu(PsxPal& pal, PsxGpu& gpu, uint32_t frame_idx);
void pal_audio_push(PsxPal& pal, const int16_t* stereo_pcm, uint32_t num_frames);
void pal_poll_input(PsxPal& pal, PsxInputState& out_state);
// Controller vibration: small motor on/off, large motor 0..255. No-op without a controller.
void pal_set_rumble(PsxPal& pal, uint8_t small_on, uint8_t large);
bool pal_pump_events(PsxPal& pal);
uint64_t pal_get_time_ms();
void pal_log(const char* fmt, ...);
std::string pal_resolve_storage_path(const char* filename);
bool pal_storage_select_and_mount(PsxPal& pal);
void pal_storage_flush();
void pal_storage_unmount();

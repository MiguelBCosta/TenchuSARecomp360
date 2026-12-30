// Xbox 360 RGH Platform Abstraction Layer using native xenosworks/xsdk APIs.
// Drives Xenos display/present/texture (with VdSwap fallback for Xenia Canary),
// audio render driver, XamInput, and xsdk logging directly.

#include "platform/pal.h"
#include "platform/xbox360/xenos_psx_renderer.h"
#include "gpu/psx_gpu.h"
#include "gpu/psx_upscaler.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>

#if defined(__XSDK__) || defined(TARGET_XBOX360)
#include <sys/stat.h>
#include <xsdk/audio.h>
#include <xsdk/display.h>
#include <xsdk/gpu.h>
#include <xsdk/kernel.h>
#include <xsdk/log.h>
#include <xsdk/present.h>
#include <xsdk/texture.h>
#include <xsdk/thread.h>
#include <xsdk/xam.h>

static constexpr uint32_t X360_MAX_W = 1280;
static constexpr uint32_t X360_MAX_H = 720;
static constexpr uint32_t X360_RING_FRAMES = 16384; // power of 2 (~371 ms @ 44.1 kHz)
static constexpr uint32_t X360_RING_MASK = X360_RING_FRAMES - 1u;
static constexpr uint32_t X360_OPAQUE_BLACK = 0x000000FFu; // B,G,R,A byte order in xsdk front buffer
// Exact rational resampling ratio: 44100 / 48000 = 147 / 160 (zero drift).
static constexpr uint32_t X360_RESAMPLE_NUM = 147u;
static constexpr uint32_t X360_RESAMPLE_DEN = 160u;
// Exact 60.000 Hz frame period matches 564480 / 768 = 735 samples/VBlank -> 44100.00 Hz exact.
static constexpr uint64_t X360_FRAME_NS = 16666667ULL;

// 16-byte aligned linear staging buffer for VMX128-accelerated xsdk_texture_upload.
alignas(16) static uint32_t g_linear_fb[X360_MAX_W * X360_MAX_H];
static uint32_t g_sx_lut[X360_MAX_W];

struct Xbox360PalState {
    bool gpu_open = false;
    bool has_display = false;
    bool use_xenia_swap = false;
    bool audio_open = false;
    bool quit = false;

    uint32_t disp_w = 0;
    uint32_t disp_h = 0;
    uint32_t lut_src_w = 0;
    uint32_t lut_dst_w = 0;
    XsdkTexture frame_tex = {};

    // Frame pacing & FPS telemetry
    uint64_t next_frame_ns = 0;
    uint64_t fps_window_start_ns = 0;
    uint32_t fps_window_frames = 0;
    uint32_t last_fps_x10 = 0;

    // Xenia Canary VdSwap fallback state (used when raw display controller is unavailable).
    volatile uint32_t* xenia_fb[2] = { nullptr, nullptr };
    uint32_t xenia_fence[2] = { 0, 0 };
    uint32_t xenia_idx = 0;
    XsdkTexture xenia_swap_tex = {};

    // Native Xenos 720p hardware GPU renderer
    XenosPsxRenderer hw_renderer;

    // Last presented HW frame signature (skips duplicate 60 Hz re-render of 30 Hz frames)
    bool last_hw_valid = false;
    bool last_display_disabled = false;
    uint32_t last_disp_slot = 0;
    uint32_t last_disp_mode = 0;
    uint32_t last_prim_count = 0;
    uint32_t last_vram_gen = 0;
    int32_t last_disp_x = 0;
    int32_t last_disp_y = 0;
    PsxXenosStats last_hw_stats = {};

    // Audio SPSC ring buffer (44.1 kHz stereo int16) + feeder thread (48 kHz 6ch float planar).
    HANDLE audio_thread = 0;
    int16_t audio_ring[X360_RING_FRAMES * 2] = {};
    std::atomic<uint32_t> audio_rd{0};
    std::atomic<uint32_t> audio_wr{0};
    std::atomic<uint32_t> audio_underruns{0};
    std::atomic<uint32_t> audio_overflows{0};
    uint32_t audio_phase_num = 0; // in [0, X360_RESAMPLE_DEN - 1]
    int16_t last_l = 0;
    int16_t last_r = 0;
};

// XAM Storage Device Selector Blade & STFS save package state.
static XsdkSave g_xam_save = {};
static bool g_xam_save_mounted = false;
static uint32_t g_xam_user = XSDK_XAM_USER_NONE;
static uint32_t g_xam_device_id = 0;

using PFN_XamShowDeviceSelectorUI = uint32_t (*)(
    uint32_t user_index,
    uint32_t content_type,
    uint32_t content_flags,
    uint64_t total_requested,
    uint32_t* device_id_ptr,
    XAM_OVERLAPPED* overlapped);

static std::string choose_x360_storage_path(const char* filename) {
    const char* name = (filename && filename[0]) ? filename : "tenchu_memcard1.mcr";
    struct Candidate {
        const char* dir;
        const char* subdir;
    };
    static const Candidate kCandidates[] = {
        { "hdd:", "TenchuRecomp" },
        { "game:", nullptr },
        { "usb:", "TenchuRecomp" },
        { "cache:", nullptr },
    };

    for (const auto& c : kCandidates) {
        std::string base = c.dir;
        if (c.subdir) {
            std::string dir_path = base + "/" + c.subdir;
            (void)mkdir(dir_path.c_str(), 0777);
            base += "/";
            base += c.subdir;
        }
        std::string full = base + "/" + name;
        // Probe: open existing r+b, or create with ab (does not truncate).
        FILE* f = std::fopen(full.c_str(), "r+b");
        if (!f) {
            f = std::fopen(full.c_str(), "ab");
        }
        if (f) {
            std::fclose(f);
            return full;
        }
    }
    return std::string("game:/") + name;
}

std::string pal_resolve_storage_path(const char* filename) {
    const char* name = (filename && filename[0]) ? filename : "tenchu_memcard1.mcr";
    if (g_xam_save_mounted) {
        std::string p = std::string("save:/") + name;
        pal_log("[X360 PAL] Storage path resolved (STFS): %s\n", p.c_str());
        return p;
    }
    static bool logged = false;
    std::string path = choose_x360_storage_path(name);
    if (!logged) {
        logged = true;
        pal_log("[X360 PAL] Storage path resolved: %s\n", path.c_str());
    }
    return path;
}

static void present_ui_pump_frame(PsxPal& pal, uint32_t& frame_counter) {
    static const uint32_t kBlackPx[4] = { 0u, 0u, 0u, 0u };
    pal_present_frame(pal, kBlackPx, 2u, 2u, ++frame_counter);
    (void)xsdk_system_ui_open();
}

bool pal_storage_select_and_mount(PsxPal& pal) {
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st || !st->has_display) {
        return true;
    }

    (void)xsdk_system_ui_open();

    char gamertag[XSDK_XAM_GAMERTAG_BYTES] = {};
    const uint32_t ures = xsdk_xam_signed_in_user(&g_xam_user, gamertag);
    if (ures == ERROR_SUCCESS) {
        pal_log("[X360 PAL] Signed-in user %u: '%s'\n", (unsigned)g_xam_user, gamertag);
    } else {
        g_xam_user = XSDK_XAM_USER_NONE;
        pal_log("[X360 PAL] Signed-in user: none (res=0x%08X)\n", (unsigned)ures);
    }

    // Pump 2 initial frames so the display/VdSwap pipeline is live before opening the Guide blade.
    uint32_t ui_frame = 0;
    present_ui_pump_frame(pal, ui_frame);
    present_ui_pump_frame(pal, ui_frame);

    uint32_t selected_dev = 0;
    HANDLE xam_mod = 0;
    void* fn_ptr = nullptr;
    const uint32_t mod_res = XexGetModuleHandle("xam.xex", &xam_mod);
    const NTSTATUS proc_res = (mod_res == 0 && xam_mod)
        ? XexGetProcedureAddress(xam_mod, 0x2CBu, &fn_ptr)
        : -1;

    if (mod_res == 0 && xam_mod && NT_SUCCESS(proc_res) && fn_ptr) {
        auto pfn_selector = reinterpret_cast<PFN_XamShowDeviceSelectorUI>(fn_ptr);
        const uint32_t ui_user = (g_xam_user == XSDK_XAM_USER_NONE) ? 0u : g_xam_user;
        XAM_OVERLAPPED ov = {};
        xsdk_xam_prepare(&ov);
        uint32_t res = xsdk_xam_returned(
            &ov,
            pfn_selector(ui_user, 1u /*CONTENT_SAVED_GAME*/, 0u, 262144ULL, &selected_dev, &ov));
        pal_log("[X360 PAL] XamShowDeviceSelectorUI launched (user=%u ret=0x%08X)\n",
                (unsigned)ui_user, (unsigned)res);
        while (res == ERROR_IO_PENDING && !pal.quit_requested) {
            present_ui_pump_frame(pal, ui_frame);
            const uint32_t w = xsdk_xam_wait(&ov, 0, nullptr);
            if (w != ERROR_IO_INCOMPLETE) {
                res = w;
                break;
            }
        }
        // Let the native Guide blade finish sliding out cleanly.
        for (int i = 0; i < 60 && xsdk_system_ui_open() && !pal.quit_requested; ++i) {
            present_ui_pump_frame(pal, ui_frame);
        }
        pal_log("[X360 PAL] XamShowDeviceSelectorUI result=0x%08X ext=0x%08X device_id=0x%08X\n",
                (unsigned)res, (unsigned)ov.extended_error, (unsigned)selected_dev);

        constexpr uint32_t kErrCancelled = 0x000004C7u;
        constexpr uint32_t kHresultCancelled = 0x800704C7u;
        if (res == kErrCancelled ||
            ov.extended_error == kErrCancelled ||
            ov.extended_error == kHresultCancelled) {
            pal_log("[X360 PAL] Storage device selector cancelled — continuing without saving.\n");
            return false;
        }
    } else {
        pal_log("[X360 PAL] XamShowDeviceSelectorUI unavailable (mod=0x%08X proc=0x%08X) — falling back\n",
                (unsigned)mod_res, (unsigned)proc_res);
    }

    if (selected_dev == 0) {
        uint32_t dev_res = xsdk_save_device(&selected_dev);
        pal_log("[X360 PAL] Fallback xsdk_save_device res=0x%08X device_id=0x%08X\n",
                (unsigned)dev_res, (unsigned)selected_dev);
    }

    if (selected_dev != 0) {
        std::memset(&g_xam_save, 0, sizeof(g_xam_save));
        g_xam_save.user_index = g_xam_user;
        g_xam_save.flush_result = ERROR_IO_PENDING;
        g_xam_save.data.device_id = selected_dev;
        g_xam_save.data.content_type = 1u; // CONTENT_SAVED_GAME
        std::strcpy(g_xam_save.drive, "save");
        std::strcpy(g_xam_save.data.file_name, "tenchu_memcard");
        static const char16_t kDisplayName[] = u"Tenchu: Stealth Assassins";
        constexpr size_t kMaxChars = sizeof(g_xam_save.data.display_name) / sizeof(g_xam_save.data.display_name[0]);
        for (size_t i = 0; i + 1 < kMaxChars && kDisplayName[i]; ++i) {
            g_xam_save.data.display_name[i] = static_cast<uint16_t>(kDisplayName[i]);
        }

        xsdk_xam_prepare(&g_xam_save.overlapped);
        uint32_t mres = xsdk_xam_returned(
            &g_xam_save.overlapped,
            XamContentCreateEx(
                g_xam_user,
                g_xam_save.drive,
                &g_xam_save.data,
                4u /*CONTENT_OPEN_ALWAYS*/,
                &g_xam_save.disposition,
                &g_xam_save.license_mask,
                0u,
                0ULL,
                &g_xam_save.overlapped));
        while (mres == ERROR_IO_PENDING && !pal.quit_requested) {
            present_ui_pump_frame(pal, ui_frame);
            const uint32_t w = xsdk_xam_wait(&g_xam_save.overlapped, 0, nullptr);
            if (w != ERROR_IO_INCOMPLETE) {
                mres = w;
                break;
            }
        }
        if (mres == ERROR_SUCCESS) {
            g_xam_save_mounted = true;
            g_xam_device_id = selected_dev;
            pal_log("[X360 PAL] Mounted Xbox 360 save package on device 0x%08X as save:/ (disp=%u)\n",
                    (unsigned)selected_dev, (unsigned)g_xam_save.disposition);
        } else {
            pal_log("[X360 PAL] XamContentCreateEx failed (res=0x%08X ext=0x%08X) — using filesystem fallback\n",
                    (unsigned)mres, (unsigned)g_xam_save.overlapped.extended_error);
        }
    }

    return true;
}

void pal_storage_flush() {
    if (!g_xam_save_mounted) return;
    XAM_OVERLAPPED ov = {};
    xsdk_xam_prepare(&ov);
    uint32_t res = xsdk_xam_returned(&ov, XamContentFlush(g_xam_save.drive, &ov));
    if (res == ERROR_IO_PENDING) {
        for (int i = 0; i < 20; ++i) {
            const uint32_t w = xsdk_xam_wait(&ov, 100, nullptr);
            if (w != ERROR_IO_INCOMPLETE) {
                res = w;
                break;
            }
        }
    }
    if (res != ERROR_SUCCESS) {
        pal_log("[X360 PAL] XamContentFlush res=0x%08X\n", (unsigned)res);
    }
}

void pal_storage_unmount() {
    if (!g_xam_save_mounted) return;
    uint32_t res = xsdk_save_unmount(&g_xam_save);
    if (res == ERROR_IO_PENDING) {
        for (int i = 0; i < 30; ++i) {
            const uint32_t w = xsdk_save_wait(&g_xam_save, 100);
            if (w != ERROR_IO_INCOMPLETE) {
                res = w;
                break;
            }
        }
    }
    pal_log("[X360 PAL] Unmounted save:/ (res=0x%08X flush=0x%08X)\n",
            (unsigned)res, (unsigned)g_xam_save.flush_result);
    g_xam_save_mounted = false;
    g_xam_device_id = 0;
}

static uint64_t get_time_ns() {
    struct timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

static void pace_ntsc_frame(Xbox360PalState* st) {
    uint64_t now = get_time_ns();
    if (st->next_frame_ns == 0) {
        st->next_frame_ns = now + X360_FRAME_NS;
        st->fps_window_start_ns = now;
        st->fps_window_frames = 1;
        return;
    }

    while (now < st->next_frame_ns) {
        const uint64_t rem = st->next_frame_ns - now;
        if (rem > 3000000ULL) {
            // xsdk_thread_sleep(1) can sleep ~1.8-2.0 ms; leave 2 ms margin for spin-wait.
            const uint32_t ms = static_cast<uint32_t>((rem - 2000000ULL) / 1000000ULL);
            if (ms > 0) {
                (void)xsdk_thread_sleep(ms);
            }
        }
        now = get_time_ns();
    }

    st->next_frame_ns += X360_FRAME_NS;
    if (now > st->next_frame_ns + 50000000ULL) {
        // Resync if more than 50 ms behind (e.g., disc load stall) to avoid fast-forward catch-up.
        st->next_frame_ns = now + X360_FRAME_NS;
    }

    st->fps_window_frames++;
    const uint64_t elapsed_ns = now - st->fps_window_start_ns;
    if (elapsed_ns >= 1000000000ULL) {
        st->last_fps_x10 = static_cast<uint32_t>(
            (static_cast<uint64_t>(st->fps_window_frames) * 10000000000ULL) / elapsed_ns);
        st->fps_window_start_ns = now;
        st->fps_window_frames = 0;
    }
}

static uint32_t audio_feeder_fn(void* context) {
    auto* st = static_cast<Xbox360PalState*>(context);
    if (!st) return 0;

    for (;;) {
        float* frame = nullptr;
        const NTSTATUS status = xsdk_audio_next_frame(100, &frame);
        if (status == STATUS_IO_TIMEOUT) {
            continue;
        }
        if (status != STATUS_SUCCESS || !frame) {
            return 0;
        }

        volatile float* ch_l = frame + XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES;
        volatile float* ch_r = frame + XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES;
        // Zero unused surround channels (center, LFE, back L/R).
        volatile float* ch_surr = frame + XSDK_AUDIO_CENTER * XSDK_AUDIO_FRAME_SAMPLES;
        for (uint32_t i = 0; i < 4u * XSDK_AUDIO_FRAME_SAMPLES; ++i) {
            ch_surr[i] = 0.0f;
        }

        uint32_t rd = st->audio_rd.load(std::memory_order_relaxed);
        const uint32_t wr = st->audio_wr.load(std::memory_order_acquire);
        uint32_t phase = st->audio_phase_num;
        int16_t last_l = st->last_l;
        int16_t last_r = st->last_r;
        bool had_underrun = false;

        for (uint32_t i = 0; i < XSDK_AUDIO_FRAME_SAMPLES; ++i) {
            const uint32_t avail = wr - rd;
            int16_t out_l = 0;
            int16_t out_r = 0;

            if (avail >= 2u) {
                const uint32_t i0 = (rd & X360_RING_MASK) * 2u;
                const uint32_t i1 = ((rd + 1u) & X360_RING_MASK) * 2u;
                const float t = static_cast<float>(phase) * (1.0f / static_cast<float>(X360_RESAMPLE_DEN));
                const float l0 = static_cast<float>(st->audio_ring[i0 + 0]);
                const float r0 = static_cast<float>(st->audio_ring[i0 + 1]);
                const float l1 = static_cast<float>(st->audio_ring[i1 + 0]);
                const float r1 = static_cast<float>(st->audio_ring[i1 + 1]);
                out_l = static_cast<int16_t>(l0 + (l1 - l0) * t);
                out_r = static_cast<int16_t>(r0 + (r1 - r0) * t);
                last_l = out_l;
                last_r = out_r;
            } else if (avail == 1u) {
                const uint32_t i0 = (rd & X360_RING_MASK) * 2u;
                out_l = st->audio_ring[i0 + 0];
                out_r = st->audio_ring[i0 + 1];
                last_l = out_l;
                last_r = out_r;
            } else {
                had_underrun = true;
                // Smooth decay to zero on underrun to avoid harsh clicks.
                last_l = static_cast<int16_t>((last_l * 15) / 16);
                last_r = static_cast<int16_t>((last_r * 15) / 16);
                out_l = last_l;
                out_r = last_r;
            }

            ch_l[i] = static_cast<float>(out_l) * (1.0f / 32768.0f);
            ch_r[i] = static_cast<float>(out_r) * (1.0f / 32768.0f);

            phase += X360_RESAMPLE_NUM;
            if (phase >= X360_RESAMPLE_DEN) {
                phase -= X360_RESAMPLE_DEN;
                if (avail > 0) {
                    rd++;
                }
            }
        }

        if (had_underrun) {
            st->audio_underruns.fetch_add(1, std::memory_order_relaxed);
        }

        st->audio_phase_num = phase;
        st->last_l = last_l;
        st->last_r = last_r;
        st->audio_rd.store(rd, std::memory_order_release);

        __asm__ volatile("sync" ::: "memory");
        xsdk_audio_queue_frame();
    }
}

static void scale_psx_to_linear_fb(Xbox360PalState* st, const uint32_t* rgba, uint32_t w, uint32_t h) {
    psx_upscaler::upscale_psx_to_fb<true>(
        rgba, w, h, g_linear_fb, st->disp_w, st->disp_h,
        g_sx_lut, st->lut_src_w, st->lut_dst_w);
}

void pal_log(const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return;
    size_t len = (static_cast<size_t>(n) >= sizeof(buf)) ? (sizeof(buf) - 1u) : static_cast<size_t>(n);
    xsdk_log_write_bytes(buf, len);
}

uint64_t pal_get_time_ms() {
    struct timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

bool pal_init(PsxPal& pal, const char* title, uint32_t win_w, uint32_t win_h) {
    (void)title;

    auto* st = new Xbox360PalState();
    pal.platform_data = st;
    pal.width = win_w;
    pal.height = win_h;

    for (uint32_t i = 0; i < X360_MAX_W * X360_MAX_H; ++i) {
        g_linear_fb[i] = X360_OPAQUE_BLACK;
    }

    NTSTATUS status = xsdk_gpu_open();
    if (status == STATUS_IO_TIMEOUT) {
        pal_log("[X360 PAL] xsdk_gpu_open timed out (waiting for GPU thread...)\n");
        status = xsdk_gpu_wait(xsdk_gpu_fence(), 10000);
    }
    if (!NT_SUCCESS(status)) {
        pal_log("[X360 PAL] xsdk_gpu_open failed: 0x%08X (continuing without display)\n", (unsigned)status);
    } else {
        st->gpu_open = true;
        uint32_t dw = 0, dh = 0;
        status = xsdk_present_open(XSDK_DISPLAY_720P, 3, 1, &dw, &dh);
        if (NT_SUCCESS(status) && dw > 0 && dh > 0 && dw <= X360_MAX_W && dh <= X360_MAX_H) {
            st->disp_w = dw;
            st->disp_h = dh;
            status = xsdk_texture_init(&st->frame_tex, XSDK_FORMAT_A8R8G8B8, dw, dh, 1, true);
            if (!NT_SUCCESS(status)) {
                pal_log("[X360 PAL] xsdk_texture_init failed: 0x%08X\n", (unsigned)status);
                xsdk_present_close();
            } else {
                st->has_display = true;
                pal.width = dw;
                pal.height = dh;
                pal_log("[X360 PAL] Display ready: %ux%u (4:3 centered)\n", (unsigned)dw, (unsigned)dh);
            }
        } else {
            if (NT_SUCCESS(status)) {
                pal_log("[X360 PAL] Unsupported display dimensions %ux%u (max %ux%u)\n",
                        (unsigned)dw, (unsigned)dh, (unsigned)X360_MAX_W, (unsigned)X360_MAX_H);
                xsdk_present_close();
            } else {
                pal_log("[X360 PAL] xsdk_present_open failed: 0x%08X — trying VdSwap fallback\n",
                        (unsigned)status);
            }

            // VdSwap fallback for Xenia Canary (no raw R500 display controller registers).
            st->disp_w = X360_MAX_W;
            st->disp_h = X360_MAX_H;
            const uint32_t fb_bytes = xsdk_gpu_resolve_bytes(st->disp_w, st->disp_h);
            st->xenia_fb[0] = xsdk_gpu_alloc(fb_bytes);
            st->xenia_fb[1] = xsdk_gpu_alloc(fb_bytes);
            if (st->xenia_fb[0] && st->xenia_fb[1]) {
                const uint32_t fb_words = fb_bytes / 4u;
                for (uint32_t i = 0; i < fb_words; ++i) {
                    st->xenia_fb[0][i] = X360_OPAQUE_BLACK;
                    st->xenia_fb[1][i] = X360_OPAQUE_BLACK;
                }
                NTSTATUS s1 = xsdk_texture_init(&st->frame_tex, XSDK_FORMAT_A8R8G8B8, st->disp_w, st->disp_h, 1, true);
                NTSTATUS s2 = xsdk_texture_init(&st->xenia_swap_tex, XSDK_FORMAT_B8G8R8A8, st->disp_w, st->disp_h, 1, true);
                if (NT_SUCCESS(s1) && NT_SUCCESS(s2)) {
                    (void)VdSetDisplayMode(0x40000000u);
                    st->use_xenia_swap = true;
                    st->has_display = true;
                    pal.width = st->disp_w;
                    pal.height = st->disp_h;
                    pal_log("[X360 PAL] Using VdSwap fallback display: 1280x720 (Xenia compatible)\n");
                } else {
                    pal_log("[X360 PAL] VdSwap texture init failed: s1=0x%08X s2=0x%08X\n",
                            (unsigned)s1, (unsigned)s2);
                    xsdk_gpu_free(st->xenia_fb[0]);
                    xsdk_gpu_free(st->xenia_fb[1]);
                    st->xenia_fb[0] = st->xenia_fb[1] = nullptr;
                }
            } else {
                pal_log("[X360 PAL] VdSwap fallback alloc failed (%u bytes each)\n", (unsigned)fb_bytes);
                if (st->xenia_fb[0]) xsdk_gpu_free(st->xenia_fb[0]);
                if (st->xenia_fb[1]) xsdk_gpu_free(st->xenia_fb[1]);
                st->xenia_fb[0] = st->xenia_fb[1] = nullptr;
            }
        }
    }

    if (st->has_display) {
        if (!st->hw_renderer.init(st->disp_w, st->disp_h)) {
            pal_log("[X360 PAL] Warning: Xenos hardware renderer init failed — using software fallback\n");
        }
    }

    status = xsdk_audio_open(0);
    if (!NT_SUCCESS(status)) {
        pal_log("[X360 PAL] xsdk_audio_open failed: 0x%08X (continuing without audio)\n", (unsigned)status);
    } else {
        st->audio_open = true;
        status = xsdk_thread_create(&st->audio_thread, 65536, audio_feeder_fn, st);
        if (!NT_SUCCESS(status)) {
            pal_log("[X360 PAL] xsdk_thread_create (audio) failed: 0x%08X\n", (unsigned)status);
            xsdk_audio_close();
            st->audio_open = false;
            st->audio_thread = 0;
        } else {
            pal_log("[X360 PAL] Audio ready: 44.1 kHz -> 48 kHz stereo feeder started\n");
        }
    }

    return true;
}

void pal_shutdown(PsxPal& pal) {
    pal_set_rumble(pal, 0, 0); // never leave the controller shaking
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st) return;

    if (st->audio_open) {
        (void)xsdk_audio_close();
        if (st->audio_thread) {
            int64_t timeout = -20000000LL; // 2 seconds relative in 100 ns units
            (void)NtWaitForSingleObjectEx(st->audio_thread, USER_MODE, 0, &timeout);
            (void)NtClose(st->audio_thread);
            st->audio_thread = 0;
        }
        st->audio_open = false;
    }

    if (st->hw_renderer.is_ready()) {
        st->hw_renderer.shutdown();
    }

    if (st->use_xenia_swap) {
        for (int i = 0; i < 2; ++i) {
            if (st->xenia_fence[i] != 0) {
                (void)xsdk_gpu_wait(st->xenia_fence[i], 200);
                st->xenia_fence[i] = 0;
            }
            if (st->xenia_fb[i]) {
                xsdk_gpu_free(st->xenia_fb[i]);
                st->xenia_fb[i] = nullptr;
            }
        }
        st->use_xenia_swap = false;
        st->has_display = false;
    } else if (st->has_display) {
        xsdk_present_close();
        st->has_display = false;
    }

    if (st->gpu_open) {
        (void)xsdk_gpu_close();
        st->gpu_open = false;
    }

    delete st;
    pal.platform_data = nullptr;
}

void pal_present_frame(PsxPal& pal, const uint32_t* rgba, uint32_t w, uint32_t h, uint32_t frame_idx) {
    (void)frame_idx;
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st || !st->has_display || !rgba || w == 0 || h == 0) return;

    if (!st->use_xenia_swap) {
        uint32_t addr = 0;
        if (!NT_SUCCESS(xsdk_present_begin(&addr, 5000))) {
            return;
        }
        scale_psx_to_linear_fb(st, rgba, w, h);
        xsdk_texture_attach(&st->frame_tex, xsdk_present_pixels(addr));
        xsdk_texture_upload(&st->frame_tex, 0, g_linear_fb, st->disp_w * 4u);
        __asm__ volatile("sync" ::: "memory");
        xsdk_present_end();
        pace_ntsc_frame(st);
        if (frame_idx == 1 || (frame_idx % 120u) == 0) {
            XsdkAudioStats ast = {};
            if (st->audio_open) xsdk_audio_stats(&ast);
            const uint32_t ring_fill = st->audio_wr.load(std::memory_order_relaxed) -
                                       st->audio_rd.load(std::memory_order_relaxed);
            pal_log("[X360 PAL] Frame %u (%ux%u, xsdk_present) fps=%u.%u aud(played=%u silent=%u ur=%u ov=%u ring=%u)\n",
                    frame_idx, w, h, st->last_fps_x10 / 10u, st->last_fps_x10 % 10u,
                    (unsigned)ast.played, (unsigned)ast.silent,
                    (unsigned)st->audio_underruns.load(std::memory_order_relaxed),
                    (unsigned)st->audio_overflows.load(std::memory_order_relaxed),
                    (unsigned)ring_fill);
        }
        return;
    }

    // Xenia Canary VdSwap path
    const uint32_t idx = st->xenia_idx & 1u;
    volatile uint32_t* fb = st->xenia_fb[idx];
    if (st->xenia_fence[idx] != 0) {
        (void)xsdk_gpu_wait(st->xenia_fence[idx], 100);
    }

    scale_psx_to_linear_fb(st, rgba, w, h);
    xsdk_texture_attach(&st->frame_tex, fb);
    xsdk_texture_upload(&st->frame_tex, 0, g_linear_fb, st->disp_w * 4u);
    __asm__ volatile("sync" ::: "memory");

    XsdkTexture desc = st->xenia_swap_tex;
    desc.fetch[1] |= static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fb));
    uint32_t sys_buf[0x94 / 4] = {};
    uint32_t sys_val = 0;
    VdGetSystemCommandBuffer(sys_buf, &sys_val);
    static volatile uint32_t dummy_wb = 0;
    uint32_t front_addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fb));
    uint32_t fmt = 6;
    uint32_t cs = 0;
    uint32_t sw = st->disp_w;
    uint32_t sh = st->disp_h;
    volatile uint32_t* space = xsdk_gpu_reserve(64);
    VdSwap(space, desc.fetch, &dummy_wb, sys_buf, sys_val, &front_addr, &fmt, &cs, &sw, &sh);
    st->xenia_fence[idx] = xsdk_gpu_fence();
    st->xenia_idx++;
    pace_ntsc_frame(st);
    if (frame_idx == 1 || (frame_idx % 120u) == 0) {
        XsdkAudioStats ast = {};
        if (st->audio_open) xsdk_audio_stats(&ast);
        const uint32_t ring_fill = st->audio_wr.load(std::memory_order_relaxed) -
                                   st->audio_rd.load(std::memory_order_relaxed);
        pal_log("[X360 PAL] Frame %u (%ux%u, VdSwap) fps=%u.%u aud(played=%u silent=%u ur=%u ov=%u ring=%u)\n",
                frame_idx, w, h, st->last_fps_x10 / 10u, st->last_fps_x10 % 10u,
                (unsigned)ast.played, (unsigned)ast.silent,
                (unsigned)st->audio_underruns.load(std::memory_order_relaxed),
                (unsigned)st->audio_overflows.load(std::memory_order_relaxed),
                (unsigned)ring_fill);
    }
}

void pal_present_gpu(PsxPal& pal, PsxGpu& gpu, uint32_t frame_idx) {
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st || !st->has_display || !st->hw_renderer.is_ready()) {
        gpu.render_display_rgba();
        pal_present_frame(pal, gpu.display_rgba.data(), gpu.display_w, gpu.display_h, frame_idx);
        return;
    }

    const bool is_24bit = (gpu.disp_mode & 0x10u) != 0;
    const uint32_t disp_slot = gpu.active_hw_slot_for_y(gpu.disp_start_y);
    const PsxHwSlot& slot = gpu.hw_slots[disp_slot];
    const uint32_t prim_count = (uint32_t)slot.prims.size();

    const bool unchanged_30hz =
        st->last_hw_valid &&
        !xsdk_system_ui_open() &&
        !is_24bit &&
        !slot.direct_vram_touched &&
        slot.presented &&
        disp_slot == st->last_disp_slot &&
        gpu.display_disabled == st->last_display_disabled &&
        gpu.disp_start_x == st->last_disp_x &&
        gpu.disp_start_y == st->last_disp_y &&
        gpu.disp_mode == st->last_disp_mode &&
        // slot.stale: the textures of what is on screen are gone, so keep the picture as it is.
        (slot.stale || (prim_count == st->last_prim_count && gpu.vram_gen == st->last_vram_gen));

    PsxXenosStats hw_stats = st->last_hw_stats;
    if (unchanged_30hz) {
        pace_ntsc_frame(st);
    } else {
        hw_stats = {};
        if (!st->use_xenia_swap) {
            uint32_t addr = 0;
            if (!NT_SUCCESS(xsdk_present_begin(&addr, 5000))) {
                return;
            }
            st->hw_renderer.render_frame(gpu, addr, frame_idx, &hw_stats);
            __asm__ volatile("sync" ::: "memory");
            xsdk_present_end();
            pace_ntsc_frame(st);
        } else {
            const uint32_t idx = st->xenia_idx & 1u;
            volatile uint32_t* fb = st->xenia_fb[idx];
            if (st->xenia_fence[idx] != 0) {
                (void)xsdk_gpu_wait(st->xenia_fence[idx], 100);
            }
            st->hw_renderer.render_frame(gpu, xsdk_gpu_address(fb), frame_idx, &hw_stats);
            __asm__ volatile("sync" ::: "memory");

            XsdkTexture desc = st->xenia_swap_tex;
            desc.fetch[1] |= static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fb));
            uint32_t sys_buf[0x94 / 4] = {};
            uint32_t sys_val = 0;
            VdGetSystemCommandBuffer(sys_buf, &sys_val);
            static volatile uint32_t dummy_wb = 0;
            uint32_t front_addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fb));
            uint32_t fmt = 6;
            uint32_t cs = 0;
            uint32_t sw = st->disp_w;
            uint32_t sh = st->disp_h;
            volatile uint32_t* space = xsdk_gpu_reserve(64);
            VdSwap(space, desc.fetch, &dummy_wb, sys_buf, sys_val, &front_addr, &fmt, &cs, &sw, &sh);
            st->xenia_fence[idx] = xsdk_gpu_fence();
            st->xenia_idx++;
            pace_ntsc_frame(st);
        }

        st->last_hw_valid = true;
        st->last_display_disabled = gpu.display_disabled;
        st->last_disp_slot = disp_slot;
        st->last_disp_mode = gpu.disp_mode;
        st->last_prim_count = prim_count;
        st->last_vram_gen = gpu.vram_gen;
        st->last_disp_x = gpu.disp_start_x;
        st->last_disp_y = gpu.disp_start_y;
        st->last_hw_stats = hw_stats;
    }

    if (frame_idx == 1 || (frame_idx % 120u) == 0) {
        XsdkAudioStats ast = {};
        if (st->audio_open) xsdk_audio_stats(&ast);
        const uint32_t ring_fill = st->audio_wr.load(std::memory_order_relaxed) -
                                   st->audio_rd.load(std::memory_order_relaxed);
        static const char* const kModeNames[4] = { "XENOS_720P", "XENOS_FB_24B", "XENOS_FB_EMP", "XENOS_FB_DVR" };
        const char* mode_str = kModeNames[hw_stats.fallback_reason & 3u];
        pal_log("[X360 HW] Frame %u (%ux%u, %s) fps=%u.%u disp=(%d,%d) slot=%u dis=%d draw_y1=%d s0=%u s1=%u prims=%u batches=%u hd=%u/%u pgxp=%u tex(h=%u u=%u) aud(p=%u ur=%u ov=%u ring=%u)\n",
                frame_idx, gpu.display_w, gpu.display_h,
                mode_str,
                st->last_fps_x10 / 10u, st->last_fps_x10 % 10u,
                (int)gpu.disp_start_x, (int)gpu.disp_start_y,
                (unsigned)gpu.active_hw_slot_for_y(gpu.disp_start_y),
                gpu.display_disabled ? 1 : 0,
                (int)gpu.draw_area_y1,
                (unsigned)gpu.hw_slots[0].prims.size(),
                (unsigned)gpu.hw_slots[1].prims.size(),
                (unsigned)hw_stats.prims, (unsigned)hw_stats.batches,
                (unsigned)hw_stats.hd_prims, (unsigned)hw_stats.hd_badges,
                (unsigned)hw_stats.pgxp_prims,
                (unsigned)hw_stats.tex_hits, (unsigned)hw_stats.tex_uploads,
                (unsigned)ast.played,
                (unsigned)st->audio_underruns.load(std::memory_order_relaxed),
                (unsigned)st->audio_overflows.load(std::memory_order_relaxed),
                (unsigned)ring_fill);
    }
}

void pal_audio_push(PsxPal& pal, const int16_t* stereo_pcm, uint32_t num_frames) {
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st || !st->audio_open || !stereo_pcm || num_frames == 0) return;

    const uint32_t rd = st->audio_rd.load(std::memory_order_acquire);
    uint32_t wr = st->audio_wr.load(std::memory_order_relaxed);
    const uint32_t free_frames = X360_RING_FRAMES - (wr - rd);
    if (num_frames > free_frames) {
        st->audio_overflows.fetch_add(1, std::memory_order_relaxed);
    }
    const uint32_t count = (num_frames < free_frames) ? num_frames : free_frames;

    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t idx = (wr & X360_RING_MASK) * 2u;
        st->audio_ring[idx + 0] = stereo_pcm[i * 2u + 0];
        st->audio_ring[idx + 1] = stereo_pcm[i * 2u + 1];
        wr++;
    }
    st->audio_wr.store(wr, std::memory_order_release);
}

static void set_motors(uint8_t small_on, uint8_t large) {
    INPUT_VIBRATION v = {};
    v.left_motor_speed = (uint16_t)(large * 257u);      // low frequency: the DualShock's large motor
    v.right_motor_speed = small_on ? 0x9000u : 0u;      // high frequency: the small one
    (void)XamInputSetState(0, 0, &v);
}

void pal_set_rumble(PsxPal& pal, uint8_t small_on, uint8_t large) {
    if (!pal.platform_data) return;
    if (xsdk_system_ui_open()) small_on = large = 0;
    set_motors(small_on, large);
}

void pal_poll_input(PsxPal& pal, PsxInputState& out_state) {
    out_state = PsxInputState{};
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st) return;
    if (xsdk_system_ui_open()) {
        return;
    }

    INPUT_STATE input = {};
    if (XamInputGetState(0, 0, &input) != ERROR_SUCCESS) {
        return;
    }

    const uint16_t b = input.gamepad.buttons;
    if (b & INPUT_GAMEPAD_DPAD_UP)        out_state.buttons |= PSX_BTN_UP;
    if (b & INPUT_GAMEPAD_DPAD_DOWN)      out_state.buttons |= PSX_BTN_DOWN;
    if (b & INPUT_GAMEPAD_DPAD_LEFT)      out_state.buttons |= PSX_BTN_LEFT;
    if (b & INPUT_GAMEPAD_DPAD_RIGHT)     out_state.buttons |= PSX_BTN_RIGHT;
    if (b & INPUT_GAMEPAD_START)          out_state.buttons |= PSX_BTN_START;
    if (b & INPUT_GAMEPAD_BACK)           out_state.buttons |= PSX_BTN_SELECT;
    if (b & INPUT_GAMEPAD_A)              out_state.buttons |= PSX_BTN_CROSS;
    if (b & INPUT_GAMEPAD_B)              out_state.buttons |= PSX_BTN_CIRCLE;
    if (b & INPUT_GAMEPAD_X)              out_state.buttons |= PSX_BTN_SQUARE;
    if (b & INPUT_GAMEPAD_Y)              out_state.buttons |= PSX_BTN_TRIANGLE;
    if (b & INPUT_GAMEPAD_LEFT_SHOULDER)  out_state.buttons |= PSX_BTN_L1;
    if (b & INPUT_GAMEPAD_RIGHT_SHOULDER) out_state.buttons |= PSX_BTN_R1;
    if (input.gamepad.left_trigger > 64)  out_state.buttons |= PSX_BTN_L2;
    if (input.gamepad.right_trigger > 64) out_state.buttons |= PSX_BTN_R2;

    if (input.gamepad.thumb_ly >  12000) out_state.buttons |= PSX_BTN_UP;
    if (input.gamepad.thumb_ly < -12000) out_state.buttons |= PSX_BTN_DOWN;
    if (input.gamepad.thumb_lx < -12000) out_state.buttons |= PSX_BTN_LEFT;
    if (input.gamepad.thumb_lx >  12000) out_state.buttons |= PSX_BTN_RIGHT;

    // Clean exit combo: Back + L3 + R3
    constexpr uint16_t kExitCombo =
        INPUT_GAMEPAD_BACK | INPUT_GAMEPAD_LEFT_THUMB | INPUT_GAMEPAD_RIGHT_THUMB;
    if ((b & kExitCombo) == kExitCombo) {
        st->quit = true;
        pal.quit_requested = true;
    }
}

bool pal_pump_events(PsxPal& pal) {
    auto* st = static_cast<Xbox360PalState*>(pal.platform_data);
    if (!st) return true;
    (void)xsdk_system_ui_open();
    return !st->quit;
}

#else
// Non-XSDK fallback stub (should not be compiled on PC).
void pal_log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stdout, fmt, args);
    va_end(args);
}
uint64_t pal_get_time_ms() { return 0; }
std::string pal_resolve_storage_path(const char* filename) {
    return std::string(filename ? filename : "tenchu_memcard1.mcr");
}
bool pal_storage_select_and_mount(PsxPal&) { return true; }
void pal_storage_flush() {}
void pal_storage_unmount() {}
bool pal_init(PsxPal&, const char*, uint32_t, uint32_t) { return false; }
void pal_shutdown(PsxPal&) {}
void pal_set_rumble(PsxPal&, uint8_t, uint8_t) {}
void pal_present_frame(PsxPal&, const uint32_t*, uint32_t, uint32_t, uint32_t) {}
void pal_audio_push(PsxPal&, const int16_t*, uint32_t) {}
void pal_poll_input(PsxPal&, PsxInputState& out) { out = PsxInputState{}; }
bool pal_pump_events(PsxPal&) { return false; }
#endif

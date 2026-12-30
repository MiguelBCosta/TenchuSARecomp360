#include "platform/pal.h"
#include "gpu/psx_gpu.h"
#include "gpu/psx_upscaler.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#endif

#include <cstdarg>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

struct Win32PalState {
#ifdef _WIN32
    HWND hwnd = nullptr;
    HDC hdc = nullptr;
    HWAVEOUT hwo = nullptr;
    static constexpr int AUDIO_BUFS = 8;
    static constexpr int AUDIO_FRAMES = 512;
    WAVEHDR whdr[AUDIO_BUFS] = {};
    int16_t audio_data[AUDIO_BUFS][AUDIO_FRAMES * 2] = {};
    int16_t accum_buf[AUDIO_FRAMES * 2] = {};
    uint32_t accum_frames = 0;
    int audio_cur = 0;
    LARGE_INTEGER qpc_freq = {};
    int64_t next_frame_qpc = 0;
    bool timer_period_set = false;
#endif
    uint32_t win_w = 960;
    uint32_t win_h = 720;
    std::vector<uint32_t> upscale_fb;
    uint32_t sx_lut[960] = {};
    uint32_t lut_src_w = 0;
    uint32_t lut_dst_w = 0;
    bool quit = false;
};

#ifdef _WIN32
static LRESULT CALLBACK win_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<Win32PalState*>(GetWindowLongPtrA(hwnd, GWLP_USERDATA));
    if (msg == WM_DESTROY || msg == WM_CLOSE) {
        if (st) st->quit = true;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}
#endif

void pal_log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stdout, fmt, args);
    va_end(args);
    std::fflush(stdout);
}

uint64_t pal_get_time_ms() {
#ifdef _WIN32
    return GetTickCount64();
#else
    return 0;
#endif
}

std::string pal_resolve_storage_path(const char* filename) {
    return std::string(filename ? filename : "tenchu_memcard1.mcr");
}

bool pal_storage_select_and_mount(PsxPal&) {
    return true;
}

void pal_storage_flush() {}

void pal_storage_unmount() {}

bool pal_init(PsxPal& pal, const char* title, uint32_t win_w, uint32_t win_h) {
    auto* st = new Win32PalState();
    st->win_w = win_w;
    st->win_h = win_h;
    st->upscale_fb.assign(960u * 720u, 0xFF000000u);
    pal.platform_data = st;
    pal.width = win_w;
    pal.height = win_h;

    if (!pal.dump_dir.empty()) {
        std::filesystem::create_directories(pal.dump_dir);
    }

    if (pal.headless) {
        return true;
    }

#ifdef _WIN32
    WNDCLASSA wc = {};
    wc.lpfnWndProc = win_proc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "TenchuRecompWin";
    RegisterClassA(&wc);

    RECT rc = { 0, 0, (LONG)win_w, (LONG)win_h };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    st->hwnd = CreateWindowA(
        "TenchuRecompWin", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!st->hwnd) return false;
    SetWindowLongPtrA(st->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
    st->hdc = GetDC(st->hwnd);
    timeBeginPeriod(1);
    st->timer_period_set = true;
    QueryPerformanceFrequency(&st->qpc_freq);
    st->next_frame_qpc = 0;

    WAVEFORMATEX wfx = {};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 44100;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = 4;
    wfx.nAvgBytesPerSec = 44100 * 4;
    if (waveOutOpen(&st->hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
        for (int i = 0; i < Win32PalState::AUDIO_BUFS; ++i) {
            st->whdr[i].lpData = reinterpret_cast<LPSTR>(st->audio_data[i]);
            st->whdr[i].dwBufferLength = sizeof(st->audio_data[i]);
            waveOutPrepareHeader(st->hwo, &st->whdr[i], sizeof(WAVEHDR));
        }
    }
#else
    (void)title;
#endif
    return true;
}

void pal_shutdown(PsxPal& pal) {
    auto* st = static_cast<Win32PalState*>(pal.platform_data);
    if (!st) return;
#ifdef _WIN32
    if (st->hwo) {
        waveOutReset(st->hwo);
        for (int i = 0; i < Win32PalState::AUDIO_BUFS; ++i) {
            waveOutUnprepareHeader(st->hwo, &st->whdr[i], sizeof(WAVEHDR));
        }
        waveOutClose(st->hwo);
    }
    if (st->hwnd && st->hdc) ReleaseDC(st->hwnd, st->hdc);
    if (st->hwnd) DestroyWindow(st->hwnd);
    if (st->timer_period_set) {
        timeEndPeriod(1);
        st->timer_period_set = false;
    }
#endif
    delete st;
    pal.platform_data = nullptr;
}

static void write_ppm_frame(const std::string& path, const uint32_t* rgba, uint32_t w, uint32_t h) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::vector<uint8_t> rgb(w * h * 3);
    for (uint32_t i = 0; i < w * h; ++i) {
        uint32_t p = rgba[i];
        rgb[i * 3 + 0] = (uint8_t)((p >> 16) & 0xFFu);
        rgb[i * 3 + 1] = (uint8_t)((p >> 8) & 0xFFu);
        rgb[i * 3 + 2] = (uint8_t)(p & 0xFFu);
    }
    std::fwrite(rgb.data(), 1, rgb.size(), f);
    std::fclose(f);
}

void pal_present_frame(PsxPal& pal, const uint32_t* rgba, uint32_t w, uint32_t h, uint32_t frame_idx) {
    auto* st = static_cast<Win32PalState*>(pal.platform_data);
    if (!pal.dump_dir.empty() && pal.dump_interval > 0 && (frame_idx % pal.dump_interval == 0)) {
        char fname[512];
        std::snprintf(fname, sizeof(fname), "%s/frame_%05u.ppm", pal.dump_dir.c_str(), frame_idx);
        if (pal.dump_hd && st) {
            psx_upscaler::upscale_psx_to_fb<false>(
                rgba, w, h, st->upscale_fb.data(), 960u, 720u,
                st->sx_lut, st->lut_src_w, st->lut_dst_w);
            write_ppm_frame(fname, st->upscale_fb.data(), 960u, 720u);
        } else {
            write_ppm_frame(fname, rgba, w, h);
        }
    }

    if (!st || pal.headless) return;

#ifdef _WIN32
    if (!st->hdc) return;
    psx_upscaler::upscale_psx_to_fb<false>(
        rgba, w, h, st->upscale_fb.data(), 960u, 720u,
        st->sx_lut, st->lut_src_w, st->lut_dst_w);
    RECT cr = {};
    int dst_w = (int)st->win_w;
    int dst_h = (int)st->win_h;
    if (st->hwnd && GetClientRect(st->hwnd, &cr) && cr.right > 0 && cr.bottom > 0) {
        dst_w = cr.right;
        dst_h = cr.bottom;
    }
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 960;
    bmi.bmiHeader.biHeight = -720; // Top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(st->hdc, 0, 0, dst_w, dst_h,
                  0, 0, 960, 720, st->upscale_fb.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);

    // Exact 60.000 Hz frame pacing (matches 735 SPU samples/VBlank -> 44100.00 Hz exact).
    if (st->qpc_freq.QuadPart > 0) {
        const int64_t frame_ticks = st->qpc_freq.QuadPart / 60LL;
        const int64_t two_ms_ticks = st->qpc_freq.QuadPart / 500LL;
        const int64_t fifty_ms_ticks = st->qpc_freq.QuadPart / 20LL;
        LARGE_INTEGER now = {};
        QueryPerformanceCounter(&now);
        if (st->next_frame_qpc == 0) {
            st->next_frame_qpc = now.QuadPart + frame_ticks;
        } else {
            while (now.QuadPart < st->next_frame_qpc) {
                const int64_t rem = st->next_frame_qpc - now.QuadPart;
                if (rem > two_ms_ticks) {
                    Sleep(1);
                }
                QueryPerformanceCounter(&now);
            }
            st->next_frame_qpc += frame_ticks;
            if (now.QuadPart > st->next_frame_qpc + fifty_ms_ticks) {
                st->next_frame_qpc = now.QuadPart + frame_ticks;
            }
        }
    }
#endif
}

void pal_present_gpu(PsxPal& pal, PsxGpu& gpu, uint32_t frame_idx) {
    gpu.render_display_rgba();
    pal_present_frame(pal, gpu.display_rgba.data(), gpu.display_w, gpu.display_h, frame_idx);
}

void pal_audio_push(PsxPal& pal, const int16_t* stereo_pcm, uint32_t num_frames) {
    auto* st = static_cast<Win32PalState*>(pal.platform_data);
    if (!st || pal.headless) return;
#ifdef _WIN32
    if (!st->hwo || !stereo_pcm || num_frames == 0) return;
    uint32_t offset = 0;
    while (offset < num_frames) {
        const uint32_t space = (uint32_t)Win32PalState::AUDIO_FRAMES - st->accum_frames;
        const uint32_t take = (num_frames - offset < space) ? (num_frames - offset) : space;
        std::memcpy(st->accum_buf + st->accum_frames * 2u,
                    stereo_pcm + offset * 2u,
                    take * 4u);
        st->accum_frames += take;
        offset += take;

        if (st->accum_frames >= (uint32_t)Win32PalState::AUDIO_FRAMES) {
            WAVEHDR& hdr = st->whdr[st->audio_cur];
            if (!(hdr.dwFlags & WHDR_INQUEUE)) {
                std::memcpy(st->audio_data[st->audio_cur], st->accum_buf,
                            Win32PalState::AUDIO_FRAMES * 4u);
                hdr.dwBufferLength = Win32PalState::AUDIO_FRAMES * 4u;
                waveOutWrite(st->hwo, &hdr, sizeof(WAVEHDR));
                st->audio_cur = (st->audio_cur + 1) % Win32PalState::AUDIO_BUFS;
            }
            st->accum_frames = 0;
        }
    }
#else
    (void)stereo_pcm; (void)num_frames;
#endif
}

// The PC build reads the keyboard only, so there are no motors to drive.
void pal_set_rumble(PsxPal&, uint8_t, uint8_t) {}

void pal_poll_input(PsxPal& pal, PsxInputState& out_state) {
    out_state = PsxInputState{};
    if (pal.headless) return;
#ifdef _WIN32
    auto key = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    if (key(VK_UP)    || key('W')) out_state.buttons |= PSX_BTN_UP;
    if (key(VK_DOWN)  || key('S')) out_state.buttons |= PSX_BTN_DOWN;
    if (key(VK_LEFT)  || key('A')) out_state.buttons |= PSX_BTN_LEFT;
    if (key(VK_RIGHT) || key('D')) out_state.buttons |= PSX_BTN_RIGHT;
    if (key(VK_RETURN))            out_state.buttons |= PSX_BTN_START;
    if (key(VK_SPACE))             out_state.buttons |= PSX_BTN_SELECT;
    if (key('Z') || key('K'))      out_state.buttons |= PSX_BTN_CROSS;
    if (key('X') || key('L'))      out_state.buttons |= PSX_BTN_CIRCLE;
    if (key('C') || key('J'))      out_state.buttons |= PSX_BTN_SQUARE;
    if (key('V') || key('I'))      out_state.buttons |= PSX_BTN_TRIANGLE;
    if (key('Q'))                  out_state.buttons |= PSX_BTN_L1;
    if (key('E'))                  out_state.buttons |= PSX_BTN_R1;
    if (key('1'))                  out_state.buttons |= PSX_BTN_L2;
    if (key('3'))                  out_state.buttons |= PSX_BTN_R2;
#endif
}

bool pal_pump_events(PsxPal& pal) {
    auto* st = static_cast<Win32PalState*>(pal.platform_data);
    if (!st || pal.headless) return true;
#ifdef _WIN32
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            st->quit = true;
            pal.quit_requested = true;
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    if (st->quit) {
        pal.quit_requested = true;
        return false;
    }
#endif
    return true;
}

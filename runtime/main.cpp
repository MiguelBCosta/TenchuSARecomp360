#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "cpu/psx_io.h"
#include "bios/psx_bios.h"
#include "gpu/psx_gpu.h"
#include "gte/psx_gte.h"
#include "gte/psx_pgxp.h"
#include "cdrom/psx_cdrom.h"
#include "mdec/psx_mdec.h"
#include "spu/psx_spu.h"
#include "memcard/psx_memcard.h"
#include "platform/pal.h"

#include "mod_slus.h"
#include "mod_run.h"
#include "mod_menu.h"
#include "mod_main.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static bool load_exe_into_ram(PsxContext& ctx, const std::string& iso_path, const PsxModule& mod) {
    uint32_t lba = 0, sz = 0;
    if (!ctx.cdrom->find_iso_file(iso_path, lba, sz)) {
        pal_log("[ERROR] Could not find %s on disc!\n", iso_path.c_str());
        return false;
    }
    uint8_t hdr[2048];
    if (!ctx.cdrom->read_file_bytes(lba, 0, hdr, 2048)) {
        pal_log("[ERROR] Failed to read PS-X EXE header for %s\n", iso_path.c_str());
        return false;
    }
    uint32_t t_addr = psx_le32_read(hdr + 24);
    uint32_t t_size = psx_le32_read(hdr + 28);
    uint32_t phys = psx_phys_addr(t_addr) & 0x001FFFFFu;
    if (phys + t_size > sizeof(ctx.ram)) {
        pal_log("[ERROR] EXE too large for RAM: %s\n", iso_path.c_str());
        return false;
    }
    if (!ctx.cdrom->read_file_bytes(lba, 2048, &ctx.ram[phys], t_size)) {
        pal_log("[ERROR] Failed to read EXE body for %s\n", iso_path.c_str());
        return false;
    }
    pal_log("[BOOT] Loaded %s -> RAM 0x%08X (size=0x%X, pc0=0x%08X, entries=%u)\n",
            iso_path.c_str(), t_addr, t_size, mod.pc0, mod.entry_count);
    return true;
}

static uint16_t parse_button_name(const std::string& name) {
    if (name == "start") return PSX_BTN_START;
    if (name == "select") return PSX_BTN_SELECT;
    if (name == "cross" || name == "x") return PSX_BTN_CROSS;
    if (name == "circle" || name == "o") return PSX_BTN_CIRCLE;
    if (name == "square") return PSX_BTN_SQUARE;
    if (name == "triangle") return PSX_BTN_TRIANGLE;
    if (name == "up") return PSX_BTN_UP;
    if (name == "down") return PSX_BTN_DOWN;
    if (name == "left") return PSX_BTN_LEFT;
    if (name == "right") return PSX_BTN_RIGHT;
    if (name == "l1") return PSX_BTN_L1;
    if (name == "r1") return PSX_BTN_R1;
    if (name == "l2") return PSX_BTN_L2;
    if (name == "r2") return PSX_BTN_R2;
    return 0;
}

int main(int argc, char** argv) {
    std::string disc_path = "Tenchu - Stealth Assassins (USA) (v1.1)/Tenchu - Stealth Assassins (USA) (v1.1).bin";
    bool disc_explicit = false;
#if defined(__XSDK__) || defined(_XBOX) || defined(TARGET_XBOX360)
    disc_path = "game:/tenchu.bin";
#endif
    bool headless = false;
    bool original_cd = false;
    bool linear_audio = false;
    bool trace_bios = false;
    bool trace_cd = false;
    bool trace_dispatch = false;
    uint32_t max_frames = 0;
    uint32_t dump_interval = 30;
    bool dump_hd = false;
    bool pgxp_stats = false;
    bool draw_dist = false;
    bool sw_render = false;
    float fog_intensity = 1.0f;
    bool fog_explicit = false;
    std::string dump_dir;
    std::string memcard1_path;
    std::string memcard2_path;
    bool no_memcard = false;
    std::vector<PsxScriptedPress> scripted_presses;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--disc" && i + 1 < argc) { disc_path = argv[++i]; disc_explicit = true; }
        else if (a == "--headless") headless = true;
        else if (a == "--frames" && i + 1 < argc) max_frames = (uint32_t)std::strtoul(argv[++i], nullptr, 10);
        else if (a == "--dump-frames" && i + 1 < argc) dump_dir = argv[++i];
        else if (a == "--dump-interval" && i + 1 < argc) dump_interval = (uint32_t)std::strtoul(argv[++i], nullptr, 10);
        else if (a == "--dump-hd") dump_hd = true;
        else if (a == "--pgxp-stats") pgxp_stats = true;
        else if (a == "--draw-dist") draw_dist = true;
        else if (a == "--sw-render") sw_render = true;
        else if (a == "--original-cd") original_cd = true; // load through the emulated drive
        else if (a == "--linear-audio") linear_audio = true; // previous, simpler resampling
        else if (a == "--fog" && i + 1 < argc) {
            fog_intensity = (float)std::strtod(argv[++i], nullptr);
            if (fog_intensity < 0.0f) fog_intensity = 0.0f;
            if (fog_intensity > 1.0f) fog_intensity = 1.0f;
            fog_explicit = true;
        }
        else if (a == "--memcard" && i + 1 < argc) memcard1_path = argv[++i];
        else if (a == "--memcard2" && i + 1 < argc) memcard2_path = argv[++i];
        else if (a == "--no-memcard") no_memcard = true;
        else if (a == "--trace-bios") trace_bios = true;
        else if (a == "--trace-cd") trace_cd = true;
        else if (a == "--trace-dispatch") trace_dispatch = true;
        else if (a == "--press" && i + 1 < argc) {
            std::string spec = argv[++i];
            auto p1 = spec.find(':');
            auto p2 = (p1 != std::string::npos) ? spec.find(':', p1 + 1) : std::string::npos;
            if (p1 != std::string::npos && p2 != std::string::npos) {
                uint32_t sf = (uint32_t)std::strtoul(spec.substr(0, p1).c_str(), nullptr, 10);
                uint32_t ef = (uint32_t)std::strtoul(spec.substr(p1 + 1, p2 - p1 - 1).c_str(), nullptr, 10);
                uint16_t btn = parse_button_name(spec.substr(p2 + 1));
                if (btn) scripted_presses.push_back({ sf, ef, btn });
            }
        }
    }

    static PsxContext ctx;
    static PsxGpu gpu;
    static PsxGte gte;
    static PsxPgxp pgxp;
    static PsxCdrom cdrom;
    static PsxMdec mdec;
    static PsxSpu spu;
    static PsxBios bios;
    static PsxTimers timers;
    static PsxPad pad;
    static PsxPal pal;
    static PsxMemCard memcard;

    gpu.reset();
    gte.reset();
#if defined(__XSDK__) || defined(TARGET_XBOX360)
    gpu.hw_capture_enabled = true;
    pgxp.set_enabled(true);
    ctx.ext_ram_enabled = true;
    gte.extended_draw_distance = true;
    gte.fog_intensity = fog_explicit ? fog_intensity : 1.0f;
    (void)draw_dist;
#else
    if (pgxp_stats || draw_dist) {
        gpu.hw_capture_enabled = !sw_render;
        pgxp.set_enabled(true);
    }
    if (draw_dist) {
        ctx.ext_ram_enabled = true;
        gte.extended_draw_distance = true;
        gte.fog_intensity = fog_explicit ? fog_intensity : 1.0f;
    } else if (fog_explicit) {
        gte.fog_intensity = fog_intensity;
    }
#endif
    gte.pgxp = &pgxp;
    gpu.pgxp = &pgxp;
    mdec.reset();
    spu.reset();
    bios.reset();

    pal.headless = headless;
    pal.dump_dir = dump_dir;
    pal.dump_interval = dump_interval;
    pal.dump_hd = dump_hd;
    pal.scripted_presses = scripted_presses;
    if (!pal_init(pal, "Tenchu: Stealth Assassins (Static Recomp)", 960, 720)) {
        pal_log("[ERROR] pal_init failed\n");
        return 1;
    }

    if (no_memcard) {
        memcard.enabled = false;
        pal_log("[MEMCARD] Disabled by --no-memcard\n");
    } else if (memcard1_path.empty() && memcard2_path.empty() && !pal_storage_select_and_mount(pal)) {
        memcard.enabled = false;
        pal_log("[MEMCARD] Storage selection cancelled — running without Memory Card\n");
    } else {
        std::string p1 = memcard1_path.empty() ? pal_resolve_storage_path("tenchu_memcard1.mcr") : memcard1_path;
        std::string p2 = memcard2_path;
        if (p2.empty() && memcard1_path.empty()) {
            p2 = pal_resolve_storage_path("tenchu_memcard2.mcr");
        }
        memcard.init(p1, p2, true);
    }

    bool disc_opened = false;
#if defined(__XSDK__) || defined(_XBOX) || defined(TARGET_XBOX360)
    if (!disc_explicit) {
        static const char* const kCandidates[] = {
            "game:/disc/disc.toc", // folder made by tools/extract_folder.py
            "game:/tenchu.bin",
            "game:/Tenchu - Stealth Assassins (USA) (v1.1).bin",
            "usb:/tenchu.bin",
            "hdd:/Games/TenchuRecomp/tenchu.bin",
        };
        for (const char* cand : kCandidates) {
            if (cdrom.open_disc(cand)) {
                disc_path = cand;
                disc_opened = true;
                break;
            }
            pal_log("[BOOT] Disc not found at %s\n", cand);
        }
    } else {
        disc_opened = cdrom.open_disc(disc_path);
    }
#else
    disc_opened = cdrom.open_disc(disc_path);
    if (!disc_opened && !disc_explicit) { // an extracted "disc" folder next to the game
        disc_path = "disc";
        disc_opened = cdrom.open_disc(disc_path);
    }
#endif
    if (!disc_opened) {
        pal_log("[ERROR] Failed to open disc image: %s\n", disc_path.c_str());
        pal_shutdown(pal);
        return 1;
    }
    pal_log("[BOOT] Opened disc: %s (%u sectors, %zu ISO files)\n",
            disc_path.c_str(), cdrom.total_sectors, cdrom.iso_files.size());

    ctx.gpu = &gpu;
    ctx.gte = &gte;
    ctx.pgxp = &pgxp;
    ctx.cdrom = &cdrom;
    ctx.native_loading = !original_cd;
    spu.high_quality = !linear_audio;
    ctx.mdec = &mdec;
    ctx.spu = &spu;
    ctx.bios = &bios;
    ctx.timers = &timers;
    ctx.pad = &pad;
    ctx.pal = &pal;
    ctx.memcard = &memcard;
    ctx.trace_bios = trace_bios;
    ctx.trace_cd = trace_cd;
    ctx.trace_dispatch = trace_dispatch;
    ctx.target_frames = max_frames;

    // Register compiled modules
    bios.register_module(&g_mod_slus);
    bios.register_module(&g_mod_run);
    bios.register_module(&g_mod_menu);
    bios.register_module(&g_mod_main);
    ctx.resident_module = &g_mod_run;

    // Enable hardware interrupts by default (COP0 SR = 0x401: IEc=1, IM2=1)
    ctx.cop0[12] = 0x00000401u;

    // Load SLUS_007.06 into RAM
    if (!load_exe_into_ram(ctx, "\\SLUS_007.06;1", g_mod_slus)) {
        pal_shutdown(pal);
        return 1;
    }

    // Set initial module & CPU state
    ctx.active_module = &g_mod_slus;
    ctx.r[28] = g_mod_slus.gp0;
    ctx.r[29] = g_mod_slus.sp_base ? (g_mod_slus.sp_base + g_mod_slus.sp_off) : 0x801FFFF0u;
    ctx.r[31] = 0xFFFF0000u;
    ctx.pc = g_mod_slus.pc0;

    // Top-level module-switch execution loop
    while (!ctx.stop_requested) {
        pal_log("[RUN] Entering module '%s' at pc=0x%08X sp=0x%08X gp=0x%08X (frame=%u)\n",
                ctx.active_module->name, ctx.pc, ctx.r[29], ctx.r[28], ctx.frame_count);
        ctx.dispatch(ctx.pc);

        if (ctx.module_switch_requested && ctx.pending_module) {
            ctx.module_switch_requested = false;
            if (std::strcmp(ctx.pending_module->name, "main") == 0 ||
                std::strcmp(ctx.pending_module->name, "run") == 0) {
                gpu.hd_ui_active_mask = 0;
            }
            ctx.active_module = ctx.pending_module;
            ctx.pc = ctx.pending_pc;
            ctx.r[28] = ctx.pending_gp;
            ctx.r[29] = ctx.pending_sp;
            ctx.r[4] = ctx.pending_a0;
            ctx.r[5] = ctx.pending_a1;
            ctx.r[31] = 0xFFFF0000u;
            ctx.pending_module = nullptr;
            continue;
        }
        break;
    }

    pal_log("[LOADER] bytes read directly=%llu drive commands=%u\n", (unsigned long long)ctx.native_bytes_loaded,
            cdrom.commands_seen);
    pal_log("[DONE] frames=%u cycles=%llu gp0_cmds=%llu draw_prims=%llu mdec_mbs=%llu cd_sectors=%llu final_mod=%s final_pc=0x%08X disp=(%d,%d) mode=0x%02X dis=%d dims=%ux%u\n",
            ctx.frame_count,
            (unsigned long long)ctx.cycles,
            (unsigned long long)gpu.gp0_cmds,
            (unsigned long long)gpu.draw_prims,
            (unsigned long long)mdec.macroblocks_decoded,
            (unsigned long long)cdrom.sectors_read,
            ctx.active_module ? ctx.active_module->name : "none",
            ctx.pc,
            gpu.disp_start_x, gpu.disp_start_y, gpu.disp_mode,
            gpu.display_disabled ? 1 : 0, gpu.display_w, gpu.display_h);
    if (pgxp_stats || pgxp.enabled) {
        pal_log("[PGXP] rtps_valid=%llu poly_pgxp=%llu poly_fallback=%llu\n",
                (unsigned long long)pgxp.stat_rtps_valid,
                (unsigned long long)pgxp.stat_poly_pgxp,
                (unsigned long long)pgxp.stat_poly_fallback);
    }
    if (gte.extended_draw_distance) {
        pal_log("[DRAWDIST] world_blocks_drawn=%llu fog=%.2f ext_ram=%d\n",
                (unsigned long long)gte.stat_world_blocks_drawn,
                gte.fog_intensity,
                ctx.ext_ram_enabled ? 1 : 0);
    }

    memcard.shutdown();
    pal_storage_unmount();
    cdrom.close_bin();
    pal_shutdown(pal);
    return 0;
}

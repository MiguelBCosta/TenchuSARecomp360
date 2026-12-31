#include "gpu/psx_texpack.h"
#include "gpu/psx_pbr.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "gte/psx_gte.h"
#include "gte/psx_pgxp.h"
#include "cdrom/psx_cdrom.h"
#include "cpu/psx_io.h"
#include "mdec/psx_mdec.h"
#include "spu/psx_spu.h"
#include "bios/psx_bios.h"
#include "memcard/psx_memcard.h"
#include "gpu/psx_gpu.h"
#include "gpu/psx_hd_ui.h"
#include "gpu/psx_upscaler.h"
#ifndef ENABLE_XBOX_BUTTON_TEXTURES
#define ENABLE_XBOX_BUTTON_TEXTURES 1
#endif
#if ENABLE_XBOX_BUTTON_TEXTURES
#include "gpu/xbox_tex_patch.h"
#endif

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); \
        g_failures++; \
    } else { \
        std::printf("PASS: %s\n", msg); \
    } \
} while (0)

int main() {
    static PsxContext ctx;
    static PsxGte gte;
    static PsxCdrom cdrom;
    ctx.gte = &gte;
    ctx.cdrom = &cdrom;

#if defined(PSX_SIMULATE_BIG_ENDIAN) && PSX_SIMULATE_BIG_ENDIAN
    std::printf("=== Running unit tests with SIMULATED BIG-ENDIAN mode ===\n");
#else
    std::printf("=== Running unit tests (native endian mode) ===\n");
#endif

    // 1. Endian-safe RAM read/write
    psx_write32(ctx, 0x80010000u, 0x11223344u);
    CHECK(ctx.ram[0x10000] == 0x44u && ctx.ram[0x10001] == 0x33u &&
          ctx.ram[0x10002] == 0x22u && ctx.ram[0x10003] == 0x11u,
          "LE byte layout in RAM");
    CHECK(psx_read32(ctx, 0x80010000u) == 0x11223344u, "psx_read32 roundtrip");
    CHECK(psx_read16(ctx, 0x80010000u) == 0x3344u, "psx_read16 low halfword");
    CHECK(psx_read16(ctx, 0x80010002u) == 0x1122u, "psx_read16 high halfword");
    CHECK(psx_read8(ctx, 0x80010003u) == 0x11u, "psx_read8 MSB");

    psx_write16(ctx, 0xA0010004u, 0xBEEFu);
    CHECK(psx_read16(ctx, 0x00010004u) == 0xBEEFu, "KSEG1 write -> KUSEG read mirror");

    // 2. Unaligned LWL / LWR / SWL / SWR
    psx_write32(ctx, 0x80010010u, 0x44332211u);
    psx_write32(ctx, 0x80010014u, 0x88776655u);
    uint32_t reg = 0;
    reg = psx_lwl(ctx, 0x80010015u, reg);
    reg = psx_lwr(ctx, 0x80010012u, reg);
    CHECK(reg == 0x66554433u, "LWL/LWR unaligned load across word boundary");

    psx_write32(ctx, 0x80010020u, 0u);
    psx_write32(ctx, 0x80010024u, 0u);
    psx_swl(ctx, 0x80010025u, 0xAABBCCDDu);
    psx_swr(ctx, 0x80010022u, 0xAABBCCDDu);
    uint32_t back = 0;
    back = psx_lwl(ctx, 0x80010025u, back);
    back = psx_lwr(ctx, 0x80010022u, back);
    CHECK(back == 0xAABBCCDDu, "SWL/SWR unaligned store roundtrip");

    // 3. COP0 SR Isolate Cache (IsC) check
    psx_write32(ctx, 0x80010030u, 0xCAFEBABEu);
    ctx.cop0[12] |= 0x00010000u; // Isolate cache
    psx_write32(ctx, 0x80010030u, 0x00000000u);
    ctx.cop0[12] &= ~0x00010000u;
    CHECK(psx_read32(ctx, 0x80010030u) == 0xCAFEBABEu, "COP0 SR.IsC suppresses RAM writes");

    // 4. MIPS R3000A exact divide-by-zero and overflow
    mips_div(ctx, 42, 0);
    CHECK(ctx.lo == 0xFFFFFFFFu && ctx.hi == 42u, "div positive by zero");
    mips_div(ctx, -42, 0);
    CHECK(ctx.lo == 1u && ctx.hi == (uint32_t)-42, "div negative by zero");
    mips_div(ctx, (int32_t)0x80000000u, -1);
    CHECK(ctx.lo == 0x80000000u && ctx.hi == 0u, "div INT32_MIN / -1");
    mips_divu(ctx, 123u, 0u);
    CHECK(ctx.lo == 0xFFFFFFFFu && ctx.hi == 123u, "divu by zero");

    // 5. GTE NCLIP & AVSZ3
    gte.reset();
    gte.write_data(12, 0u | (0u << 16));      // SXY0 = (0, 0)
    gte.write_data(13, 100u | (0u << 16));    // SXY1 = (100, 0)
    gte.write_data(14, 0u | (50u << 16));     // SXY2 = (0, 50)
    gte.exec(0x4A000006u);                    // NCLIP
    CHECK((int32_t)gte.read_data(24) == 5000, "GTE NCLIP cross product == 5000");

    gte.write_data(17, 1000u);
    gte.write_data(18, 2000u);
    gte.write_data(19, 3000u);
    gte.write_ctrl(29, 0x0555u); // ~1/3 in 4.12 fixed point
    gte.exec(0x4B58002Du);       // AVSZ3
    CHECK(gte.read_data(7) == 1999u || gte.read_data(7) == 2000u, "GTE AVSZ3 average Z");

    // 6. ISO9660 Tenchu disc read test (SYSTEM.CNF)
    const char* disc = "Tenchu - Stealth Assassins (USA) (v1.1)/Tenchu - Stealth Assassins (USA) (v1.1).bin";
    if (cdrom.open_bin(disc)) {
        uint32_t lba = 0, sz = 0;
        bool found = cdrom.find_iso_file("\\SYSTEM.CNF;1", lba, sz);
        CHECK(found && lba == 143 && sz == 60, "ISO9660 found SYSTEM.CNF at LBA 143");
        uint8_t buf[64] = {};
        cdrom.read_file_bytes(lba, 0, buf, sz);
        CHECK(std::strstr((const char*)buf, "SLUS_007.06") != nullptr, "SYSTEM.CNF contains SLUS_007.06");
        cdrom.close_bin();
    } else {
        std::printf("SKIP: disc image not found at cwd relative path\n");
    }

    // 7. SPU 15-bit signed volume, sweep protection, ADPCM + ADSR + ENDX, and XA ring wrap-around
    {
        static PsxSpu spu;
        spu.reset();

        // 15-bit signed volume decoding (bit 15 == 0)
        spu.write_reg16(0x1F801C00u, 0x3FFFu); // +0x7FFE
        spu.write_reg16(0x1F801C02u, 0x7FFFu); // -2
        CHECK(spu.voices[0].vol_l == 0x7FFE && spu.voices[0].vol_r == -2,
              "SPU voice fixed volume signed 15-bit decode");
        spu.write_reg16(0x1F801C00u, 0x4000u); // -0x8000
        CHECK(spu.voices[0].vol_l == (int16_t)-32768,
              "SPU voice volume 0x4000 decodes to -32768");
        spu.write_reg16(0x1F801C00u, 0x8000u); // sweep bit set -> must not overwrite volume
        CHECK(spu.voices[0].vol_l == (int16_t)-32768,
              "SPU voice sweep write does not corrupt volume");

        // ADPCM one-shot block: verify final 28 samples play before ENDX stops voice, and ADSR Attack/Release
        spu.reset();
        spu.write_reg16(0x1F801C00u, 0x3FFFu); // max positive L
        spu.write_reg16(0x1F801C02u, 0x3FFFu); // max positive R
        spu.write_reg16(0x1F801C04u, 0x1000u); // pitch = 1.0x
        spu.write_reg16(0x1F801C06u, 0x0200u); // start_addr = 0x1000
        spu.write_reg16(0x1F801C08u, 0x00FFu); // fastest Attack, Decay 0, Sustain level max
        spu.write_reg16(0x1F801C0Au, 0x1F04u); // infinite Sustain, gentle Release shift=4
        // Write 16-byte ADPCM block at 0x1000: shift=0, filter=0, flags=0x01 (end, no loop), nibbles=+1
        spu.ram[0x1000] = 0x00u;
        spu.ram[0x1001] = 0x01u;
        for (int i = 2; i < 16; ++i) spu.ram[0x1000 + i] = 0x11u;

        spu.write_reg16(0x1F801D88u, 0x0001u); // KON voice 0
        spu.mix_samples(ctx, 20);
        CHECK(spu.voices[0].key_on && (spu.endx & 1u) == 0u,
              "SPU one-shot block stays active during final 28 samples");
        bool nonzero = false;
        for (size_t i = 0; i < spu.mix_buf.size(); ++i) {
            if (spu.mix_buf[i] != 0) { nonzero = true; break; }
        }
        CHECK(nonzero, "SPU ADPCM + ADSR attack emits non-zero PCM");

        // Trigger KOFF -> smooth release before silence
        spu.write_reg16(0x1F801D8Cu, 0x0001u);
        int32_t env_before = spu.voices[0].env_level;
        spu.mix_samples(ctx, 4);
        CHECK(spu.voices[0].adsr_phase == AdsrPhase::Release && spu.voices[0].env_level < env_before,
              "SPU KOFF enters smooth ADSR Release phase");

        // Finish block -> ENDX bit 0 set and voice stops
        spu.mix_samples(ctx, 16);
        CHECK((spu.endx & 1u) == 1u && !spu.voices[0].key_on,
              "SPU sets ENDX and stops one-shot voice after 28 samples");

        // XA ring buffer continuous wrap-around (push > XA_RING_FRAMES while draining)
        spu.reset();
        uint8_t subhdr[4] = { 0, 0, 0x44, 0x01 }; // stereo, 37800 Hz, 4-bit
        uint8_t payload[2324] = {};
        for (int g = 0; g < 18; ++g) {
            uint8_t* sg = payload + g * 128;
            for (int u = 0; u < 8; ++u) sg[4 + u] = 0x00;
            for (int b = 16; b < 128; ++b) sg[b] = 0x11;
        }
        bool ring_ok = true;
        for (int s = 0; s < 10; ++s) {
            spu.push_xa_sector(subhdr, payload);
            uint32_t before = spu.xa_wr - spu.xa_rd;
            if (before < 2000u) { ring_ok = false; break; }
            spu.mix_samples(ctx, 1024);
            uint32_t after = spu.xa_wr - spu.xa_rd;
            if (after != before - 1024u) { ring_ok = false; break; }
        }
        CHECK(ring_ok && spu.xa_wr > PsxSpu::XA_RING_FRAMES,
              "SPU XA ring buffer wraps cleanly without wiping buffered audio");
    }

    // 7b. PS1 Memory Card (.mcr) image format, checksum, sector I/O and persistence
    {
        PsxMemCard mc;
        mc.reset();
        mc.slots[0].format_blank();
        CHECK(mc.slots[0].has_valid_header(), "MemCard blank format creates valid 'MC' header");
        CHECK(mc.slots[0].data[127] == 0x0E, "MemCard header XOR checksum == 0x0E");
        CHECK(mc.slots[0].dir_frame(1)[0] == 0xA0 &&
              mc.slots[0].dir_frame(1)[127] == psx_memcard_checksum(mc.slots[0].dir_frame(1)),
              "MemCard free directory frame state 0xA0 with valid XOR checksum");

        // Persistence roundtrip to temp .mcr file
        const char* tmp_path = "test_memcard_tmp.mcr";
        mc.slots[0].path = tmp_path;
        mc.slots[0].present = true;
        uint8_t sec[128] = {};
        for (int i = 0; i < 128; ++i) sec[i] = (uint8_t)(i * 3 + 7);
        CHECK(mc.slots[0].write_sector(64, sec), "MemCard write sector 64");
        CHECK(mc.slots[0].save(), "MemCard save to disk");

        PsxMemCardSlot loaded;
        CHECK(loaded.load(tmp_path), "MemCard reload from disk");
        uint8_t out[128] = {};
        CHECK(loaded.read_sector(64, out) && std::memcmp(out, sec, 128) == 0,
              "MemCard persisted sector 64 matches written bytes");
        std::remove(tmp_path);

        // End-to-end BIOS bu00: syscalls (open/write/read sync+async, firstfile a1, erase B0:45, format B0:41)
        const char* bios_tmp = "test_memcard_bios_tmp.mcr";
        std::remove(bios_tmp);
        PsxMemCard bmc;
        bmc.init(bios_tmp, "", true);
        PsxBios bios;
        bios.reset();
        ctx.memcard = &bmc;
        ctx.bios = &bios;

        // Helper to write a C string into guest RAM
        auto put_str = [&](uint32_t addr, const char* s) {
            size_t len = std::strlen(s);
            for (size_t i = 0; i <= len; ++i) psx_write8(ctx, addr + (uint32_t)i, (uint8_t)s[i]);
        };

        // A0:70 _bu_init populates low-RAM "bu" device table at 0x0150/0x0154
        ctx.r[9] = 0x70u;
        bios.dispatch_bios_call(ctx, 0xA0u);
        uint32_t dev_tbl = psx_read32(ctx, 0x0150u);
        uint32_t dev_sz  = psx_read32(ctx, 0x0154u);
        uint32_t name_p  = dev_tbl ? psx_read32(ctx, dev_tbl) : 0u;
        CHECK(dev_tbl != 0u && dev_sz == 80u &&
              psx_read8(ctx, name_p) == 'b' && psx_read8(ctx, name_p + 1u) == 'u',
              "BIOS A0:70 populates low-RAM 'bu' device table");

        // Open & enable SwCARD (0xF4000001) spec 0x0004 poll event
        uint32_t ev_sw = bios.open_event(0xF4000001u, 0x0004u, 0x2000u, 0u);
        ctx.r[4] = ev_sw; ctx.r[9] = 0x0Cu; bios.dispatch_bios_call(ctx, 0xB0u); // EnableEvent

        // B0:32 open("bu00:BASLUS-00706TENCHU", 0x00010200) creates 1-block (8192B) file
        put_str(0x80020000u, "bu00:BASLUS-00706TENCHU");
        ctx.r[4] = 0x80020000u; ctx.r[5] = 0x00010200u; ctx.r[9] = 0x32u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        uint32_t fd = ctx.r[2];
        CHECK(fd >= 2u && fd < (uint32_t)PsxBios::MAX_FILES, "BIOS B0:32 creates 1-block bu00: file");

        // Sync write 128 bytes
        for (uint32_t i = 0; i < 128u; ++i) psx_write8(ctx, 0x80021000u + i, (uint8_t)(0xA5u ^ i));
        ctx.r[4] = fd; ctx.r[5] = 0x80021000u; ctx.r[6] = 128u; ctx.r[9] = 0x35u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        CHECK(ctx.r[2] == 128u, "BIOS B0:35 sync write returns byte count");

        // Sync close
        ctx.r[4] = fd; ctx.r[9] = 0x36u; bios.dispatch_bios_call(ctx, 0xB0u);

        // B0:42 firstfile("bu00:*", direntry_a1) uses a1 (r[5])
        put_str(0x80020100u, "bu00:*");
        ctx.r[4] = 0x80020100u; ctx.r[5] = 0x80022000u; ctx.r[6] = 0xDEADBEEFu; ctx.r[9] = 0x42u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        uint32_t de_size = psx_read32(ctx, 0x80022000u + 24u);
        CHECK(ctx.r[2] == 0x80022000u && de_size == 8192u &&
              psx_read8(ctx, 0x80022000u) == 'B',
              "BIOS B0:42 firstfile writes DIRENTRY to a1 with size 8192");

        // Async open (0x8001) + async read returns 0 and delivers SwCARD 0x0004
        ctx.r[4] = ev_sw; ctx.r[9] = 0x0Bu; bios.dispatch_bios_call(ctx, 0xB0u); // clear any prior
        ctx.r[4] = 0x80020000u; ctx.r[5] = 0x8001u; ctx.r[9] = 0x32u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        uint32_t afd = ctx.r[2];
        ctx.r[4] = afd; ctx.r[5] = 0x80023000u; ctx.r[6] = 128u; ctx.r[9] = 0x34u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        uint32_t r_async_ret = ctx.r[2];
        ctx.r[4] = ev_sw; ctx.r[9] = 0x0Bu; bios.dispatch_bios_call(ctx, 0xB0u); // TestEvent
        bool read_match = true;
        for (uint32_t i = 0; i < 128u; ++i) {
            if (psx_read8(ctx, 0x80023000u + i) != (uint8_t)(0xA5u ^ i)) read_match = false;
        }
        CHECK(r_async_ret == 0u && ctx.r[2] == 1u && read_match,
              "BIOS B0:34 async read returns 0, delivers SwCARD EvSpIOE, and reads back bytes");
        ctx.r[4] = afd; ctx.r[9] = 0x36u; bios.dispatch_bios_call(ctx, 0xB0u);

        // Create a second file, erase only the first via B0:45, verify second survives
        put_str(0x80020200u, "bu00:SECONDFILE");
        ctx.r[4] = 0x80020200u; ctx.r[5] = 0x00010200u; ctx.r[9] = 0x32u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        ctx.r[4] = ctx.r[2]; ctx.r[9] = 0x36u; bios.dispatch_bios_call(ctx, 0xB0u);

        ctx.r[4] = 0x80020000u; ctx.r[9] = 0x45u; bios.dispatch_bios_call(ctx, 0xB0u);
        CHECK(ctx.r[2] == 1u, "BIOS B0:45 erase returns 1");
        ctx.r[4] = 0x80020100u; ctx.r[5] = 0x80022100u; ctx.r[9] = 0x42u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        CHECK(ctx.r[2] == 0x80022100u && psx_read8(ctx, 0x80022100u) == 'S',
              "BIOS B0:45 erase leaves other files intact");

        // B0:41 format wipes card and delivers SwCARD 0x0004
        put_str(0x80020300u, "bu00:");
        ctx.r[4] = 0x80020300u; ctx.r[9] = 0x41u; bios.dispatch_bios_call(ctx, 0xB0u);
        uint32_t fmt_ret = ctx.r[2];
        ctx.r[4] = ev_sw; ctx.r[9] = 0x0Bu; bios.dispatch_bios_call(ctx, 0xB0u);
        uint32_t fmt_ev = ctx.r[2];
        ctx.r[4] = 0x80020100u; ctx.r[5] = 0x80022200u; ctx.r[9] = 0x42u;
        bios.dispatch_bios_call(ctx, 0xB0u);
        CHECK(fmt_ret == 1u && fmt_ev == 1u && ctx.r[2] == 0u,
              "BIOS B0:41 format clears card, returns 1, and delivers SwCARD EvSpIOE");

        ctx.memcard = nullptr;
        ctx.bios = nullptr;
        std::remove(bios_tmp);
    }

#if ENABLE_XBOX_BUTTON_TEXTURES
    // 8. Xbox 360 button texture VRAM rewriter (4bpp TIM indexed VRAM + CLUT)
    {
        static PsxGpu ygpu;
        ygpu.reset();
        // Populate realistic MBUTTON CLUT at (976, 511): idx 0 = white text, idx 15 = transparent black, idx 1..5 gray
        for (uint32_t i = 0; i < 16; ++i) {
            ygpu.vram[511u * PsxGpu::VRAM_W + 976u + i] = (uint16_t)(0x7C00u + i);
        }
        ygpu.vram[511u * PsxGpu::VRAM_W + 976u + 0u] = 0x7FFFu;  // white text
        ygpu.vram[511u * PsxGpu::VRAM_W + 976u + 15u] = 0x0000u; // transparent
        // Fill 96x32 4bpp image at halfword (968, 256) with transparent nibble 15,
        // old icon nibble 1 inside (4..19, 0..15), and white text nibble 0 at x=20..35
        for (uint32_t y = 0; y < 32; ++y) {
            for (uint32_t hx = 0; hx < 24; ++hx) {
                ygpu.vram[(256u + y) * PsxGpu::VRAM_W + (968u + hx)] = 0xFFFFu;
            }
        }
        for (uint32_t y = 0; y < 16; ++y) {
            ygpu.vram[(256u + y) * PsxGpu::VRAM_W + (968u + 1u)] = 0x1111u; // pixels 4..7 old icon
        }
        ygpu.vram[(256u + 5u) * PsxGpu::VRAM_W + (968u + 5u)] = 0x0000u; // pixels 20..23 white text
        xbox_tex_patch::on_vram_upload(ygpu, 968u, 256u, 24u, 32u);
        xbox_tex_patch::on_vram_upload(ygpu, 976u, 511u, 16u, 1u);
        CHECK(ygpu.btn_stamped_mask != 0u, "Xbox button patch rule matched MBUTTON TIM upload");
        // Badge 'A' pixel at (bx=4, by=2) + (tx=5, ty=2) = (px=9, py=4) -> halfword 2, nibble 1 = glyph
        uint16_t hw_glyph = ygpu.vram[(256u + 4u) * PsxGpu::VRAM_W + (968u + 2u)];
        uint8_t nib9 = (uint8_t)((hw_glyph >> 4) & 0xFu);
        uint16_t rgb_glyph = ygpu.vram[511u * PsxGpu::VRAM_W + 976u + nib9];
        CHECK(nib9 != 15u && nib9 != 1u && rgb_glyph == xbox_buttons::kPal_A_glyph,
              "Xbox 360 A glyph index & CLUT stamped at MBUTTON Yes/Okay position");
        // Old icon pixel at (px=4, py=0) erased to transparent nibble 15; text sentinel at (px=20, py=5) untouched
        uint8_t nib4 = (uint8_t)(ygpu.vram[(256u + 0u) * PsxGpu::VRAM_W + 968u] & 0xFu);
        uint16_t hw_sent = ygpu.vram[(256u + 5u) * PsxGpu::VRAM_W + (968u + 5u)];
        CHECK(nib4 == 15u && hw_sent == 0x0000u,
              "Old PlayStation icon pixel erased to transparent without touching label text");

        // Regression test: MENU_N 104x20 (Select/Exit) — transparent index is 15, index 0 is dark 0x0421!
        ygpu.reset();
        const uint16_t kMenuNClut[16] = {
            // synthetic palette: dark at 0, white at 11, transparent at 15
            0x0421u, 0x0400u, 0x6000u, 0x2108u, 0x2529u, 0x0842u, 0x1084u, 0x3186u,
            0x18C6u, 0x3DEFu, 0x0300u, 0x7FFFu, 0x739Cu, 0x6318u, 0x4E73u, 0x0000u
        };
        for (uint32_t i = 0; i < 16u; ++i) {
            ygpu.vram[245u * PsxGpu::VRAM_W + 352u + i] = kMenuNClut[i];
        }
        // Fill MENU_N 104x20 at (448, 483) (26x20 hw) with transparent nibble 15, text nibble 11 (white)
        for (uint32_t y = 0; y < 20u; ++y) {
            for (uint32_t hx = 0; hx < 26u; ++hx) {
                ygpu.vram[(483u + y) * PsxGpu::VRAM_W + (448u + hx)] = 0xFFFFu;
            }
        }
        // Put old blue X icon pixels (idx 2) inside A box and green Tri pixels (idx 10) inside Y box
        ygpu.vram[(483u + 8u) * PsxGpu::VRAM_W + (448u + 1u)] = 0x2222u;
        ygpu.vram[(483u + 8u) * PsxGpu::VRAM_W + (448u + 15u)] = 0xAAAAu;
        // Put text pixels (idx 0, 11) outside erase boxes
        ygpu.vram[(483u + 8u) * PsxGpu::VRAM_W + (448u + 6u)] = 0xB0B0u;
        // Ensure MENU_E slot (512, 37) stays untouched (zeros)
        for (uint32_t y = 0; y < 20u; ++y) {
            for (uint32_t hx = 0; hx < 26u; ++hx) {
                ygpu.vram[(37u + y) * PsxGpu::VRAM_W + (512u + hx)] = 0x0000u;
            }
        }
        xbox_tex_patch::on_vram_upload(ygpu, 448u, 483u, 26u, 20u);
        xbox_tex_patch::on_vram_upload(ygpu, 352u, 245u, 16u, 1u);
        CHECK((ygpu.btn_stamped_mask & (1u << 11u)) != 0u &&
              (ygpu.btn_stamped_mask & (1u << 10u)) == 0u,
              "MENU_N rule 11 stamped and MENU_E rule 10 did not stamp");
        CHECK(ygpu.vram[245u * PsxGpu::VRAM_W + 352u + 15u] == 0x0000u &&
              ygpu.vram[245u * PsxGpu::VRAM_W + 352u + 0u] == 0x0421u &&
              ygpu.vram[245u * PsxGpu::VRAM_W + 352u + 11u] == 0x7FFFu,
              "MENU_N CLUT preserves transparent 15, dark 0, and white 11");
        uint8_t corner_nib = (uint8_t)((ygpu.vram[(483u + 4u) * PsxGpu::VRAM_W + 448u] >> 4) & 0xFu);
        CHECK(corner_nib == 15u, "MENU_N erased box corner uses transparent index 15");
        // Verify A body at (bx=2, by=6) + (tx=4, ty=2) = (px=6, py=8) and Y body at (bx=59, by=7) + (tx=5, ty=2) = (px=64, py=9)
        uint16_t hw_a = ygpu.vram[(483u + 8u) * PsxGpu::VRAM_W + (448u + (6u >> 2))];
        uint8_t nib_a = (uint8_t)((hw_a >> ((6u & 3u) * 4u)) & 0xFu);
        uint16_t hw_y = ygpu.vram[(483u + 9u) * PsxGpu::VRAM_W + (448u + (64u >> 2))];
        uint8_t nib_y = (uint8_t)((hw_y >> ((64u & 3u) * 4u)) & 0xFu);
        CHECK(ygpu.vram[245u * PsxGpu::VRAM_W + 352u + nib_a] == xbox_buttons::kPal_A_body &&
              ygpu.vram[245u * PsxGpu::VRAM_W + 352u + nib_y] == xbox_buttons::kPal_Y_body,
              "MENU_N stamps crisp green Xbox A body and yellow Xbox Y body");

        // Regression test: MENU_N Controller (rule 24) vs MENU_F Controller (rule 26)
        // when MENU_N's AYAME CLUT sits at (320, 251).
        ygpu.reset();
        // Fill (320, 263, 146x200 hw = 292x200 8bpp) with wood color idx 1,
        // and reserve idx 200..255 unused so badge colors get exact RGB555 slots.
        for (uint32_t i = 0; i < 256u; ++i) {
            ygpu.vram[258u * PsxGpu::VRAM_W + 320u + i] = (i == 1u) ? 0x254Bu : 0x0000u;
            ygpu.vram[251u * PsxGpu::VRAM_W + 320u + i] = 0x1084u; // neutral gray AYAME CLUT -> chroma 0
        }
        for (uint32_t y = 0; y < 200u; ++y) {
            for (uint32_t hx = 0; hx < 146u; ++hx) {
                ygpu.vram[(263u + y) * PsxGpu::VRAM_W + (320u + hx)] = 0x0101u;
            }
        }
        // Upload unrelated AYAME CLUT at (320, 251), then MENU_N Controller image + CLUT
        xbox_tex_patch::on_vram_upload(ygpu, 320u, 251u, 256u, 1u);
        xbox_tex_patch::on_vram_upload(ygpu, 320u, 263u, 146u, 200u);
        CHECK((ygpu.btn_stamped_mask & (1ULL << 26u)) == 0ULL,
              "MENU_F Controller does not falsely trigger on MENU_N image + AYAME CLUT");
        xbox_tex_patch::on_vram_upload(ygpu, 320u, 258u, 256u, 1u);
        CHECK((ygpu.btn_stamped_mask & (1ULL << 24u)) != 0ULL,
              "MENU_N Controller rule 24 stamped cleanly");
        // Verify A body at (bx=100, by=183) + (tx=4, ty=2) = (104, 185)
        // and Y body at (bx=152, by=183) + (tx=5, ty=2) = (157, 185)
        uint16_t hw_ca = ygpu.vram[(263u + 185u) * PsxGpu::VRAM_W + (320u + (104u >> 1))];
        uint8_t idx_ca = (104u & 1u) ? (uint8_t)(hw_ca >> 8) : (uint8_t)(hw_ca & 0xFFu);
        uint16_t hw_cy = ygpu.vram[(263u + 185u) * PsxGpu::VRAM_W + (320u + (157u >> 1))];
        uint8_t idx_cy = (157u & 1u) ? (uint8_t)(hw_cy >> 8) : (uint8_t)(hw_cy & 0xFFu);
        CHECK(ygpu.vram[258u * PsxGpu::VRAM_W + 320u + idx_ca] == xbox_buttons::kPal_A_body &&
              ygpu.vram[258u * PsxGpu::VRAM_W + 320u + idx_cy] == xbox_buttons::kPal_Y_body,
              "MENU_N Controller stamps crisp Xbox A and Y badges at exact coords");
    }
#endif

    // 9. Edge-adaptive Scale3x + sharp-bilinear upscaler
    {
        static uint32_t src320[320 * 240];
        static uint32_t dst960[960 * 720];
        static uint32_t dst1280[1280 * 720];
        static uint32_t sx_lut[1280];
        uint32_t lw = 0, ld = 0;

        std::fill(src320, src320 + 320 * 240, 0xFF000000u);
        // Diagonal white edge around (10, 10)
        src320[9 * 320 + 10] = 0xFFFFFFFFu;
        src320[10 * 320 + 9] = 0xFFFFFFFFu;
        // Flat red block at (200, 100)
        for (int y = 98; y <= 102; ++y) {
            for (int x = 198; x <= 202; ++x) {
                src320[y * 320 + x] = 0xFFCC2211u;
            }
        }

        psx_upscaler::upscale_psx_to_fb<false>(src320, 320u, 240u, dst960, 960u, 720u, sx_lut, lw, ld);
        uint32_t corner_e0 = dst960[(10u * 3u) * 960u + (10u * 3u)];
        uint32_t flat_mid  = dst960[(100u * 3u + 1u) * 960u + (200u * 3u + 1u)];
        CHECK(corner_e0 == 0xFFFFFFFFu && flat_mid == 0xFFCC2211u,
              "Scale3x smooths diagonal corner while preserving flat colors");

        // Byte-swapped 1280x720 output leaves pillarboxes intact and swaps active pixels
        std::fill(dst1280, dst1280 + 1280 * 720, 0x11223344u);
        psx_upscaler::upscale_psx_to_fb<true>(src320, 320u, 240u, dst1280, 1280u, 720u, sx_lut, lw, ld);
        uint32_t pillar = dst1280[100u * 1280u + 10u];
        uint32_t swapped_flat = dst1280[(100u * 3u + 1u) * 1280u + (160u + 200u * 3u + 1u)];
        uint32_t expected_swap = psx_upscaler::pack_out<true>(0xFFCC2211u);
        CHECK(pillar == 0x11223344u && swapped_flat == expected_swap,
              "Scale3x <BswapOut=true> byte-swaps active viewport and preserves pillarboxes");

        // Sharp-bilinear fallback for 256x240 -> 960x720
        static uint32_t src256[256 * 240];
        for (uint32_t y = 0; y < 240u; ++y) {
            for (uint32_t x = 0; x < 256u; ++x) {
                src256[y * 256u + x] = (x & 1u) ? 0xFFFFFFFFu : 0xFF000000u;
            }
        }
        std::fill(dst960, dst960 + 960 * 720, 0u);
        psx_upscaler::upscale_psx_to_fb<false>(src256, 256u, 240u, dst960, 960u, 720u, sx_lut, lw, ld);
        bool all_opaque = true;
        for (uint32_t i = 0; i < 960u * 720u; ++i) {
            if ((dst960[i] & 0xFF000000u) != 0xFF000000u) { all_opaque = false; break; }
        }
        CHECK(all_opaque, "Sharp-bilinear fallback fills 256x240 -> 960x720 cleanly");
    }

    // 10. Hardware GPU command capture & VRAM dirty tracking
    {
        static PsxGpu hgpu;
        hgpu.reset();
        hgpu.hw_capture_enabled = true;
        hgpu.write_gp1(0x08000001u); // 320x240
        hgpu.write_gp0(0xE3000000u); // draw area (0,0)
        hgpu.write_gp0(0xE4000000u | 319u | (239u << 10));
        hgpu.write_gp0(0xE5000000u); // draw offset (0,0)

        // Full-screen fill rect clears slot 0 and records 2 untextured triangles
        hgpu.write_gp0(0x02112233u);
        hgpu.write_gp0(0x00000000u);
        hgpu.write_gp0(320u | (240u << 16));
        CHECK(hgpu.hw_slots[0].prims.size() == 2u &&
              (hgpu.hw_slots[0].prims[0].flags & PSX_HW_FILL) != 0u,
              "HW capture records GP0(0x02) fill rect into slot 0");

        // Textured sprite with u0=200, w=100 -> u1=300 preserved in int16_t
        hgpu.write_gp0(0xE1000085u); // tpage tx=5, ty=0, 8bpp
        hgpu.write_gp0(0x64808080u); // textured rect variable size
        hgpu.write_gp0(10u | (20u << 16));
        hgpu.write_gp0(200u | (10u << 8) | (0x3D40u << 16));
        hgpu.write_gp0(100u | (30u << 16));
        CHECK(hgpu.hw_slots[0].prims.size() == 4u &&
              hgpu.hw_slots[0].prims[2].v[1].u == 300,
              "HW capture preserves extended int16_t UVs on textured rect");

        // Slot 1 (y >= 240) records independently from slot 0
        hgpu.write_gp0(0xE3000000u | (240u << 10));
        hgpu.write_gp0(0xE4000000u | 319u | (479u << 10));
        hgpu.write_gp0(0x60FF0000u); // flat untextured rect
        hgpu.write_gp0(0u | (240u << 16));
        hgpu.write_gp0(64u | (32u << 16));
        CHECK(hgpu.hw_slots[1].prims.size() == 2u && hgpu.hw_slots[0].prims.size() == 4u,
              "HW capture separates double-buffer slots (y=0 vs y=240)");

        // Dirty tracking bumps page_gen and clut_row_gen on mark_vram_dirty
        uint32_t pg_before = hgpu.page_gen[5];
        uint32_t cg_before = hgpu.clut_row_gen[245];
        hgpu.mark_vram_dirty(320u, 245u, 16u, 1u);
        hgpu.mark_vram_dirty(320u, 0u, 64u, 64u);
        CHECK(hgpu.page_gen[5] > pg_before && hgpu.clut_row_gen[245] > cg_before,
              "HW dirty tracking bumps page_gen and clut_row_gen");
    }

    // 11. Phase 2 Native 720p HD UI sheets & glossy Xbox 360 badges
    {
        static PsxGpu ugpu;
        ugpu.reset();
        // Exact upload activates FONT322
        psx_hd_ui::on_vram_upload(ugpu, 640u, 256u, 48u, 160u);
        CHECK((ugpu.hd_ui_active_mask & (1ULL << psx_hd_ui::SHEET_FONT322)) != 0ULL,
              "HD UI activates FONT322 on exact upload (640,256,48,160)");

        // Overlapping ITEMHELP upload invalidates FONT322
        psx_hd_ui::on_vram_upload(ugpu, 640u, 256u, 61u, 32u);
        CHECK((ugpu.hd_ui_active_mask & (1ULL << psx_hd_ui::SHEET_FONT322)) == 0ULL,
              "HD UI invalidates FONT322 on overlapping ITEMHELP upload");

        // Re-activate FONT322 and also activate GOVER_PROMPT on same tpage 0x01A
        psx_hd_ui::on_vram_upload(ugpu, 640u, 256u, 48u, 160u);
        psx_hd_ui::on_vram_upload(ugpu, 640u, 400u, 40u, 20u);
        PsxHwPrim p_gov = {};
        p_gov.flags = PSX_HW_TEXTURED;
        p_gov.tpage = 0x01Au;
        p_gov.clut = (uint16_t)((640u >> 4) | (504u << 6));
        p_gov.v[0] = { 0, 0, 128, 128, 128, 0, 0, 144 };
        p_gov.v[1] = { 160, 0, 128, 128, 128, 0, 160, 144 };
        p_gov.v[2] = { 0, 20, 128, 128, 128, 0, 0, 164 };
        CHECK(psx_hd_ui::match_prim(ugpu.hd_ui_active_mask, p_gov) == (int32_t)psx_hd_ui::SHEET_GOVER_PROMPT,
              "HD UI disambiguates GOVER_PROMPT over FONT322 via CLUT y=504");

        // 3D PGXP-flagged primitives must never be hijacked by 2D menu HD UI sheets
        p_gov.flags |= PSX_HW_PGXP;
        CHECK(psx_hd_ui::match_prim(ugpu.hd_ui_active_mask, p_gov) == -1,
              "HD UI never hijacks 3D PGXP world geometry");

        // MENU_SELEXIT partial [Y] Exit slice (u=56..104, v=227..247) matches SHEET_MENU_SELEXIT
        psx_hd_ui::on_vram_upload(ugpu, 448u, 483u, 26u, 20u);
        PsxHwPrim p_exit = {};
        p_exit.flags = PSX_HW_TEXTURED;
        p_exit.tpage = 0x017u;
        p_exit.clut = (uint16_t)((352u >> 4) | (245u << 6));
        p_exit.v[0] = { 100, 200, 128, 128, 128, 0, 56, 227 };
        p_exit.v[1] = { 148, 200, 128, 128, 128, 0, 104, 227 };
        p_exit.v[2] = { 100, 220, 128, 128, 128, 0, 56, 247 };
        CHECK(psx_hd_ui::match_prim(ugpu.hd_ui_active_mask, p_exit) == (int32_t)psx_hd_ui::SHEET_MENU_SELEXIT,
              "HD UI matches partial [Y] Exit slice of MENU_SELEXIT");

        // VRAM-to-VRAM copy overlapping a sheet slot must invalidate that sheet bit
        psx_hd_ui::on_vram_copy(ugpu, 448u, 483u, 26u, 20u);
        CHECK(psx_hd_ui::match_prim(ugpu.hd_ui_active_mask, p_exit) == -1,
              "HD UI on_vram_copy clears stale sheet bits on VRAM MoveImage overlap");

        // Synthesize sheets and verify non-empty smooth 8-bit alpha coverage
        static uint32_t hd_buf[512 * 512];
        psx_hd_ui::synthesize_badges_atlas(hd_buf);
        uint32_t badge_opaque = 0, badge_aa = 0;
        for (uint32_t y = 0; y < 48u; ++y) {
            for (uint32_t x = 0; x < 240u; ++x) {
                uint32_t a = hd_buf[y * 256u + x] >> 24;
                if (a == 255u) badge_opaque++;
                else if (a > 0u) badge_aa++;
            }
        }
        CHECK(badge_opaque > 2000u && badge_aa > 500u,
              "HD badges atlas has opaque cores and smooth anti-aliased rims");

        psx_hd_ui::synthesize_sheet(psx_hd_ui::SHEET_TTL_SEL, hd_buf);
        uint32_t ttl_aa = 0, ttl_fg = 0;
        for (uint32_t i = 0; i < 512u * 512u; ++i) {
            uint32_t a = hd_buf[i] >> 24;
            if (a == 255u) ttl_fg++;
            else if (a > 0u) ttl_aa++;
        }
        CHECK(ttl_fg > 10000u && ttl_aa > 2000u,
              "HD TTL_SEL sheet renders crisp anti-aliased typography");

        // Check seamless TTL_COPY_L / TTL_COPY_R synthesis + CLUT tint helper
        psx_hd_ui::synthesize_sheet(psx_hd_ui::SHEET_TTL_COPY_L, hd_buf);
        uint32_t l_nz = 0;
        for (uint32_t i = 0; i < 512u * 256u; ++i) if (hd_buf[i] >> 24) l_nz++;
        psx_hd_ui::synthesize_sheet(psx_hd_ui::SHEET_TTL_COPY_R, hd_buf);
        uint32_t r_nz = 0;
        for (uint32_t i = 0; i < 512u * 256u; ++i) if (hd_buf[i] >> 24) r_nz++;
        CHECK(l_nz > 5000u && r_nz > 5000u,
              "HD TTL_COPY_L and TTL_COPY_R both render copyright text");

        // Verify CLUT tint picks brightest non-zero entry (red)
        ugpu.vram[242u * PsxGpu::VRAM_W + 384u] = 0x0000u;
        ugpu.vram[242u * PsxGpu::VRAM_W + 385u] = 0x001Fu; // pure red
        ugpu.vram[242u * PsxGpu::VRAM_W + 386u] = 0x0008u; // dark red
        float tr = 0, tg = 0, tb = 0;
        psx_hd_ui::sample_clut_tint(ugpu, (uint16_t)((384u >> 4) | (242u << 6)), tr, tg, tb);
        CHECK(tr > 0.99f && tg < 0.01f && tb < 0.01f,
              "HD CLUT tint extracts brightest non-zero RGB color");

        // Optional visual sheet dump when TENCHU_DUMP_HD_SHEETS is set
        if (const char* dump_dir = std::getenv("TENCHU_DUMP_HD_SHEETS")) {
            static const uint32_t kDumpIds[] = {
                psx_hd_ui::SHEET_FONT322, psx_hd_ui::SHEET_MENU_OPTS,
                psx_hd_ui::SHEET_MENU_SELEXIT, psx_hd_ui::SHEET_MENU_OKCANC,
                psx_hd_ui::SHEET_MENU_NORM_OFF, psx_hd_ui::SHEET_MENU_HDR1,
                psx_hd_ui::SHEET_MENU_HDR2, psx_hd_ui::SHEET_MENU_LAYOUT,
                psx_hd_ui::SHEET_TTL_SEL, psx_hd_ui::SHEET_TTL_UNSEL,
                psx_hd_ui::SHEET_TTL_COPY_L, psx_hd_ui::SHEET_TTL_COPY_R,
                psx_hd_ui::SHEET_MBUTTON, psx_hd_ui::SHEET_GOVER_PROMPT
            };
            for (uint32_t sid : kDumpIds) {
                const auto& def = psx_hd_ui::get_sheet_def(sid);
                psx_hd_ui::synthesize_sheet(sid, hd_buf);
                std::string path = std::string(dump_dir) + "/" + def.name + ".raw";
                if (FILE* f = std::fopen(path.c_str(), "wb")) {
                    uint32_t hdr[2] = { def.hd_w, def.hd_h };
                    std::fwrite(hdr, sizeof(uint32_t), 2, f);
                    std::fwrite(hd_buf, sizeof(uint32_t), (size_t)def.hd_w * def.hd_h, f);
                    std::fclose(f);
                }
            }
        }
    }

    // 12. Phase 3 PGXP subpixel GTE + indirect copy propagation + GPU validation
    {
        static PsxContext pctx;
        static PsxGte pgte;
        static PsxGpu pgpu;
        static PsxPgxp pgxp;
        pctx.r[0] = 0;
        std::memset(&pctx, 0, sizeof(pctx));
        pgte.reset();
        pgpu.reset();
        pgxp.set_enabled(true);
        pctx.gte = &pgte;
        pctx.gpu = &pgpu;
        pctx.pgxp = &pgxp;
        pgte.pgxp = &pgxp;
        pgpu.pgxp = &pgxp;
        pgpu.hw_capture_enabled = true;
        pgpu.write_gp1(0x08000001u); // 320x240
        pgpu.write_gp0(0xE3000000u);
        pgpu.write_gp0(0xE4000000u | 319u | (239u << 10));
        pgpu.write_gp0(0xE5000000u);

        // Identity rotation matrix (1.0 = 0x1000), zero translation, H=200, OFX=160.0, OFY=120.0
        gte_write_ctrl(pctx, 0, 0x00001000u); // r11=1, r12=0
        gte_write_ctrl(pctx, 1, 0x00000000u); // r13=0, r21=0
        gte_write_ctrl(pctx, 2, 0x00001000u); // r22=1, r23=0
        gte_write_ctrl(pctx, 3, 0x00000000u); // r31=0, r32=0
        gte_write_ctrl(pctx, 4, 0x00001000u); // r33=1
        gte_write_ctrl(pctx, 5, 0u);
        gte_write_ctrl(pctx, 6, 0u);
        gte_write_ctrl(pctx, 7, 0u);
        gte_write_ctrl(pctx, 24, 160u << 16); // OFX
        gte_write_ctrl(pctx, 25, 120u << 16); // OFY
        gte_write_ctrl(pctx, 26, 200u);       // H

        // Subpixel vertex: v0=(1, 1, 300) -> fx = 160 + 200/300 = 160.6667, fy = 120.6667
        //                  v1=(50, 1, 400) -> fx = 185.0, fy = 120.5
        //                  v2=(1, 50, 500) -> fx = 160.4, fy = 140.0
        gte_write_data(pctx, 0, 1u | (1u << 16));
        gte_write_data(pctx, 1, 300u);
        gte_write_data(pctx, 2, 50u | (1u << 16));
        gte_write_data(pctx, 3, 400u);
        gte_write_data(pctx, 4, 1u | (50u << 16));
        gte_write_data(pctx, 5, 500u);
        gte_exec(pctx, 0x4A280030u); // RTPT (sf=1)

        // Integer SXY0..2 stay exact PS1 integer values
        int16_t isx0 = (int16_t)(gte_read_data(pctx, 12) & 0xFFFFu);
        int16_t isy0 = (int16_t)(gte_read_data(pctx, 12) >> 16);
        CHECK(isx0 == 160 && isy0 == 120 && pgxp.stat_rtps_valid == 3u,
              "PGXP RTPT keeps bit-exact integer SXY and records 3 valid float vertices");

        // Test direct SWC2 -> RAM OT for v0, v1, AND indirect SWC2 -> Scratchpad -> LW -> SW -> RAM OT for v2
        uint32_t ot_addr = 0x80010000u;
        psx_write32(pctx, ot_addr + 0u,  0x00800000u | (4u << 24)); // 4-word flat tri packet, end of OT
        psx_write32(pctx, ot_addr + 4u,  0x20FF8040u);              // GP0(0x20) flat tri
        psx_write32(pctx, ot_addr + 8u,  gte_read_data(pctx, 12));  // v0 direct
        psx_write32(pctx, ot_addr + 12u, gte_read_data(pctx, 13));  // v1 direct
        // v2 routed through scratchpad buffer
        psx_write32(pctx, 0x1F800010u,   gte_read_data(pctx, 14));
        uint32_t tmp_v2 = psx_read32(pctx, 0x1F800010u);
        psx_write32(pctx, ot_addr + 16u, tmp_v2);

        pgpu.dma_write(pctx, ot_addr & 0x001FFFFCu, 0u, (2u << 9) | 1u);
        CHECK(pgpu.hw_slots[0].prims.size() == 1u &&
              (pgpu.hw_slots[0].prims[0].flags & PSX_HW_PGXP) != 0u,
              "PGXP propagates direct + scratchpad-indirect vertices into PSX_HW_PGXP prim");
        const PsxHwVert& hv0 = pgpu.hw_slots[0].prims[0].v[0];
        const PsxHwVert& hv1 = pgpu.hw_slots[0].prims[0].v[1];
        const PsxHwVert& hv2 = pgpu.hw_slots[0].prims[0].v[2];
        CHECK(std::fabs(hv0.fx - 160.6667f) < 0.01f && std::fabs(hv0.fy - 120.6667f) < 0.01f &&
              std::fabs(hv0.fz - 300.0f) < 0.1f &&
              std::fabs(hv1.fx - 185.0f) < 0.01f && std::fabs(hv2.fx - 160.4f) < 0.01f,
              "PGXP float coords and eye-space depth match analytical projection");

        // Overwrite invalidation + partial-vertex guard: break v1 with psx_write16 -> triangle falls back
        psx_write16(pctx, ot_addr + 12u, (uint16_t)(psx_read32(pctx, ot_addr + 12u) & 0xFFFFu));
        pgpu.hw_slots[0].prims.clear();
        pgpu.dma_write(pctx, ot_addr & 0x001FFFFCu, 0u, (2u << 9) | 1u);
        CHECK(pgpu.hw_slots[0].prims.size() == 1u &&
              (pgpu.hw_slots[0].prims[0].flags & PSX_HW_PGXP) == 0u,
              "PGXP invalidates on psx_write16 and falls back when any vertex is non-PGXP");

        // Near-plane clamp guard (sz=50 <= H/2=100) must NOT mark PGXP valid
        uint64_t valid_before = pgxp.stat_rtps_valid;
        gte_write_data(pctx, 0, 10u | (10u << 16));
        gte_write_data(pctx, 1, 50u);
        gte_exec(pctx, 0x4A180001u); // RTPS (sf=1)
        CHECK(pgxp.stat_rtps_valid == valid_before &&
              pgte.pgxp_sxy[2].packed_xy == PsxPgxp::kInvalidPacked,
              "PGXP rejects vertices behind near-plane clamp (sz*2 <= H)");
    }

    // 13. Long-distance rendering: fog disable, monotonic far-Z compression, 4 MB extended RAM
    {
        static PsxContext dctx;
        static PsxGte dgte;
        static PsxGpu dgpu;
        static PsxPgxp dpgxp;
        std::memset(&dctx, 0, sizeof(dctx));
        dgte.reset();
        dgpu.reset();
        dpgxp.set_enabled(true);
        dctx.gte = &dgte;
        dctx.gpu = &dgpu;
        dctx.pgxp = &dpgxp;
        dgte.pgxp = &dpgxp;
        dgpu.pgxp = &dpgxp;
        dgpu.hw_capture_enabled = true;
        dgpu.write_gp1(0x08000001u);
        dgpu.write_gp0(0xE3000000u);
        dgpu.write_gp0(0xE4000000u | 319u | (239u << 10));
        dgpu.write_gp0(0xE5000000u);

        // Fog disable check (DPCS with full IR0=0x1000, far color = black, input RGB = 200,100,50)
        gte_write_ctrl(dctx, 21, 0u);
        gte_write_ctrl(dctx, 22, 0u);
        gte_write_ctrl(dctx, 23, 0u);
        gte_write_data(dctx, 6, 200u | (100u << 8) | (50u << 16) | (0x20u << 24));
        gte_write_data(dctx, 8, 0x1000u);
        dgte.fog_intensity = 1.0f;
        gte_exec(dctx, 0x4A780010u); // DPCS (sf=1)
        uint32_t rgb_fog_on = gte_read_data(dctx, 22) & 0xFFFFFFu;
        dgte.fog_intensity = 0.0f;
        gte_exec(dctx, 0x4A780010u); // DPCS (sf=1)
        uint32_t rgb_fog_off = gte_read_data(dctx, 22) & 0xFFFFFFu;
        CHECK(rgb_fog_on == 0x000000u && rgb_fog_off == ((50u << 16) | (100u << 8) | 200u),
              "DPCS fog_intensity=0.0 preserves full color while 1.0 fades to black");

        // DCPL fog disable check (modulate RGB=200,100,50 by IR=0x1000,0x1000,0x1000)
        gte_write_data(dctx, 9,  0x1000u);
        gte_write_data(dctx, 10, 0x1000u);
        gte_write_data(dctx, 11, 0x1000u);
        gte_write_data(dctx, 8,  0x1000u);
        dgte.fog_intensity = 1.0f;
        gte_exec(dctx, 0x4A780029u); // DCPL (sf=1)
        uint32_t dcpl_on = gte_read_data(dctx, 22) & 0xFFFFFFu;
        gte_write_data(dctx, 9,  0x1000u);
        gte_write_data(dctx, 10, 0x1000u);
        gte_write_data(dctx, 11, 0x1000u);
        dgte.fog_intensity = 0.0f;
        gte_exec(dctx, 0x4A780029u); // DCPL (sf=1)
        uint32_t dcpl_off = gte_read_data(dctx, 22) & 0xFFFFFFu;
        CHECK(dcpl_on == 0x000000u && dcpl_off == ((50u << 16) | (100u << 8) | 200u),
              "DCPL fog_intensity=0.0 disables depth cue fade cleanly");

        // 32-bit DQB preservation & vanilla vs extended fog curve (Tenchu H=300, DQA=-32500, DQB=0x02F282E0)
        gte_write_ctrl(dctx, 0, 0x00001000u);
        gte_write_ctrl(dctx, 1, 0u);
        gte_write_ctrl(dctx, 2, 0x00001000u);
        gte_write_ctrl(dctx, 3, 0u);
        gte_write_ctrl(dctx, 4, 0x00001000u);
        gte_write_ctrl(dctx, 5, 0u);
        gte_write_ctrl(dctx, 6, 0u);
        gte_write_ctrl(dctx, 24, 160u << 16);
        gte_write_ctrl(dctx, 25, 120u << 16);
        gte_write_ctrl(dctx, 26, 300u);
        gte_write_ctrl(dctx, 27, 0xFFFF810Cu);
        gte_write_ctrl(dctx, 28, 0x02F282E0u);
        gte_write_data(dctx, 0, 0u);
        gte_write_data(dctx, 1, 0u);
        CHECK(gte_read_ctrl(dctx, 28) == 0x02F282E0u,
              "GTE DQB (cr[28]) preserves full 32-bit signed value");

        dgte.extended_draw_distance = false;
        gte_write_ctrl(dctx, 7, 10000u);
        gte_exec(dctx, 0x4A180001u); // RTPS (sf=1)
        uint32_t ir0_van_near = gte_read_data(dctx, 8);
        gte_write_ctrl(dctx, 7, 20000u);
        gte_exec(dctx, 0x4A180001u);
        uint32_t ir0_van_far = gte_read_data(dctx, 8);
        CHECK(ir0_van_near == 0u && ir0_van_far == 0x1000u,
              "Vanilla GTE fog computes IR0=0 at z=10000 and IR0=0x1000 at z=20000");

        dgte.extended_draw_distance = true;
        gte_write_ctrl(dctx, 7, 16000u);
        gte_exec(dctx, 0x4A180001u);
        uint32_t ir0_ext_near = gte_read_data(dctx, 8);
        gte_write_ctrl(dctx, 7, 25000u);
        gte_exec(dctx, 0x4A180001u);
        uint32_t ir0_ext_mid = gte_read_data(dctx, 8);
        gte_write_ctrl(dctx, 7, 35000u);
        gte_exec(dctx, 0x4A180001u);
        uint32_t ir0_ext_far = gte_read_data(dctx, 8);
        CHECK(ir0_ext_near == 0u && ir0_ext_mid > 0u && ir0_ext_mid < 0x1000u && ir0_ext_far == 0x1000u,
              "Extended GTE fog keeps z=16000 clear, fades smoothly at z=25000, opaque by z=35000");

        // Monotonic far-Z compression: world vertex at z=60000 (via tx/tz) keeps screen projection
        // exact, compresses integer sz < 19000 (otz < 1188 < 1250), and keeps true PGXP fz=60000!
        dgte.extended_draw_distance = true;
        gte_write_ctrl(dctx, 0, 0x00001000u);
        gte_write_ctrl(dctx, 1, 0u);
        gte_write_ctrl(dctx, 2, 0x00001000u);
        gte_write_ctrl(dctx, 3, 0u);
        gte_write_ctrl(dctx, 4, 0x00001000u);
        gte_write_ctrl(dctx, 5, 15000u); // tx
        gte_write_ctrl(dctx, 6, 0u);
        gte_write_ctrl(dctx, 7, 60000u); // tz = 60,000 (well beyond int16 & vanilla clip)
        gte_write_ctrl(dctx, 24, 160u << 16);
        gte_write_ctrl(dctx, 25, 120u << 16);
        gte_write_ctrl(dctx, 26, 200u);
        gte_write_data(dctx, 0, 0u);
        gte_write_data(dctx, 1, 0u);
        gte_exec(dctx, 0x4A180001u); // RTPS (sf=1)
        uint16_t sz_far = (uint16_t)gte_read_data(dctx, 19);
        int16_t sx_far = (int16_t)(gte_read_data(dctx, 14) & 0xFFFFu);
        float expected_fx = 160.0f + (15000.0f * 200.0f) / 60000.0f; // 210.0
        CHECK(sz_far > 8000u && sz_far < 19000u &&
              sx_far >= 209 && sx_far <= 211 &&
              std::fabs(dgte.pgxp_sxy[2].x - expected_fx) < 0.2f &&
              std::fabs(dgte.pgxp_sxy[2].z - 60000.0f) < 1.0f,
              "Far-Z compression maps z=60000 into (8000,19000) with exact projection & true PGXP z");

        // Monotonicity check: z=40000 < z=120000 -> sz_40k < sz_120k < 19000
        gte_write_ctrl(dctx, 7, 40000u);
        gte_exec(dctx, 0x4A180001u);
        uint16_t sz_40k = (uint16_t)gte_read_data(dctx, 19);
        gte_write_ctrl(dctx, 7, 120000u);
        gte_exec(dctx, 0x4A180001u);
        uint16_t sz_120k = (uint16_t)gte_read_data(dctx, 19);
        CHECK(sz_40k < sz_120k && sz_120k < 19000u,
              "Far-Z compression is strictly monotonic and stays below 19000");

        // Extended 4 MB RAM isolation + DMA + PGXP lookup at 0x80200000 + 2 MB mirror preservation
        dctx.ext_ram_enabled = true;
        psx_write32(dctx, 0x80001000u, 0x12345678u);
        psx_write32(dctx, 0x80201000u, 0xAABBCCDDu);
        psx_write32(dctx, 0x801FF6A8u, 0xCAFEBABEu);
        CHECK(psx_read32(dctx, 0x80001000u) == 0x12345678u &&
              psx_read32(dctx, 0x80201000u) == 0xAABBCCDDu &&
              psx_read32(dctx, 0x807FF6A8u) == 0xCAFEBABEu,
              "Extended 4 MB RAM isolates 0x80200000 while preserving 0x807FFFFF 2 MB mirror");

        gte_write_ctrl(dctx, 5, 0u);
        gte_write_ctrl(dctx, 7, 0u);
        gte_write_data(dctx, 0, 10u | (10u << 16));
        gte_write_data(dctx, 1, 500u);
        gte_write_data(dctx, 2, 100u | (10u << 16));
        gte_write_data(dctx, 3, 500u);
        gte_write_data(dctx, 4, 10u | (100u << 16));
        gte_write_data(dctx, 5, 500u);
        gte_exec(dctx, 0x4A280030u); // RTPT
        uint32_t ext_ot = 0x80200000u;
        psx_write32(dctx, ext_ot + 0u,  0x00800000u | (4u << 24));
        psx_write32(dctx, ext_ot + 4u,  0x20FF8040u);
        psx_write32(dctx, ext_ot + 8u,  gte_read_data(dctx, 12));
        psx_write32(dctx, ext_ot + 12u, gte_read_data(dctx, 13));
        psx_write32(dctx, ext_ot + 16u, gte_read_data(dctx, 14));
        dgpu.hw_slots[0].prims.clear();
        dgpu.dma_write(dctx, ext_ot & 0x003FFFFCu, 0u, (2u << 9) | 1u);
        CHECK(dgpu.hw_slots[0].prims.size() == 1u &&
              (dgpu.hw_slots[0].prims[0].flags & PSX_HW_PGXP) != 0u,
              "DMA linked-list & PGXP work cleanly from extended RAM 0x80200000");
    }

    // 14. 16-bit direct-VRAM FMV + HW overlay compositing (TRAINING.STR fix)
    {
        PsxGpu g;
        g.reset();
        g.hw_capture_enabled = true;
        g.disp_mode = 0x01u; // 320x240 16-bit
        g.disp_start_x = 0;
        g.disp_start_y = 0;
        g.draw_area_x1 = 0;   g.draw_area_y1 = 0;
        g.draw_area_x2 = 319; g.draw_area_y2 = 239;

        // 14a. Stale ClearImage fill dropped when LoadImage writes into display VRAM
        g.write_gp0(0x02000000u); // FillRect black
        g.write_gp0(0x00000000u); // (0, 0)
        g.write_gp0((240u << 16) | 320u);
        CHECK(g.hw_slots[0].prims.size() == 2u && !g.hw_slots[0].direct_vram_touched,
              "Full-screen ClearImage records 2 fill prims and leaves direct_vram_touched=false");

        g.write_gp0(0xA0000000u); // LoadImage
        g.write_gp0((32u << 16) | 0u); // dst (0, 32)
        g.write_gp0((16u << 16) | 16u); // 16x16 = 256 px = 128 words
        for (int i = 0; i < 128; ++i) g.write_gp0(0x7FFF7FFFu);
        CHECK(g.hw_slots[0].direct_vram_touched && g.hw_slots[0].prims.empty(),
              "LoadImage into display VRAM sets direct_vram_touched=true and drops stale clear fill");

        // 14b. HW overlays (rect / poly) preserve direct_vram_touched
        g.write_gp0(0x60FFFFFFu); // colored rect (subtitle/fade)
        g.write_gp0((40u << 16) | 20u);
        g.write_gp0((12u << 16) | 64u);
        g.write_gp0(0x2000FF00u); // flat triangle
        g.write_gp0((10u << 16) | 10u);
        g.write_gp0((10u << 16) | 30u);
        g.write_gp0((30u << 16) | 10u);
        CHECK(g.hw_slots[0].direct_vram_touched && g.hw_slots[0].prims.size() == 3u,
              "HW rect/poly overlays preserve direct_vram_touched=true while capturing prims");

        // MoveImage into slot 1 display area also sets direct_vram_touched and preserves on poly
        g.draw_area_y1 = 240; g.draw_area_y2 = 479;
        g.write_gp0(0x80000000u); // MoveImage
        g.write_gp0((0u << 16) | 512u);   // src (512, 0)
        g.write_gp0((240u << 16) | 0u);   // dst (0, 240)
        g.write_gp0((16u << 16) | 16u);   // 16x16
        g.write_gp0(0x20FFFFFFu);         // overlay triangle in slot 1
        g.write_gp0((250u << 16) | 10u);
        g.write_gp0((250u << 16) | 30u);
        g.write_gp0((270u << 16) | 10u);
        CHECK(g.hw_slots[1].direct_vram_touched && !g.hw_slots[1].prims.empty(),
              "MoveImage into slot 1 sets direct_vram_touched=true and overlay poly preserves it");

        // 14c. Normal frame flip clears direct_vram_touched; offscreen LoadImage does not set it
        g.disp_start_y = 240;
        g.hw_slots[0].presented = true;
        g.draw_area_y1 = 0; g.draw_area_y2 = 239;
        g.write_gp0(0x20FF0000u);
        g.write_gp0((10u << 16) | 10u);
        g.write_gp0((10u << 16) | 30u);
        g.write_gp0((30u << 16) | 10u);
        g.write_gp0(0xA0000000u); // offscreen LoadImage at (512, 0)
        g.write_gp0((0u << 16) | 512u);
        g.write_gp0((16u << 16) | 16u);
        for (int i = 0; i < 128; ++i) g.write_gp0(0x12345678u);
        CHECK(!g.hw_slots[0].direct_vram_touched && g.hw_slots[0].prims.size() == 1u,
              "Normal frame after flip + offscreen LoadImage keeps direct_vram_touched=false");

        // No-op self-copy MoveImage (libgpu 2x1 GPU sync dummy) must not trigger direct_vram_touched
        g.write_gp0(0x80000000u);
        g.write_gp0((0u << 16) | 0u); // src (0, 0)
        g.write_gp0((0u << 16) | 0u); // dst (0, 0)
        g.write_gp0((1u << 16) | 2u); // 2x1
        CHECK(!g.hw_slots[0].direct_vram_touched,
              "Self-copy MoveImage (0,0)->(0,0) 2x1 does not trigger direct_vram_touched");

        // Full-screen ClearImage resets direct_vram_touched on slot 1
        g.draw_area_y1 = 240; g.draw_area_y2 = 479;
        g.write_gp0(0x02000000u);
        g.write_gp0((240u << 16) | 0u);
        g.write_gp0((240u << 16) | 320u);
        CHECK(!g.hw_slots[1].direct_vram_touched && g.hw_slots[1].prims.size() == 2u,
              "Full-screen ClearImage resets direct_vram_touched=false on slot 1");
    }

    // Depth buffer: a wall spanning z=2000..30000 must occlude an item at z=8000 at its
    // screen midpoint, where the real wall depth is 3750 (screen-linear interpolation).
    {
        const float wall_mid = 0.5f * (psx_hw_depth_ndc(2000.0f) + psx_hw_depth_ndc(30000.0f));
        CHECK(psx_hw_depth_ndc(8000.0f) > wall_mid, "PGXP depth: wall interior occludes item behind it");
        CHECK(psx_hw_depth_ndc(3000.0f) < wall_mid, "PGXP depth: item in front of wall stays visible");
        CHECK(psx_hw_depth_ndc(40000.0f) > psx_hw_depth_ndc(39990.0f), "PGXP depth: monotonic at max radius");
    }

    // Item icons are screen-space sprites at the fixed depth H=300; real geometry is not.
    {
        PsxHwPrim p = {};
        p.flags = PSX_HW_PGXP;
        for (auto& v : p.v) v.fz = 300.0f;
        CHECK(psx_hw_is_flat_sprite(p), "Flat item sprite detected");
        p.v[2].fz = 450.0f;
        CHECK(!psx_hw_is_flat_sprite(p), "3D triangle is not a flat sprite");
    }

    // Extracted-folder disc: plain data is wrapped into sectors, raw files pass through.
    {
        std::FILE* f = std::fopen("test_disc_data.tmp", "wb");
        for (int i = 0; i < 2100; ++i) std::fputc(i & 0xFF, f);
        std::fclose(f);
        f = std::fopen("test_disc_raw.tmp", "wb");
        for (int i = 0; i < 2352; ++i) std::fputc(0x5A, f);
        std::fclose(f);
        f = std::fopen("test_disc.toc", "wb");
        std::fputs("TENCHU-DISC 1 100\n20 2 D 0 test_disc_data.tmp\n30 1 R 0 test_disc_raw.tmp\n", f);
        std::fclose(f);
        {
            static PsxCdrom disc;
            uint8_t sec[2352];
            CHECK(disc.open_disc("test_disc.toc") && disc.total_sectors == 100u, "Folder disc opens");
            CHECK(disc.read_raw_sector(21, sec) && sec[24] == (2048 & 0xFF) && sec[24 + 51] == (2099 & 0xFF) &&
                  sec[24 + 52] == 0 && sec[18] == 0x89, "Folder disc: last data sector is padded and flagged");
            CHECK(disc.read_raw_sector(30, sec) && sec[0] == 0x5A && sec[2351] == 0x5A, "Folder disc: raw sector");
            CHECK(disc.read_raw_sector(50, sec) && sec[24] == 0 && !disc.read_raw_sector(100, sec),
                  "Folder disc: blank gap and end of disc");
            disc.close_bin();
        }
        std::remove("test_disc_data.tmp");
        std::remove("test_disc_raw.tmp");
        std::remove("test_disc.toc");
    }

    // Streamed audio resampling: an 8 kHz tone at 37.8 kHz must come out much closer to the
    // ideal 44.1 kHz tone than with linear interpolation, across sector boundaries.
    {
        static PsxSpu spu;
        spu.reset();
        const double w = 2.0 * 3.14159265358979323846 * 8000.0 / 37800.0;
        static int16_t in[2016 * 2], out[2352 * 2];
        double err_new = 0.0, err_linear = 0.0;
        size_t total = 0;
        for (int sector = 0; sector < 3; ++sector) {
            for (int i = 0; i < 2016; ++i) {
                in[i * 2] = in[i * 2 + 1] = (int16_t)std::lround(12000.0 * std::sin(w * (sector * 2016 + i)));
            }
            const size_t n = spu.resample_xa(in, 2016, 6, out);
            CHECK(n == 2352u, "XA resampler: one 37.8 kHz sector gives 2352 frames");
            for (size_t i = (sector == 0 ? 32u : 0u); i < n; ++i) {
                const double t = sector * 2016.0 + i * 6.0 / 7.0;
                const double ideal = 12000.0 * std::sin(w * (t - PsxSpu::kTaps / 2)); // filter delay
                const size_t s0 = i * 6 / 7;
                const double frac = (double)(i * 6 % 7) / 7.0;
                const double lin = in[s0 * 2] + frac * (in[(s0 + 1 < 2016 ? s0 + 1 : s0) * 2] - in[s0 * 2]);
                err_new += (out[i * 2] - ideal) * (out[i * 2] - ideal);
                err_linear += (lin - 12000.0 * std::sin(w * t)) * (lin - 12000.0 * std::sin(w * t));
                ++total;
            }
        }
        std::printf("      resampling RMS error: new %.0f, linear %.0f\n", std::sqrt(err_new / total),
                    std::sqrt(err_linear / total));
        CHECK(err_new * 9.0 < err_linear, "XA resampler: at least 3x less error than linear");
    }

    // Native XA stream: one sector per 1/150 s, only the selected channel, can be stopped.
    {
        std::FILE* f = std::fopen("test_xa.tmp", "wb");
        for (int i = 0; i < 4; ++i) {
            uint8_t sec[2352] = {};
            const uint8_t sub[4] = { 1, (uint8_t)(i & 1), 0x64, 0x01 }; // file, channel, XA audio, stereo 37.8 kHz
            std::memcpy(sec + 16, sub, 4);
            std::fwrite(sec, 1, sizeof(sec), f);
        }
        std::fclose(f);
        f = std::fopen("test_xa.toc", "wb");
        std::fputs("TENCHU-DISC 1 100\n20 4 R 0 test_xa.tmp\n", f);
        std::fclose(f);
        {
            static PsxContext c;
            static PsxCdrom disc;
            static PsxSpu spu;
            spu.reset();
            c.cdrom = &disc;
            CHECK(disc.open_disc("test_xa.toc"), "XA stream: test disc opens");
            spu.set_stream_channel(1);
            spu.start_stream(20);
            spu.advance_stream(c, PsxSpu::kCyclesPerSector - 1);
            CHECK(spu.stream_position() == 20u && spu.xa_wr == 0u, "XA stream: nothing before the first period");
            spu.advance_stream(c, 1 + 3 * PsxSpu::kCyclesPerSector);
            CHECK(spu.stream_position() == 24u && spu.xa_wr == 2u * 2352u, "XA stream: only the chosen channel plays");
            spu.stop_stream();
            CHECK(!spu.stream_active(), "XA stream: stops");
            disc.close_bin();
        }
        std::remove("test_xa.tmp");
        std::remove("test_xa.toc");
    }

    // Vibration: DualShock motor bytes, stopped when the game stops reading the controller.
    {
        PsxPad p;
        uint8_t small = 9, large = 9;
        p.motors(100, 1, 200, small, large);
        CHECK(small == 0 && large == 0, "Rumble: nothing before the game registers its motor bytes");
        p.act_addr = 0x800BC332u;
        p.polled_frame = 100;
        p.motors(101, 0x41, 200, small, large);
        CHECK(small == 1 && large == 200, "Rumble: small motor is bit 0, large motor is a speed");
        p.motors(130, 1, 200, small, large);
        CHECK(small == 0 && large == 0, "Rumble: stops when the controller is not read for half a second");
    }

    // GPU DMA from a RAM mirror (the game builds packets on its stack) with extended RAM on.
    {
        static PsxContext c;
        static PsxGpu g;
        g.reset();
        c.ext_ram_enabled = true;
        psx_write32(c, 0x807FFB88u, 0x01FFFFFFu);                       // one word, end of list
        psx_write32(c, 0x807FFB8Cu, 0xE5000000u | (240u << 11) | 16u);  // set drawing offset
        g.dma_write(c, 0x807FFB88u, 0u, 0x01000401u);
        CHECK(g.draw_off_x == 16 && g.draw_off_y == 240, "GPU DMA follows the RAM mirror with extended RAM");
    }

    // A shown draw list is stale only when its own texels or palette are overwritten.
    {
        PsxHwSlot slot;
        PsxHwPrim p = {};
        p.flags = PSX_HW_TEXTURED;
        p.tpage = 0x0015; // page x=320, y=256, 4-bit
        p.clut = (uint16_t)((487u << 6) | 21u); // x=336, y=487
        p.v[0].u = 0; p.v[0].v = 0; p.v[1].u = 63; p.v[1].v = 0; p.v[2].u = 0; p.v[2].v = 31;
        slot.prims.push_back(p);
        CHECK(slot.samples(320, 256, 1, 1) && slot.samples(330, 270, 8, 8), "Stale check: texel overwrite");
        CHECK(slot.samples(336, 487, 16, 1), "Stale check: palette overwrite");
        CHECK(!slot.samples(336, 256, 16, 16) && !slot.samples(320, 288, 16, 16) && !slot.samples(640, 0, 64, 64),
              "Stale check: unrelated writes are ignored");
    }

    // Texture pack: a piece of a page is known by its texels and, apart, by its colours.
    {
        static uint16_t vram[1024 * 512];
        for (int i = 0; i < 16; ++i) vram[487 * 1024 + 336 + i] = (uint16_t)(i * 0x421);
        for (int v = 0; v < 64; ++v)
            for (int w = 0; w < 16; ++w) vram[(256 + v) * 1024 + 320 + w] = (uint16_t)(v * 273 + w * 7);
        psx_texpack::Rect r;
        CHECK(psx_texpack::rect_from_uv(0x0015, (uint16_t)((487u << 6) | 21u), 0, 0, 63, 63, r) && r.w == 64 && r.h == 64,
              "Texture pack: polygon corners name the last texel");
        psx_texpack::Rect s;
        CHECK(psx_texpack::rect_from_uv(0x0015, r.clut, 0, 0, 64, 64, s) && s.w == 64 && s.h == 64,
              "Texture pack: rectangles name the texel after it");
        CHECK(!psx_texpack::rect_from_uv(0x0015, r.clut, 0, 0, 3, 3, s) && !psx_texpack::rect_from_uv(0x0015, r.clut, 224, 0, 287, 63, s),
              "Texture pack: tiny or out of page pieces are left alone");
        const psx_texpack::Hash a = psx_texpack::hash_rect(vram, r);
        vram[487 * 1024 + 336 + 5] ^= 0x1F; // another palette of the same picture
        const psx_texpack::Hash b = psx_texpack::hash_rect(vram, r);
        CHECK(a.texels == b.texels && a.palette != b.palette, "Texture pack: the palette is hashed apart");
        vram[(256 + 3) * 1024 + 320 + 2] ^= 0x1111;
        CHECK(psx_texpack::hash_rect(vram, r).texels != a.texels, "Texture pack: a changed texel changes the hash");

        std::vector<uint32_t> pixels, back;
        psx_texpack::decode_rect(vram, r, pixels);
        int w = 0, h = 0;
        CHECK(psx_texpack::write_tga("texpack_test.tga", r.w, r.h, pixels.data()) &&
              psx_texpack::read_tga("texpack_test.tga", w, h, back) && w == 64 && h == 64 && back == pixels,
              "Texture pack: a saved texture is read back unchanged");
        // run-length encoded, bottom-up, 24-bit: what some editors write
        const uint8_t rle[] = { 0,0,10, 0,0,0,0,0, 0,0,0,0, 2,0, 2,0, 24, 0,  0x81, 1,2,3,  0x01, 4,5,6, 7,8,9 };
        FILE* f = std::fopen("texpack_test.tga", "wb");
        std::fwrite(rle, 1, sizeof(rle), f);
        std::fclose(f);
        CHECK(psx_texpack::read_tga("texpack_test.tga", w, h, back) && w == 2 && h == 2 && back[0] == 0xFF060504u &&
              back[1] == 0xFF090807u && back[2] == 0xFF030201u && back[3] == 0xFF030201u,
              "Texture pack: run-length encoded bottom-up TGA");
        std::remove("texpack_test.tga");
    }

    // Lighting mod: the frame of a triangle and the directions it hands to the shader.
    {
        PsxHwCamera cam = { { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, { 100, 0, 0 }, 300.0f, true };
        const std::vector<psx_pbr::Light> lamps = { { { 100, 0, 20000 }, 9000 }, { { 100, 0, 3000 }, 9000 } };
        const psx_pbr::Frame f = psx_pbr::make_frame(cam, lamps);
        CHECK(f.lantern[0].z == 3000.0f && f.lantern[0].x == 0.0f && f.radius[2] == 0.0f, "Lighting: nearest lantern first, in view space");
        // a wall facing the camera at z = 4000: u to the right, v downwards
        const psx_pbr::Vec3 p[3] = { { -100, -100, 4000 }, { 100, -100, 4000 }, { -100, 100, 4000 } };
        const float u[3] = { 0, 63, 0 }, v[3] = { 0, 0, 63 };
        psx_pbr::VertexLight out[3];
        CHECK(psx_pbr::light_triangle(f, p, u, v, out), "Lighting: triangle accepted");
        // the lantern is 1000 in front of the wall, up and to the right of the lower left corner
        CHECK(out[2].lantern[0][0] > 0.0f && out[2].lantern[0][1] < 0.0f && out[2].lantern[0][2] > 0.9f && out[2].lantern[0][3] > 0.9f,
              "Lighting: direction in tangent space");
        CHECK(out[0].lantern[2][3] == 0.0f, "Lighting: a missing lantern gives nothing");
        const float same[3] = { 5, 5, 5 };
        CHECK(!psx_pbr::light_triangle(f, p, same, same, out), "Lighting: no texture direction, no lighting");
        std::vector<uint32_t> flat(16, 0xFF808080u), slope(16), n;
        int nw = 0, nh = 0;
        psx_pbr::normal_from_picture(flat.data(), 4, 4, 1.0f, n, nw, nh);
        CHECK(nw == 8 && nh == 8 && ((n[27] >> 16) & 255u) - 127u <= 1u && ((n[27] >> 8) & 255u) - 127u <= 1u && (n[27] & 255u) == 255u, "Lighting: an even picture has a flat normal map, twice the size");
        // boards: dark gaps between brown planks standing side by side
        std::vector<uint32_t> boards(32 * 32);
        for (int i = 0; i < 32 * 32; ++i) boards[i] = (i % 32) % 8 == 0 ? 0xFF1E140Au : 0xFF6E5032u;
        CHECK(psx_pbr::classify(boards.data(), 32, 32) == psx_pbr::Material::Wood, "Lighting: brown lined picture is wood");
        CHECK(psx_pbr::classify(flat.data(), 4, 4) == psx_pbr::Material::Stone &&
              psx_pbr::classify(std::vector<uint32_t>(16, 0xFFE0E0D8u).data(), 4, 4) == psx_pbr::Material::Smooth,
              "Lighting: grey is stone, pale is smooth");
        psx_pbr::normal_from_picture(boards.data(), 32, 32, 1.0f, n, nw, nh);
        const uint32_t left = (n[32 * nw + 19] >> 16) & 255u, right = (n[32 * nw + 14] >> 16) & 255u;
        CHECK(left != right && ((n[32 * nw + 19] >> 8) & 255u) == 128u, "Lighting: relief lies across the grain only");

        psx_pbr::Settings tune;
        FILE* f2 = std::fopen("pbr_test.txt", "wb");
        std::fputs("# comment\nalcance 2\nlanterna 1 2 3\nlua 9 9\n", f2);
        std::fclose(f2);
        CHECK(psx_pbr::load_settings("pbr_test.txt", tune) && tune.range == 2.0f && tune.lantern[2] == 3.0f &&
              tune.moon[0] == psx_pbr::Settings().moon[0], "Lighting: settings file, incomplete lines ignored");
        std::remove("pbr_test.txt");
        const std::vector<psx_pbr::Light> many = { { { 100, 0, 3000 }, 9000 }, { { 100, 0, 4000 }, 9000 },
                                                   { { 100, 0, 5000 }, 9000 }, { { 100, 0, 5000 }, 9000 } };
        const psx_pbr::Frame still = psx_pbr::make_frame(cam, lamps, 1.0f, 3.0, 0.0f);
        const psx_pbr::Frame lively = psx_pbr::make_frame(cam, lamps, 1.0f, 3.0, 1.0f);
        float low = 9.0f, high = 0.0f;
        for (int i = 0; i < 400; ++i) {
            const float f1 = psx_pbr::make_frame(cam, lamps, 1.0f, i / 60.0, 1.0f).flicker[0];
            low = f1 < low ? f1 : low;
            high = f1 > high ? f1 : high;
        }
        CHECK(still.flicker[0] == 1.0f && still.weight[0] == 1.0f && lively.weight[0] == lively.flicker[0] &&
              lively.flicker[0] != lively.flicker[1] && low > 0.75f && high < 1.25f && high - low > 0.2f,
              "Lighting: each flame flickers on its own, within a quarter");
        CHECK(psx_pbr::make_frame(cam, many).weight[2] == 0.0f && psx_pbr::make_frame(cam, lamps).weight[2] == 1.0f,
              "Lighting: the third lantern fades before a fourth takes its place");
    }

    if (g_failures == 0) {
        std::printf("ALL UNIT TESTS PASSED.\n");
        return 0;
    }
    std::fprintf(stderr, "%d UNIT TEST(S) FAILED.\n", g_failures);
    return 1;
}

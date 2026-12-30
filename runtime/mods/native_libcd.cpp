// Replaces the public functions of Sony's CD library (libcd) that the game calls, in all four
// executables. There is no CD-ROM drive behind them (see cd_register_write in cpu/psx_mem.cpp).
#include "mods/tenchu_enhancements.h"

#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "platform/pal.h"
#include "spu/psx_spu.h"

#include <cstring>
#include <string>

namespace {

struct CdLibrary {
    uint32_t init, sync, ready, control, control_f, control_b, read, read_sync, search_file;
};

const CdLibrary kSlus = { 0x8001A8F4u, 0x8001AB48u, 0x8001AB68u, 0x8001ABB0u, 0x8001ACECu,
                          0x8001AE20u, 0x8001D814u, 0x8001D914u, 0x8001C8F4u };
const CdLibrary kRun = { 0x80114DDCu, 0x80116FF0u, 0x80117010u, 0x80117058u, 0x80117194u,
                         0x801172C8u, 0x80116CBCu, 0x80116DBCu, 0x8011798Cu };
const CdLibrary kMenu = { 0x80026808u, 0x80026A5Cu, 0x80026A7Cu, 0x80026AC4u, 0x80026C00u,
                          0x80026D34u, 0x80029728u, 0x80029828u, 0x80028808u };
const CdLibrary kEnding = { 0x8001D5F8u, 0x8001D84Cu, 0x8001D86Cu, 0x8001D8B4u, 0x8001D9F0u,
                            0x8001DB24u, 0x80020518u, 0x80020618u, 0x8001F5F8u };
const CdLibrary kMain = { 0x8005E918u, 0x8005EBBCu, 0x8005EBDCu, 0x8005EC24u, 0x8005ED60u,
                          0x8005EE94u, 0x80061898u, 0x80061998u, 0x80060968u };

constexpr uint8_t kStatus = 0x02u; // motor on, idle
constexpr int kComplete = 2;

struct Position {
    uint32_t lba = 0;
    uint8_t mode = 0;
} position; // set by CdControl, used by CdRead

void write_result(PsxContext& ctx, uint32_t at) {
    if (!at) return;
    psx_write8(ctx, at, kStatus);
    for (uint32_t i = 1; i < 8u; ++i) psx_write8(ctx, at + i, 0);
}

uint32_t from_bcd(uint8_t v) { return (uint32_t)((v >> 4) * 10 + (v & 15)); }
uint8_t to_bcd(uint32_t v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }

// CdControl(command, param, result). Only the position and the mode matter to later reads.
void control(PsxContext& ctx) {
    const uint32_t command = ctx.r[4] & 0xFFu, param = ctx.r[5], result = ctx.r[6];
    if (command == 0x02u && param) { // Setloc
        const uint32_t m = from_bcd(psx_read8(ctx, param)), s = from_bcd(psx_read8(ctx, param + 1u));
        const uint32_t f = from_bcd(psx_read8(ctx, param + 2u));
        const uint32_t at = (m * 60u + s) * 75u + f;
        position.lba = at >= 150u ? at - 150u : 0u;
    } else if (command == 0x0Eu && param) { // Setmode
        position.mode = psx_read8(ctx, param);
    } else if (command == 0x06u || command == 0x1Bu) { // ReadN / ReadS: every reader is native
        pal_log("[CD] unexpected read command 0x%02X at sector %u\n", command, position.lba);
    }
    write_result(ctx, result);
    ctx.r[2] = 1;
}

// CdRead(sectors, buffer, mode): the data is there at once.
bool read(PsxContext& ctx) {
    const uint32_t sectors = ctx.r[4], buffer = ctx.r[5], mode = ctx.r[6];
    if (sectors == 0 || sectors > 1024u) return false;
    const uint32_t size = (mode & 0x20u) ? 2340u : (mode & 0x10u) ? 2328u : 2048u;
    const uint32_t offset = (mode & 0x20u) ? 12u : 24u;
    for (uint32_t s = 0; s < sectors; ++s) {
        uint8_t sector[2352];
        if (!ctx.cdrom->read_raw_sector(position.lba + s, sector)) return false;
        for (uint32_t i = 0; i < size; ++i) psx_write8(ctx, buffer + s * size + i, sector[offset + i]);
        ctx.native_bytes_loaded += size;
    }
    position.lba += sectors;
    ctx.r[2] = 1;
    return true;
}

// CdSearchFile(CdlFILE* out, name): position (BCD), size, name.
bool search_file(PsxContext& ctx) {
    const uint32_t out = ctx.r[4], name_at = ctx.r[5];
    std::string name;
    for (uint32_t i = 0; i < 128u; ++i) {
        const char c = (char)psx_read8(ctx, name_at + i);
        if (!c) break;
        name += c;
    }
    uint32_t lba = 0, size = 0;
    if (!ctx.cdrom->find_iso_file(name, lba, size)) return false; // the original reports the failure
    const uint32_t at = lba + 150u;
    psx_write8(ctx, out, to_bcd(at / 4500u));
    psx_write8(ctx, out + 1u, to_bcd(at / 75u % 60u));
    psx_write8(ctx, out + 2u, to_bcd(at % 75u));
    psx_write8(ctx, out + 3u, 0);
    psx_write32(ctx, out + 4u, size);
    const size_t slash = name.find_last_of('\\');
    const std::string leaf = (slash == std::string::npos) ? name : name.substr(slash + 1);
    for (uint32_t i = 0; i < 16u; ++i) psx_write8(ctx, out + 8u + i, i < leaf.size() ? (uint8_t)leaf[i] : 0);
    ctx.r[2] = out;
    return true;
}

// CdInit: nothing to start, but the library also opened the CD audio path of the SPU.
void init(PsxContext& ctx) {
    if (ctx.spu) {
        static const uint32_t kVolumes[] = { 0x1F801D80u, 0x1F801D82u, 0x1F801DB0u, 0x1F801DB2u };
        for (uint32_t reg : kVolumes) {
            if (ctx.spu->read_reg16(reg) == 0) ctx.spu->write_reg16(reg, 0x3FFFu);
        }
        ctx.spu->write_reg16(0x1F801DAAu, 0xC001u);
    }
    position = Position{};
    ctx.r[2] = 1;
}

bool hook(PsxContext& ctx, uint32_t addr, const CdLibrary& lib) {
    if (!ctx.cdrom) return false;
    if (addr == lib.control || addr == lib.control_f || addr == lib.control_b) {
        control(ctx);
    } else if (addr == lib.read) {
        if (!read(ctx)) ctx.r[2] = 0;
    } else if (addr == lib.search_file) {
        if (!search_file(ctx)) ctx.r[2] = 0; // CdSearchFile returns null when there is no such file
    } else if (addr == lib.init) {
        init(ctx);
    } else if (addr == lib.sync || addr == lib.ready) {
        write_result(ctx, ctx.r[5]);
        ctx.r[2] = (uint32_t)kComplete;
    } else if (addr == lib.read_sync) {
        write_result(ctx, ctx.r[5]);
        ctx.r[2] = 0; // no sectors left
    } else {
        return false;
    }
    return true;
}

} // namespace

bool tenchu_libcd_slus_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kSlus); }
bool tenchu_libcd_run_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kRun); }
bool tenchu_libcd_menu_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMenu); }
bool tenchu_libcd_main_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMain); }
bool tenchu_libcd_ending_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kEnding); }

bool tenchu_run_hook(PsxContext& ctx, uint32_t addr) { return tenchu_libcd_run_hook(ctx, addr); }

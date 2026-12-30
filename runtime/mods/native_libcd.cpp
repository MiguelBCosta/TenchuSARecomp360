// Replaces the public functions of Sony's CD library (libcd) that the game calls, in all four
// executables, so that no command reaches the emulated CD-ROM drive. The drive stays in place as
// a fallback: if a call cannot be served here it runs the original, and any command that still
// reaches the drive is logged (see PsxCdrom::exec_command).
#include "mods/tenchu_enhancements.h"

#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "platform/pal.h"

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
const CdLibrary kMain = { 0x8005E918u, 0x8005EBBCu, 0x8005EBDCu, 0x8005EC24u, 0x8005ED60u,
                          0x8005EE94u, 0x80061898u, 0x80061998u, 0x80060968u };

constexpr uint8_t kStatus = 0x02u; // motor on, idle
constexpr int kComplete = 2;

struct Position {
    uint32_t lba = 0;
    uint8_t mode = 0;
} position; // what the library would have told the drive

bool drive_busy(const PsxContext& ctx) { return ctx.cdrom->reading || !ctx.cdrom->pending_irqs.empty(); }

void write_result(PsxContext& ctx, uint32_t at) {
    if (!at) return;
    psx_write8(ctx, at, kStatus);
    for (uint32_t i = 1; i < 8u; ++i) psx_write8(ctx, at + i, 0);
}

uint32_t from_bcd(uint8_t v) { return (uint32_t)((v >> 4) * 10 + (v & 15)); }
uint8_t to_bcd(uint32_t v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }

// CdControl(command, param, result). Returns false for commands that need the drive itself.
bool control(PsxContext& ctx) {
    const uint32_t command = ctx.r[4] & 0xFFu, param = ctx.r[5], result = ctx.r[6];
    switch (command) {
        case 0x02u: // Setloc
            if (param) {
                const uint32_t m = from_bcd(psx_read8(ctx, param)), s = from_bcd(psx_read8(ctx, param + 1u));
                const uint32_t f = from_bcd(psx_read8(ctx, param + 2u));
                const uint32_t at = (m * 60u + s) * 75u + f;
                position.lba = at >= 150u ? at - 150u : 0u;
                ctx.cdrom->target_lba = position.lba; // in case the drive has to take over
            }
            break;
        case 0x0Eu: // Setmode
            if (param) {
                position.mode = psx_read8(ctx, param);
                ctx.cdrom->mode = position.mode;
            }
            break;
        case 0x01u: case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu: case 0x0Cu: case 0x0Du:
        case 0x15u: case 0x16u: // status, stop, pause, init, mute, demute, filter, seek
            if (drive_busy(ctx)) return false; // something is really using the drive: let it through
            break;
        default:
            return false; // reads and anything else need the drive
    }
    write_result(ctx, result);
    ctx.r[2] = 1;
    return true;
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

bool hook(PsxContext& ctx, uint32_t addr, const CdLibrary& lib) {
    if (!ctx.native_loading || !ctx.cdrom) return false;
    if (addr == lib.control || addr == lib.control_b) return control(ctx);
    if (addr == lib.control_f) return control(ctx);
    if (addr == lib.read) return read(ctx);
    if (addr == lib.search_file) return search_file(ctx);
    if (addr == lib.init) {
        // The original runs while the drive is still there as a fallback: it installs the
        // drive's interrupt handler. Removing the drive means replacing this too.
        position = Position{};
        return false;
    }
    if (drive_busy(ctx)) return false; // waiting on a real drive operation
    if (addr == lib.sync || addr == lib.ready) {
        write_result(ctx, ctx.r[5]);
        ctx.r[2] = (uint32_t)kComplete;
        return true;
    }
    if (addr == lib.read_sync) {
        write_result(ctx, ctx.r[5]);
        ctx.r[2] = 0; // no sectors left
        return true;
    }
    return false;
}

} // namespace

bool tenchu_libcd_slus_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kSlus); }
bool tenchu_libcd_run_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kRun); }
bool tenchu_libcd_menu_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMenu); }
bool tenchu_libcd_main_hook(PsxContext& ctx, uint32_t addr) { return hook(ctx, addr, kMain); }

bool tenchu_run_hook(PsxContext& ctx, uint32_t addr) { return tenchu_libcd_run_hook(ctx, addr); }

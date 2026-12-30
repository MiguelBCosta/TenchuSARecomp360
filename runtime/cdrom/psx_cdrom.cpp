#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "spu/psx_spu.h"
#include "platform/pal.h"

#include <algorithm>
#include <cctype>
#include <cstring>

static inline uint8_t bcd_to_bin(uint8_t b) {
    return (uint8_t)(((b >> 4) * 10u) + (b & 0xFu));
}

static inline uint8_t bin_to_bcd(uint8_t v) {
    return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

static uint32_t msf_to_lba(uint8_t m, uint8_t s, uint8_t f) {
    int32_t lba = (int32_t)m * 60 * 75 + (int32_t)s * 75 + (int32_t)f - 150;
    return (lba < 0) ? 0u : (uint32_t)lba;
}

static void lba_to_msf(uint32_t lba, uint8_t& m, uint8_t& s, uint8_t& f) {
    uint32_t t = lba + 150u;
    f = (uint8_t)(t % 75u);
    t /= 75u;
    s = (uint8_t)(t % 60u);
    m = (uint8_t)(t / 60u);
}

static std::string normalize_iso_path(const std::string& raw) {
    std::string s = raw;
    for (char& c : s) {
        if (c == '/') c = '\\';
        else c = (char)std::toupper((unsigned char)c);
    }
    if (!s.empty() && s[0] != '\\') s.insert(s.begin(), '\\');
    // Strip trailing ;1 for comparison convenience
    auto semi = s.find(';');
    if (semi != std::string::npos) s.resize(semi);
    return s;
}

bool PsxCdrom::open_bin(const std::string& path) {
    close_bin();
    bin_file = std::fopen(path.c_str(), "rb");
    if (!bin_file) return false;
    std::fseek(bin_file, 0, SEEK_END);
    long sz = std::ftell(bin_file);
    std::fseek(bin_file, 0, SEEK_SET);
    total_sectors = (uint32_t)(sz / 2352);
    parse_iso9660();
    reset();
    return true;
}

bool PsxCdrom::open_disc(const std::string& path) {
    const bool is_toc = path.size() >= 4 && path.compare(path.size() - 4, 4, ".toc") == 0;
    if (is_toc) return open_folder(path);
    if (path.size() >= 4) {
        std::string ext = path.substr(path.size() - 4);
        for (char& c : ext) c = (char)std::tolower((unsigned char)c);
        if (ext == ".bin") return open_bin(path);
    }
    const char last = path.empty() ? '\0' : path.back();
    return open_folder(path + ((last == '/' || last == '\\') ? "" : "/") + "disc.toc");
}

bool PsxCdrom::open_folder(const std::string& toc_path) {
    close_bin();
    FILE* toc = std::fopen(toc_path.c_str(), "rb");
    if (!toc) return false;
    const size_t slash = toc_path.find_last_of("/\\:");
    const std::string dir = (slash == std::string::npos) ? std::string() : toc_path.substr(0, slash + 1);

    char line[512];
    unsigned version = 0, total = 0;
    if (!std::fgets(line, sizeof(line), toc) || std::sscanf(line, "TENCHU-DISC %u %u", &version, &total) != 2 ||
        version != 1u) {
        std::fclose(toc);
        return false;
    }
    while (std::fgets(line, sizeof(line), toc)) {
        unsigned lba = 0, sectors = 0, first = 0;
        char kind = 0;
        int name_at = 0;
        if (std::sscanf(line, "%u %u %c %u %n", &lba, &sectors, &kind, &first, &name_at) < 4 || !name_at) continue;
        std::string name = line + name_at;
        while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
        PsxDiscExtent e;
        e.lba = lba;
        e.sectors = sectors;
        e.first = first;
        e.kind = kind;
        e.path = dir + name;
#if defined(__XSDK__) || defined(TARGET_XBOX360)
        std::replace(e.path.begin(), e.path.end(), '/', '\\');
#endif
        extents.push_back(e);
    }
    std::fclose(toc);
    if (extents.empty()) return false;
    std::sort(extents.begin(), extents.end(),
              [](const PsxDiscExtent& a, const PsxDiscExtent& b) { return a.lba < b.lba; });
    total_sectors = total;
    parse_iso9660();
    reset();
    return true;
}

// Rebuilds one 2352-byte sector from the extracted files. Sectors outside every extent are blank.
bool PsxCdrom::read_folder_sector(uint32_t lba, uint8_t out_sector[2352]) {
    std::memset(out_sector, 0, 2352);
    std::memset(out_sector + 1, 0xFF, 10);
    lba_to_msf(lba, out_sector[12], out_sector[13], out_sector[14]);
    for (int i = 12; i <= 14; ++i) out_sector[i] = bin_to_bcd(out_sector[i]);
    out_sector[15] = 2;

    PsxDiscExtent* e = nullptr;
    if (ext_hint < extents.size() && lba >= extents[ext_hint].lba &&
        lba - extents[ext_hint].lba < extents[ext_hint].sectors) {
        e = &extents[ext_hint];
    } else {
        auto it = std::upper_bound(extents.begin(), extents.end(), lba,
                                   [](uint32_t v, const PsxDiscExtent& x) { return v < x.lba; });
        if (it != extents.begin() && lba - (it - 1)->lba < (it - 1)->sectors) {
            ext_hint = (uint32_t)(it - 1 - extents.begin());
            e = &extents[ext_hint];
        }
    }
    if (!e) {
        out_sector[18] = out_sector[22] = 0x08u;
        return true;
    }
    if (!e->file) {
        e->file = std::fopen(e->path.c_str(), "rb");
        if (!e->file) {
            pal_log("[CDROM] missing file: %s\n", e->path.c_str());
            return false;
        }
    }
    const uint32_t index = lba - e->lba;
    if (e->kind == 'D') {
        out_sector[18] = out_sector[22] = (index + 1u == e->sectors) ? 0x89u : 0x08u;
        if (std::fseek(e->file, (long)(index * 2048u), SEEK_SET) != 0) return false;
        const size_t got = std::fread(out_sector + 24, 1, 2048, e->file);
        (void)got; // the last sector of a file is short and stays zero padded
        return true;
    }
    if (std::fseek(e->file, (long)((e->first + index) * 2352u), SEEK_SET) != 0) return false;
    return std::fread(out_sector, 1, 2352, e->file) == 2352u;
}

void PsxCdrom::close_bin() {
    for (PsxDiscExtent& e : extents) {
        if (e.file) std::fclose(e.file);
    }
    extents.clear();
    ext_hint = 0;
    if (bin_file) {
        std::fclose(bin_file);
        bin_file = nullptr;
    }
    iso_files.clear();
    total_sectors = 0;
}

void PsxCdrom::reset() {
    index = 0;
    int_enable = 0x1Fu; // PS1 BIOS leaves CDROM interrupts enabled at game boot!
    int_flag = 0;
    mode = 0;
    filter_file = 0;
    filter_channel = 0;
    xa_muted = false;
    playing = false;
    reading = false;
    seeking = false;
    status_byte = 0x02;
    param_len = resp_len = resp_pos = 0;
    pending_irqs.clear();
    target_lba = current_lba = read_lba = 0;
    read_countdown = 0;
    data_len = data_pos = 0;
    data_ready = false;
    sectors_read = 0;
}

bool PsxCdrom::read_raw_sector(uint32_t lba, uint8_t out_sector[2352]) {
    if (!extents.empty()) return lba < total_sectors && read_folder_sector(lba, out_sector);
    if (!bin_file || lba >= total_sectors) return false;
    std::fseek(bin_file, (long)((uint64_t)lba * 2352ull), SEEK_SET);
    return std::fread(out_sector, 1, 2352, bin_file) == 2352;
}

bool PsxCdrom::read_file_bytes(uint32_t lba, uint32_t offset, uint8_t* dst, uint32_t len) {
    uint8_t sec[2352];
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur_off = offset + done;
        uint32_t cur_lba = lba + (cur_off / 2048u);
        uint32_t in_sec = cur_off % 2048u;
        uint32_t chunk = std::min(len - done, 2048u - in_sec);
        if (!read_raw_sector(cur_lba, sec)) return false;
        std::memcpy(dst + done, sec + 24 + in_sec, chunk);
        done += chunk;
    }
    return true;
}

void PsxCdrom::parse_iso9660() {
    iso_files.clear();
    uint8_t pvd[2352];
    if (!read_raw_sector(16, pvd)) return;
    if (std::memcmp(pvd + 24, "\x01" "CD001", 6) != 0) return;
    uint32_t root_lba  = psx_le32_read(pvd + 24 + 156 + 2);
    uint32_t root_size = psx_le32_read(pvd + 24 + 156 + 10);
    parse_iso_dir(root_lba, root_size, "\\");
}

void PsxCdrom::parse_iso_dir(uint32_t lba, uint32_t size, const std::string& prefix) {
    std::vector<uint8_t> data(size);
    if (!read_file_bytes(lba, 0, data.data(), size)) return;
    uint32_t off = 0;
    while (off < size) {
        uint8_t rec_len = data[off];
        if (rec_len == 0) {
            uint32_t next = ((off / 2048u) + 1u) * 2048u;
            if (next >= size) break;
            off = next;
            continue;
        }
        const uint8_t* rec = &data[off];
        off += rec_len;
        uint32_t f_lba = psx_le32_read(rec + 2);
        uint32_t f_size = psx_le32_read(rec + 10);
        uint8_t flags = rec[25];
        uint8_t name_len = rec[32];
        if (name_len == 1 && (rec[33] == 0 || rec[33] == 1)) continue;
        std::string name((const char*)(rec + 33), name_len);
        bool is_dir = (flags & 2) != 0;
        if (is_dir) {
            parse_iso_dir(f_lba, f_size, prefix + name + "\\");
        } else {
            iso_files.push_back({ prefix + name, f_lba, f_size });
        }
    }
}

bool PsxCdrom::find_iso_file(const std::string& raw_path, uint32_t& out_lba, uint32_t& out_size) const {
    std::string target = normalize_iso_path(raw_path);
    for (const auto& f : iso_files) {
        if (normalize_iso_path(f.iso_path) == target) {
            out_lba = f.lba;
            out_size = f.size;
            return true;
        }
    }
    return false;
}

void PsxCdrom::queue_irq(int32_t delay, uint8_t flag, const uint8_t* resp, uint8_t len) {
    PendingIrq p;
    p.countdown = delay;
    p.flag = flag;
    p.resp_len = len;
    if (resp && len) std::memcpy(p.resp, resp, len);
    pending_irqs.push_back(p);
}

void PsxCdrom::deliver_next_irq(PsxContext& ctx) {
    if (pending_irqs.empty()) return;
    if ((int_flag & 0x7u) != 0) return; // Wait until software acknowledges previous IRQ

    PendingIrq p = pending_irqs.front();
    pending_irqs.erase(pending_irqs.begin());
    std::memcpy(resp_fifo, p.resp, p.resp_len);
    resp_len = p.resp_len;
    resp_pos = 0;
    int_flag = (int_flag & ~0x7u) | (p.flag & 0x7u);
    // Suppress noisy per-IRQ logs during long runs; keep summary/commands
    if (ctx.trace_cd && sectors_read <= 5) {
        pal_log("[CDROM IRQ] deliver flag=INT%u resp_len=%u resp0=0x%02X int_en=0x%02X i_mask=0x%03X sr=0x%08X\n",
                p.flag, p.resp_len, p.resp_len ? p.resp[0] : 0, int_enable, ctx.i_mask, ctx.cop0[12]);
    }
    if ((int_flag & int_enable & 0x1Fu) != 0) {
        ctx.raise_irq(2);
    }
}

void PsxCdrom::deliver_next_sector(PsxContext& ctx) {
    if (!read_raw_sector(read_lba, raw_sector)) {
        reading = false;
        status_byte &= ~0x20u;
        return;
    }
    current_lba = read_lba;
    read_lba++;
    sectors_read++;

    const uint8_t* subhdr = raw_sector + 16; // file, channel, submode, coding
    bool is_audio = (subhdr[2] & 0x04u) != 0;
    bool is_rt    = (subhdr[2] & 0x40u) != 0;

    // CD-XA ADPCM playback routing
    if ((mode & 0x40u) && is_audio && is_rt) {
        bool filter_match = !(mode & 0x08u) ||
                            (subhdr[0] == filter_file && subhdr[1] == filter_channel);
        if (filter_match && !xa_muted && ctx.spu) {
            ctx.spu->push_xa_sector(subhdr, raw_sector + 24);
        }
        return; // XA audio sectors do NOT fire INT1 data ready
    }

    // Copy either whole sector (2340 bytes, bit 5 set) or user data (2048 bytes)
    if (mode & 0x20u) {
        std::memcpy(data_buf, raw_sector + 12, 2340);
        data_len = 2340;
    } else {
        std::memcpy(data_buf, raw_sector + 24, 2048);
        data_len = 2048;
    }
    // Update status/pos debug log when reading
    if (ctx.trace_cd && sectors_read <= 10) {
        pal_log("[CDROM SEC] cyc=%llu lba=%u mode=0x%02X len=%u hdr=%02X:%02X:%02X:%02X\n",
                (unsigned long long)ctx.cycles, current_lba, mode, data_len,
                raw_sector[12], raw_sector[13], raw_sector[14], raw_sector[15]);
    }
    data_pos = 0;
    data_ready = true;
    uint8_t st = status_byte;
    // Deliver INT1 cleanly without resetting read_countdown prematurely
    queue_irq(100, 1, &st, 1); // INT1: Data Ready
}

void PsxCdrom::tick(PsxContext& ctx, uint32_t cpu_cycles) {
    if (!pending_irqs.empty()) {
        pending_irqs.front().countdown -= (int32_t)cpu_cycles;
        if (pending_irqs.front().countdown <= 0 && (int_flag & 0x7u) == 0) {
            deliver_next_irq(ctx);
        }
    }

    if (reading) {
        // Real PS1 CD-ROM never overwrites the sector buffer while an IRQ is pending.
        if (!pending_irqs.empty() || (int_flag & 0x7u) != 0) {
            return;
        }
        // Double speed (bit 7): ~225792 cycles/sector; Single speed: ~451584
        int32_t sector_period = (mode & 0x80u) ? 225792 : 451584;
        read_countdown -= (int32_t)cpu_cycles;
        if (read_countdown <= 0) {
            read_countdown = sector_period;
            deliver_next_sector(ctx);
        }
    }
}

void PsxCdrom::exec_command(PsxContext& ctx, uint8_t cmd) {
    if (ctx.native_loading && ++commands_seen <= 64u) {
        pal_log("[CD] still reaching the drive: command 0x%02X lba=%u pc=0x%08X ra=0x%08X module=%s\n", cmd,
                target_lba, ctx.pc, ctx.r[31], ctx.active_module ? ctx.active_module->name : "none");
    }
    if (ctx.trace_cd) {
        pal_log("[CDROM] cmd=0x%02X params=%u (lba=%u mode=0x%02X)\n",
                cmd, param_len, target_lba, mode);
    }

    uint8_t st = status_byte;
    switch (cmd) {
        case 0x01u: // Getstat
            queue_irq(2000, 3, &st, 1);
            break;
        case 0x02u: // Setloc(mm, ss, ff)
            if (param_len >= 3) {
                target_lba = msf_to_lba(bcd_to_bin(param_fifo[0]),
                                        bcd_to_bin(param_fifo[1]),
                                        bcd_to_bin(param_fifo[2]));
                if (ctx.trace_cd) pal_log("[CDROM Setloc] lba=%u\n", target_lba);
            }
            queue_irq(2000, 3, &st, 1);
            break;
        case 0x06u: // ReadN
        case 0x1Bu: // ReadS
            status_byte = 0x22u; // Reading + Motor ON
            read_lba = target_lba;
            reading = true;
            read_countdown = (mode & 0x80u) ? 60000 : 120000;
            queue_irq(2000, 3, &status_byte, 1);
            break;
        case 0x08u: // Stop
            reading = false;
            status_byte = 0x00u;
            queue_irq(2000, 3, &st, 1);
            queue_irq(8000, 2, &status_byte, 1);
            break;
        case 0x09u: // Pause
            reading = false;
            status_byte = 0x02u;
            queue_irq(2000, 3, &st, 1);
            queue_irq(8000, 2, &status_byte, 1);
            break;
        case 0x0Au: // Init (preserve host-side int_enable and index!)
            reading = false;
            playing = false;
            seeking = false;
            xa_muted = false;
            mode = 0x20u; // Default 2340/sector? No, standard Init clears mode to 0x20 or 0x00
            status_byte = 0x02u;
            data_pos = data_len = 0;
            data_ready = false;
            pending_irqs.clear();
            queue_irq(2000, 3, &status_byte, 1);
            queue_irq(8000, 2, &status_byte, 1);
            break;
        case 0x0Bu: // Mute
            xa_muted = true;
            queue_irq(2000, 3, &st, 1);
            break;
        case 0x0Cu: // Demute
            xa_muted = false;
            queue_irq(2000, 3, &st, 1);
            break;
        case 0x0Du: // Setfilter(file, chan)
            if (param_len >= 2) {
                filter_file = param_fifo[0];
                filter_channel = param_fifo[1];
            }
            queue_irq(2000, 3, &st, 1);
            break;
        case 0x0Eu: // Setmode
            if (param_len >= 1) mode = param_fifo[0];
            queue_irq(2000, 3, &st, 1);
            break;
        case 0x10u: { // GetlocL
            uint8_t resp[8] = {};
            std::memcpy(resp, raw_sector + 12, 8);
            queue_irq(2000, 3, resp, 8);
            break;
        }
        case 0x11u: { // GetlocP
            uint8_t m, s, f;
            lba_to_msf(current_lba, m, s, f);
            uint8_t resp[8] = {
                0x01, 0x01,
                bin_to_bcd(m), bin_to_bcd(s), bin_to_bcd(f),
                bin_to_bcd(m), bin_to_bcd(s), bin_to_bcd(f)
            };
            queue_irq(2000, 3, resp, 8);
            break;
        }
        case 0x13u: { // GetTN
            uint8_t resp[3] = { status_byte, 0x01, 0x01 };
            queue_irq(2000, 3, resp, 3);
            break;
        }
        case 0x14u: { // GetTD(track)
            uint8_t m, s, f;
            if (param_len >= 1 && param_fifo[0] == 0) lba_to_msf(total_sectors, m, s, f);
            else { m = 0; s = 2; f = 0; }
            uint8_t resp[3] = { status_byte, bin_to_bcd(m), bin_to_bcd(s) };
            queue_irq(2000, 3, resp, 3);
            break;
        }
        case 0x15u: // SeekL
        case 0x16u: // SeekP
            current_lba = target_lba;
            read_lba = target_lba;
            status_byte = 0x02u;
            queue_irq(2000, 3, &st, 1);
            queue_irq(6000, 2, &status_byte, 1);
            break;
        case 0x19u: { // Test
            uint8_t sub = (param_len >= 1) ? param_fifo[0] : 0;
            if (sub == 0x20u) {
                uint8_t ver[4] = { 0x95, 0x05, 0x16, 0xC1 };
                queue_irq(2000, 3, ver, 4);
            } else {
                uint8_t z = 0;
                queue_irq(2000, 3, &z, 1);
            }
            break;
        }
        case 0x1Au: { // GetID (Licensed SCEA disc)
            queue_irq(2000, 3, &status_byte, 1);
            uint8_t id[8] = { 0x02, 0x00, 0x20, 0x00, 'S', 'C', 'E', 'A' };
            queue_irq(6000, 2, id, 8);
            break;
        }
        case 0x1Eu: // ReadTOC
            queue_irq(2000, 3, &status_byte, 1);
            queue_irq(6000, 2, &status_byte, 1);
            break;
        default:
            queue_irq(2000, 3, &status_byte, 1);
            break;
    }
    param_len = 0;
}

uint8_t PsxCdrom::read_reg(PsxContext& ctx, uint32_t phys) {
    (void)ctx;
    uint32_t off = phys & 3u;
    if (off == 0) {
        uint8_t st = index & 3u;
        if (param_len == 0) st |= 0x08u; // Param FIFO empty
        if (param_len < 16) st |= 0x10u; // Param FIFO not full
        if (resp_pos < resp_len) st |= 0x20u; // Response FIFO not empty
        if (data_ready && data_pos < data_len) st |= 0x40u; // Data FIFO not empty
        if (!pending_irqs.empty()) st |= 0x80u; // Busy
        return st;
    }
    if (off == 1) {
        if (resp_pos < resp_len) return resp_fifo[resp_pos++];
        return 0;
    }
    if (off == 2) {
        if (data_ready && data_pos < data_len) return data_buf[data_pos++];
        return 0;
    }
    if (off == 3) {
        if (index == 0 || index == 2) return (uint8_t)(int_enable | 0xE0u);
        return (uint8_t)(int_flag | 0xE0u);
    }
    return 0;
}

void PsxCdrom::write_reg(PsxContext& ctx, uint32_t phys, uint8_t val) {
    uint32_t off = phys & 3u;
    if (off == 0) {
        index = val & 3u;
        return;
    }
    if (index == 0) {
        if (off == 1) exec_command(ctx, val);
        else if (off == 2) {
            if (param_len < 16) param_fifo[param_len++] = val;
        } else if (off == 3) {
            // Request register (bit 7 = BFRD want data).
            // Real PS1 hardware: BFRD=0 resets read pointer / disables output latch,
            // it MUST NOT erase the current sector buffer before BFRD=1 is written!
            if ((val & 0x80u) == 0) {
                data_pos = 0;
            } else if (data_len > 0) {
                data_ready = true;
            }
        }
    } else if (index == 1) {
        if (off == 2) {
            int_enable = val & 0x1Fu;
        } else if (off == 3) {
            int_flag &= (uint8_t)~(val & 0x1Fu);
            if (val & 0x40u) param_len = 0;
        }
    } else if (ctx.trace_cd) {
        pal_log("[CDROM] write idx=%u off=%u val=0x%02X\n", index, off, val);
    }
}

void PsxCdrom::dma_read(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr) {
    (void)chcr;
    if (ctx.trace_cd && sectors_read <= 5) {
        pal_log("[CDROM DMA3] madr=0x%08X bcr=0x%08X chcr=0x%08X data_len=%u data_pos=%u ready=%d\n",
                madr, bcr, chcr, data_len, data_pos, (int)data_ready);
    }
    uint32_t bs = bcr & 0xFFFFu;
    uint32_t ba = (bcr >> 16) & 0xFFFFu;
    uint32_t words = (ba == 0) ? bs : bs * ba;
    uint32_t addr = madr & 0x001FFFFCu;
    for (uint32_t i = 0; i < words; ++i) {
        uint8_t b0 = (data_ready && data_pos < data_len) ? data_buf[data_pos++] : 0;
        uint8_t b1 = (data_ready && data_pos < data_len) ? data_buf[data_pos++] : 0;
        uint8_t b2 = (data_ready && data_pos < data_len) ? data_buf[data_pos++] : 0;
        uint8_t b3 = (data_ready && data_pos < data_len) ? data_buf[data_pos++] : 0;
        uint32_t w = (uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16) | ((uint32_t)b3 << 24);
        psx_le32_write(&ctx.ram[addr], w);
        if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_invalidate_word(addr >> 2);
        addr = (addr + 4u) & 0x001FFFFCu;
    }
    // Note: if libcd only DMA'd 512 words (2048B) out of 2340B, libcd writes BFRD=0 right after.
    if (data_pos >= data_len) {
        data_ready = false;
    }
}

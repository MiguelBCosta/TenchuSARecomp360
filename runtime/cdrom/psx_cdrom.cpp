#include "cdrom/psx_cdrom.h"
#include "cpu/psx_mem.h"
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

#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// The game disc as files and sectors. There is no CD-ROM drive: the game's loaders, its CD
// library, the XA player and the movie reader (runtime/mods/native_*.cpp) read from here.

struct PsxIsoFile {
    std::string iso_path; // Normalized uppercase e.g. "\TENCHU\MENU.EXE;1"
    uint32_t lba = 0;
    uint32_t size = 0;
};

// One run of sectors in an extracted game folder (see tools/extract_folder.py).
struct PsxDiscExtent {
    uint32_t lba = 0, sectors = 0;
    uint32_t first = 0;   // first sector inside the file
    char kind = 'D';      // 'D' plain 2048-byte data; 'R'/'S' whole 2352-byte sectors
    std::string path;
    FILE* file = nullptr; // opened on first use
};

struct PsxCdrom {
    FILE* bin_file = nullptr;
    std::vector<PsxDiscExtent> extents; // non-empty when playing from a folder
    uint32_t ext_hint = 0;
    uint32_t total_sectors = 0;
    std::vector<PsxIsoFile> iso_files;

    // Accepts a .bin image, an extracted folder, or that folder's disc.toc.
    bool open_disc(const std::string& path);
    bool open_bin(const std::string& path);
    bool open_folder(const std::string& toc_path);
    void close_bin();
    bool find_iso_file(const std::string& raw_path, uint32_t& out_lba, uint32_t& out_size) const;
    bool read_file_bytes(uint32_t lba, uint32_t offset, uint8_t* dst, uint32_t len);
    bool read_raw_sector(uint32_t lba, uint8_t out_sector[2352]);

private:
    bool read_folder_sector(uint32_t lba, uint8_t out_sector[2352]);
    void parse_iso9660();
    void parse_iso_dir(uint32_t lba, uint32_t size, const std::string& prefix);
};

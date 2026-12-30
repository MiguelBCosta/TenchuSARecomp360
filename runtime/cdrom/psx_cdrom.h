#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct PsxContext;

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

    // Registers
    uint8_t index = 0;
    uint8_t int_enable = 0;
    uint8_t int_flag = 0;
    uint8_t mode = 0;
    uint8_t filter_file = 0;
    uint8_t filter_channel = 0;
    bool    xa_muted = false;
    bool    playing = false;
    bool    reading = false;
    bool    seeking = false;
    uint8_t status_byte = 0x02; // Motor ON

    // FIFOs
    uint8_t param_fifo[16] = {};
    uint8_t param_len = 0;
    uint8_t resp_fifo[16] = {};
    uint8_t resp_len = 0;
    uint8_t resp_pos = 0;

    // Pending interrupt queue (for accurate async delivery to libcd)
    struct PendingIrq {
        int32_t countdown = 0;
        uint8_t flag = 0;
        uint8_t resp[8] = {};
        uint8_t resp_len = 0;
    };
    std::vector<PendingIrq> pending_irqs;

    // Current position & sector buffer
    uint32_t target_lba = 0;
    uint32_t current_lba = 0;
    uint32_t read_lba = 0;
    int32_t  read_countdown = 0;
    uint8_t  raw_sector[2352] = {};
    uint8_t  data_buf[2352] = {};
    uint32_t data_len = 0;
    uint32_t data_pos = 0;
    bool     data_ready = false;

    uint64_t sectors_read = 0;
    uint32_t commands_seen = 0; // commands that reached the emulated drive

    // Accepts a .bin image, an extracted folder, or that folder's disc.toc.
    bool open_disc(const std::string& path);
    bool open_bin(const std::string& path);
    bool open_folder(const std::string& toc_path);
    void close_bin();
    void reset();
    bool find_iso_file(const std::string& raw_path, uint32_t& out_lba, uint32_t& out_size) const;
    bool read_file_bytes(uint32_t lba, uint32_t offset, uint8_t* dst, uint32_t len);
    bool read_raw_sector(uint32_t lba, uint8_t out_sector[2352]);

    void tick(PsxContext& ctx, uint32_t cpu_cycles);
    uint8_t read_reg(PsxContext& ctx, uint32_t phys);
    void write_reg(PsxContext& ctx, uint32_t phys, uint8_t val);
    void dma_read(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr);

private:
    bool read_folder_sector(uint32_t lba, uint8_t out_sector[2352]);
    void parse_iso9660();
    void parse_iso_dir(uint32_t lba, uint32_t size, const std::string& prefix);
    void exec_command(PsxContext& ctx, uint8_t cmd);
    void queue_irq(int32_t delay, uint8_t flag, const uint8_t* resp, uint8_t len);
    void deliver_next_irq(PsxContext& ctx);
    void deliver_next_sector(PsxContext& ctx);
};

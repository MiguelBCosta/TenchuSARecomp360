#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Standard PlayStation 1 Memory Card (128 KB = 16 blocks x 8 KB = 1024 sectors x 128 B).
// Backed by a standard .mcr image file on PC and Xbox 360 storage (hdd:/, usb:/, game:/).
struct PsxMemCardSlot {
    static constexpr size_t CARD_SIZE = 128 * 1024;
    static constexpr size_t SECTOR_SIZE = 128;
    static constexpr size_t SECTOR_COUNT = CARD_SIZE / SECTOR_SIZE; // 1024
    static constexpr size_t BLOCK_COUNT = 16;
    static constexpr size_t SECTORS_PER_BLOCK = 64;

    uint8_t data[CARD_SIZE] = {};
    bool present = false;
    bool dirty = false;
    std::string path;

    void format_blank();
    bool has_valid_header() const;
    bool load(const std::string& file_path);
    bool save();
    bool read_sector(uint32_t sector, uint8_t out[128]) const;
    bool write_sector(uint32_t sector, const uint8_t in[128]);

    uint8_t* dir_frame(uint32_t block);              // block 1..15
    const uint8_t* dir_frame(uint32_t block) const;  // block 1..15
    void update_dir_checksum(uint32_t block);
};

struct PsxMemCard {
    PsxMemCardSlot slots[2]; // 0 = Slot 1 (bu00: / SwCARD), 1 = Slot 2 (bu10: / HwCARD)
    bool enabled = true;

    void reset();
    bool init(const std::string& slot0_path, const std::string& slot1_path, bool create_if_missing = true);
    void shutdown();

    PsxMemCardSlot& slot(uint32_t chan) { return slots[chan & 1u]; }
    const PsxMemCardSlot& slot(uint32_t chan) const { return slots[chan & 1u]; }
};

uint8_t psx_memcard_checksum(const uint8_t* sector);

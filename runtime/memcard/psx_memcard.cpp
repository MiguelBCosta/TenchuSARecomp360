#include "memcard/psx_memcard.h"
#include "platform/pal.h"

#include <cstdio>
#include <cstring>

uint8_t psx_memcard_checksum(const uint8_t* sector) {
    uint8_t x = 0;
    for (int i = 0; i < 127; ++i) {
        x ^= sector[i];
    }
    return x;
}

void PsxMemCardSlot::format_blank() {
    std::memset(data, 0, sizeof(data));

    // Block 0, Frame 0: card header ("MC", zeros, XOR checksum 0x0E at byte 127).
    data[0] = 'M';
    data[1] = 'C';
    data[127] = psx_memcard_checksum(data);

    // Block 0, Frames 1..15: directory entries (free block state 0xA0 + XOR checksum).
    for (uint32_t b = 1; b < BLOCK_COUNT; ++b) {
        uint8_t* f = data + b * SECTOR_SIZE;
        std::memset(f, 0, SECTOR_SIZE);
        f[0] = 0xA0; // Free block (freshly formatted)
        f[127] = psx_memcard_checksum(f);
    }

    // Block 0, Frames 16..35: broken sector list (no broken sectors -> sector field 0xFFFFFFFF).
    for (uint32_t s = 16; s < 36; ++s) {
        uint8_t* f = data + s * SECTOR_SIZE;
        std::memset(f, 0, SECTOR_SIZE);
        f[0] = 0xFF; f[1] = 0xFF; f[2] = 0xFF; f[3] = 0xFF;
        f[127] = psx_memcard_checksum(f);
    }

    // Block 0, Frames 36..55: broken sector replacement data (filled with 0xFF).
    std::memset(data + 36 * SECTOR_SIZE, 0xFF, 20 * SECTOR_SIZE);
    // Block 0, Frames 56..62: unused frames (0xFF).
    std::memset(data + 56 * SECTOR_SIZE, 0xFF, 7 * SECTOR_SIZE);
    // Block 0, Frame 63: write test frame (0x00 data, checksum 0x00).
    std::memset(data + 63 * SECTOR_SIZE, 0x00, SECTOR_SIZE);

    dirty = true;
}

bool PsxMemCardSlot::has_valid_header() const {
    return data[0] == 'M' && data[1] == 'C';
}

bool PsxMemCardSlot::load(const std::string& file_path) {
    path = file_path;
    present = false;
    dirty = false;

    if (file_path.empty()) return false;

    FILE* f = std::fopen(file_path.c_str(), "rb");
    if (!f) {
        return false;
    }
    size_t got = std::fread(data, 1, sizeof(data), f);
    std::fclose(f);

    if (got != sizeof(data) || !has_valid_header()) {
        return false;
    }
    present = true;
    return true;
}

bool PsxMemCardSlot::save() {
    if (path.empty()) return false;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        pal_log("[MEMCARD] Failed to open '%s' for writing\n", path.c_str());
        return false;
    }
    const size_t wrote = std::fwrite(data, 1, sizeof(data), f);
    std::fflush(f);
    std::fclose(f);
    if (wrote != sizeof(data)) {
        pal_log("[MEMCARD] Short write to '%s' (%zu/%zu bytes)\n", path.c_str(), wrote, sizeof(data));
        return false;
    }
    pal_storage_flush();
    dirty = false;
    return true;
}

bool PsxMemCardSlot::read_sector(uint32_t sector, uint8_t out[128]) const {
    if (!present || sector >= SECTOR_COUNT) return false;
    std::memcpy(out, data + sector * SECTOR_SIZE, SECTOR_SIZE);
    return true;
}

bool PsxMemCardSlot::write_sector(uint32_t sector, const uint8_t in[128]) {
    if (!present || sector >= SECTOR_COUNT) return false;
    std::memcpy(data + sector * SECTOR_SIZE, in, SECTOR_SIZE);
    dirty = true;
    return true;
}

uint8_t* PsxMemCardSlot::dir_frame(uint32_t block) {
    if (block < 1 || block >= BLOCK_COUNT) return nullptr;
    return data + block * SECTOR_SIZE;
}

const uint8_t* PsxMemCardSlot::dir_frame(uint32_t block) const {
    if (block < 1 || block >= BLOCK_COUNT) return nullptr;
    return data + block * SECTOR_SIZE;
}

void PsxMemCardSlot::update_dir_checksum(uint32_t block) {
    uint8_t* f = dir_frame(block);
    if (!f) return;
    f[127] = psx_memcard_checksum(f);
    dirty = true;
}

void PsxMemCard::reset() {
    for (auto& s : slots) {
        std::memset(s.data, 0, sizeof(s.data));
        s.present = false;
        s.dirty = false;
        s.path.clear();
    }
    enabled = true;
}

bool PsxMemCard::init(const std::string& slot0_path, const std::string& slot1_path, bool create_if_missing) {
    reset();
    const std::string paths[2] = { slot0_path, slot1_path };
    bool any = false;
    for (int i = 0; i < 2; ++i) {
        if (paths[i].empty()) {
            slots[i].present = false;
            continue;
        }
        slots[i].path = paths[i];
        if (slots[i].load(paths[i])) {
            pal_log("[MEMCARD] Slot %d loaded: %s (128 KB PS1 .mcr)\n", i + 1, paths[i].c_str());
            any = true;
        } else if (create_if_missing) {
            slots[i].format_blank();
            slots[i].present = true;
            if (slots[i].save()) {
                pal_log("[MEMCARD] Slot %d created & formatted: %s (128 KB PS1 .mcr)\n", i + 1, paths[i].c_str());
            } else {
                // Still keep card present in RAM even if disk is read-only.
                pal_log("[MEMCARD] Slot %d created in RAM (disk write failed): %s\n", i + 1, paths[i].c_str());
            }
            any = true;
        } else {
            slots[i].present = false;
        }
    }
    enabled = any;
    return any;
}

void PsxMemCard::shutdown() {
    for (auto& s : slots) {
        if (s.present && s.dirty) {
            s.save();
        }
    }
}

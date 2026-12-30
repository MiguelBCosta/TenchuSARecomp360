#pragma once

#include <cstdint>

struct PsxContext;

struct PsxTimers {
    uint32_t counter[3] = {};
    uint32_t mode[3] = {};
    uint32_t target[3] = {};
    uint32_t sub_accum[3] = {};

    void tick(PsxContext& ctx, uint32_t cpu_cycles);
    uint32_t read_reg(uint32_t phys);
    void write_reg(uint32_t phys, uint32_t val);
};

// The controller as the host reads it (runtime/mods/native_pad.cpp hands it to the game).
struct PsxPad {
    uint16_t buttons = 0; // active HIGH
};

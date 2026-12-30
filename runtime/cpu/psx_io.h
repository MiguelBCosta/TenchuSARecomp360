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

    // Vibration: the two motor bytes the game keeps in its own memory (PadSetAct), and the
    // last frame it asked about the controller.
    uint32_t act_addr = 0;
    uint32_t polled_frame = 0;
    uint8_t rumble_small = 0, rumble_large = 0; // as last sent to the host

    // DualShock meaning: byte 0 bit 0 switches the small motor, byte 1 is the large motor's
    // speed. The motors stop if the game has not looked at the controller for half a second
    // (loading screens), so a value can never stay stuck.
    void motors(uint32_t frame, uint8_t act0, uint8_t act1, uint8_t& small, uint8_t& large) const {
        const bool alive = act_addr != 0u && frame - polled_frame < 30u;
        small = alive ? (uint8_t)(act0 & 1u) : 0u;
        large = alive ? act1 : 0u;
    }
};

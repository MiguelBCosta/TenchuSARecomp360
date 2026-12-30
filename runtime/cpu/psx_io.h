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

struct PsxPad {
    uint16_t tx_data = 0;
    uint16_t stat = 0x0005u; // TX ready + TX finished
    uint16_t mode = 0;
    uint16_t ctrl = 0;
    uint16_t baud = 0;
    uint8_t rx_fifo[8] = {};
    uint8_t rx_len = 0;
    uint8_t rx_pos = 0;
    uint8_t state = 0;
    uint8_t dev_sel = 0;
    uint8_t ack_countdown = 0;
    int32_t irq_countdown = 0;
    bool irq_pending = false;
    uint16_t buttons = 0; // active HIGH

    void tick(PsxContext& ctx, uint32_t cpu_cycles);
    uint8_t read_data();
    void write_data(PsxContext& ctx, uint8_t val);
    uint32_t read_reg(uint32_t phys, int width);
    void write_reg(PsxContext& ctx, uint32_t phys, uint32_t val, int width);
};

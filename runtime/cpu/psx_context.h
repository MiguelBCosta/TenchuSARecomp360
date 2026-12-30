#pragma once

#include <cstdint>
#include <cstddef>

struct PsxContext;
using PsxFuncPtr = void (*)(PsxContext&);

struct PsxFuncEntry {
    uint32_t addr;
    PsxFuncPtr fn;
};

struct PsxModule {
    const char* name;
    uint32_t pc0;
    uint32_t gp0;
    uint32_t text_addr;
    uint32_t text_size;
    uint32_t sp_base;
    uint32_t sp_off;
    const PsxFuncEntry* entries;
    uint32_t entry_count;

    PsxFuncPtr lookup(uint32_t addr) const;
};

struct PsxGpu;
struct PsxGte;
struct PsxPgxp;
struct PsxCdrom;
struct PsxMdec;
struct PsxSpu;
struct PsxBios;
struct PsxTimers;
struct PsxPad;
struct PsxPal;
struct PsxMemCard;

struct PsxDmaChannel {
    uint32_t madr = 0;
    uint32_t bcr = 0;
    uint32_t chcr = 0;
};

struct PsxContext {
    // CPU Registers
    uint32_t r[32] = {};
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint32_t pc = 0;
    uint32_t cop0[32] = {};

    // Memory (ALWAYS stored in Little-Endian byte order, even on Big-Endian Xbox 360!)
    // 4 MB total: 0..2 MB vanilla PS1 RAM, 2..4 MB optional extended RAM for GPU packet buffers.
    uint8_t ram[4 * 1024 * 1024] = {};
    uint8_t scratchpad[1024] = {};
    bool ext_ram_enabled = false;
    bool native_loading = true;      // read game files directly instead of emulating the drive
    uint64_t native_bytes_loaded = 0;

    // Interrupt & DMA state
    uint32_t i_stat = 0;
    uint32_t i_mask = 0;
    uint32_t dpcr = 0x07654321u;
    uint32_t dicr = 0;
    PsxDmaChannel dma[7];

    // Timing & frame tracking
    uint64_t cycles = 0;
    int32_t vblank_countdown = 564480; // ~33.8688 MHz / 60 Hz
    int32_t irq_check_countdown = 512;
    uint32_t frame_count = 0;
    uint32_t in_interrupt = 0;
    uint32_t interrupt_depth = 0;

    // Execution control
    const PsxModule* active_module = nullptr;
    const PsxModule* resident_module = nullptr; // RUN.EXE at 0x80110000
    const PsxModule* pending_module = nullptr;
    uint32_t pending_pc = 0;
    uint32_t pending_sp = 0;
    uint32_t pending_gp = 0;
    uint32_t pending_a0 = 0;
    uint32_t pending_a1 = 0;
    bool module_switch_requested = false;
    bool stop_requested = false;
    bool longjmp_requested = false;
    uint32_t longjmp_target = 0;
    uint32_t target_frames = 0; // 0 = unlimited

    // Subsystems
    PsxGpu* gpu = nullptr;
    PsxGte* gte = nullptr;
    PsxPgxp* pgxp = nullptr;
    PsxCdrom* cdrom = nullptr;
    PsxMdec* mdec = nullptr;
    PsxSpu* spu = nullptr;
    PsxBios* bios = nullptr;
    PsxTimers* timers = nullptr;
    PsxPad* pad = nullptr;
    PsxPal* pal = nullptr;
    PsxMemCard* memcard = nullptr;

    // Debug flags
    bool trace_bios = false;
    bool trace_cd = false;
    bool trace_gpu = false;
    bool trace_dispatch = false;

    // Methods implemented in psx_mem.cpp
    bool tick_cycles(uint32_t n);
    void dispatch(uint32_t addr);
    void raise_irq(uint32_t bit);
    bool irq_enabled() const {
        return (cop0[12] & 0x1u) != 0 && (cop0[12] & 0x400u) != 0;
    }
    bool need_unwind() const {
        return module_switch_requested || stop_requested || longjmp_requested;
    }
};

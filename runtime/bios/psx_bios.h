#pragma once

#include <cstdint>
#include <string>

struct PsxContext;
struct PsxModule;

struct PsxEvent {
    bool used = false;
    bool enabled = false;
    bool delivered = false;
    uint32_t class_id = 0;
    uint32_t spec = 0;
    uint32_t mode = 0; // 0x1000 = callback, 0x2000 = no callback (wait)
    uint32_t callback = 0;
};

struct PsxIrqNode {
    uint32_t next_ptr = 0;
    uint32_t func1 = 0; // check function (returns non-zero if handled)
    uint32_t func2 = 0; // handler function
    uint32_t pad = 0;
};

struct PsxFileHandle {
    bool used = false;
    bool is_memcard = false;
    bool mc_async = false;
    int mc_slot = 0;
    uint32_t mc_size = 0;
    uint32_t mc_pos = 0;
    uint8_t mc_head_block = 0;
    std::string mc_name;
    std::string iso_path;
    uint32_t lba = 0;
    uint32_t size = 0;
    uint32_t pos = 0;
};

struct PsxBios {
    static constexpr int MAX_EVENTS = 64;
    static constexpr int MAX_FILES = 16;

    PsxEvent events[MAX_EVENTS];
    uint32_t int_rp_head[4] = {}; // SysEnqIntRP priority queues (pointers in PS1 RAM)
    uint32_t rcnt_auto_clear[4] = {}; // ChangeClearRCnt flags
    uint32_t pad_auto_clear = 0;

    // Pad HLE buffers (from B0:12 InitPAD)
    uint32_t pad_buf1 = 0;
    uint32_t pad_len1 = 0;
    uint32_t pad_buf2 = 0;
    uint32_t pad_len2 = 0;
    bool pad_started = false;

    // Heap / Exit / Random
    uint32_t heap_base = 0;
    uint32_t heap_size = 0;
    uint32_t custom_exit_fn = 0;
    uint32_t rand_seed = 1;

    // Memory card probe / event scheduling
    bool card_probe_pending = false;
    int32_t card_probe_delay = 0;
    uint32_t card_probe_port = 0;
    bool card_events_started = false;

    // Memory card directory iteration (firstfile / nextfile)
    int card_find_slot = -1;
    int card_find_next_block = 0;
    std::string card_find_prefix;
    std::string card_find_pattern;
    uint32_t card_direntry_addr = 0;
    char card_direntry_name[20] = {};

    // Virtual filesystem (cdrom: files)
    PsxFileHandle files[MAX_FILES];
    std::string last_loaded_exe;

    // Registered modules for Exec (A0:43) switching
    const PsxModule* modules[8] = {};
    int module_count = 0;

    void reset();
    void register_module(const PsxModule* mod);
    void dispatch_bios_call(PsxContext& ctx, uint32_t vector);
    void handle_irq_dispatch(PsxContext& ctx, uint32_t irq_mask);
    void deliver_event(PsxContext& ctx, uint32_t class_id, uint32_t spec);
    void update_pad_buffers(PsxContext& ctx);
    uint32_t open_event(uint32_t class_id, uint32_t spec, uint32_t mode, uint32_t func);
    void schedule_card_probe(uint32_t port, int32_t delay_cycles);
    void tick_card_probe(PsxContext& ctx, uint32_t cyc);
    void deliver_card_events(PsxContext& ctx, uint32_t port, bool success, uint16_t fail_spec = 0x0100u);
};

// Called directly by recompiled code when jumping to 0xA0 / 0xB0 / 0xC0.
void psx_bios_call(PsxContext& ctx, uint32_t vector);

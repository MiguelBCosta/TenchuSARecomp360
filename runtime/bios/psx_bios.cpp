#include "bios/psx_bios.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "cpu/psx_io.h"
#include "gpu/psx_gpu.h"
#include "cdrom/psx_cdrom.h"
#include "memcard/psx_memcard.h"
#include "platform/pal.h"

#include <cctype>
#include <cstring>
#include <string>

static std::string read_psx_cstr(PsxContext& ctx, uint32_t addr, size_t max_len = 256) {
    std::string out;
    for (size_t i = 0; i < max_len; ++i) {
        uint8_t c = psx_read8(ctx, addr + (uint32_t)i);
        if (c == 0) break;
        out.push_back((char)c);
    }
    return out;
}

static void write_psx_cstr(PsxContext& ctx, uint32_t addr, const std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        psx_write8(ctx, addr + (uint32_t)i, (uint8_t)s[i]);
    }
    psx_write8(ctx, addr + (uint32_t)s.size(), 0);
}

void PsxBios::reset() {
    for (auto& e : events) e = PsxEvent{};
    for (auto& h : int_rp_head) h = 0;
    for (auto& c : rcnt_auto_clear) c = 0;
    for (auto& f : files) f = PsxFileHandle{};
    pad_auto_clear = 0;
    pad_buf1 = pad_len1 = 0;
    pad_buf2 = pad_len2 = 0;
    pad_started = false;
    heap_base = heap_size = 0;
    custom_exit_fn = 0;
    rand_seed = 1;
    card_probe_pending = false;
    card_probe_delay = 0;
    card_probe_port = 0;
    card_events_started = false;
    card_find_slot = -1;
    card_find_next_block = 0;
    card_find_prefix.clear();
    card_find_pattern.clear();
    card_direntry_addr = 0;
    std::memset(card_direntry_name, 0, sizeof(card_direntry_name));
    last_loaded_exe.clear();
}

static std::string mc_upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

static bool mc_parse_path(const std::string& raw, int& slot, std::string& file_name) {
    std::string up = mc_upper(raw);
    if (up.rfind("BU00:", 0) == 0 || up.rfind("BU01:", 0) == 0) slot = 0;
    else if (up.rfind("BU10:", 0) == 0 || up.rfind("BU11:", 0) == 0) slot = 1;
    else return false;
    file_name = raw.substr(5);
    // Strip any leading slashes or backslashes
    while (!file_name.empty() && (file_name[0] == '/' || file_name[0] == '\\')) {
        file_name.erase(file_name.begin());
    }
    return true;
}

static std::string mc_entry_name(const uint8_t* frame) {
    char buf[21] = {};
    std::memcpy(buf, frame + 10, 20);
    size_t len = 20;
    while (len > 0 && (buf[len - 1] == '\0' || buf[len - 1] == ' ')) len--;
    return std::string(buf, len);
}

static bool mc_wildcard_match(const std::string& pat, const std::string& name) {
    std::string p = mc_upper(pat), s = mc_upper(name);
    size_t pi = 0, si = 0, star = std::string::npos, match = 0;
    while (si < s.size()) {
        if (pi < p.size() && (p[pi] == '?' || p[pi] == s[si])) {
            pi++; si++;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            match = si;
        } else if (star != std::string::npos) {
            pi = star + 1;
            si = ++match;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') pi++;
    return pi == p.size();
}

static int mc_find_block(const PsxMemCardSlot& card, const std::string& name) {
    std::string target = mc_upper(name);
    for (int b = 1; b < (int)PsxMemCardSlot::BLOCK_COUNT; ++b) {
        const uint8_t* f = card.dir_frame((uint32_t)b);
        if (!f) continue;
        if (f[0] == 0x51 && mc_upper(mc_entry_name(f)) == target) {
            return b;
        }
    }
    return -1;
}

static int mc_alloc_free_block(PsxMemCardSlot& card) {
    for (int b = 1; b < (int)PsxMemCardSlot::BLOCK_COUNT; ++b) {
        uint8_t* f = card.dir_frame((uint32_t)b);
        if (!f) continue;
        if (f[0] == 0xA0 || f[0] == 0xA1 || f[0] == 0xA2 || f[0] == 0xA3) {
            return b;
        }
    }
    return -1;
}

static void mc_init_dir_frame(PsxMemCardSlot& card, int block, const std::string& name, uint32_t size, uint16_t next_block) {
    uint8_t* f = card.dir_frame((uint32_t)block);
    if (!f) return;
    std::memset(f, 0, 128);
    f[0] = 0x51; // In use: first/only block
    f[4] = (uint8_t)(size & 0xFFu);
    f[5] = (uint8_t)((size >> 8) & 0xFFu);
    f[6] = (uint8_t)((size >> 16) & 0xFFu);
    f[7] = (uint8_t)((size >> 24) & 0xFFu);
    f[8] = (uint8_t)(next_block & 0xFFu);
    f[9] = (uint8_t)((next_block >> 8) & 0xFFu);
    size_t nlen = (name.size() > 19) ? 19 : name.size();
    std::memcpy(f + 10, name.c_str(), nlen);
    for (size_t i = nlen; i < 20; ++i) f[10 + i] = ' ';
    card.update_dir_checksum((uint32_t)block);
}

static uint16_t mc_read_u16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void mc_write_u16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint32_t mc_read_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void mc_write_u32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void mc_fill_direntry(PsxContext& ctx, const PsxMemCardSlot& card, int block, uint32_t direntry_addr) {
    const uint8_t* f = card.dir_frame((uint32_t)block);
    if (!f) return;
    uint8_t de[40] = {};
    std::memcpy(de + 0, f + 10, 20);
    mc_write_u32(de + 20, 0u); // attr: normal file
    mc_write_u32(de + 24, mc_read_u32(f + 4)); // size
    mc_write_u32(de + 28, direntry_addr); // next = self
    mc_write_u32(de + 32, (uint32_t)block); // head = block index
    for (int i = 0; i < 40; ++i) {
        psx_write8(ctx, direntry_addr + (uint32_t)i, de[i]);
    }
}

static int mc_get_block_at_index(const PsxMemCardSlot& card, int head_block, uint32_t block_idx) {
    int cur = head_block;
    for (uint32_t i = 0; i < block_idx && cur > 0 && cur < (int)PsxMemCardSlot::BLOCK_COUNT; ++i) {
        const uint8_t* f = card.dir_frame((uint32_t)cur);
        if (!f) return -1;
        uint16_t nxt = mc_read_u16(f + 8);
        if (nxt == 0xFFFFu || nxt >= (PsxMemCardSlot::BLOCK_COUNT - 1u)) return -1;
        cur = (int)nxt + 1;
    }
    return cur;
}

static void mc_ensure_bu_device_table(PsxContext& ctx) {
    if (psx_read32(ctx, 0x0150u) != 0u) return;
    // Populate a minimal 1-entry "bu" BIOS device table entry in low RAM
    // so libmcrd's fn_8004AEF4 can locate and hook the "bu" firstfile entry.
    constexpr uint32_t kDevTableAddr = 0x00000900u;
    constexpr uint32_t kDevNameAddr  = 0x00000960u;
    for (uint32_t i = 0; i < 80u; ++i) {
        psx_write8(ctx, kDevTableAddr + i, 0u);
    }
    write_psx_cstr(ctx, kDevNameAddr, "bu");
    psx_write32(ctx, kDevTableAddr + 0u, 0x80000000u | kDevNameAddr);
    psx_write32(ctx, 0x0150u, 0x80000000u | kDevTableAddr);
    psx_write32(ctx, 0x0154u, 80u);
}

static int mc_count_free_blocks(const PsxMemCardSlot& card) {
    int count = 0;
    for (int b = 1; b < (int)PsxMemCardSlot::BLOCK_COUNT; ++b) {
        const uint8_t* f = card.dir_frame((uint32_t)b);
        if (!f) continue;
        if (f[0] == 0xA0 || f[0] == 0xA1 || f[0] == 0xA2 || f[0] == 0xA3) {
            count++;
        }
    }
    return count;
}

void PsxBios::schedule_card_probe(uint32_t port, int32_t delay_cycles) {
    card_probe_pending = true;
    card_probe_port = port & 1u;
    card_probe_delay = delay_cycles;
}

void PsxBios::deliver_card_events(PsxContext& ctx, uint32_t port, bool success, uint16_t fail_spec) {
    (void)port;
    const uint16_t spec = success ? 0x0004u : fail_spec;
    deliver_event(ctx, 0xF4000001u, spec); // SwCARD
    deliver_event(ctx, 0xF0000011u, spec); // HwCARD
}

void PsxBios::tick_card_probe(PsxContext& ctx, uint32_t cyc) {
    if (!card_probe_pending) return;
    card_probe_delay -= (int32_t)cyc;
    if (card_probe_delay > 0) return;
    card_probe_pending = false;
    const bool present = (ctx.memcard && ctx.memcard->slot(card_probe_port).present);
    deliver_card_events(ctx, card_probe_port, present, 0x0100u);
}

void PsxBios::register_module(const PsxModule* mod) {
    if (mod && module_count < 8) {
        modules[module_count++] = mod;
    }
}

uint32_t PsxBios::open_event(uint32_t class_id, uint32_t spec, uint32_t mode, uint32_t func) {
    for (int i = 0; i < MAX_EVENTS; ++i) {
        if (!events[i].used) {
            events[i].used = true;
            events[i].enabled = false;
            events[i].delivered = false;
            events[i].class_id = class_id;
            events[i].spec = spec;
            events[i].mode = mode;
            events[i].callback = func;
            return 0xF1000000u | (uint32_t)i;
        }
    }
    return 0xFFFFFFFFu;
}

void PsxBios::deliver_event(PsxContext& ctx, uint32_t class_id, uint32_t spec) {
    for (int i = 0; i < MAX_EVENTS; ++i) {
        PsxEvent& ev = events[i];
        if (!ev.used || !ev.enabled) continue;
        if (ev.class_id != class_id || ev.spec != spec) continue;

        if (ev.mode == 0x1000u && ev.callback != 0) {
            // Save volatile regs and invoke callback
            uint32_t saved_r[32];
            std::memcpy(saved_r, ctx.r, sizeof(saved_r));
            uint32_t saved_pc = ctx.pc;
            uint32_t saved_hi = ctx.hi, saved_lo = ctx.lo;

            ctx.r[31] = 0xFFFF0000u;
            ctx.dispatch(ev.callback);

            std::memcpy(ctx.r, saved_r, sizeof(saved_r));
            ctx.pc = saved_pc;
            ctx.hi = saved_hi;
            ctx.lo = saved_lo;
        } else {
            ev.delivered = true;
        }
    }
}

void PsxBios::update_pad_buffers(PsxContext& ctx) {
    if (!pad_started || !ctx.pad) return;
    uint16_t raw = (uint16_t)~ctx.pad->buttons; // Active LOW
    if (pad_buf1 && pad_len1 >= 4) {
        psx_write8(ctx, pad_buf1 + 0, 0x00u); // Status OK
        psx_write8(ctx, pad_buf1 + 1, 0x41u); // Digital controller (16-bit buttons)
        psx_write8(ctx, pad_buf1 + 2, (uint8_t)(raw & 0xFFu));
        psx_write8(ctx, pad_buf1 + 3, (uint8_t)(raw >> 8));
    }
    if (pad_buf2 && pad_len2 >= 4) {
        psx_write8(ctx, pad_buf2 + 0, 0xFFu); // Slot 2 disconnected
    }
}

void PsxBios::handle_irq_dispatch(PsxContext& ctx, uint32_t irq_mask) {
    if (ctx.trace_cd && (irq_mask & 4u)) {
        static uint32_t cd_irq_log = 0;
        if (++cd_irq_log <= 5) {
            pal_log("[IRQ] dispatching CDROM irq_mask=0x%X heads=[%08X %08X %08X %08X]\n",
                    irq_mask, int_rp_head[0], int_rp_head[1], int_rp_head[2], int_rp_head[3]);
        }
    }
    // Save full CPU register state (as PS1 exception handler does)
    uint32_t saved_r[32];
    std::memcpy(saved_r, ctx.r, sizeof(saved_r));
    uint32_t saved_pc = ctx.pc;
    uint32_t saved_hi = ctx.hi, saved_lo = ctx.lo;
    uint32_t saved_sr = ctx.cop0[12];

    // Temporarily mask nested interrupts while running SysEnqIntRP handlers
    ctx.cop0[12] &= ~0x05u;

    for (int pri = 0; pri < 4; ++pri) {
        uint32_t node = int_rp_head[pri];
        int guard = 0;
        while (node != 0 && guard++ < 32) {
            uint32_t next = psx_read32(ctx, node + 0);
            uint32_t func2 = psx_read32(ctx, node + 4); // handler (called if func1 returns != 0)
            uint32_t func1 = psx_read32(ctx, node + 8); // verifier (called first!)
            static uint32_t irq_dbg = 0;
            if (ctx.trace_cd && (irq_mask & 4u) && ++irq_dbg <= 5) {
                pal_log("[IRQ node] pri=%d node=0x%08X func1=0x%08X func2=0x%08X\n", pri, node, func1, func2);
            }
            bool run_func2 = (func1 == 0);
            if (func1 != 0) {
                ctx.r[31] = 0xFFFF0000u;
                ctx.dispatch(func1);
                if (ctx.need_unwind()) break;
                run_func2 = (ctx.r[2] != 0);
            }
            if (run_func2 && func2 != 0) {
                ctx.r[31] = 0xFFFF0000u;
                ctx.dispatch(func2);
                if (ctx.need_unwind()) break;
            }
            node = next;
        }
        if (ctx.need_unwind()) break;
    }

    // PsyQ ResetCallback() installs a master IRQ dispatcher via B0:19 SetCustomExitFromException(jmp_buf).
    // At saved_ra+8 lies `jal irq_dispatcher` (e.g. 0x80039240 in SLUS_007.06).
    if (custom_exit_fn != 0 && (ctx.i_stat & ctx.i_mask) != 0 && !ctx.need_unwind()) {
        uint32_t saved_ra_jb = psx_read32(ctx, custom_exit_fn + 0);
        uint32_t saved_sp_jb = psx_read32(ctx, custom_exit_fn + 4);
        uint32_t saved_gp_jb = psx_read32(ctx, custom_exit_fn + 44);
        uint32_t jal_pc = saved_ra_jb + 8u;
        uint32_t w = psx_read32(ctx, jal_pc);
        if ((w >> 26) == 3u) { // jal target
            uint32_t irq_fn = ((jal_pc + 4u) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
            if (saved_sp_jb != 0) ctx.r[29] = saved_sp_jb;
            ctx.r[28] = saved_gp_jb;
            ctx.r[31] = 0xFFFF0000u;
            ctx.dispatch(irq_fn);
        }
    }

    // Deliver Root Counter events if auto-clear configured
    for (int i = 0; i < 4; ++i) {
        uint32_t bit = (i == 3) ? 0u : (uint32_t)(4 + i);
        if (irq_mask & (1u << bit)) {
            if (rcnt_auto_clear[i]) {
                ctx.i_stat &= ~(1u << bit);
            }
            if (i < 3) {
                deliver_event(ctx, 0xF2000000u + (uint32_t)i, 0x0002u);
            }
        }
    }

    // Auto-ack VBlank only if no custom_exit_fn master dispatcher is installed
    // (so PsyQ's VSync callback always observes I_STAT bit 0).
    if (custom_exit_fn == 0 && (irq_mask & 1u)) {
        ctx.i_stat &= ~1u;
    }
    if ((ctx.i_stat & ctx.i_mask) == 0) {
        ctx.cop0[13] &= ~0x400u;
    }

    std::memcpy(ctx.r, saved_r, sizeof(saved_r));
    ctx.pc = saved_pc;
    ctx.hi = saved_hi;
    ctx.lo = saved_lo;
    ctx.cop0[12] = saved_sr;
}

static void handle_exec(PsxContext& ctx, uint32_t hdr_addr, uint32_t argc, uint32_t argv) {
    uint32_t pc0    = psx_read32(ctx, hdr_addr + 0x00);
    uint32_t gp0    = psx_read32(ctx, hdr_addr + 0x04);
    uint32_t t_addr = psx_read32(ctx, hdr_addr + 0x08);
    uint32_t t_size = psx_read32(ctx, hdr_addr + 0x0C);
    uint32_t s_addr = psx_read32(ctx, hdr_addr + 0x20);
    uint32_t s_size = psx_read32(ctx, hdr_addr + 0x24);

    pal_log("[BIOS Exec] pc0=0x%08X gp0=0x%08X t_addr=0x%08X t_size=0x%X sp=0x%08X+0x%X argc=%u last_exe=%s\n",
            pc0, gp0, t_addr, t_size, s_addr, s_size, argc, ctx.bios->last_loaded_exe.c_str());

    const PsxModule* target = nullptr;
    for (int i = 0; i < ctx.bios->module_count; ++i) {
        const PsxModule* m = ctx.bios->modules[i];
        if (m->pc0 == pc0 && m->text_addr == t_addr) {
            target = m;
            break;
        }
    }
    if (!target) {
        pal_log("[BIOS Exec ERROR] No recompiled module matches pc0=0x%08X t_addr=0x%08X!\n", pc0, t_addr);
        ctx.stop_requested = true;
        return;
    }

    // RUN.EXE at 0x80110000 is the resident chain-loader; keep it registered as resident.
    if (t_addr == 0x80110000u) {
        ctx.resident_module = target;
    }

    // Clear old module's IRQ handlers & custom_exit_fn (the new EXE installs its own
    // via ResetCallback / SysEnqIntRP). Resetting prevents dispatching stale addresses!
    ctx.bios->custom_exit_fn = 0;
    for (int i = 0; i < 4; ++i) ctx.bios->int_rp_head[i] = 0;
    ctx.i_stat = 0;
    ctx.i_mask = 0;

    ctx.pending_module = target;
    ctx.pending_pc = pc0;
    ctx.pending_gp = gp0;
    ctx.pending_sp = (s_addr != 0) ? (s_addr + s_size) : 0x801FFFF0u;
    ctx.pending_a0 = argc;
    ctx.pending_a1 = argv;
    ctx.module_switch_requested = true;
}

void PsxBios::dispatch_bios_call(PsxContext& ctx, uint32_t vector) {
    uint32_t fn = ctx.r[9] & 0xFFu; // $t1
    uint32_t a0 = ctx.r[4];
    uint32_t a1 = ctx.r[5];
    uint32_t a2 = ctx.r[6];
    uint32_t a3 = ctx.r[7];

    if (ctx.trace_bios && !(vector == 0xA0 && (fn == 0x28 || fn == 0x2A || fn == 0x2B))) {
        pal_log("[BIOS %02X:%02X] a0=0x%08X a1=0x%08X a2=0x%08X a3=0x%08X\n",
                vector, fn, a0, a1, a2, a3);
    }

    if (vector == 0xA0u) {
        switch (fn) {
            case 0x13u: // setjmp
                if (a0) {
                    psx_write32(ctx, a0 + 0,  ctx.r[31]);
                    psx_write32(ctx, a0 + 4,  ctx.r[29]);
                    psx_write32(ctx, a0 + 8,  ctx.r[30]);
                    for (int i = 0; i < 8; ++i) psx_write32(ctx, a0 + 12 + i * 4, ctx.r[16 + i]);
                    psx_write32(ctx, a0 + 44, ctx.r[28]);
                }
                ctx.r[2] = 0;
                break;
            case 0x15u: { // strcat
                std::string s1 = read_psx_cstr(ctx, a0);
                std::string s2 = read_psx_cstr(ctx, a1);
                write_psx_cstr(ctx, a0, s1 + s2);
                ctx.r[2] = a0;
                break;
            }
            case 0x17u: { // strcmp
                std::string s1 = read_psx_cstr(ctx, a0);
                std::string s2 = read_psx_cstr(ctx, a1);
                int r = std::strcmp(s1.c_str(), s2.c_str());
                ctx.r[2] = (uint32_t)r;
                break;
            }
            case 0x18u: { // strncmp
                std::string s1 = read_psx_cstr(ctx, a0, a2);
                std::string s2 = read_psx_cstr(ctx, a1, a2);
                int r = std::strncmp(s1.c_str(), s2.c_str(), a2);
                ctx.r[2] = (uint32_t)r;
                break;
            }
            case 0x19u: { // strcpy
                std::string s2 = read_psx_cstr(ctx, a1);
                write_psx_cstr(ctx, a0, s2);
                ctx.r[2] = a0;
                break;
            }
            case 0x1Au: { // strncpy
                for (uint32_t i = 0; i < a2; ++i) {
                    uint8_t c = psx_read8(ctx, a1 + i);
                    psx_write8(ctx, a0 + i, c);
                    if (c == 0) {
                        for (uint32_t j = i + 1; j < a2; ++j) psx_write8(ctx, a0 + j, 0);
                        break;
                    }
                }
                ctx.r[2] = a0;
                break;
            }
            case 0x1Bu: { // strlen
                uint32_t len = 0;
                while (len < 65536 && psx_read8(ctx, a0 + len) != 0) len++;
                ctx.r[2] = len;
                break;
            }
            case 0x25u: // toupper
                ctx.r[2] = (uint32_t)std::toupper((int)(a0 & 0xFFu));
                break;
            case 0x28u: // bzero
                for (uint32_t i = 0; i < a1; ++i) psx_write8(ctx, a0 + i, 0);
                break;
            case 0x2Au: // memcpy
                for (uint32_t i = 0; i < a2; ++i) psx_write8(ctx, a0 + i, psx_read8(ctx, a1 + i));
                ctx.r[2] = a0;
                break;
            case 0x2Bu: // memset
                for (uint32_t i = 0; i < a2; ++i) psx_write8(ctx, a0 + i, (uint8_t)(a1 & 0xFFu));
                ctx.r[2] = a0;
                break;
            case 0x2Eu: { // memchr(src, c, len)
                uint8_t needle = (uint8_t)(a1 & 0xFFu);
                uint32_t found = 0;
                for (uint32_t i = 0; i < a2; ++i) {
                    if (psx_read8(ctx, a0 + i) == needle) {
                        found = a0 + i;
                        break;
                    }
                }
                ctx.r[2] = found;
                break;
            }
            case 0x2Fu: // rand()
                rand_seed = rand_seed * 1103515245u + 12345u;
                ctx.r[2] = (rand_seed >> 16) & 0x7FFFu;
                break;
            case 0x30u: // srand(seed)
                rand_seed = a0;
                break;
            case 0x39u: // InitHeap
                heap_base = a0;
                heap_size = a1;
                pal_log("[BIOS InitHeap] base=0x%08X size=0x%X\n", a0, a1);
                break;
            case 0x3Fu: { // printf
                std::string fmt = read_psx_cstr(ctx, a0);
                pal_log("[PSX printf] %s", fmt.c_str());
                if (fmt.empty() || fmt.back() != '\n') pal_log("\n");
                ctx.r[2] = (uint32_t)fmt.size();
                break;
            }
            case 0x43u: // Exec
                handle_exec(ctx, a0, a1, a2);
                ctx.r[2] = 0;
                break;
            case 0x44u: // FlushCache
                break;
            case 0x49u: // GPU_cw
                if (ctx.gpu) ctx.gpu->write_gp0(a0);
                break;
            case 0x70u: { // _bu_init (Backup Unit / memory card subsystem init)
                mc_ensure_bu_device_table(ctx);
                ctx.r[2] = 0;
                schedule_card_probe(0, 60000);
                break;
            }
            case 0x72u: // _96_remove
                break;
            case 0xABu: { // _card_info(chan) -> card status / triggers SwCARD+HwCARD events
                const uint32_t port = a0 & 1u;
                const bool present = (ctx.memcard && ctx.memcard->slot(port).present);
                deliver_card_events(ctx, port, present, 0x0100u);
                ctx.r[2] = present ? 1u : 0u;
                break;
            }
            case 0xACu: { // _card_load(chan) -> load directory / trigger card events
                const uint32_t port = a0 & 1u;
                const bool present = (ctx.memcard && ctx.memcard->slot(port).present);
                deliver_card_events(ctx, port, present, 0x0100u);
                ctx.r[2] = present ? 1u : 0u;
                break;
            }
            default:
                pal_log("[BIOS UNIMP A0:%02X] a0=0x%08X a1=0x%08X\n", fn, a0, a1);
                break;
        }
        return;
    }

    if (vector == 0xB0u) {
        switch (fn) {
            case 0x07u: // DeliverEvent
                deliver_event(ctx, a0, a1);
                break;
            case 0x08u: // OpenEvent
                ctx.r[2] = open_event(a0, a1, a2, a3);
                break;
            case 0x09u: { // CloseEvent
                uint32_t idx = a0 & 0xFFu;
                if (idx < MAX_EVENTS) events[idx].used = false;
                ctx.r[2] = 1;
                break;
            }
            case 0x0Au: { // WaitEvent
                uint32_t idx = a0 & 0xFFu;
                if (idx < MAX_EVENTS && events[idx].used) {
                    events[idx].delivered = false;
                    ctx.r[2] = 1;
                } else {
                    ctx.r[2] = 0;
                }
                break;
            }
            case 0x0Bu: { // TestEvent
                uint32_t idx = a0 & 0xFFu;
                if (idx < MAX_EVENTS && events[idx].used && events[idx].delivered) {
                    events[idx].delivered = false;
                    ctx.r[2] = 1;
                } else {
                    ctx.r[2] = 0;
                }
                break;
            }
            case 0x0Cu: { // EnableEvent
                uint32_t idx = a0 & 0xFFu;
                if (idx < MAX_EVENTS && events[idx].used) events[idx].enabled = true;
                ctx.r[2] = 1;
                break;
            }
            case 0x0Du: { // DisableEvent
                uint32_t idx = a0 & 0xFFu;
                if (idx < MAX_EVENTS && events[idx].used) events[idx].enabled = false;
                ctx.r[2] = 1;
                break;
            }
            case 0x12u: // InitPAD
                pad_buf1 = a0; pad_len1 = a1;
                pad_buf2 = a2; pad_len2 = a3;
                pad_started = false;
                ctx.r[2] = 1;
                break;
            case 0x13u: // StartPAD
                pad_started = true;
                update_pad_buffers(ctx);
                ctx.r[2] = 1;
                break;
            case 0x14u: // StopPAD
                pad_started = false;
                break;
            case 0x15u: // PAD_init2
                pad_buf1 = a1; pad_len1 = a2;
                pad_started = true;
                ctx.r[2] = 1;
                break;
            case 0x17u: // ReturnFromException
                break;
            case 0x18u: // SetDefaultExitFromException
                custom_exit_fn = 0;
                break;
            case 0x19u: // SetCustomExitFromException
                custom_exit_fn = a0;
                break;
            case 0x32u: { // open(path, accessmode)
                std::string path = read_psx_cstr(ctx, a0);
                pal_log("[BIOS open] '%s' mode=0x%X\n", path.c_str(), a1);
                if (path.rfind("cdrom:", 0) == 0 || path.rfind("CDROM:", 0) == 0) {
                    std::string sub = path.substr(6);
                    uint32_t lba = 0, sz = 0;
                    if (ctx.cdrom && ctx.cdrom->find_iso_file(sub, lba, sz)) {
                        for (int fd = 2; fd < MAX_FILES; ++fd) {
                            if (!files[fd].used) {
                                files[fd] = PsxFileHandle{};
                                files[fd].used = true;
                                files[fd].iso_path = sub;
                                files[fd].lba = lba;
                                files[fd].size = sz;
                                files[fd].pos = 0;
                                ctx.r[2] = (uint32_t)fd;
                                return;
                            }
                        }
                    }
                }

                int mc_slot = -1;
                std::string mc_name;
                if (mc_parse_path(path, mc_slot, mc_name) && !mc_name.empty()) {
                    if (ctx.memcard && ctx.memcard->slot((uint32_t)mc_slot).present) {
                        PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)mc_slot);
                        int block = mc_find_block(card, mc_name);
                        const bool want_creat = (a1 & 0x0200u) != 0;
                        const bool want_trunc = (a1 & 0x0400u) != 0;
                        const bool want_async = (a1 & 0x8000u) != 0;
                        if (block < 0 && want_creat) {
                            uint32_t req_blocks = (a1 >> 16);
                            if (req_blocks == 0u) req_blocks = 1u;
                            if (req_blocks > (PsxMemCardSlot::BLOCK_COUNT - 1u) ||
                                (uint32_t)mc_count_free_blocks(card) < req_blocks) {
                                ctx.r[2] = 0xFFFFFFFFu;
                                return;
                            }
                            int blocks[PsxMemCardSlot::BLOCK_COUNT] = {};
                            for (uint32_t i = 0; i < req_blocks; ++i) {
                                int nb = mc_alloc_free_block(card);
                                if (nb < 0) {
                                    ctx.r[2] = 0xFFFFFFFFu;
                                    return;
                                }
                                blocks[i] = nb;
                                uint8_t* nf = card.dir_frame((uint32_t)nb);
                                if (nf) {
                                    std::memset(nf, 0, 128);
                                    nf[0] = (i == 0u) ? 0x51 : ((i + 1u == req_blocks) ? 0x53 : 0x52);
                                    card.update_dir_checksum((uint32_t)nb);
                                }
                            }
                            const uint32_t init_size = req_blocks * 8192u;
                            for (uint32_t i = 0; i < req_blocks; ++i) {
                                uint16_t next_link = (i + 1u < req_blocks)
                                    ? (uint16_t)(blocks[i + 1u] - 1) : 0xFFFFu;
                                if (i == 0u) {
                                    mc_init_dir_frame(card, blocks[0], mc_name, init_size, next_link);
                                } else {
                                    uint8_t* nf = card.dir_frame((uint32_t)blocks[i]);
                                    if (nf) {
                                        mc_write_u16(nf + 8, next_link);
                                        card.update_dir_checksum((uint32_t)blocks[i]);
                                    }
                                }
                                std::memset(card.data + (size_t)blocks[i] * 8192u, 0, 8192u);
                            }
                            block = blocks[0];
                            card.save();
                        } else if (block >= 0 && want_trunc) {
                            uint8_t* f = card.dir_frame((uint32_t)block);
                            if (f) {
                                uint32_t old_sz = mc_read_u32(f + 4);
                                if (old_sz == 0u) {
                                    mc_write_u32(f + 4, 8192u);
                                }
                                card.update_dir_checksum((uint32_t)block);
                                card.save();
                            }
                        }
                        if (block >= 0) {
                            uint8_t* f = card.dir_frame((uint32_t)block);
                            uint32_t fsize = f ? mc_read_u32(f + 4) : 0u;
                            for (int fd = 2; fd < MAX_FILES; ++fd) {
                                if (!files[fd].used) {
                                    files[fd] = PsxFileHandle{};
                                    files[fd].used = true;
                                    files[fd].is_memcard = true;
                                    files[fd].mc_async = want_async;
                                    files[fd].mc_slot = mc_slot;
                                    files[fd].mc_head_block = (uint8_t)block;
                                    files[fd].mc_size = fsize;
                                    files[fd].mc_pos = (a1 & 0x0100u) ? fsize : 0u;
                                    files[fd].mc_name = mc_name;
                                    ctx.r[2] = (uint32_t)fd;
                                    return;
                                }
                            }
                        }
                    }
                }
                ctx.r[2] = 0xFFFFFFFFu;
                break;
            }
            case 0x33u: { // lseek(fd, offset, whence)
                int fd = (int)a0;
                int32_t off = (int32_t)a1;
                if (fd >= 2 && fd < MAX_FILES && files[fd].used) {
                    if (files[fd].is_memcard) {
                        int64_t np = files[fd].mc_pos;
                        if (a2 == 0) np = off;
                        else if (a2 == 1) np += off;
                        else if (a2 == 2) np = (int64_t)files[fd].mc_size + off;
                        if (np < 0) np = 0;
                        if (np > (int64_t)files[fd].mc_size) np = files[fd].mc_size;
                        files[fd].mc_pos = (uint32_t)np;
                        ctx.r[2] = files[fd].mc_pos;
                    } else {
                        int64_t np = files[fd].pos;
                        if (a2 == 0) np = off;
                        else if (a2 == 1) np += off;
                        else if (a2 == 2) np = (int64_t)files[fd].size + off;
                        if (np < 0) np = 0;
                        if (np > (int64_t)files[fd].size) np = files[fd].size;
                        files[fd].pos = (uint32_t)np;
                        ctx.r[2] = files[fd].pos;
                    }
                } else {
                    ctx.r[2] = 0xFFFFFFFFu;
                }
                break;
            }
            case 0x34u: { // read(fd, dst, len)
                int fd = (int)a0;
                if (fd >= 2 && fd < MAX_FILES && files[fd].used) {
                    if (files[fd].is_memcard && ctx.memcard) {
                        PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)files[fd].mc_slot);
                        uint32_t avail = (files[fd].mc_pos < files[fd].mc_size)
                            ? (files[fd].mc_size - files[fd].mc_pos) : 0u;
                        uint32_t to_read = (a2 < avail) ? a2 : avail;
                        uint32_t pos = files[fd].mc_pos;
                        uint32_t done = 0;
                        while (done < to_read) {
                            uint32_t blk_idx = pos / 8192u;
                            uint32_t in_blk = pos % 8192u;
                            int b = mc_get_block_at_index(card, files[fd].mc_head_block, blk_idx);
                            if (b < 0) break;
                            uint32_t chunk = 8192u - in_blk;
                            if (chunk > to_read - done) chunk = to_read - done;
                            const uint8_t* src = card.data + (size_t)b * 8192u + in_blk;
                            for (uint32_t i = 0; i < chunk; ++i) {
                                psx_write8(ctx, a1 + done + i, src[i]);
                            }
                            pos += chunk;
                            done += chunk;
                        }
                        files[fd].mc_pos = pos;
                        if (files[fd].mc_async) {
                            deliver_card_events(ctx, (uint32_t)files[fd].mc_slot, true, 0x0100u);
                            ctx.r[2] = 0u; // Async BIOS read returns 0 (started); event signals completion.
                        } else {
                            ctx.r[2] = done;
                        }
                        break;
                    }
                    if (ctx.cdrom) {
                        uint32_t avail = files[fd].size - files[fd].pos;
                        uint32_t to_read = (a2 < avail) ? a2 : avail;
                        uint8_t tmp[2048];
                        uint32_t done = 0;
                        while (done < to_read) {
                            uint32_t chunk = (to_read - done < 2048u) ? (to_read - done) : 2048u;
                            ctx.cdrom->read_file_bytes(files[fd].lba, files[fd].pos + done, tmp, chunk);
                            for (uint32_t i = 0; i < chunk; ++i) {
                                psx_write8(ctx, a1 + done + i, tmp[i]);
                            }
                            done += chunk;
                        }
                        files[fd].pos += done;
                        if (files[fd].iso_path.find(".EXE") != std::string::npos ||
                            files[fd].iso_path.find(".exe") != std::string::npos) {
                            last_loaded_exe = files[fd].iso_path;
                        }
                        ctx.r[2] = done;
                    } else {
                        ctx.r[2] = 0xFFFFFFFFu;
                    }
                } else {
                    ctx.r[2] = 0xFFFFFFFFu;
                }
                break;
            }
            case 0x35u: { // write(fd, src, len)
                if (a0 == 1) {
                    std::string s;
                    for (uint32_t i = 0; i < a2 && i < 256; ++i) s.push_back((char)psx_read8(ctx, a1 + i));
                    pal_log("[PSX stdout] %s", s.c_str());
                    ctx.r[2] = a2;
                } else if ((int)a0 >= 2 && (int)a0 < MAX_FILES && files[(int)a0].used && files[(int)a0].is_memcard) {
                    int fd = (int)a0;
                    if (ctx.memcard && ctx.memcard->slot((uint32_t)files[fd].mc_slot).present) {
                        PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)files[fd].mc_slot);
                        uint32_t pos = files[fd].mc_pos;
                        uint32_t req_end = pos + a2;
                        uint32_t need_blocks = (req_end + 8191u) / 8192u;
                        if (need_blocks < 1u) need_blocks = 1u;
                        // Count existing blocks and extend chain as needed (0-based next link per PS1 spec).
                        uint32_t have_blocks = 0;
                        int cur = files[fd].mc_head_block;
                        while (cur > 0 && cur < (int)PsxMemCardSlot::BLOCK_COUNT) {
                            have_blocks++;
                            uint8_t* f = card.dir_frame((uint32_t)cur);
                            uint16_t nxt = f ? mc_read_u16(f + 8) : 0xFFFFu;
                            if (nxt == 0xFFFFu || nxt >= (PsxMemCardSlot::BLOCK_COUNT - 1u)) break;
                            cur = (int)nxt + 1;
                        }
                        while (have_blocks < need_blocks) {
                            int nb = mc_alloc_free_block(card);
                            if (nb < 0) break;
                            // Mark new block as in-use continuation.
                            uint8_t* nf = card.dir_frame((uint32_t)nb);
                            if (!nf) break;
                            std::memset(nf, 0, 128);
                            nf[0] = 0x53; // In use: last block of chain
                            mc_write_u16(nf + 8, 0xFFFFu);
                            card.update_dir_checksum((uint32_t)nb);
                            std::memset(card.data + (size_t)nb * 8192u, 0, 8192u);
                            // Update previous last block's state and next pointer (0-based slot index).
                            if (cur > 0 && cur < (int)PsxMemCardSlot::BLOCK_COUNT) {
                                uint8_t* pf = card.dir_frame((uint32_t)cur);
                                if (pf) {
                                    if (pf[0] == 0x53) pf[0] = 0x52; // middle block
                                    mc_write_u16(pf + 8, (uint16_t)(nb - 1));
                                    card.update_dir_checksum((uint32_t)cur);
                                }
                            }
                            cur = nb;
                            have_blocks++;
                        }
                        uint32_t max_end = have_blocks * 8192u;
                        uint32_t to_write = (req_end <= max_end) ? a2 : (max_end > pos ? (max_end - pos) : 0u);
                        uint32_t done = 0;
                        while (done < to_write) {
                            uint32_t blk_idx = pos / 8192u;
                            uint32_t in_blk = pos % 8192u;
                            int b = mc_get_block_at_index(card, files[fd].mc_head_block, blk_idx);
                            if (b < 0) break;
                            uint32_t chunk = 8192u - in_blk;
                            if (chunk > to_write - done) chunk = to_write - done;
                            uint8_t* dst = card.data + (size_t)b * 8192u + in_blk;
                            for (uint32_t i = 0; i < chunk; ++i) {
                                dst[i] = psx_read8(ctx, a1 + done + i);
                            }
                            pos += chunk;
                            done += chunk;
                        }
                        files[fd].mc_pos = pos;
                        if (pos > files[fd].mc_size) files[fd].mc_size = pos;
                        uint32_t dir_size = (files[fd].mc_size > max_end) ? files[fd].mc_size : max_end;
                        files[fd].mc_size = dir_size;
                        uint8_t* hf = card.dir_frame((uint32_t)files[fd].mc_head_block);
                        if (hf) {
                            mc_write_u32(hf + 4, dir_size);
                            card.update_dir_checksum((uint32_t)files[fd].mc_head_block);
                        }
                        card.save();
                        if (files[fd].mc_async) {
                            deliver_card_events(ctx, (uint32_t)files[fd].mc_slot, true, 0x0100u);
                            ctx.r[2] = 0u; // Async BIOS write returns 0 (started); event signals completion.
                        } else {
                            ctx.r[2] = done;
                        }
                    } else {
                        ctx.r[2] = 0u;
                    }
                } else {
                    ctx.r[2] = 0xFFFFFFFFu;
                }
                break;
            }
            case 0x36u: { // close
                int fd = (int)a0;
                if (fd >= 2 && fd < MAX_FILES) {
                    if (files[fd].used && files[fd].is_memcard && ctx.memcard) {
                        PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)files[fd].mc_slot);
                        if (files[fd].mc_head_block > 0 && files[fd].mc_head_block < PsxMemCardSlot::BLOCK_COUNT) {
                            uint8_t* hf = card.dir_frame(files[fd].mc_head_block);
                            if (hf) {
                                mc_write_u32(hf + 4, files[fd].mc_size);
                                card.update_dir_checksum(files[fd].mc_head_block);
                            }
                        }
                        card.save();
                    }
                    files[fd] = PsxFileHandle{};
                }
                ctx.r[2] = a0;
                break;
            }
            case 0x3Fu: { // puts
                std::string s = read_psx_cstr(ctx, a0);
                pal_log("[PSX puts] %s\n", s.c_str());
                break;
            }
            case 0x41u: { // format(dev) (real PS1 BIOS B0:41)
                std::string path = read_psx_cstr(ctx, a0);
                pal_log("[BIOS format] '%s'\n", path.c_str());
                int mc_slot = -1; std::string dummy;
                if (mc_parse_path(path, mc_slot, dummy) && ctx.memcard &&
                    ctx.memcard->slot((uint32_t)mc_slot).present) {
                    PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)mc_slot);
                    card.format_blank();
                    card.save();
                    deliver_card_events(ctx, (uint32_t)mc_slot, true, 0x0100u);
                    ctx.r[2] = 1u;
                } else {
                    if (mc_slot >= 0) {
                        deliver_card_events(ctx, (uint32_t)mc_slot, false, 0x0100u);
                    }
                    ctx.r[2] = 0u;
                }
                break;
            }
            case 0x42u: { // firstfile(pattern, direntry)
                mc_ensure_bu_device_table(ctx);
                std::string pat = read_psx_cstr(ctx, a0);
                pal_log("[BIOS firstfile] '%s'\n", pat.c_str());
                card_find_slot = -1;
                card_find_next_block = 0;
                card_find_pattern.clear();
                card_direntry_addr = a1;
                int mc_slot = -1; std::string file_pat;
                if (mc_parse_path(pat, mc_slot, file_pat) && ctx.memcard &&
                    ctx.memcard->slot((uint32_t)mc_slot).present) {
                    PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)mc_slot);
                    card_find_slot = mc_slot;
                    card_find_pattern = file_pat;
                    for (int b = 1; b < (int)PsxMemCardSlot::BLOCK_COUNT; ++b) {
                        const uint8_t* f = card.dir_frame((uint32_t)b);
                        if (!f || f[0] != 0x51) continue;
                        std::string nm = mc_entry_name(f);
                        if (mc_wildcard_match(file_pat, nm)) {
                            card_find_next_block = b + 1;
                            mc_fill_direntry(ctx, card, b, a1);
                            ctx.r[2] = a1;
                            return;
                        }
                    }
                }
                ctx.r[2] = 0u;
                break;
            }
            case 0x43u: { // nextfile(direntry)
                if (card_find_slot >= 0 && ctx.memcard && ctx.memcard->slot((uint32_t)card_find_slot).present) {
                    PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)card_find_slot);
                    for (int b = card_find_next_block; b < (int)PsxMemCardSlot::BLOCK_COUNT; ++b) {
                        const uint8_t* f = card.dir_frame((uint32_t)b);
                        if (!f || f[0] != 0x51) continue;
                        std::string nm = mc_entry_name(f);
                        if (mc_wildcard_match(card_find_pattern, nm)) {
                            card_find_next_block = b + 1;
                            mc_fill_direntry(ctx, card, b, a0);
                            ctx.r[2] = a0;
                            return;
                        }
                    }
                }
                ctx.r[2] = 0u;
                break;
            }
            case 0x45u: { // erase(path) (real PS1 BIOS B0:45)
                std::string path = read_psx_cstr(ctx, a0);
                pal_log("[BIOS erase] '%s'\n", path.c_str());
                int mc_slot = -1; std::string mc_name;
                if (mc_parse_path(path, mc_slot, mc_name) && ctx.memcard &&
                    ctx.memcard->slot((uint32_t)mc_slot).present) {
                    PsxMemCardSlot& card = ctx.memcard->slot((uint32_t)mc_slot);
                    int b = mc_find_block(card, mc_name);
                    if (b > 0) {
                        int cur = b;
                        int guard = 0;
                        while (cur > 0 && cur < (int)PsxMemCardSlot::BLOCK_COUNT && guard++ < (int)PsxMemCardSlot::BLOCK_COUNT) {
                            uint8_t* f = card.dir_frame((uint32_t)cur);
                            if (!f) break;
                            uint16_t nxt = mc_read_u16(f + 8);
                            if (f[0] == 0x51) {
                                f[0] = 0xA1;
                                std::memset(f + 10, 0, 20);
                                mc_write_u32(f + 4, 0u);
                            } else if (f[0] == 0x52) {
                                f[0] = 0xA2;
                            } else if (f[0] == 0x53) {
                                f[0] = 0xA3;
                            } else {
                                f[0] = 0xA1;
                            }
                            mc_write_u16(f + 8, 0xFFFFu);
                            card.update_dir_checksum((uint32_t)cur);
                            if (nxt == 0xFFFFu || nxt >= (PsxMemCardSlot::BLOCK_COUNT - 1u)) break;
                            cur = (int)nxt + 1;
                        }
                        card.save();
                        ctx.r[2] = 1u;
                    } else {
                        ctx.r[2] = 0u;
                    }
                } else {
                    ctx.r[2] = 0u;
                }
                break;
            }
            case 0x4Au: // InitCARD
                mc_ensure_bu_device_table(ctx);
                ctx.r[2] = 1;
                card_events_started = true;
                break;
            case 0x4Bu: // StartCARD
                ctx.r[2] = 1;
                schedule_card_probe(0, 60000);
                break;
            case 0x4Cu: // StopCARD
                ctx.r[2] = 1;
                card_events_started = false;
                break;
            case 0x4Eu: { // _card_write(chan, block, buf)
                const uint32_t chan = a0 & 1u;
                const uint32_t block = a1;
                const uint32_t buf_addr = a2;
                bool ok = false;
                if (ctx.memcard && ctx.memcard->slot(chan).present &&
                    block < PsxMemCardSlot::SECTOR_COUNT) {
                    uint8_t sec[128] = {};
                    if (buf_addr != 0) {
                        for (int i = 0; i < 128; ++i) {
                            sec[i] = psx_read8(ctx, buf_addr + (uint32_t)i);
                        }
                    }
                    ok = ctx.memcard->slot(chan).write_sector(block, sec);
                    if (ok) {
                        ctx.memcard->slot(chan).save();
                    }
                }
                deliver_card_events(ctx, chan, ok, 0x0100u);
                ctx.r[2] = ok ? 1u : 0u;
                break;
            }
            case 0x4Fu: { // _card_read(chan, block, buf)
                const uint32_t chan = a0 & 1u;
                const uint32_t block = a1;
                const uint32_t buf_addr = a2;
                uint8_t sec[128] = {};
                bool ok = false;
                if (ctx.memcard && ctx.memcard->slot(chan).present &&
                    block < PsxMemCardSlot::SECTOR_COUNT) {
                    ok = ctx.memcard->slot(chan).read_sector(block, sec);
                    if (ok && buf_addr != 0) {
                        for (int i = 0; i < 128; ++i) {
                            psx_write8(ctx, buf_addr + (uint32_t)i, sec[i]);
                        }
                    }
                }
                deliver_card_events(ctx, chan, ok, 0x0100u);
                ctx.r[2] = ok ? 1u : 0u;
                break;
            }
            case 0x50u: { // _new_card(chan)
                const uint32_t chan = a0 & 1u;
                const bool present = (ctx.memcard && ctx.memcard->slot(chan).present);
                deliver_card_events(ctx, chan, present, 0x0100u);
                ctx.r[2] = present ? 1u : 0u;
                break;
            }
            case 0x56u: // GetC0Table
                ctx.r[2] = 0x80000400u;
                break;
            case 0x57u: // GetB0Table
                ctx.r[2] = 0x80000800u;
                break;
            case 0x5Bu: // ChangeClearPad
                pad_auto_clear = a0;
                ctx.r[2] = 0;
                break;
            default:
                pal_log("[BIOS UNIMP B0:%02X] a0=0x%08X a1=0x%08X\n", fn, a0, a1);
                break;
        }
        return;
    }

    if (vector == 0xC0u) {
        switch (fn) {
            case 0x02u: { // SysEnqIntRP(priority, node)
                uint32_t pri = a0 & 3u;
                psx_write32(ctx, a1 + 0, int_rp_head[pri]);
                int_rp_head[pri] = a1;
                ctx.r[2] = 1;
                break;
            }
            case 0x03u: { // SysDeqIntRP(priority, node)
                uint32_t pri = a0 & 3u;
                uint32_t cur = int_rp_head[pri];
                uint32_t prev = 0;
                int guard = 0;
                while (cur && guard++ < 32) {
                    uint32_t nxt = psx_read32(ctx, cur + 0);
                    if (cur == a1) {
                        if (prev == 0) int_rp_head[pri] = nxt;
                        else psx_write32(ctx, prev + 0, nxt);
                        ctx.r[2] = 1;
                        return;
                    }
                    prev = cur;
                    cur = nxt;
                }
                ctx.r[2] = 0;
                break;
            }
            case 0x0Au: { // ChangeClearRCnt(t, flag)
                uint32_t idx = a0 & 3u;
                uint32_t old = rcnt_auto_clear[idx];
                rcnt_auto_clear[idx] = a1;
                ctx.r[2] = old;
                break;
            }
            default:
                pal_log("[BIOS UNIMP C0:%02X] a0=0x%08X a1=0x%08X\n", fn, a0, a1);
                break;
        }
    }
}

void psx_bios_call(PsxContext& ctx, uint32_t vector) {
    if (ctx.bios) {
        ctx.bios->dispatch_bios_call(ctx, vector);
    }
}

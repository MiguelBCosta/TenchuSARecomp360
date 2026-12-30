#include "cpu/psx_mem.h"
#include "cpu/psx_io.h"
#include "bios/psx_bios.h"
#include "gpu/psx_gpu.h"
#include "mdec/psx_mdec.h"
#include "spu/psx_spu.h"
#include "platform/pal.h"
#include "debug/tenchu_debug.h"

#include <cstdio>

PsxFuncPtr PsxModule::lookup(uint32_t addr) const {
    uint32_t lo = 0;
    uint32_t hi = entry_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint32_t e = entries[mid].addr;
        if (e == addr) return entries[mid].fn;
        if (e < addr) lo = mid + 1;
        else hi = mid;
    }
    return nullptr;
}

// There is no CD-ROM drive. Its four registers read as an idle drive, and a command written to
// them is reported: it would mean part of the game is not served natively yet.
static uint8_t cd_index = 0;

static uint8_t cd_register_read(uint32_t phys) {
    return ((phys & 3u) == 0u) ? (uint8_t)(cd_index | 0x18u) : 0u;
}

static void cd_register_write(const PsxContext& ctx, uint32_t phys, uint8_t val) {
    if ((phys & 3u) == 0u) {
        cd_index = val & 3u;
    } else if ((phys & 3u) == 1u && cd_index == 0u) {
        static uint32_t reported = 0;
        if (++reported <= 32u) {
            pal_log("[CD] ignored drive command 0x%02X pc=0x%08X ra=0x%08X module=%s\n", val, ctx.pc, ctx.r[31],
                    ctx.active_module ? ctx.active_module->name : "none");
        }
    }
}

void PsxContext::raise_irq(uint32_t bit) {
    i_stat |= (1u << bit);
    cop0[13] |= 0x400u; // Cause IP2 (hardware interrupt)
}

void PsxContext::dispatch(uint32_t addr) {
    if (need_unwind()) return;

    // Normalize KSEG0/KSEG1 code addresses for lookup
    uint32_t norm = addr;
    if (norm >= 0xA0000000u && norm < 0xC0000000u) {
        norm -= 0x20000000u;
    }

    // Intercept BIOS jump vectors (0xA0, 0xB0, 0xC0)
    if (norm == 0x000000A0u || norm == 0x000000B0u || norm == 0x000000C0u ||
        norm == 0x800000A0u || norm == 0x800000B0u || norm == 0x800000C0u) {
        psx_bios_call(*this, norm & 0xFFu);
        return;
    }

    // Return-from-interrupt sentinel address
    if (norm == 0xFFFF0000u) {
        return;
    }

    // Lookup in active module first
    if (active_module) {
        if (PsxFuncPtr fn = active_module->lookup(norm)) {
            fn(*this);
            return;
        }
    }

    // Lookup in resident module (RUN.EXE at 0x80110000)
    if (resident_module && resident_module != active_module) {
        if (PsxFuncPtr fn = resident_module->lookup(norm)) {
            fn(*this);
            return;
        }
    }

    if (trace_dispatch) {
        pal_log("[DISPATCH] Unresolved target 0x%08X (from pc=0x%08X, ra=0x%08X, mod=%s)\n",
                addr, pc, r[31], active_module ? active_module->name : "none");
    }
    static uint32_t unresolved_count = 0;
    if (++unresolved_count <= 32) {
        pal_log("[DISPATCH WARN] Missing fn 0x%08X (from pc=0x%08X ra=0x%08X mod=%s)\n",
                addr, pc, r[31], active_module ? active_module->name : "none");
    }
}

bool PsxContext::tick_cycles(uint32_t n) {
    if (stop_requested) return false;
    // Scale coarse basic-block/loop ticks to realistic R3000A cycle counts
    // so tight polling loops (like PsyQ VSync) don't trip software timeouts.
    const uint32_t cyc = n * 8u;
    cycles += cyc;
    vblank_countdown -= (int32_t)cyc;
    irq_check_countdown -= (int32_t)cyc;

    if (timers) timers->tick(*this, cyc);
    if (spu)    spu->tick(*this, cyc);
    if (pad)    pad->tick(*this, cyc);
    if (bios)   bios->tick_card_probe(*this, cyc);

    bool did_irq = false;

    if (vblank_countdown <= 0) {
        vblank_countdown += 564480; // 33.8688 MHz / 60 Hz
        frame_count++;

        if (pal) {
            PsxInputState inp;
            pal_poll_input(*pal, inp);
            for (const auto& sp : pal->scripted_presses) {
                if (frame_count >= sp.start_frame && frame_count <= sp.end_frame) {
                    inp.buttons |= sp.button_mask;
                }
            }
            if (pad) pad->buttons = inp.buttons;
#if TENCHU_DEBUG_MENU
            tenchu_debug_update(*this);
#endif
            if (!pal_pump_events(*pal) || pal->quit_requested) {
                stop_requested = true;
            }
        }
        if (bios) {
            bios->update_pad_buffers(*this);
        }
        if (gpu) {
            if (pal) {
#if TENCHU_DEBUG_MENU
                const size_t dbg_saved = tenchu_debug_overlay_push(*this);
#endif
                pal_present_gpu(*pal, *gpu, frame_count);
#if TENCHU_DEBUG_MENU
                tenchu_debug_overlay_pop(*this, dbg_saved);
#endif
            } else {
                gpu->render_display_rgba();
            }
        }
        // Raise VBlank IRQ (bit 0)
        raise_irq(0);
        if (bios) {
            bios->deliver_event(*this, 0xF2000003u, 0x0002u); // HwVBLANK
        }
        if (target_frames > 0 && frame_count >= target_frames) {
            stop_requested = true;
        }
        did_irq = true;
    }

    if (irq_check_countdown <= 0 || did_irq || ((i_stat & i_mask) != 0 && irq_enabled())) {
        irq_check_countdown = 256;
        if ((i_stat & i_mask) != 0 && irq_enabled() && interrupt_depth < 4) {
            if (bios) {
                uint32_t active_irqs = i_stat & i_mask;
                interrupt_depth++;
                in_interrupt = 1;
                bios->handle_irq_dispatch(*this, active_irqs);
                in_interrupt = (interrupt_depth > 1) ? 1 : 0;
                interrupt_depth--;
                did_irq = true;
            }
        }
    }
    return did_irq;
}

// ---------------------------------------------------------------------------
// Timers (Root Counters 0, 1, 2)
// ---------------------------------------------------------------------------
uint32_t PsxTimers::read_reg(uint32_t phys) {
    uint32_t idx = (phys >> 4) & 3u;
    if (idx > 2) return 0;
    uint32_t reg = phys & 0xFu;
    if (reg == 0) return counter[idx] & 0xFFFFu;
    if (reg == 4) {
        uint32_t v = mode[idx];
        // Bits 11 & 12 (reached target / overflow) cleared on read
        mode[idx] &= ~0x1800u;
        return v;
    }
    if (reg == 8) return target[idx] & 0xFFFFu;
    return 0;
}

void PsxTimers::write_reg(uint32_t phys, uint32_t val) {
    uint32_t idx = (phys >> 4) & 3u;
    if (idx > 2) return;
    uint32_t reg = phys & 0xFu;
    if (reg == 0) {
        counter[idx] = val & 0xFFFFu;
    } else if (reg == 4) {
        mode[idx] = (val & 0x03FFu) | 0x0400u; // bit 10 = IRQ not requested (1)
        counter[idx] = 0;
        sub_accum[idx] = 0;
    } else if (reg == 8) {
        target[idx] = val & 0xFFFFu;
    }
}

void PsxTimers::tick(PsxContext& ctx, uint32_t cpu_cycles) {
    // Approximate clock sources for root counters (0=sys/dotclk, 1=sys/hblank, 2=sys or sys/8)
    for (int i = 0; i < 3; ++i) {
        uint32_t m = mode[i];
        uint32_t inc = 0;
        if (i == 0) {
            inc = cpu_cycles;
        } else if (i == 1) {
            if ((m & 0x0100u) != 0) {
                // HBlank (~2150 cycles per scanline)
                sub_accum[1] += cpu_cycles;
                inc = sub_accum[1] / 2150u;
                sub_accum[1] %= 2150u;
            } else {
                inc = cpu_cycles;
            }
        } else {
            if ((m & 0x0200u) != 0) {
                sub_accum[2] += cpu_cycles;
                inc = sub_accum[2] >> 3;
                sub_accum[2] &= 7u;
            } else {
                inc = cpu_cycles;
            }
        }
        if (inc == 0) continue;
        // If counter 2 sync mode stops counter
        if (i == 2 && (m & 1u) && (((m >> 1) & 3u) == 0 || ((m >> 1) & 3u) == 3)) {
            continue;
        }

        uint32_t old_val = counter[i];
        uint32_t new_val = old_val + inc;
        bool hit_target = false;
        bool hit_overflow = false;

        if ((m & 0x0008u) && target[i] > 0 && old_val < target[i] && new_val >= target[i]) {
            hit_target = true;
            mode[i] |= 0x0800u;
            new_val = (new_val - target[i]) % (target[i] + 1u);
        }
        if (new_val >= 0x10000u) {
            hit_overflow = true;
            mode[i] |= 0x1000u;
            new_val &= 0xFFFFu;
        }
        counter[i] = new_val;

        bool fire = (hit_target && (m & 0x0010u)) || (hit_overflow && (m & 0x0020u));
        if (fire) {
            mode[i] &= ~0x0400u;
            ctx.raise_irq(4u + (uint32_t)i);
        }
    }
}

// ---------------------------------------------------------------------------
// SIO0 Joypad / Memory Card (minimal hardware fallback alongside HLE InitPAD)
// ---------------------------------------------------------------------------
void PsxPad::tick(PsxContext& ctx, uint32_t cpu_cycles) {
    if (irq_pending) {
        irq_countdown -= (int32_t)cpu_cycles;
        if (irq_countdown <= 0) {
            irq_pending = false;
            if (ctrl & 0x1000u) {
                stat |= 0x0200u;
                ctx.raise_irq(7);
            }
        }
    }
}

uint8_t PsxPad::read_data() {
    if (rx_pos < rx_len) {
        uint8_t v = rx_fifo[rx_pos++];
        if (rx_pos >= rx_len) stat &= ~0x0002u;
        return v;
    }
    return 0xFFu;
}

void PsxPad::write_data(PsxContext& ctx, uint8_t val) {
    tx_data = val;
    rx_pos = 0;
    rx_len = 0;

    uint8_t resp = 0xFFu;
    bool ack = false;
    const bool port2 = (ctrl & 0x2000u) != 0;

    if (port2) {
        // Slot 2 is empty (no controller or memory card)
        resp = 0xFFu;
        ack = false;
    } else if (state == 0) {
        if (val == 0x01u) { // Controller select (Port 1)
            dev_sel = 1;
            state = 1;
            resp = 0xFFu;
            ack = true;
        } else if (val == 0x81u) { // Memory card (absent)
            dev_sel = 2;
            state = 0;
            resp = 0xFFu;
            ack = false;
        }
    } else if (dev_sel == 1) {
        uint16_t raw = (uint16_t)~buttons; // active LOW
        switch (state) {
            case 1:
                if (val == 0x42u) { resp = 0x41u; state = 2; ack = true; } // Digital pad ID lo
                else { state = 0; resp = 0xFFu; ack = false; }
                break;
            case 2:
                resp = 0x5Au; state = 3; ack = true; break;
            case 3:
                resp = (uint8_t)(raw & 0xFFu); state = 4; ack = true; break;
            case 4:
                resp = (uint8_t)(raw >> 8); state = 0; ack = false; break;
            default:
                state = 0; break;
        }
    }

    rx_fifo[rx_len++] = resp;
    stat |= 0x0002u; // RX not empty
    if (ack) {
        // Real PS1 /ACK pulses asynchronously after shifting a byte.
        // Raising IRQ7 synchronously gets wiped by libpad's `I_STAT &= ~0x80` in 0x8004D198!
        stat &= ~0x0080u;
        irq_pending = true;
        irq_countdown = 800;
    } else {
        stat &= ~0x0080u;
        irq_pending = false;
        irq_countdown = 0;
    }
}

uint32_t PsxPad::read_reg(uint32_t phys, int width) {
    uint32_t reg = phys & 0xFu;
    uint32_t res = 0;
    if (reg == 0) res = read_data();
    else if (reg == 4) {
        res = stat;
        if (ack_countdown > 0) {
            if (--ack_countdown == 0) stat &= ~0x0080u;
        }
    } else if (reg == 8) res = mode;
    else if (reg == 10) res = ctrl;
    else if (reg == 14) res = baud;
    (void)width;
    return res;
}

void PsxPad::write_reg(PsxContext& ctx, uint32_t phys, uint32_t val, int width) {
    uint32_t reg = phys & 0xFu;
    (void)width;
    if (reg == 0) {
        write_data(ctx, (uint8_t)(val & 0xFFu));
    } else if (reg == 8) {
        mode = (uint16_t)val;
    } else if (reg == 10) {
        ctrl = (uint16_t)val;
        if (val & 0x0010u) { // ACK reset
            stat &= ~0x0200u;
        }
        if ((val & 0x0040u) || !(val & 0x0002u)) { // Reset or DTR off
            state = 0;
            rx_pos = rx_len = 0;
            irq_pending = false;
            irq_countdown = 0;
            stat = 0x0005u;
        }
    } else if (reg == 14) {
        baud = (uint16_t)val;
    }
}

// ---------------------------------------------------------------------------
// DMA execution (channels 0..6)
// ---------------------------------------------------------------------------
static void psx_dma_exec(PsxContext& ctx, int ch) {
    PsxDmaChannel& d = ctx.dma[ch];
    uint32_t chcr = d.chcr;
    if ((chcr & (1u << 24)) == 0) return; // Not enabled/busy

    switch (ch) {
        case 0: // MDEC in (RAM -> MDEC)
            if (ctx.mdec) ctx.mdec->dma_in(ctx, d.madr, d.bcr, chcr);
            break;
        case 1: // MDEC out (MDEC -> RAM)
            if (ctx.mdec) ctx.mdec->dma_out(ctx, d.madr, d.bcr, chcr);
            break;
        case 2: // GPU (RAM <-> GPU)
            if (ctx.gpu) ctx.gpu->dma_write(ctx, d.madr, d.bcr, chcr);
            break;
        case 3: // CDROM (CDROM -> RAM)
            // no CD-ROM drive: all reads are served natively (runtime/mods/native_*.cpp)
            break;
        case 4: // SPU (RAM <-> SPU)
            if (ctx.spu) ctx.spu->dma_transfer(ctx, d.madr, d.bcr, chcr);
            break;
        case 6: { // Ordering Table Clear (reverse linked list)
            uint32_t addr = d.madr & 0x001FFFFCu;
            uint32_t count = d.bcr & 0xFFFFu;
            if (count == 0) count = 0x10000u;
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t val = (i + 1u == count) ? 0x00FFFFFFu : ((addr - 4u) & 0x001FFFFCu);
                psx_le32_write(&ctx.ram[addr], val);
                if (ctx.pgxp && ctx.pgxp->enabled) ctx.pgxp->on_ram_invalidate_word(addr >> 2);
                addr = (addr - 4u) & 0x001FFFFCu;
            }
            break;
        }
        default:
            break;
    }

    // Clear Start/Busy and Trigger bits
    d.chcr &= ~((1u << 24) | (1u << 28));

    // Raise DMA IRQ if enabled in DICR
    uint32_t irq_en_bit = 1u << (16 + ch);
    if (ctx.dicr & irq_en_bit) {
        ctx.dicr |= (1u << (24 + ch));
        if (ctx.dicr & (1u << 23)) { // Master DMA IRQ enable
            ctx.dicr |= (1u << 31);
            ctx.raise_irq(3);
        }
    }
}

// ---------------------------------------------------------------------------
// MMIO Read / Write dispatch
// ---------------------------------------------------------------------------
uint32_t psx_mmio_read32(PsxContext& ctx, uint32_t phys) {
    // Interrupt controller
    if (phys == 0x1F801070u) return ctx.i_stat;
    if (phys == 0x1F801074u) return ctx.i_mask;

    // SIO0
    if (phys >= 0x1F801040u && phys < 0x1F801050u) {
        return ctx.pad ? ctx.pad->read_reg(phys, 4) : 0u;
    }

    // DMA registers
    if (phys >= 0x1F801080u && phys < 0x1F8010F0u) {
        int ch = (int)((phys - 0x1F801080u) >> 4);
        uint32_t reg = phys & 0xFu;
        if (reg == 0) return ctx.dma[ch].madr;
        if (reg == 4) return ctx.dma[ch].bcr;
        if (reg == 8) return ctx.dma[ch].chcr;
        return 0;
    }
    if (phys == 0x1F8010F0u) return ctx.dpcr;
    if (phys == 0x1F8010F4u) return ctx.dicr;

    // Root Counters (Timers)
    if (phys >= 0x1F801100u && phys < 0x1F801130u) {
        return ctx.timers ? ctx.timers->read_reg(phys) : 0u;
    }

    // CDROM
    if (phys >= 0x1F801800u && phys <= 0x1F801803u) {
        return cd_register_read(phys);
    }

    // GPU
    if (phys == 0x1F801810u) return ctx.gpu ? ctx.gpu->read_gpuread() : 0u;
    if (phys == 0x1F801814u) return ctx.gpu ? ctx.gpu->read_gpustat() : 0x14802000u;

    // MDEC
    if (phys == 0x1F801820u) return ctx.mdec ? ctx.mdec->read_data() : 0u;
    if (phys == 0x1F801824u) return ctx.mdec ? ctx.mdec->read_status() : 0x80040000u;

    // SPU
    if (phys >= 0x1F801C00u && phys < 0x1F802000u) {
        if (!ctx.spu) return 0u;
        uint32_t lo = ctx.spu->read_reg16(phys);
        uint32_t hi = ctx.spu->read_reg16(phys + 2);
        return lo | (hi << 16);
    }

    return 0u;
}

uint16_t psx_mmio_read16(PsxContext& ctx, uint32_t phys) {
    if (phys >= 0x1F801C00u && phys < 0x1F802000u) {
        return ctx.spu ? ctx.spu->read_reg16(phys) : 0u;
    }
    if (phys >= 0x1F801040u && phys < 0x1F801050u) {
        return ctx.pad ? (uint16_t)ctx.pad->read_reg(phys, 2) : 0u;
    }
    uint32_t v = psx_mmio_read32(ctx, phys & ~3u);
    return (uint16_t)((v >> ((phys & 2u) * 8u)) & 0xFFFFu);
}

uint8_t psx_mmio_read8(PsxContext& ctx, uint32_t phys) {
    if (phys >= 0x1F801800u && phys <= 0x1F801803u) {
        return cd_register_read(phys);
    }
    if (phys >= 0x1F801040u && phys < 0x1F801050u) {
        return ctx.pad ? (uint8_t)ctx.pad->read_reg(phys, 1) : 0u;
    }
    uint32_t v = psx_mmio_read32(ctx, phys & ~3u);
    return (uint8_t)((v >> ((phys & 3u) * 8u)) & 0xFFu);
}

void psx_mmio_write32(PsxContext& ctx, uint32_t phys, uint32_t val) {
    // Interrupt controller
    if (phys == 0x1F801070u) {
        ctx.i_stat &= val;
        if ((ctx.i_stat & ctx.i_mask) == 0) {
            ctx.cop0[13] &= ~0x400u;
        }
        return;
    }
    if (phys == 0x1F801074u) {
        ctx.i_mask = val & 0x7FFu;
        return;
    }

    // SIO0
    if (phys >= 0x1F801040u && phys < 0x1F801050u) {
        if (ctx.pad) ctx.pad->write_reg(ctx, phys, val, 4);
        return;
    }

    // DMA registers
    if (phys >= 0x1F801080u && phys < 0x1F8010F0u) {
        int ch = (int)((phys - 0x1F801080u) >> 4);
        uint32_t reg = phys & 0xFu;
        if (reg == 0) ctx.dma[ch].madr = val & 0x00FFFFFFu;
        else if (reg == 4) ctx.dma[ch].bcr = val;
        else if (reg == 8) {
            ctx.dma[ch].chcr = val;
            if (val & (1u << 24)) psx_dma_exec(ctx, ch);
        }
        return;
    }
    if (phys == 0x1F8010F0u) { ctx.dpcr = val; return; }
    if (phys == 0x1F8010F4u) {
        // Bits 24..30 cleared by writing 1
        uint32_t ack = val & 0x7F000000u;
        ctx.dicr = (ctx.dicr & 0x7F000000u & ~ack) | (val & 0x00FFFFFFu);
        uint32_t flags = (ctx.dicr >> 24) & 0x7Fu;
        uint32_t enables = (ctx.dicr >> 16) & 0x7Fu;
        bool master = (ctx.dicr & (1u << 23)) && (flags & enables);
        if (master || (ctx.dicr & (1u << 15))) ctx.dicr |= (1u << 31);
        else ctx.dicr &= ~(1u << 31);
        return;
    }

    // Root Counters (Timers)
    if (phys >= 0x1F801100u && phys < 0x1F801130u) {
        if (ctx.timers) ctx.timers->write_reg(phys, val);
        return;
    }

    // CDROM
    if (phys >= 0x1F801800u && phys <= 0x1F801803u) {
        cd_register_write(ctx, phys, (uint8_t)val);
        return;
    }

    // GPU
    if (phys == 0x1F801810u) { if (ctx.gpu) ctx.gpu->write_gp0(val); return; }
    if (phys == 0x1F801814u) { if (ctx.gpu) ctx.gpu->write_gp1(val); return; }

    // MDEC
    if (phys == 0x1F801820u) { if (ctx.mdec) ctx.mdec->write_cmd(val); return; }
    if (phys == 0x1F801824u) { if (ctx.mdec) ctx.mdec->write_ctrl(val); return; }

    // SPU
    if (phys >= 0x1F801C00u && phys < 0x1F802000u) {
        if (ctx.spu) {
            ctx.spu->write_reg16(phys, (uint16_t)(val & 0xFFFFu));
            ctx.spu->write_reg16(phys + 2, (uint16_t)(val >> 16));
        }
        return;
    }
}

void psx_mmio_write16(PsxContext& ctx, uint32_t phys, uint16_t val) {
    if (phys >= 0x1F801C00u && phys < 0x1F802000u) {
        if (ctx.spu) ctx.spu->write_reg16(phys, val);
        return;
    }
    if (phys >= 0x1F801040u && phys < 0x1F801050u) {
        if (ctx.pad) ctx.pad->write_reg(ctx, phys, val, 2);
        return;
    }
    if (phys == 0x1F801070u) {
        ctx.i_stat &= val;
        if ((ctx.i_stat & ctx.i_mask) == 0) ctx.cop0[13] &= ~0x400u;
        return;
    }
    if (phys == 0x1F801074u) {
        ctx.i_mask = val & 0x7FFu;
        return;
    }
    if (phys >= 0x1F801100u && phys < 0x1F801130u) {
        if (ctx.timers) ctx.timers->write_reg(phys, val);
        return;
    }
}

void psx_mmio_write8(PsxContext& ctx, uint32_t phys, uint8_t val) {
    if (phys >= 0x1F801800u && phys <= 0x1F801803u) {
        cd_register_write(ctx, phys, (uint8_t)val);
        return;
    }
    if (phys >= 0x1F801040u && phys < 0x1F801050u) {
        if (ctx.pad) ctx.pad->write_reg(ctx, phys, val, 1);
        return;
    }
    psx_mmio_write32(ctx, phys & ~3u, (uint32_t)val << ((phys & 3u) * 8u));
}

// ---------------------------------------------------------------------------
// COP0 / Syscall / Break / Unknown handlers
// ---------------------------------------------------------------------------
void psx_mtc0(PsxContext& ctx, uint32_t reg, uint32_t val) {
    if (reg < 32) {
        ctx.cop0[reg] = val;
    }
}

void psx_rfe(PsxContext& ctx) {
    uint32_t sr = ctx.cop0[12];
    uint32_t mode = sr & 0x3Fu;
    ctx.cop0[12] = (sr & ~0x0Fu) | (mode >> 2);
}

void psx_syscall(PsxContext& ctx, uint32_t pc) {
    uint32_t fn = ctx.r[4]; // $a0
    switch (fn) {
        case 1: { // EnterCriticalSection
            uint32_t sr = ctx.cop0[12];
            uint32_t prev = (sr & 0x05u) ? 1u : 0u;
            ctx.cop0[12] = sr & ~0x05u;
            ctx.r[2] = prev;
            break;
        }
        case 2: { // ExitCriticalSection
            ctx.cop0[12] |= 0x05u;
            ctx.r[2] = 0;
            break;
        }
        default:
            if (ctx.trace_bios) {
                pal_log("[SYSCALL] fn=%u pc=0x%08X\n", fn, pc);
            }
            break;
    }
}

void psx_break(PsxContext& ctx, uint32_t pc, uint32_t code) {
    // PsyQ emits `break 0x1C00` for div-by-zero checks; log and continue cleanly.
    static uint32_t brk_count = 0;
    if (++brk_count <= 16) {
        pal_log("[BREAK] code=0x%X pc=0x%08X mod=%s\n",
                code, pc, ctx.active_module ? ctx.active_module->name : "none");
    }
}

void psx_unknown(PsxContext& ctx, uint32_t pc, uint32_t word) {
    static uint32_t unk_count = 0;
    if (++unk_count <= 16) {
        pal_log("[UNKNOWN INSN] 0x%08X at pc=0x%08X mod=%s\n",
                word, pc, ctx.active_module ? ctx.active_module->name : "none");
    }
}

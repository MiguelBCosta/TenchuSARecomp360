#include "spu/psx_spu.h"
#include "cdrom/psx_cdrom.h"
#include "cpu/psx_context.h"
#include "cpu/psx_mem.h"
#include "platform/pal.h"

#include <algorithm>
#include <cmath>
#include <cstring>

static const int32_t kAdpcmF0[5] = { 0, 60, 115, 98, 122 };
static const int32_t kAdpcmF1[5] = { 0, 0, -52, -55, -60 };

static inline int16_t clamp16(int32_t v) {
    return (int16_t)std::clamp(v, -32768, 32767);
}

static inline int32_t clamp_env(int32_t v) {
    return std::clamp(v, 0, 0x7FFF);
}

namespace {
// Windowed-sinc low-pass, one row per output phase (positions k/7 between two input samples).
struct SincTable {
    int16_t c[PsxSpu::kPhases][PsxSpu::kTaps];
    SincTable() {
        const double pi = 3.14159265358979323846;
        for (int p = 0; p < PsxSpu::kPhases; ++p) {
            double raw[PsxSpu::kTaps], sum = 0.0;
            for (int t = 0; t < PsxSpu::kTaps; ++t) {
                const double x = (double)(t - (PsxSpu::kTaps / 2 - 1)) - (double)p / PsxSpu::kPhases;
                const double a = pi * x * 0.92; // cut just below the input's Nyquist frequency
                const double sinc = (x == 0.0) ? 1.0 : std::sin(a) / a;
                const double w = 0.5 + 0.5 * std::cos(pi * x / (PsxSpu::kTaps / 2)); // Hann window
                raw[t] = sinc * w;
                sum += raw[t];
            }
            for (int t = 0; t < PsxSpu::kTaps; ++t) c[p][t] = (int16_t)std::lround(raw[t] / sum * 16384.0);
        }
    }
};
} // namespace

size_t PsxSpu::resample_xa(const int16_t* in_lr, size_t in_frames, size_t num, int16_t* out_lr) {
    static const SincTable table;
    const size_t out_frames = (in_frames * (size_t)kPhases) / num;
    // Index -kTaps..in_frames-1: the previous sector's tail followed by this one.
    auto sample = [&](ptrdiff_t i, int ch) -> int32_t {
        return (i < 0) ? xa_history[(kTaps + i) * 2 + ch] : in_lr[i * 2 + ch];
    };
    for (size_t i = 0; i < out_frames; ++i) {
        const size_t pos = i * num;
        const int16_t* k = table.c[pos % kPhases];
        const ptrdiff_t first = (ptrdiff_t)(pos / kPhases) - kTaps + 1;
        for (int ch = 0; ch < 2; ++ch) {
            int32_t acc = 0;
            for (int t = 0; t < kTaps; ++t) acc += sample(first + t, ch) * k[t];
            out_lr[i * 2 + ch] = clamp16(acc >> 14);
        }
    }
    for (int t = 0; t < kTaps; ++t) {
        for (int ch = 0; ch < 2; ++ch) xa_history[t * 2 + ch] = (int16_t)sample((ptrdiff_t)in_frames - kTaps + t, ch);
    }
    return out_frames;
}

// Catmull-Rom spline through p1 (frac = 0) and p2 (frac = 0x1000). Integer only: int to float
// conversions are expensive on the console, and this runs for every voice and sample.
static inline int32_t cubic(int32_t p0, int32_t p1, int32_t p2, int32_t p3, int32_t frac) {
    const int32_t t = frac >> 1; // 11 bits keeps every product inside 32 bits
    const int32_t a = -p0 + 3 * p1 - 3 * p2 + p3; // twice the spline coefficients
    const int32_t b = 2 * p0 - 5 * p1 + 4 * p2 - p3;
    const int32_t c = p2 - p0;
    const int32_t v = ((((((a * t) >> 11) + b) * t) >> 11) + c) * t;
    return clamp16(p1 + (v >> 12));
}

void PsxSpu::reset() {
    std::memset(ram, 0, sizeof(ram));
    std::memset(regs, 0, sizeof(regs));
    std::memset(xa_ring, 0, sizeof(xa_ring));
    std::memset(xa_history, 0, sizeof(xa_history));
    for (auto& v : voices) v = PsxSpuVoice{};
    transfer_addr = 0;
    spucnt = 0xC001u;
    spustat = 0x0001u;
    endx = 0;
    main_vol_l = main_vol_r = 0x7FFE;
    cd_vol_l = cd_vol_r = 0x7FFF;
    xa_prev_l[0] = xa_prev_l[1] = 0;
    xa_prev_r[0] = xa_prev_r[1] = 0;
    xa_rd = 0;
    xa_wr = 0;
    streaming = false;
    mix_buf.clear();
    mix_cycle_accum = 0;
}

uint16_t PsxSpu::read_reg16(uint32_t phys) {
    uint32_t off = (phys - 0x1F801C00u) >> 1;
    if (off >= 256) return 0;
    if (phys >= 0x1F801C00u && phys < 0x1F801D80u) {
        int vi = (int)((phys - 0x1F801C00u) >> 4);
        if ((phys & 0xFu) == 0xCu) {
            return (uint16_t)(voices[vi].env_level & 0x7FFFu);
        }
        return regs[off];
    }
    switch (phys) {
        case 0x1F801D9Cu: return (uint16_t)(endx & 0xFFFFu);
        case 0x1F801D9Eu: return (uint16_t)((endx >> 16) & 0xFFu);
        case 0x1F801DAEu: return spustat;
        case 0x1F801DB8u: return (uint16_t)main_vol_l;
        case 0x1F801DBAu: return (uint16_t)main_vol_r;
        default: return regs[off];
    }
}

void PsxSpu::write_reg16(uint32_t phys, uint16_t val) {
    uint32_t off = (phys - 0x1F801C00u) >> 1;
    if (off >= 256) return;
    regs[off] = val;

    if (phys >= 0x1F801C00u && phys < 0x1F801D80u) {
        int vi = (int)((phys - 0x1F801C00u) >> 4);
        uint32_t r = phys & 0xFu;
        PsxSpuVoice& v = voices[vi];
        if (r == 0) {
            // Fixed volume mode when bit 15 == 0: 15-bit signed -> 16-bit signed.
            if ((val & 0x8000u) == 0) v.vol_l = (int16_t)(val << 1);
        } else if (r == 2) {
            if ((val & 0x8000u) == 0) v.vol_r = (int16_t)(val << 1);
        } else if (r == 4) v.pitch = val;
        else if (r == 6) v.start_addr = ((uint32_t)val << 3) & (RAM_SIZE - 1u);
        else if (r == 8) v.adsr_lo = val;
        else if (r == 10) v.adsr_hi = val;
        else if (r == 14) { v.loop_addr = ((uint32_t)val << 3) & (RAM_SIZE - 1u); v.loop_set = true; }
        return;
    }

    switch (phys) {
        case 0x1F801D80u:
            if ((val & 0x8000u) == 0) main_vol_l = (int16_t)(val << 1);
            break;
        case 0x1F801D82u:
            if ((val & 0x8000u) == 0) main_vol_r = (int16_t)(val << 1);
            break;
        case 0x1F801D88u: // KON lo (0..15)
            for (int i = 0; i < 16; ++i) {
                if (val & (1u << i)) {
                    PsxSpuVoice& v = voices[i];
                    v.key_on = true;
                    v.cur_addr = v.start_addr;
                    v.prev1 = v.prev2 = 0;
                    v.interp_prev = 0;
                    v.history[0] = v.history[1] = 0;
                    v.sample_pos = 0;
                    v.dec_idx = 28;
                    v.block_flags = 0;
                    v.env_level = 0;
                    v.adsr_phase = AdsrPhase::Attack;
                    v.adsr_cycles = 0;
                    endx &= ~(1u << i);
                }
            }
            break;
        case 0x1F801D8Au: // KON hi (16..23)
            for (int i = 0; i < 8; ++i) {
                if (val & (1u << i)) {
                    int vi = 16 + i;
                    PsxSpuVoice& v = voices[vi];
                    v.key_on = true;
                    v.cur_addr = v.start_addr;
                    v.prev1 = v.prev2 = 0;
                    v.interp_prev = 0;
                    v.history[0] = v.history[1] = 0;
                    v.sample_pos = 0;
                    v.dec_idx = 28;
                    v.block_flags = 0;
                    v.env_level = 0;
                    v.adsr_phase = AdsrPhase::Attack;
                    v.adsr_cycles = 0;
                    endx &= ~(1u << vi);
                }
            }
            break;
        case 0x1F801D8Cu: // KOFF lo
            for (int i = 0; i < 16; ++i) {
                if (val & (1u << i)) {
                    PsxSpuVoice& v = voices[i];
                    if (v.key_on && v.adsr_phase != AdsrPhase::Off) {
                        v.adsr_phase = AdsrPhase::Release;
                        v.adsr_cycles = 0;
                    }
                }
            }
            break;
        case 0x1F801D8Eu: // KOFF hi
            for (int i = 0; i < 8; ++i) {
                if (val & (1u << i)) {
                    PsxSpuVoice& v = voices[16 + i];
                    if (v.key_on && v.adsr_phase != AdsrPhase::Off) {
                        v.adsr_phase = AdsrPhase::Release;
                        v.adsr_cycles = 0;
                    }
                }
            }
            break;
        case 0x1F801DA6u:
            transfer_addr = ((uint32_t)val << 3) & (RAM_SIZE - 1u);
            break;
        case 0x1F801DA8u: // Manual FIFO write
            ram[transfer_addr] = (uint8_t)(val & 0xFFu);
            ram[(transfer_addr + 1) & (RAM_SIZE - 1u)] = (uint8_t)(val >> 8);
            transfer_addr = (transfer_addr + 2u) & (RAM_SIZE - 1u);
            break;
        case 0x1F801DAAu:
            spucnt = val;
            spustat = (spustat & ~0x3Fu) | (val & 0x3Fu);
            break;
        case 0x1F801DB0u: cd_vol_l = (int16_t)val; break;
        case 0x1F801DB2u: cd_vol_r = (int16_t)val; break;
        default: break;
    }
}

void PsxSpu::dma_transfer(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr) {
    bool to_spu = (chcr & 1u) != 0;
    uint32_t bs = bcr & 0xFFFFu;
    uint32_t ba = (bcr >> 16) & 0xFFFFu;
    uint32_t bytes = ((ba == 0) ? bs : bs * ba) * 4u;
    uint32_t addr = madr & 0x001FFFFCu;

    for (uint32_t i = 0; i < bytes; ++i) {
        if (to_spu) {
            ram[transfer_addr] = ctx.ram[(addr + i) & 0x001FFFFFu];
        } else {
            ctx.ram[(addr + i) & 0x001FFFFFu] = ram[transfer_addr];
        }
        transfer_addr = (transfer_addr + 1u) & (RAM_SIZE - 1u);
    }
}

void PsxSpu::decode_adpcm_block(PsxSpuVoice& v) {
    uint32_t a = v.cur_addr & (RAM_SIZE - 16u);
    uint8_t header = ram[a];
    uint8_t flags = ram[a + 1];
    int shift = header & 0x0Fu;
    if (shift > 12) shift = 9;
    int filter = (header >> 4) & 0x07u;
    if (filter > 4) filter = 4;
    int32_t f0 = kAdpcmF0[filter];
    int32_t f1 = kAdpcmF1[filter];

    if (flags & 4u) v.loop_addr = a;
    for (int i = 0; i < 28; ++i) {
        uint8_t byte = ram[a + 2 + (i >> 1)];
        int32_t nib = (i & 1) ? (byte >> 4) : (byte & 0x0Fu);
        if (nib & 8) nib -= 16;
        int32_t sample = (nib << (12 - shift)) + ((f0 * v.prev1 + f1 * v.prev2 + 32) >> 6);
        int16_t s16 = clamp16(sample);
        v.prev2 = v.prev1;
        v.prev1 = s16;
        v.decoded[i] = s16;
    }

    v.block_flags = flags & 3u;
    if (flags & 1u) {
        // Keep playing these 28 samples before honoring end/loop on block wrap.
        v.cur_addr = v.loop_addr;
    } else {
        v.cur_addr = (v.cur_addr + 16u) & (RAM_SIZE - 16u);
    }
}

void PsxSpu::step_adsr(PsxSpuVoice& v) {
    if (v.adsr_phase == AdsrPhase::Off) {
        v.env_level = 0;
        return;
    }

    if (v.adsr_cycles > 0) {
        v.adsr_cycles--;
        return;
    }

    switch (v.adsr_phase) {
        case AdsrPhase::Attack: {
            bool exp = ((v.adsr_lo >> 15) & 1u) != 0;
            int shift = (int)((v.adsr_lo >> 10) & 0x1Fu);
            int step_idx = (int)((v.adsr_lo >> 8) & 3u);
            int32_t cycles = 1 << std::max(0, shift - 11);
            int32_t step = (7 - step_idx) << std::max(0, 11 - shift);
            if (exp && v.env_level > 0x6000) cycles *= 4;
            v.adsr_cycles = cycles - 1;
            v.env_level = clamp_env(v.env_level + step);
            if (v.env_level >= 0x7FFF) {
                v.env_level = 0x7FFF;
                v.adsr_phase = AdsrPhase::Decay;
                v.adsr_cycles = 0;
            }
            break;
        }
        case AdsrPhase::Decay: {
            int shift = (int)((v.adsr_lo >> 4) & 0x0Fu);
            int32_t cycles = 1 << std::max(0, shift - 11);
            int32_t step = -(8 << std::max(0, 11 - shift));
            step = (step * v.env_level) >> 15;
            if (step == 0) step = -1;
            v.adsr_cycles = cycles - 1;
            v.env_level = clamp_env(v.env_level + step);
            int32_t sustain_level = ((int32_t)(v.adsr_lo & 0x0Fu) + 1) * 0x800;
            if (v.env_level <= sustain_level) {
                v.adsr_phase = AdsrPhase::Sustain;
                v.adsr_cycles = 0;
            }
            break;
        }
        case AdsrPhase::Sustain: {
            bool exp = ((v.adsr_hi >> 15) & 1u) != 0;
            bool dec = ((v.adsr_hi >> 14) & 1u) != 0;
            int shift = (int)((v.adsr_hi >> 8) & 0x1Fu);
            int step_idx = (int)((v.adsr_hi >> 6) & 3u);
            if (shift == 31) {
                // Infinite sustain
                v.adsr_cycles = 0;
                break;
            }
            int32_t cycles = 1 << std::max(0, shift - 11);
            int32_t shift_amt = std::max(0, 11 - shift);
            int32_t step = dec ? -((8 - step_idx) << shift_amt) : ((7 - step_idx) << shift_amt);
            if (exp) {
                if (dec) {
                    step = (step * v.env_level) >> 15;
                    if (step == 0) step = -1;
                } else if (v.env_level > 0x6000) {
                    cycles *= 4;
                }
            }
            v.adsr_cycles = cycles - 1;
            v.env_level = clamp_env(v.env_level + step);
            break;
        }
        case AdsrPhase::Release: {
            bool exp = ((v.adsr_hi >> 5) & 1u) != 0;
            int shift = (int)(v.adsr_hi & 0x1Fu);
            int32_t cycles = 1 << std::max(0, shift - 11);
            int32_t step = -(8 << std::max(0, 11 - shift));
            if (exp) {
                step = (step * v.env_level) >> 15;
                if (step == 0) step = -1;
            }
            v.adsr_cycles = cycles - 1;
            v.env_level = clamp_env(v.env_level + step);
            if (v.env_level <= 0) {
                v.env_level = 0;
                v.adsr_phase = AdsrPhase::Off;
                v.key_on = false;
            }
            break;
        }
        case AdsrPhase::Off:
            break;
    }
}

void PsxSpu::push_xa_sector(const uint8_t subheader[4], const uint8_t payload[2324]) {
    uint8_t coding = subheader[3];
    bool stereo = (coding & 0x03u) == 1;
    bool rate_18900 = ((coding >> 2) & 0x03u) == 1;
    bool bits_8 = ((coding >> 4) & 0x03u) == 1;
    if (bits_8) return; // Tenchu uses standard 4-bit ADPCM

    // 18 sound groups per sector, 128 bytes per group
    std::vector<int16_t> out_lr;
    out_lr.reserve(18 * 28 * 8);

    auto decode_unit = [&](const uint8_t* sg, int unit, int16_t prev[2], int16_t out[28]) {
        uint8_t hdr = sg[4 + unit];
        int s_val = hdr & 0x0Fu;
        if (s_val > 12) s_val = 9;
        int shift = 12 - s_val;
        int filter = (hdr >> 4) & 0x03u;
        int32_t f0 = kAdpcmF0[filter];
        int32_t f1 = kAdpcmF1[filter];
        for (int s = 0; s < 28; ++s) {
            uint8_t b = sg[16 + s * 4 + (unit >> 1)];
            int32_t nib = (unit & 1) ? (b >> 4) : (b & 0x0Fu);
            if (nib & 8) nib -= 16;
            int32_t val = (nib << shift) + ((f0 * prev[0] + f1 * prev[1] + 32) >> 6);
            int16_t s16 = clamp16(val);
            prev[1] = prev[0];
            prev[0] = s16;
            out[s] = s16;
        }
    };

    for (int g = 0; g < 18; ++g) {
        const uint8_t* sg = payload + g * 128;
        if (stereo) {
            for (int u = 0; u < 8; u += 2) {
                int16_t l[28], r[28];
                decode_unit(sg, u, xa_prev_l, l);
                decode_unit(sg, u + 1, xa_prev_r, r);
                for (int i = 0; i < 28; ++i) {
                    out_lr.push_back(l[i]); out_lr.push_back(r[i]);
                }
            }
        } else {
            for (int u = 0; u < 8; ++u) {
                int16_t m[28];
                decode_unit(sg, u, xa_prev_l, m);
                for (int i = 0; i < 28; ++i) {
                    out_lr.push_back(m[i]); out_lr.push_back(m[i]);
                }
            }
        }
    }

    const size_t in_frames = out_lr.size() / 2;
    if (in_frames == 0) return;

    // Linear-interpolation resample to 44100 Hz:
    //   37800 Hz -> 44100 Hz: ratio = 6 / 7 (exact)
    //   18900 Hz -> 44100 Hz: ratio = 3 / 7 (exact)
    const size_t num = rate_18900 ? 3u : 6u;
    const size_t den = 7u;
    const size_t out_frames = (in_frames * den) / num;

    uint32_t free_frames = XA_RING_FRAMES - (xa_wr - xa_rd);
    if (out_frames > free_frames) {
        // Drop oldest frames instead of wiping the entire buffer.
        const uint32_t drop = (uint32_t)(out_frames - free_frames);
        if (drop >= (xa_wr - xa_rd)) {
            xa_rd = xa_wr;
        } else {
            xa_rd += drop;
        }
    }

    std::vector<int16_t> smooth;
    if (high_quality) {
        smooth.resize(out_frames * 2);
        resample_xa(out_lr.data(), in_frames, num, smooth.data());
    }

    for (size_t i = 0; i < out_frames; ++i) {
        const size_t pos_num = i * num;
        const size_t s0 = pos_num / den;
        const size_t frac = pos_num % den;
        const size_t idx0 = (s0 < in_frames) ? s0 : (in_frames - 1);
        const size_t idx1 = (idx0 + 1 < in_frames) ? (idx0 + 1) : idx0;

        int32_t l0 = out_lr[idx0 * 2 + 0];
        int32_t r0 = out_lr[idx0 * 2 + 1];
        int32_t l1 = out_lr[idx1 * 2 + 0];
        int32_t r1 = out_lr[idx1 * 2 + 1];

        int16_t ol = (int16_t)(l0 + ((l1 - l0) * (int32_t)frac) / (int32_t)den);
        int16_t or_ = (int16_t)(r0 + ((r1 - r0) * (int32_t)frac) / (int32_t)den);

        if (high_quality) {
            ol = smooth[i * 2 + 0];
            or_ = smooth[i * 2 + 1];
        }

        const uint32_t wi = (xa_wr & XA_RING_MASK) * 2u;
        xa_ring[wi + 0] = ol;
        xa_ring[wi + 1] = or_;
        xa_wr++;
    }
}

void PsxSpu::mix_samples(PsxContext& ctx, uint32_t num_frames) {
    mix_buf.resize(num_frames * 2);

    const bool spu_enabled = (spucnt & 0x8000u) != 0;
    const bool spu_unmuted = (spucnt & 0x4000u) != 0;
    const bool cd_audio_on = (spucnt & 0x0001u) != 0;

    if (!spu_enabled) {
        std::memset(mix_buf.data(), 0, num_frames * 2u * sizeof(int16_t));
        if (ctx.pal && !ctx.pal->headless) {
            pal_audio_push(*ctx.pal, mix_buf.data(), num_frames);
        }
        return;
    }

    for (uint32_t i = 0; i < num_frames; ++i) {
        int32_t acc_l = 0;
        int32_t acc_r = 0;

        if (spu_unmuted) {
            for (int vi = 0; vi < 24; ++vi) {
                PsxSpuVoice& v = voices[vi];
                if (!v.key_on) continue;

                while (v.dec_idx >= 28) {
                    if (v.block_flags & 1u) {
                        endx |= (1u << vi);
                        if ((v.block_flags & 2u) == 0) {
                            v.env_level = 0;
                            v.adsr_phase = AdsrPhase::Off;
                            v.key_on = false;
                            break;
                        }
                    }
                    decode_adpcm_block(v);
                    v.dec_idx -= 28;
                }
                if (!v.key_on) continue;

                const int32_t frac = (int32_t)(v.sample_pos & 0xFFFu);
                // The cubic runs one sample behind so that it has a neighbour on both sides.
                int32_t smp = high_quality
                    ? cubic(v.history[0], v.history[1], v.interp_prev, v.decoded[v.dec_idx], frac)
                    : v.interp_prev + (((v.decoded[v.dec_idx] - v.interp_prev) * frac) >> 12);

                step_adsr(v);
                smp = (smp * v.env_level) >> 15;

                acc_l += (smp * v.vol_l) >> 15;
                acc_r += (smp * v.vol_r) >> 15;

                v.sample_pos += std::min<uint32_t>(v.pitch, 0x4000u);
                while (v.sample_pos >= 0x1000u) {
                    v.sample_pos -= 0x1000u;
                    v.history[0] = v.history[1];
                    v.history[1] = v.interp_prev;
                    v.interp_prev = v.decoded[v.dec_idx];
                    v.dec_idx++;
                    if (v.dec_idx >= 28) {
                        if (v.block_flags & 1u) {
                            endx |= (1u << vi);
                            if ((v.block_flags & 2u) == 0) {
                                v.env_level = 0;
                                v.adsr_phase = AdsrPhase::Off;
                                v.key_on = false;
                                break;
                            }
                        }
                        decode_adpcm_block(v);
                        v.dec_idx -= 28;
                    }
                }
            }
        }

        if (cd_audio_on && xa_wr != xa_rd) {
            const uint32_t ri = (xa_rd & XA_RING_MASK) * 2u;
            int32_t xl = xa_ring[ri + 0];
            int32_t xr = xa_ring[ri + 1];
            xa_rd++;
            acc_l += (xl * cd_vol_l) >> 15;
            acc_r += (xr * cd_vol_r) >> 15;
        }

        acc_l = (acc_l * main_vol_l) >> 15;
        acc_r = (acc_r * main_vol_r) >> 15;

        mix_buf[i * 2 + 0] = clamp16(acc_l);
        mix_buf[i * 2 + 1] = clamp16(acc_r);
    }

    if (ctx.pal && !ctx.pal->headless) {
        pal_audio_push(*ctx.pal, mix_buf.data(), num_frames);
    }
}

void PsxSpu::advance_stream(PsxContext& ctx, uint32_t cpu_cycles) {
    if (!ctx.cdrom || ctx.cdrom->reading) { // a real drive read takes over, as it would on the console
        streaming = false;
        return;
    }
    stream_accum += (int32_t)cpu_cycles;
    while (stream_accum >= kCyclesPerSector) {
        stream_accum -= kCyclesPerSector;
        uint8_t sector[2352];
        if (!ctx.cdrom->read_raw_sector(stream_lba, sector)) {
            streaming = false;
            return;
        }
        ++stream_lba;
        const uint8_t* sub = sector + 16; // file, channel, submode, coding
        if ((sub[2] & 0x44u) == 0x44u && sub[0] == 1u && sub[1] == stream_channel) {
            push_xa_sector(sub, sector + 24);
        }
    }
}

void PsxSpu::tick(PsxContext& ctx, uint32_t cpu_cycles) {
    if (streaming) advance_stream(ctx, cpu_cycles);
    // 33.8688 MHz / 44.1 kHz = 768 cycles per sample
    mix_cycle_accum += (int32_t)cpu_cycles;
    if (mix_cycle_accum >= 768 * 128) {
        uint32_t frames = (uint32_t)(mix_cycle_accum / 768);
        mix_cycle_accum %= 768;
        mix_samples(ctx, frames);
    }
}

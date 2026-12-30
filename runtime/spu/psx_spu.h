#pragma once

#include <cstdint>
#include <vector>

struct PsxContext;

enum class AdsrPhase : uint8_t {
    Off,
    Attack,
    Decay,
    Sustain,
    Release,
};

struct PsxSpuVoice {
    int16_t   vol_l = 0;
    int16_t   vol_r = 0;
    uint16_t  pitch = 0x1000;
    uint32_t  start_addr = 0;
    uint32_t  cur_addr = 0;
    uint32_t  loop_addr = 0;
    uint16_t  adsr_lo = 0;
    uint16_t  adsr_hi = 0;
    bool      key_on = false;
    bool      loop_set = false;
    int16_t   prev1 = 0;
    int16_t   prev2 = 0;
    int16_t   interp_prev = 0;
    int16_t   history[2] = {}; // the two samples before interp_prev (cubic interpolation)
    int16_t   decoded[28] = {};
    uint32_t  sample_pos = 0; // 20.12 fixed point
    uint32_t  dec_idx = 28;
    uint8_t   block_flags = 0;
    int32_t   env_level = 0; // 0..0x7FFF
    AdsrPhase adsr_phase = AdsrPhase::Off;
    int32_t   adsr_cycles = 0;
};

struct PsxSpu {
    static constexpr uint32_t RAM_SIZE = 512 * 1024;
    static constexpr uint32_t XA_RING_FRAMES = 16384; // power of 2
    static constexpr uint32_t XA_RING_MASK = XA_RING_FRAMES - 1u;

    uint8_t ram[RAM_SIZE] = {};
    uint16_t regs[256] = {}; // 0x1F801C00..0x1F801DFF (512 bytes = 256 u16)
    PsxSpuVoice voices[24];

    uint32_t transfer_addr = 0;
    uint16_t spucnt = 0xC001u;
    uint16_t spustat = 0x0001u;
    uint32_t endx = 0;
    int16_t  main_vol_l = 0x7FFE;
    int16_t  main_vol_r = 0x7FFE;
    int16_t  cd_vol_l = 0x7FFF;
    int16_t  cd_vol_r = 0x7FFF;

    // CD-XA ADPCM decoder state & stereo ring buffer @ 44.1 kHz
    int16_t xa_prev_l[2] = {};
    int16_t xa_prev_r[2] = {};
    int16_t xa_ring[XA_RING_FRAMES * 2] = {};
    uint32_t xa_rd = 0;
    uint32_t xa_wr = 0;

    // false keeps the plain linear interpolation of voices and streamed audio.
    bool high_quality = true;
    static constexpr int kTaps = 16, kPhases = 7;
    int16_t xa_history[kTaps * 2] = {}; // last input frames of the previous sector

    // Native XA streaming (mods/native_xa.cpp): one disc sector per 1/150 s, as the drive did.
    static constexpr int32_t kCyclesPerSector = 225792;
    bool streaming = false;
    uint8_t stream_channel = 0;
    uint32_t stream_lba = 0;
    int32_t stream_accum = 0;
    void set_stream_channel(uint8_t channel) { stream_channel = channel; }
    void start_stream(uint32_t lba) { streaming = true; stream_lba = lba; stream_accum = 0; }
    void stop_stream() { streaming = false; }
    bool stream_active() const { return streaming; }
    uint32_t stream_position() const { return stream_lba; }
    void advance_stream(PsxContext& ctx, uint32_t cpu_cycles);

    // Mixing buffer
    std::vector<int16_t> mix_buf;
    int32_t mix_cycle_accum = 0;

    void reset();
    uint16_t read_reg16(uint32_t phys);
    void write_reg16(uint32_t phys, uint16_t val);
    void dma_transfer(PsxContext& ctx, uint32_t madr, uint32_t bcr, uint32_t chcr);
    // Streamed audio to 44.1 kHz: out = in * 7 / num (num = 6 for 37.8 kHz, 3 for 18.9 kHz).
    size_t resample_xa(const int16_t* in_lr, size_t in_frames, size_t num, int16_t* out_lr);
    void push_xa_sector(const uint8_t subheader[4], const uint8_t payload[2324]);
    void tick(PsxContext& ctx, uint32_t cpu_cycles);

    // Exposed for unit testing / diagnostics
    void mix_samples(PsxContext& ctx, uint32_t num_frames);

private:
    void decode_adpcm_block(PsxSpuVoice& v);
    void step_adsr(PsxSpuVoice& v);
};

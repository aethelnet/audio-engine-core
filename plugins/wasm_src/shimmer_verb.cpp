// ============================================================================
// Aethel WASM FX: Ethereal Pitch-Shifted Shimmer Reverb (shimmer_verb.wasm)
// Input Allpass Diffuser + 4-Line Hadamard FDN + Dual-Grain +1 Octave Pitch Shifter
// Params: [0] Decay, [1] Shimmer, [2] Tone, [3] Size, [4] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

// Mutually prime FDN delay lengths (up to ~85 ms @ 48 kHz)
static constexpr uint32_t kFdnMax = 4096;
static constexpr uint32_t kFdnMask = kFdnMax - 1;
static constexpr float kFdnBase[4] = {1487.0f, 1933.0f, 2411.0f, 2971.0f};

static float g_fdn[4][kFdnMax];
static uint32_t g_fdn_wr[4] = {0, 0, 0, 0};
static float g_damp[4] = {0, 0, 0, 0};
static float g_dc_x[4] = {0, 0, 0, 0};
static float g_dc_y[4] = {0, 0, 0, 0};

// 2-stage stereo input diffusion allpass
static constexpr uint32_t kApLen0 = 337;
static constexpr uint32_t kApLen1 = 541;
static float g_ap0_l[kApLen0], g_ap0_r[kApLen0];
static float g_ap1_l[kApLen1], g_ap1_r[kApLen1];
static uint32_t g_ap0_i = 0, g_ap1_i = 0;

// Dual-grain +1 Octave Pitch Shifter ring buffer (stereo)
static constexpr uint32_t kPitchBufSize = 4096;
static constexpr uint32_t kPitchBufMask = kPitchBufSize - 1;
static constexpr float kGrainLen = 2048.0f; // ~42.6 ms smooth grain window
static float g_pbuf_l[kPitchBufSize];
static float g_pbuf_r[kPitchBufSize];
static uint32_t g_pwr = 0;
static float g_gphase = 0.0f; // [0..1) phase for +1 octave pitch grain A (B is +0.5)

// Slow tank modulation LFO for lush chorus-like shimmer tail
static float g_lfo_phase = 0.0f;
static float g_sr = 48000.0f;

static float g_params[5] = {0.72f, 0.48f, 0.62f, 0.65f, 0.42f};
static float g_smooth[5] = {0.72f, 0.48f, 0.62f, 0.65f, 0.42f};
static const char* kParamNames[5] = {"Decay", "Shimmer", "Tone", "Size", "Mix"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float read_lin(const float* buf, uint32_t mask, uint32_t wr, float delay) noexcept {
    const float d = aethel_clamp(delay, 1.0f, (float)(mask - 2));
    const uint32_t di = (uint32_t)d;
    const float f = d - (float)di;
    const float s0 = buf[(wr - di) & mask];
    const float s1 = buf[(wr - di - 1u) & mask];
    return s0 + f * (s1 - s0);
}

// True Hann window using aethel_cos01: 0 at t=0, 1 at t=0.5, 0 at t=1; hann(t)+hann(t+0.5)==1
static inline float hann01(float t) noexcept {
    return 0.5f * (1.0f + aethel_cos01(t));
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    for (int k = 0; k < 4; ++k) {
        for (uint32_t i = 0; i < kFdnMax; ++i) g_fdn[k][i] = 0.0f;
        g_fdn_wr[k] = 0;
        g_damp[k] = 0.0f;
        g_dc_x[k] = 0.0f;
        g_dc_y[k] = 0.0f;
    }
    for (uint32_t i = 0; i < kApLen0; ++i) { g_ap0_l[i] = 0.0f; g_ap0_r[i] = 0.0f; }
    for (uint32_t i = 0; i < kApLen1; ++i) { g_ap1_l[i] = 0.0f; g_ap1_r[i] = 0.0f; }
    g_ap0_i = 0;
    g_ap1_i = 0;
    for (uint32_t i = 0; i < kPitchBufSize; ++i) { g_pbuf_l[i] = 0.0f; g_pbuf_r[i] = 0.0f; }
    g_pwr = 0;
    g_gphase = 0.0f;
    g_lfo_phase = 0.0f;
    for (int i = 0; i < 5; ++i) g_smooth[i] = g_params[i];
}

AETHEL_EXPORT("sov_get_num_params")
uint32_t sov_get_num_params() { return 5; }

AETHEL_EXPORT("sov_get_param_name")
uint32_t sov_get_param_name(uint32_t id) {
    return (id < 5) ? (uint32_t)(uintptr_t)kParamNames[id] : 0u;
}

AETHEL_EXPORT("sov_set_param")
void sov_set_param(uint32_t id, float value) {
    if (id < 5) g_params[id] = aethel_clamp(value, 0.0f, 1.0f);
}

AETHEL_EXPORT("sov_get_param")
float sov_get_param(uint32_t id) {
    return (id < 5) ? g_params[id] : 0.0f;
}

AETHEL_EXPORT("sov_process")
void sov_process(uint32_t num_frames) {
    if (num_frames > kAethelMaxBlock) num_frames = kAethelMaxBlock;

    const float sr_scale = aethel_clamp(g_sr / 48000.0f, 0.5f, 1.35f);
    const float lfo_inc = 0.37f / g_sr;
    // +1 octave upward shift: read pointer advances at 2x write speed -> delay shrinks by 1 sample/sample
    const float grain_inc = 1.0f / kGrainLen;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.003f;
        }
        const float decay   = g_smooth[0];
        const float shimmer = g_smooth[1];
        const float tone    = g_smooth[2];
        const float size    = g_smooth[3];
        const float wet     = g_smooth[4];
        const float dry     = 1.0f - wet * 0.55f;

        // Feedback gain calibrated for lush 1s -> 10s cathedral shimmer tails (soft-limited in tank!)
        const float fb = 0.56f + decay * 0.415f;     // [0.56 .. 0.975]
        const float shim_fb = shimmer * 0.55f;       // Lush +1 octave reinjection
        const float damp_c = 0.18f + tone * 0.76f;   // 1-pole LP alpha (preserves bright shimmer sparkle)
        const float size_mul = (0.48f + size * 0.76f) * sr_scale;

        const float xl = in_l[i];
        const float xr = in_r[i];

        // 1. Two-stage input allpass diffusion
        const float ap0_bl = g_ap0_l[g_ap0_i];
        const float ap0_br = g_ap0_r[g_ap0_i];
        const float d0l = ap0_bl - 0.55f * xl;
        const float d0r = ap0_br - 0.55f * xr;
        g_ap0_l[g_ap0_i] = xl + 0.55f * d0l;
        g_ap0_r[g_ap0_i] = xr + 0.55f * d0r;
        if (++g_ap0_i >= kApLen0) g_ap0_i = 0;

        const float ap1_bl = g_ap1_l[g_ap1_i];
        const float ap1_br = g_ap1_r[g_ap1_i];
        const float d1l = ap1_bl - 0.55f * d0l;
        const float d1r = ap1_br - 0.55f * d0r;
        g_ap1_l[g_ap1_i] = d0l + 0.55f * d1l;
        g_ap1_r[g_ap1_i] = d0r + 0.55f * d1r;
        if (++g_ap1_i >= kApLen1) g_ap1_i = 0;

        // 2. Read 4 modulated FDN delay taps
        const float mod0 = aethel_sin01(g_lfo_phase) * 9.0f;
        const float mod1 = aethel_cos01(g_lfo_phase) * 9.0f;
        g_lfo_phase += lfo_inc;
        if (g_lfo_phase >= 1.0f) g_lfo_phase -= 1.0f;

        float t[4];
        t[0] = read_lin(g_fdn[0], kFdnMask, g_fdn_wr[0], kFdnBase[0] * size_mul + mod0);
        t[1] = read_lin(g_fdn[1], kFdnMask, g_fdn_wr[1], kFdnBase[1] * size_mul + mod1);
        t[2] = read_lin(g_fdn[2], kFdnMask, g_fdn_wr[2], kFdnBase[2] * size_mul - mod0);
        t[3] = read_lin(g_fdn[3], kFdnMask, g_fdn_wr[3], kFdnBase[3] * size_mul - mod1);

        // Stereo wet tap from tank
        const float tank_l = (t[0] + t[2]) * 0.5f;
        const float tank_r = (t[1] + t[3]) * 0.5f;

        // 3. Dual-grain +1 Octave Pitch Shifter running on tank output
        g_pbuf_l[g_pwr] = tank_l;
        g_pbuf_r[g_pwr] = tank_r;

        const float ph_a = g_gphase;
        float ph_b = g_gphase + 0.5f;
        if (ph_b >= 1.0f) ph_b -= 1.0f;

        // Delay decreases from kGrainLen -> 2 as phase goes 0 -> 1 (+1 octave upward!)
        const float del_a = 2.0f + (1.0f - ph_a) * kGrainLen;
        const float del_b = 2.0f + (1.0f - ph_b) * kGrainLen;
        const float wa = hann01(ph_a);
        const float wb = hann01(ph_b);

        const float oct_l = read_lin(g_pbuf_l, kPitchBufMask, g_pwr, del_a) * wa
                          + read_lin(g_pbuf_l, kPitchBufMask, g_pwr, del_b) * wb;
        const float oct_r = read_lin(g_pbuf_r, kPitchBufMask, g_pwr, del_a) * wa
                          + read_lin(g_pbuf_r, kPitchBufMask, g_pwr, del_b) * wb;

        g_pwr = (g_pwr + 1u) & kPitchBufMask;
        g_gphase += grain_inc;
        if (g_gphase >= 1.0f) g_gphase -= 1.0f;

        // 4. Orthogonal 4x4 Hadamard Mixing Matrix (norm 0.5 = energy preserving!)
        const float s0 =  0.5f * (t[0] + t[1] + t[2] + t[3]);
        const float s1 =  0.5f * (t[0] - t[1] + t[2] - t[3]);
        const float s2 =  0.5f * (t[0] + t[1] - t[2] - t[3]);
        const float s3 =  0.5f * (t[0] - t[1] - t[2] + t[3]);
        const float h[4] = {s0, s1, s2, s3};

        // Feed input + pitch-shifted shimmer back into FDN with damping, DC-block, soft ceiling
        const float inj[4] = {
            d1l * 0.65f + oct_l * shim_fb,
            d1r * 0.65f + oct_r * shim_fb,
            d1l * 0.65f + oct_r * shim_fb,
            d1r * 0.65f + oct_l * shim_fb
        };
        const float base_fb = fb * (1.0f - shimmer * 0.12f);

        for (int k = 0; k < 4; ++k) {
            float v = h[k] * base_fb + inj[k];
            // High-frequency damping LP
            g_damp[k] = flush_denorm(g_damp[k] + damp_c * (v - g_damp[k]));
            // Gentle DC blocker (~25 Hz) so octave feedback stays crystal clear
            const float dc = g_damp[k] - g_dc_x[k] + 0.996f * g_dc_y[k];
            g_dc_x[k] = g_damp[k];
            g_dc_y[k] = flush_denorm(dc);
            // Soft tape safety ceiling lets max Decay + max Shimmer bloom infinitely without clipping!
            g_fdn[k][g_fdn_wr[k]] = aethel_tanh(dc * 0.90f) * 1.11f;
            g_fdn_wr[k] = (g_fdn_wr[k] + 1u) & kFdnMask;
        }

        // Blend reverb tank + direct shimmer sheen (balanced wet headroom)
        const float rv_l = (tank_l + oct_l * (shimmer * 0.42f)) * 0.92f;
        const float rv_r = (tank_r + oct_r * (shimmer * 0.42f)) * 0.92f;
        out_l[i] = xl * dry + rv_l * wet;
        out_r[i] = xr * dry + rv_r * wet;
    }
}

} // extern "C"

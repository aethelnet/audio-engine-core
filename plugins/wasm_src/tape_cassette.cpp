// ============================================================================
// Aethel WASM FX: Vintage Cassette & Lo-Fi Tape (tape_cassette.wasm)
// Dual-LFO Wow & Flutter + Asymmetric Tape Saturation + Head Roll-off + Hiss/Crackle
// Params: [0] Wobble, [1] Drive, [2] Tone, [3] Noise, [4] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr uint32_t kBufSize = 4096;
static constexpr uint32_t kBufMask = kBufSize - 1;

static float g_buf_l[kBufSize];
static float g_buf_r[kBufSize];
static uint32_t g_wr = 0;
static float g_sr = 48000.0f;

// Wow (slow) & Flutter (fast) LFO phases
static float g_wow_phase = 0.0f;
static float g_flt_phase = 0.0f;

// Tone LP & DC blocker / HPF states
static float g_lp_l = 0.0f, g_lp_r = 0.0f;
static float g_hp_x_l = 0.0f, g_hp_y_l = 0.0f;
static float g_hp_x_r = 0.0f, g_hp_y_r = 0.0f;

// Hiss filter & PRNG state
static uint32_t g_rng = 0xA37E1C45u;
static float g_hiss_lp_l = 0.0f, g_hiss_lp_r = 0.0f;
static float g_hiss_hp_l = 0.0f, g_hiss_hp_r = 0.0f;
static float g_crackle_env = 0.0f;

// Smoothed params
static float g_params[5] = {0.32f, 0.38f, 0.58f, 0.18f, 0.85f};
static float g_smooth[5] = {0.32f, 0.38f, 0.58f, 0.18f, 0.85f};
static const char* kParamNames[5] = {"Wobble", "Drive", "Tone", "Noise", "Mix"};

static inline float read_cubic(const float* buf, uint32_t wr, float d) noexcept {
    const float dc = aethel_clamp(d, 2.0f, (float)(kBufSize - 4));
    const uint32_t di = (uint32_t)dc;
    const float f = dc - (float)di;
    const float y0 = buf[(wr - di + 1u) & kBufMask];
    const float y1 = buf[(wr - di)      & kBufMask];
    const float y2 = buf[(wr - di - 1u) & kBufMask];
    const float y3 = buf[(wr - di - 2u) & kBufMask];
    // Catmull-Rom interpolation: silky pitch modulation without HF dulling
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * f + c2) * f + c1) * f + c0;
}

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    for (uint32_t i = 0; i < kBufSize; ++i) {
        g_buf_l[i] = 0.0f;
        g_buf_r[i] = 0.0f;
    }
    g_wr = 0;
    g_wow_phase = 0.0f;
    g_flt_phase = 0.17f;
    g_lp_l = g_lp_r = 0.0f;
    g_hp_x_l = g_hp_y_l = 0.0f;
    g_hp_x_r = g_hp_y_r = 0.0f;
    g_hiss_lp_l = g_hiss_lp_r = 0.0f;
    g_hiss_hp_l = g_hiss_hp_r = 0.0f;
    g_crackle_env = 0.0f;
    g_rng = 0xA37E1C45u;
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

    const float inv_sr = 1.0f / g_sr;
    const float ms_to_smp = g_sr * 0.001f;
    const float wow_inc = 0.52f * inv_sr;   // ~0.52 Hz slow tape reel drift
    const float flt_inc = 5.73f * inv_sr;   // ~5.73 Hz capstan flutter

    // Per-block smoothing step
    const float sm = 0.004f;
    const float hp_r = 1.0f - aethel_clamp(240.0f * inv_sr, 0.0005f, 0.05f); // ~38 Hz DC + sub-rumble trim

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * sm;
        }
        const float wobble = g_smooth[0];
        const float drive  = g_smooth[1];
        const float tone   = g_smooth[2];
        const float noise  = g_smooth[3];
        const float wet    = g_smooth[4];
        const float dry    = 1.0f - wet;

        // 1. Write input to delay line
        const float xl = in_l[i];
        const float xr = in_r[i];
        g_buf_l[g_wr] = xl;
        g_buf_r[g_wr] = xr;

        // 2. Wow + Flutter fractional read (slight stereo azimuth drift!)
        const float wow_l = aethel_sin01(g_wow_phase);
        const float wow_r = aethel_sin01(g_wow_phase + 0.04f);
        const float flt_l = aethel_sin01(g_flt_phase);
        const float flt_r = aethel_sin01(g_flt_phase + 0.13f);
        g_wow_phase += wow_inc;
        if (g_wow_phase >= 1.0f) g_wow_phase -= 1.0f;
        g_flt_phase += flt_inc;
        if (g_flt_phase >= 1.0f) g_flt_phase -= 1.0f;

        const float wob_sq = wobble * wobble;
        const float base_d = 12.0f * ms_to_smp;
        const float mod_l = (wow_l * (0.25f + wob_sq * 5.2f) + flt_l * (wobble * 0.85f)) * ms_to_smp;
        const float mod_r = (wow_r * (0.25f + wob_sq * 5.2f) + flt_r * (wobble * 0.85f)) * ms_to_smp;

        float yl = (wobble > 0.001f) ? read_cubic(g_buf_l, g_wr, base_d + mod_l) : xl;
        float yr = (wobble > 0.001f) ? read_cubic(g_buf_r, g_wr, base_d + mod_r) : xr;
        g_wr = (g_wr + 1u) & kBufMask;

        // 3. Asymmetric magnetic tape saturation (2nd + 3rd harmonics)
        const float pre_gain = 1.0f + drive * drive * 5.5f;
        const float bias = drive * 0.12f;
        const float norm_inv = 1.0f / (1.0f + drive * 0.72f);
        yl = (aethel_tanh(yl * pre_gain + bias) - aethel_tanh(bias)) * norm_inv;
        yr = (aethel_tanh(yr * pre_gain + bias) - aethel_tanh(bias)) * norm_inv;

        // 4. Warm tape head HF roll-off (Tone: 0 = dark muffled ~1.1kHz, 1 = open ~17kHz)
        const float fc = 1100.0f + tone * tone * 16000.0f;
        const float lp_a = aethel_clamp(6.283185f * fc * inv_sr / (1.0f + 6.283185f * fc * inv_sr), 0.02f, 0.96f);
        g_lp_l = flush_denorm(g_lp_l + lp_a * (yl - g_lp_l));
        g_lp_r = flush_denorm(g_lp_r + lp_a * (yr - g_lp_r));
        yl = g_lp_l;
        yr = g_lp_r;

        // DC blocker / subtle cassette low-end bump cleanup
        const float hyl = yl - g_hp_x_l + hp_r * g_hp_y_l;
        g_hp_x_l = yl;
        g_hp_y_l = flush_denorm(hyl);
        const float hyr = yr - g_hp_x_r + hp_r * g_hp_y_r;
        g_hp_x_r = yr;
        g_hp_y_r = flush_denorm(hyr);
        yl = hyl;
        yr = hyr;

        // 5. Organic stereo tape hiss + occasional dust crackle
        if (noise > 0.002f) {
            const float nl = aethel_rand_bipolar(g_rng);
            const float nr = aethel_rand_bipolar(g_rng);
            // Band-shape hiss (~2kHz - 9kHz air)
            g_hiss_lp_l = flush_denorm(g_hiss_lp_l + 0.42f * (nl - g_hiss_lp_l));
            g_hiss_lp_r = flush_denorm(g_hiss_lp_r + 0.42f * (nr - g_hiss_lp_r));
            g_hiss_hp_l = flush_denorm(g_hiss_hp_l + 0.14f * (g_hiss_lp_l - g_hiss_hp_l));
            g_hiss_hp_r = flush_denorm(g_hiss_hp_r + 0.14f * (g_hiss_lp_r - g_hiss_hp_r));
            const float hiss_l = (g_hiss_lp_l - g_hiss_hp_l) * (noise * noise * 0.055f);
            const float hiss_r = (g_hiss_lp_r - g_hiss_hp_r) * (noise * noise * 0.055f);

            // Sparse vinyl dust pop
            const float trig = aethel_rand_bipolar(g_rng);
            if (trig > (0.99935f - noise * 0.00055f)) {
                g_crackle_env = (0.3f + 0.7f * aethel_abs(nl)) * noise * 0.14f;
            }
            const float crack = g_crackle_env * (nl - nr) * 0.5f;
            g_crackle_env = flush_denorm(g_crackle_env * 0.78f);

            yl += hiss_l + crack;
            yr += hiss_r - crack * 0.6f;
        }

        out_l[i] = xl * dry + yl * wet;
        out_r[i] = xr * dry + yr * wet;
    }
}

} // extern "C"

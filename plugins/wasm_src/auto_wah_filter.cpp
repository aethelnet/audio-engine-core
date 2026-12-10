// ============================================================================
// Aethel WASM FX: Funky Envelope Auto-Wah & Acid Filter (auto_wah_filter.wasm)
// Stereo ZDF State Variable Filter (LP <-> BP <-> HP morph) + Snappy Envelope Follower + LFO
// Params: [0] Cutoff, [1] Resonance, [2] Env Depth, [3] LFO Depth, [4] LFO Rate, [5] Mode
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;
static float g_env = 0.0f;
static float g_lfo_phase = 0.0f;

// Stereo ZDF SVF integrator states
static float g_ic1_l = 0.0f, g_ic2_l = 0.0f;
static float g_ic1_r = 0.0f, g_ic2_r = 0.0f;

// Defaults tuned so dropping it on bass/drums/chords IMMEDIATELY grooves!
static float g_params[6] = {0.32f, 0.55f, 0.65f, 0.18f, 0.30f, 0.25f};
static float g_smooth[6] = {0.32f, 0.55f, 0.65f, 0.18f, 0.30f, 0.25f};
static const char* kParamNames[6] = {"Cutoff", "Resonance", "Env Depth", "LFO Depth", "LFO Rate", "Mode"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float fast_tan(float x) noexcept {
    const float xc = aethel_clamp(x, 0.001f, 1.36f);
    const float x2 = xc * xc;
    return xc * (15.0f - x2) / (15.0f - 6.0f * x2);
}

static inline float fast_exp2_pos(float x) noexcept {
    const float xc = aethel_clamp(x, 0.0f, 14.0f);
    const int n = (int)xc;
    const float f = xc - (float)n;
    const float poly = 1.0f + f * (0.693147f + f * (0.240226f + f * 0.055504f));
    return (float)(1u << n) * poly;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    g_env = 0.0f;
    g_lfo_phase = 0.0f;
    g_ic1_l = g_ic2_l = 0.0f;
    g_ic1_r = g_ic2_r = 0.0f;
    for (int i = 0; i < 6; ++i) g_smooth[i] = g_params[i];
}

AETHEL_EXPORT("sov_get_num_params")
uint32_t sov_get_num_params() { return 6; }

AETHEL_EXPORT("sov_get_param_name")
uint32_t sov_get_param_name(uint32_t id) {
    return (id < 6) ? (uint32_t)(uintptr_t)kParamNames[id] : 0u;
}

AETHEL_EXPORT("sov_set_param")
void sov_set_param(uint32_t id, float value) {
    if (id < 6) g_params[id] = aethel_clamp(value, 0.0f, 1.0f);
}

AETHEL_EXPORT("sov_get_param")
float sov_get_param(uint32_t id) {
    return (id < 6) ? g_params[id] : 0.0f;
}

AETHEL_EXPORT("sov_process")
void sov_process(uint32_t num_frames) {
    if (num_frames > kAethelMaxBlock) num_frames = kAethelMaxBlock;

    const float inv_sr = 1.0f / g_sr;
    // Fast punchy attack (~5 ms), groovy release (~110 ms)
    const float atk_c = 1.0f - aethel_exp_neg(-1.0f / (0.005f * g_sr));
    const float rel_c = 1.0f - aethel_exp_neg(-1.0f / (0.110f * g_sr));

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 6; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        const float cutoff = g_smooth[0];
        const float reso   = g_smooth[1];
        const float env_d  = g_smooth[2];
        const float lfo_d  = g_smooth[3];
        const float lfo_r  = g_smooth[4];
        const float mode   = g_smooth[5];

        const float xl = in_l[i];
        const float xr = in_r[i];

        // 1. Stereo peak envelope follower (normalized nicely for typical -12dB..0dB signals)
        const float det = aethel_abs(xl) > aethel_abs(xr) ? aethel_abs(xl) : aethel_abs(xr);
        const float coeff = (det > g_env) ? atk_c : rel_c;
        g_env = flush_denorm(g_env + coeff * (det - g_env));

        // 2. Internal LFO (0.12 Hz .. 9.5 Hz)
        const float lfo_hz = 0.12f + lfo_r * lfo_r * 9.38f;
        const float lfo = aethel_sin01(g_lfo_phase);
        g_lfo_phase += lfo_hz * inv_sr;
        if (g_lfo_phase >= 1.0f) g_lfo_phase -= 1.0f;

        // 3. Modulated Cutoff in Octaves (65 Hz .. 14.5 kHz)
        // Base spans 7.8 octaves; Env adds up to +4.8 octaves; LFO sweeps +/- 2.5 octaves
        const float env_oct = aethel_clamp(g_env * 2.2f, 0.0f, 1.35f) * env_d * 4.6f;
        const float lfo_oct = lfo * lfo_d * 2.5f;
        const float oct = aethel_clamp(cutoff * 7.8f + env_oct + lfo_oct, 0.0f, 8.1f);
        const float fc = aethel_clamp(65.0f * fast_exp2_pos(oct), 50.0f, g_sr * 0.43f);

        // 4. Stereo ZDF SVF with smooth LP (0.0) -> BP (0.5) -> HP (1.0) morph
        const float g = fast_tan(3.14159265f * fc * inv_sr);
        const float k = 2.0f - reso * 1.88f; // Self-oscillation edge without blowup
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1;
        const float a3 = g * a2;

        // Subtle analog drive into the SVF core
        const float dl = aethel_tanh(xl * 1.15f);
        const float dr = aethel_tanh(xr * 1.15f);

        const float v3_l = dl - g_ic2_l;
        const float v1_l = a1 * g_ic1_l + a2 * v3_l; // Bandpass
        const float v2_l = g_ic2_l + a2 * g_ic1_l + a3 * v3_l; // Lowpass
        const float hp_l = dl - k * v1_l - v2_l; // Highpass
        // Soft-saturate integrator feedback slightly for juicy analog resonance
        g_ic1_l = flush_denorm(aethel_tanh((2.0f * v1_l - g_ic1_l) * 0.5f) * 2.0f);
        g_ic2_l = flush_denorm(2.0f * v2_l - g_ic2_l);

        const float v3_r = dr - g_ic2_r;
        const float v1_r = a1 * g_ic1_r + a2 * v3_r;
        const float v2_r = g_ic2_r + a2 * g_ic1_r + a3 * v3_r;
        const float hp_r = dr - k * v1_r - v2_r;
        g_ic1_r = flush_denorm(aethel_tanh((2.0f * v1_r - g_ic1_r) * 0.5f) * 2.0f);
        g_ic2_r = flush_denorm(2.0f * v2_r - g_ic2_r);

        // Mode morph: 0.0 = LP, 0.5 = BP (compensated gain), 1.0 = HP
        float yl, yr;
        if (mode < 0.5f) {
            const float m = mode * 2.0f;
            yl = v2_l * (1.0f - m) + (v1_l * 1.35f) * m;
            yr = v2_r * (1.0f - m) + (v1_r * 1.35f) * m;
        } else {
            const float m = (mode - 0.5f) * 2.0f;
            yl = (v1_l * 1.35f) * (1.0f - m) + hp_l * m;
            yr = (v1_r * 1.35f) * (1.0f - m) + hp_r * m;
        }

        out_l[i] = aethel_tanh(yl * 1.35f);
        out_r[i] = aethel_tanh(yr * 1.35f);
    }
}

} // extern "C"

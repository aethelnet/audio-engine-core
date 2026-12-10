// ============================================================================
// Aethel WASM FX: 6-Stage Analog Optical Stereo Phaser (analog_phaser.wasm)
// 6 Cascaded 1st-Order Allpass Stages + Quadrature Stereo LFO + Warm Resonant Feedback
// Params: [0] Rate, [1] Depth, [2] Feedback, [3] Center, [4] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr int kStages = 6;
static float g_ap_l[kStages];
static float g_ap_r[kStages];
static float g_fb_l = 0.0f;
static float g_fb_r = 0.0f;
static float g_sr = 48000.0f;
static float g_phase = 0.0f;

static float g_params[5] = {0.26f, 0.72f, 0.58f, 0.48f, 0.55f};
static float g_smooth[5] = {0.26f, 0.72f, 0.58f, 0.48f, 0.55f};
static const char* kParamNames[5] = {"Rate", "Depth", "Feedback", "Center", "Mix"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float fast_exp2_pos(float x) noexcept {
    const float xc = aethel_clamp(x, 0.0f, 12.0f);
    const int n = (int)xc;
    const float f = xc - (float)n;
    const float poly = 1.0f + f * (0.693147f + f * (0.240226f + f * 0.055504f));
    return (float)(1u << n) * poly;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    for (int k = 0; k < kStages; ++k) {
        g_ap_l[k] = 0.0f;
        g_ap_r[k] = 0.0f;
    }
    g_fb_l = g_fb_r = 0.0f;
    g_phase = 0.0f;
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
    const float pi_inv_sr = 3.14159265f * inv_sr;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        const float rate   = g_smooth[0];
        const float depth  = g_smooth[1];
        const float fb_p   = g_smooth[2];
        const float center = g_smooth[3];
        const float mix    = g_smooth[4];

        // Rate: 0.05 Hz glacial psych sweep -> 6.5 Hz warble
        const float hz = 0.05f + rate * rate * 6.45f;
        const float lfo_l = aethel_sin01(g_phase);
        const float lfo_r = aethel_sin01(g_phase + 0.25f); // 90 deg stereo swirl!
        g_phase += hz * inv_sr;
        if (g_phase >= 1.0f) g_phase -= 1.0f;

        // Exponential center frequency (180 Hz .. 3200 Hz) +/- 2.6 octaves sweep
        const float base_oct = 1.0f + center * 4.1f; // ~160 Hz .. ~2700 Hz
        const float oct_l = aethel_clamp(base_oct + lfo_l * depth * 2.5f, 0.2f, 7.6f);
        const float oct_r = aethel_clamp(base_oct + lfo_r * depth * 2.5f, 0.2f, 7.6f);

        const float fc_l = aethel_clamp(80.0f * fast_exp2_pos(oct_l), 70.0f, g_sr * 0.36f);
        const float fc_r = aethel_clamp(80.0f * fast_exp2_pos(oct_r), 70.0f, g_sr * 0.36f);

        // First-order allpass bilinear coefficient: a = (1 - w) / (1 + w)
        const float wl = fc_l * pi_inv_sr;
        const float wr = fc_r * pi_inv_sr;
        const float al = (1.0f - wl) / (1.0f + wl);
        const float ar = (1.0f - wr) / (1.0f + wr);

        const float fb = fb_p * 0.86f;
        const float xl = in_l[i];
        const float xr = in_r[i];

        float yl = aethel_tanh(xl + g_fb_l * fb);
        float yr = aethel_tanh(xr + g_fb_r * fb);

        // 6 cascaded 1st-order allpass filters (3 rich spectral notches!)
        for (int k = 0; k < kStages; ++k) {
            const float ol = -al * yl + g_ap_l[k];
            g_ap_l[k] = flush_denorm(yl + al * ol);
            yl = ol;

            const float or_s = -ar * yr + g_ap_r[k];
            g_ap_r[k] = flush_denorm(yr + ar * or_s);
            yr = or_s;
        }

        g_fb_l = flush_denorm(yl);
        g_fb_r = flush_denorm(yr);

        // Classic phaser cancellation happens strongest around Mix = 50% (1:1 sum),
        // at Mix = 100% pure vibrato-ish phase-shifted wet signal!
        const float wet = mix;
        const float dry = 1.0f - mix * 0.5f;
        out_l[i] = xl * dry + yl * (wet * 0.85f);
        out_r[i] = xr * dry + yr * (wet * 0.85f);
    }
}

} // extern "C"

// ============================================================================
// Aethel WASM Plugin #4: West-Coast Wavefolder + Lo-Fi Crush (wavefolder.wasm)
// Buchla-style multi-stage trigonometric wavefolder + S&H decimation
// Params: [0] Fold, [1] Symmetry (Even Harmonics), [2] Crush, [3] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_params[4] = {0.45f, 0.20f, 0.0f, 0.70f};
static float g_hold_l = 0.0f;
static float g_hold_r = 0.0f;
static float g_decim_acc = 0.0f;
static float g_dc_l = 0.0f;
static float g_dc_r = 0.0f;

static const char* kParamNames[4] = {"Fold", "Symmetry", "Rate Crush", "Mix"};

static inline float fold_sample(float x, float gain, float sym) noexcept {
    float v = x * gain + sym;
    // Continuous wavefolding via triangle-bounce + sine rounding
    v = aethel_sin01(v * 0.25f + 0.5f);
    return aethel_tanh(v * 1.35f);
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t /*sample_rate*/) {
    g_hold_l = 0.0f; g_hold_r = 0.0f;
    g_decim_acc = 0.0f;
    g_dc_l = 0.0f; g_dc_r = 0.0f;
}

AETHEL_EXPORT("sov_get_num_params")
uint32_t sov_get_num_params() { return 4; }

AETHEL_EXPORT("sov_get_param_name")
uint32_t sov_get_param_name(uint32_t id) {
    return (id < 4) ? (uint32_t)(uintptr_t)kParamNames[id] : 0u;
}

AETHEL_EXPORT("sov_set_param")
void sov_set_param(uint32_t id, float value) {
    if (id < 4) g_params[id] = aethel_clamp(value, 0.0f, 1.0f);
}

AETHEL_EXPORT("sov_get_param")
float sov_get_param(uint32_t id) {
    return (id < 4) ? g_params[id] : 0.0f;
}

AETHEL_EXPORT("sov_process")
void sov_process(uint32_t num_frames) {
    if (num_frames > kAethelMaxBlock) num_frames = kAethelMaxBlock;
    const float fold_gain = 1.0f + g_params[0] * 7.5f;
    const float sym = g_params[1] * 0.55f;
    const float crush = g_params[2];
    const float step_rate = 1.0f / (1.0f + crush * crush * 28.0f);
    const float wet = g_params[3];
    const float dry = 1.0f - wet;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        float fl = fold_sample(in_l[i], fold_gain, sym);
        float fr = fold_sample(in_r[i], fold_gain, sym);

        // Simple 1-pole DC blocker for asymmetric symmetry bias
        g_dc_l += 0.002f * (fl - g_dc_l);
        g_dc_r += 0.002f * (fr - g_dc_r);
        fl -= g_dc_l;
        fr -= g_dc_r;

        if (crush > 0.01f) {
            g_decim_acc += step_rate;
            if (g_decim_acc >= 1.0f) {
                g_decim_acc -= 1.0f;
                g_hold_l = fl;
                g_hold_r = fr;
            }
            fl = g_hold_l;
            fr = g_hold_r;
        }

        out_l[i] = in_l[i] * dry + fl * wet;
        out_r[i] = in_r[i] * dry + fr * wet;
    }
}

} // extern "C"

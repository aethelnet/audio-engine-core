// ============================================================================
// Aethel WASM Plugin #3: Analog Stereo BBD Chorus / Flanger (stereo_chorus.wasm)
// Quadrature-phase stereo LFO modulated fractional delay line with feedback
// Params: [0] Rate, [1] Depth, [2] Feedback (Flange), [3] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr uint32_t kBufMask = 4095;
static float g_buf_l[kBufMask + 1];
static float g_buf_r[kBufMask + 1];
static uint32_t g_wr = 0;
static float g_sr = 48000.0f;
static float g_phase = 0.0f;
static float g_params[4] = {0.28f, 0.55f, 0.25f, 0.45f};

static const char* kParamNames[4] = {"Rate", "Depth", "Resonance", "Mix"};

static inline float read_frac(const float* buf, uint32_t wr, float d) noexcept {
    const float dc = aethel_clamp(d, 1.5f, (float)(kBufMask - 2));
    const uint32_t di = (uint32_t)dc;
    const float f = dc - (float)di;
    const uint32_t i0 = (wr - di) & kBufMask;
    const uint32_t i1 = (wr - di - 1u) & kBufMask;
    return buf[i0] + f * (buf[i1] - buf[i0]);
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate > 8000) ? (float)sample_rate : 48000.0f;
    for (uint32_t i = 0; i <= kBufMask; ++i) { g_buf_l[i] = 0.0f; g_buf_r[i] = 0.0f; }
    g_wr = 0;
    g_phase = 0.0f;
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
    const float hz = 0.10f + g_params[0] * g_params[0] * 5.0f;
    const float inc = hz / g_sr;
    const float base_ms = 5.5f + g_params[1] * 8.0f;
    const float sweep_ms = 0.6f + g_params[1] * 4.5f;
    const float fb = g_params[2] * 0.78f;
    const float wet = g_params[3];
    const float dry = 1.0f - wet * 0.45f;
    const float ms_to_smp = g_sr * 0.001f;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        const float lfo_l = aethel_sin01(g_phase);
        const float lfo_r = aethel_sin01(g_phase + 0.25f); // 90 deg stereo quadrature!
        g_phase += inc;
        if (g_phase >= 1.0f) g_phase -= 1.0f;

        const float dl = read_frac(g_buf_l, g_wr, (base_ms + lfo_l * sweep_ms) * ms_to_smp);
        const float dr = read_frac(g_buf_r, g_wr, (base_ms + lfo_r * sweep_ms) * ms_to_smp);

        g_buf_l[g_wr] = aethel_tanh(in_l[i] + dl * fb);
        g_buf_r[g_wr] = aethel_tanh(in_r[i] + dr * fb);
        g_wr = (g_wr + 1u) & kBufMask;

        out_l[i] = in_l[i] * dry + dl * wet;
        out_r[i] = in_r[i] * dry + dr * wet;
    }
}

} // extern "C"

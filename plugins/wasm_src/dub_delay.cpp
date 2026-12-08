// ============================================================================
// Aethel WASM Plugin #1: Stereo Ping-Pong Tape Dub Delay (dub_delay.wasm)
// Params: [0] Time (20..850 ms), [1] Feedback (0..92%), [2] Tone (Dark LP), [3] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr uint32_t kDelayBufMask = 65535; // 65536 samples (~1.36s @ 48kHz)
static float g_buf_l[kDelayBufMask + 1];
static float g_buf_r[kDelayBufMask + 1];
static uint32_t g_wr = 0;

static float g_sr = 48000.0f;
static float g_params[4] = {0.36f, 0.48f, 0.55f, 0.32f};
static float g_smooth_time_smp = 14400.0f;
static float g_lp_l = 0.0f;
static float g_lp_r = 0.0f;

static const char* kParamNames[4] = {"Time", "Feedback", "Dub Tone", "Mix"};

static inline float read_delay_lin(const float* buf, uint32_t wr, float delay_smp) noexcept {
    const float d = aethel_clamp(delay_smp, 2.0f, (float)(kDelayBufMask - 2));
    const uint32_t d_int = (uint32_t)d;
    const float frac = d - (float)d_int;
    const uint32_t i0 = (wr - d_int) & kDelayBufMask;
    const uint32_t i1 = (wr - d_int - 1) & kDelayBufMask;
    return buf[i0] + frac * (buf[i1] - buf[i0]);
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate > 8000) ? (float)sample_rate : 48000.0f;
    for (uint32_t i = 0; i <= kDelayBufMask; ++i) { g_buf_l[i] = 0.0f; g_buf_r[i] = 0.0f; }
    g_wr = 0;
    g_lp_l = 0.0f;
    g_lp_r = 0.0f;
    g_smooth_time_smp = (0.025f + g_params[0] * 0.80f) * g_sr;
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
    const float target_smp = (0.020f + g_params[0] * g_params[0] * 0.85f) * g_sr;
    const float fb = g_params[1] * 0.90f;
    const float lp_c = 0.06f + g_params[2] * 0.78f;
    const float wet = g_params[3];
    const float dry = 1.0f - wet * 0.35f;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        g_smooth_time_smp += 0.002f * (target_smp - g_smooth_time_smp);
        const float dl = read_delay_lin(g_buf_l, g_wr, g_smooth_time_smp);
        const float dr = read_delay_lin(g_buf_r, g_wr, g_smooth_time_smp * 0.75f); // Dotted-8th stereo ping-pong!

        // Warm dub tape lowpass + gentle saturation inside feedback loop
        g_lp_l += lp_c * (dl - g_lp_l);
        g_lp_r += lp_c * (dr - g_lp_r);
        if (aethel_abs(g_lp_l) < 1e-12f) g_lp_l = 0.0f;
        if (aethel_abs(g_lp_r) < 1e-12f) g_lp_r = 0.0f;

        const float x_l = in_l[i];
        const float x_r = in_r[i];
        const float mono_in = 0.5f * (x_l + x_r);

        // Ping-pong cross feedback (L -> R -> L)
        g_buf_l[g_wr] = aethel_tanh(mono_in + g_lp_r * fb);
        g_buf_r[g_wr] = aethel_tanh(g_lp_l * fb);
        g_wr = (g_wr + 1u) & kDelayBufMask;

        out_l[i] = x_l * dry + g_lp_l * wet;
        out_r[i] = x_r * dry + g_lp_r * wet;
    }
}

} // extern "C"

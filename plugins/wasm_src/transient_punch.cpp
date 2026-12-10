// ============================================================================
// Aethel WASM FX: Dual-Envelope Transient Punch Shaper (transient_punch.wasm)
// Differential Fast/Medium/Slow Envelope Follower + Analog Soft-Clip Ceiling
// Params: [0] Attack (50%=0), [1] Sustain (50%=0), [2] Drive, [3] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;
static float g_env_fast = 0.0f;
static float g_env_med  = 0.0f;
static float g_env_slow = 0.0f;
static float g_gain_sm  = 1.0f;

// Defaults: ready to give drums instant punch!
static float g_params[4] = {0.68f, 0.45f, 0.22f, 1.00f};
static float g_smooth[4] = {0.68f, 0.45f, 0.22f, 1.00f};
static const char* kParamNames[4] = {"Attack", "Sustain", "Drive", "Mix"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

// Fast 2^x for x in [-4, 4] (zero libc)
static inline float fast_exp2_bipolar(float x) noexcept {
    const float xc = aethel_clamp(x, -4.0f, 4.0f);
    if (xc < 0.0f) {
        const float p = -xc;
        const int n = (int)p;
        const float f = p - (float)n;
        const float poly = 1.0f + f * (0.693147f + f * (0.240226f + f * 0.055504f));
        return 1.0f / ((float)(1u << n) * poly);
    }
    const int n = (int)xc;
    const float f = xc - (float)n;
    const float poly = 1.0f + f * (0.693147f + f * (0.240226f + f * 0.055504f));
    return (float)(1u << n) * poly;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    g_env_fast = g_env_med = g_env_slow = 0.0f;
    g_gain_sm = 1.0f;
    for (int i = 0; i < 4; ++i) g_smooth[i] = g_params[i];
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

    // Differential envelope time constants (classic SPL Transient Designer ratios)
    const float c_fast_atk = 1.0f - aethel_exp_neg(-1.0f / (0.0008f * g_sr)); // 0.8 ms
    const float c_fast_rel = 1.0f - aethel_exp_neg(-1.0f / (0.025f  * g_sr)); // 25 ms
    const float c_med_atk  = 1.0f - aethel_exp_neg(-1.0f / (0.022f  * g_sr)); // 22 ms
    const float c_med_rel  = 1.0f - aethel_exp_neg(-1.0f / (0.090f  * g_sr)); // 90 ms
    const float c_slow_atk = 1.0f - aethel_exp_neg(-1.0f / (0.012f  * g_sr)); // 12 ms
    const float c_slow_rel = 1.0f - aethel_exp_neg(-1.0f / (0.280f  * g_sr)); // 280 ms
    const float c_gain_sm  = 1.0f - aethel_exp_neg(-1.0f / (0.0015f * g_sr)); // 1.5 ms de-zip

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 4; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        // Bipolar [-1 .. +1]: 0.5 = neutral
        const float atk_amt = (g_smooth[0] - 0.5f) * 2.0f;
        const float sus_amt = (g_smooth[1] - 0.5f) * 2.0f;
        const float drive   = g_smooth[2];
        const float wet     = g_smooth[3];
        const float dry     = 1.0f - wet;

        const float xl = in_l[i];
        const float xr = in_r[i];

        // Linked stereo detector (preserves stereo image on drum overheads & synths!)
        const float det = (aethel_abs(xl) > aethel_abs(xr)) ? aethel_abs(xl) : aethel_abs(xr);

        g_env_fast = flush_denorm(g_env_fast + ((det > g_env_fast) ? c_fast_atk : c_fast_rel) * (det - g_env_fast));
        g_env_med  = flush_denorm(g_env_med  + ((det > g_env_med)  ? c_med_atk  : c_med_rel)  * (det - g_env_med));
        g_env_slow = flush_denorm(g_env_slow + ((det > g_env_slow) ? c_slow_atk : c_slow_rel) * (det - g_env_slow));

        // Normalized level-independent transient & sustain detectors [0 .. 1]
        const float eps = 0.0015f;
        const float atk_diff = g_env_fast - g_env_med;
        const float atk_sig = (atk_diff > 0.0f) ? aethel_clamp(atk_diff / (g_env_med + eps), 0.0f, 1.5f) : 0.0f;

        const float sus_diff = g_env_slow - g_env_fast;
        const float sus_sig = (sus_diff > 0.0f) ? aethel_clamp(sus_diff / (g_env_slow + eps), 0.0f, 1.2f) : 0.0f;

        // Convert to musical dB gain modulation: up to +/-15 dB on attack, +/-16 dB on sustain
        const float db = atk_amt * atk_sig * 12.0f + sus_amt * sus_sig * 14.0f;
        const float target_gain = fast_exp2_bipolar(db * 0.1660964f); // 1/6.0206
        g_gain_sm += (target_gain - g_gain_sm) * c_gain_sm;

        float yl = xl * g_gain_sm;
        float yr = xr * g_gain_sm;

        // Soft-clip punch & headroom safety (drive adds crisp analog saturation)
        const float pre = 1.0f + drive * 2.2f;
        const float post = 1.0f / (1.0f + drive * 0.65f);
        yl = aethel_tanh(yl * pre * 0.85f) * (1.18f * post);
        yr = aethel_tanh(yr * pre * 0.85f) * (1.18f * post);

        out_l[i] = xl * dry + yl * wet;
        out_r[i] = xr * dry + yr * wet;
    }
}

} // extern "C"

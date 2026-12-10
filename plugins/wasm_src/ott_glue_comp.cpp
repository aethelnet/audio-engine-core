// ============================================================================
// Aethel WASM FX: 3-Band OTT Upward/Downward Multiband & Bus Glue (ott_glue_comp.wasm)
// Phase-Coherent LR2 3-Band Crossover (200 Hz / 2.4 kHz) + Per-Band Upward Expansion
// + Downward Compression + Tilt + Analog Glue + Parallel NY Mix
// Params: [0] Depth, [1] Time, [2] Tilt, [3] Drive, [4] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;

// Stereo LR2 crossover SVF states (k=2.0 -> Q=0.5 critically damped Linkwitz-Riley!)
struct SvState { float ic1, ic2; };
static SvState g_xo_lo_l, g_xo_lo_r;   // 200 Hz split
static SvState g_xo_hi_l, g_xo_hi_r;   // 2400 Hz split
static float g_ap_lo_l = 0.0f, g_ap_lo_r = 0.0f; // 2400 Hz phase-align allpass on low band

// Per-band stereo-linked envelopes & smoothed gains (0=Low, 1=Mid, 2=High)
static float g_env[3] = {0.0f, 0.0f, 0.0f};
static float g_gr[3]  = {1.0f, 1.0f, 1.0f};

static float g_params[5] = {0.55f, 0.42f, 0.54f, 0.25f, 0.60f};
static float g_smooth[5] = {0.55f, 0.42f, 0.54f, 0.25f, 0.60f};
static const char* kParamNames[5] = {"Depth", "Time", "Tilt", "Drive", "Mix"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float fast_tan(float x) noexcept {
    const float xc = aethel_clamp(x, 0.001f, 1.35f);
    const float x2 = xc * xc;
    return xc * (15.0f - x2) / (15.0f - 6.0f * x2);
}

// Fast 12dB/oct LR2 split: returns lp, sets hp_inv = -hp so (lp + hp_inv) is exact flat allpass!
static inline void lr2_split(SvState& s, float x, float a1, float a2, float a3,
                             float& lp_out, float& hp_inv_out) noexcept {
    const float v3 = x - s.ic2;
    const float v1 = a1 * s.ic1 + a2 * v3;
    const float v2 = s.ic2 + a2 * s.ic1 + a3 * v3;
    const float hp = x - 2.0f * v1 - v2;
    s.ic1 = flush_denorm(2.0f * v1 - s.ic1);
    s.ic2 = flush_denorm(2.0f * v2 - s.ic2);
    lp_out = v2;
    hp_inv_out = -hp;
}

// OTT band gain curve: downward compress above hi_th, upward expand below lo_th (with soft noise gate floor)
static inline float ott_band_gain(float env, float depth, float lo_th, float hi_th) noexcept {
    float g = 1.0f;
    if (env > hi_th) {
        // Downward compression (~5:1 ratio scaled by depth)
        const float over = env / hi_th; // > 1
        // Smooth power-like curve using sqrt: over^(-0.75) approx 1 / (sqrt(over) * sqrt(sqrt(over)))
        const float r1 = __builtin_sqrtf(over);
        const float r2 = __builtin_sqrtf(r1);
        const float comp_g = 1.0f / (r1 * r2);
        g = 1.0f + depth * (comp_g - 1.0f);
    } else if (env < lo_th && env > 0.0012f) {
        // Upward expansion (signature OTT detail lift!) fades gently near silence floor
        const float under = lo_th / env; // > 1
        const float exp_g = aethel_clamp(__builtin_sqrtf(under), 1.0f, 3.2f);
        // Smooth gate fade below 0.006 so silence stays clean (no hiss pumping!)
        const float gate = aethel_clamp((env - 0.0012f) / 0.006f, 0.0f, 1.0f);
        g = 1.0f + (depth * gate) * (exp_g - 1.0f);
    }
    return aethel_clamp(g, 0.18f, 3.2f);
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    g_xo_lo_l = {0.0f, 0.0f}; g_xo_lo_r = {0.0f, 0.0f};
    g_xo_hi_l = {0.0f, 0.0f}; g_xo_hi_r = {0.0f, 0.0f};
    g_ap_lo_l = g_ap_lo_r = 0.0f;
    for (int b = 0; b < 3; ++b) { g_env[b] = 0.0f; g_gr[b] = 1.0f; }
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

    // Precompute LR2 crossover coefficients (200 Hz and 2400 Hz, k = 2.0)
    const float g_lo = fast_tan(200.0f * pi_inv_sr);
    const float a1_lo = 1.0f / (1.0f + g_lo * (g_lo + 2.0f));
    const float a2_lo = g_lo * a1_lo;
    const float a3_lo = g_lo * a2_lo;

    const float g_hi = fast_tan(2400.0f * pi_inv_sr);
    const float a1_hi = 1.0f / (1.0f + g_hi * (g_hi + 2.0f));
    const float a2_hi = g_hi * a1_hi;
    const float a3_hi = g_hi * a2_hi;

    // Matching 1st-order allpass at 2400 Hz to phase-align Low band with (Mid + High)
    const float ap_c = (1.0f - g_hi) / (1.0f + g_hi);

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    // Update time constants once per block from current Time param
    const float t_scale = 0.25f + g_params[1] * g_params[1] * 3.75f; // [0.25x .. 4.0x]
    const float atk_c[3] = {
        1.0f - aethel_exp_neg(-1.0f / (0.018f * t_scale * g_sr)), // Low: slightly slower for punch
        1.0f - aethel_exp_neg(-1.0f / (0.010f * t_scale * g_sr)), // Mid
        1.0f - aethel_exp_neg(-1.0f / (0.005f * t_scale * g_sr))  // High: snappy air
    };
    const float rel_c[3] = {
        1.0f - aethel_exp_neg(-1.0f / (0.140f * t_scale * g_sr)),
        1.0f - aethel_exp_neg(-1.0f / (0.095f * t_scale * g_sr)),
        1.0f - aethel_exp_neg(-1.0f / (0.065f * t_scale * g_sr))
    };

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        const float depth = g_smooth[0];
        const float tilt  = (g_smooth[2] - 0.5f) * 2.0f; // -1 warm bass .. +1 bright crisp
        const float drive = g_smooth[3];
        const float wet   = g_smooth[4];
        const float dry   = 1.0f - wet;

        const float xl = in_l[i];
        const float xr = in_r[i];

        // 1. Phase-coherent 3-band LR2 split
        float lo_l, mh_l, md_l, hi_l;
        float lo_r, mh_r, md_r, hi_r;
        lr2_split(g_xo_lo_l, xl, a1_lo, a2_lo, a3_lo, lo_l, mh_l);
        lr2_split(g_xo_lo_r, xr, a1_lo, a2_lo, a3_lo, lo_r, mh_r);
        lr2_split(g_xo_hi_l, mh_l, a1_hi, a2_hi, a3_hi, md_l, hi_l);
        lr2_split(g_xo_hi_r, mh_r, a1_hi, a2_hi, a3_hi, md_r, hi_r);

        // Phase-align low band with 2400 Hz crossover allpass
        const float alo_l = -ap_c * lo_l + g_ap_lo_l;
        g_ap_lo_l = flush_denorm(lo_l + ap_c * alo_l);
        const float alo_r = -ap_c * lo_r + g_ap_lo_r;
        g_ap_lo_r = flush_denorm(lo_r + ap_c * alo_r);

        const float b_l[3] = {alo_l, md_l, hi_l};
        const float b_r[3] = {alo_r, md_r, hi_r};

        // Per-band thresholds tuned for typical mix spectral slope (bass louder than highs)
        const float lo_th[3] = {0.14f, 0.11f, 0.065f};
        const float hi_th[3] = {0.30f, 0.24f, 0.15f};
        // Subtle musical tilt balance across the 3 bands
        const float b_trim[3] = {
            1.0f - tilt * 0.35f,
            1.0f,
            1.0f + tilt * 0.45f
        };

        float sum_l = 0.0f;
        float sum_r = 0.0f;
        for (int b = 0; b < 3; ++b) {
            const float det = (aethel_abs(b_l[b]) > aethel_abs(b_r[b])) ? aethel_abs(b_l[b]) : aethel_abs(b_r[b]);
            const float c = (det > g_env[b]) ? atk_c[b] : rel_c[b];
            g_env[b] = flush_denorm(g_env[b] + c * (det - g_env[b]));

            const float tgt = ott_band_gain(g_env[b], depth, lo_th[b], hi_th[b]);
            g_gr[b] += (tgt - g_gr[b]) * 0.03f;

            const float g_tot = g_gr[b] * b_trim[b];
            sum_l += b_l[b] * g_tot;
            sum_r += b_r[b] * g_tot;
        }

        // 2. Output bus glue soft saturation + auto level compensation
        const float pre = (1.0f + drive * 2.0f) * (1.0f - depth * 0.14f);
        const float post = 1.0f / (1.0f + drive * 0.52f);
        const float yl = aethel_tanh(sum_l * pre) * post;
        const float yr = aethel_tanh(sum_r * pre) * post;

        out_l[i] = xl * dry + yl * wet;
        out_r[i] = xr * dry + yr * wet;
    }
}

} // extern "C"

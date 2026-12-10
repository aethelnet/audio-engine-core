// ============================================================================
// Aethel WASM FX: Mono-Safe Bass & Stereo Imager (stereo_imager.wasm)
// Phase-Coherent LR2 Bass-Mono Crossover + M/S Width + Haas/Allpass Widener + Side Air
// Params: [0] Width (50%=1x), [1] Haas Spread, [2] Bass Mono, [3] Side Air
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr uint32_t kDelayMax = 1024;
static constexpr uint32_t kDelayMask = kDelayMax - 1;

static float g_sr = 48000.0f;
static float g_haas_buf[kDelayMax];
static uint32_t g_wr = 0;

// LR2 crossover states for Bass-Mono split (k = 2.0 -> flat magnitude sum!)
struct SvState { float ic1, ic2; };
static SvState g_xo_l, g_xo_r;

// Complementary stereo allpass decorrelators (mono-compatible phase dispersion!)
static float g_ap1_l = 0.0f, g_ap2_l = 0.0f;
static float g_ap1_r = 0.0f, g_ap2_r = 0.0f;
// Side air high-shelf 1-pole tracker
static float g_air_lp = 0.0f;

static float g_params[4] = {0.65f, 0.25f, 0.40f, 0.30f};
static float g_smooth[4] = {0.65f, 0.25f, 0.40f, 0.30f};
static const char* kParamNames[4] = {"Width", "Haas Spread", "Bass Mono", "Side Air"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float fast_tan(float x) noexcept {
    const float xc = aethel_clamp(x, 0.001f, 1.35f);
    const float x2 = xc * xc;
    return xc * (15.0f - x2) / (15.0f - 6.0f * x2);
}

static inline float fast_exp2_pos(float x) noexcept {
    const float xc = aethel_clamp(x, 0.0f, 10.0f);
    const int n = (int)xc;
    const float f = xc - (float)n;
    const float poly = 1.0f + f * (0.693147f + f * (0.240226f + f * 0.055504f));
    return (float)(1u << n) * poly;
}

static inline float read_lin(const float* buf, uint32_t wr, float d) noexcept {
    const float dc = aethel_clamp(d, 1.0f, (float)(kDelayMax - 3));
    const uint32_t di = (uint32_t)dc;
    const float f = dc - (float)di;
    const float s0 = buf[(wr - di) & kDelayMask];
    const float s1 = buf[(wr - di - 1u) & kDelayMask];
    return s0 + f * (s1 - s0);
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    for (uint32_t i = 0; i < kDelayMax; ++i) g_haas_buf[i] = 0.0f;
    g_wr = 0;
    g_xo_l = {0.0f, 0.0f};
    g_xo_r = {0.0f, 0.0f};
    g_ap1_l = g_ap2_l = 0.0f;
    g_ap1_r = g_ap2_r = 0.0f;
    g_air_lp = 0.0f;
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

    const float inv_sr = 1.0f / g_sr;
    const float pi_inv_sr = 3.14159265f * inv_sr;
    const float ms_to_smp = g_sr * 0.001f;
    // 1-pole highpass for Side Air (~3.5 kHz)
    const float air_a = aethel_clamp(6.283185f * 3500.0f * inv_sr / (1.0f + 6.283185f * 3500.0f * inv_sr), 0.05f, 0.8f);

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 4; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        const float width_p = g_smooth[0]; // 0 = mono, 0.5 = 100% original, 1.0 = 200% wide
        const float haas_p  = g_smooth[1]; // 0 = off, 1 = 14 ms decorrelated stereo spread
        const float bass_p  = g_smooth[2]; // 0 = off (25 Hz), 1 = 420 Hz bass-mono crossover
        const float air_p   = g_smooth[3]; // 0..1 extra airy sheen on side channel

        const float xl = in_l[i];
        const float xr = in_r[i];

        // 1. Bass-Mono LR2 Crossover (40 Hz .. 420 Hz when Bass Mono > 0.01)
        float lo_l, hi_l, lo_r, hi_r;
        if (bass_p > 0.01f) {
            const float fc = 38.0f * fast_exp2_pos(bass_p * 3.45f); // 38 Hz .. 415 Hz
            const float g = fast_tan(fc * pi_inv_sr);
            const float a1 = 1.0f / (1.0f + g * (g + 2.0f));
            const float a2 = g * a1;
            const float a3 = g * a2;

            const float v3l = xl - g_xo_l.ic2;
            const float v1l = a1 * g_xo_l.ic1 + a2 * v3l;
            const float v2l = g_xo_l.ic2 + a2 * g_xo_l.ic1 + a3 * v3l;
            const float hpl = xl - 2.0f * v1l - v2l;
            g_xo_l.ic1 = flush_denorm(2.0f * v1l - g_xo_l.ic1);
            g_xo_l.ic2 = flush_denorm(2.0f * v2l - g_xo_l.ic2);

            const float v3r = xr - g_xo_r.ic2;
            const float v1r = a1 * g_xo_r.ic1 + a2 * v3r;
            const float v2r = g_xo_r.ic2 + a2 * g_xo_r.ic1 + a3 * v3r;
            const float hpr = xr - 2.0f * v1r - v2r;
            g_xo_r.ic1 = flush_denorm(2.0f * v1r - g_xo_r.ic1);
            g_xo_r.ic2 = flush_denorm(2.0f * v2r - g_xo_r.ic2);

            // Collapse sub/low band cleanly to rock-solid center mono!
            const float lo_mono = 0.5f * (v2l + v2r);
            lo_l = lo_mono;
            lo_r = lo_mono;
            hi_l = -hpl;
            hi_r = -hpr;
        } else {
            lo_l = 0.0f; lo_r = 0.0f;
            hi_l = xl;   hi_r = xr;
        }

        // 2. Haas micro-delay + complementary L/R allpass dispersion (widens even pure mono cleanly!)
        g_haas_buf[g_wr] = hi_r;
        if (haas_p > 0.005f) {
            const float del_smp = (1.8f + haas_p * 14.5f) * ms_to_smp; // 1.8 .. 16.3 ms
            const float hr_del = read_lin(g_haas_buf, g_wr, del_smp);
            // Tuned musical-band allpass dispersion (~600 Hz & ~2 kHz) for lush broadband width!
            const float ol1 = -0.92f * hi_l + g_ap1_l;
            g_ap1_l = flush_denorm(hi_l + 0.92f * ol1);
            const float ol2 = -0.76f * ol1 + g_ap2_l;
            g_ap2_l = flush_denorm(ol1 + 0.76f * ol2);

            const float or1 = -0.84f * hr_del + g_ap1_r;
            g_ap1_r = flush_denorm(hr_del + 0.84f * or1);
            const float or2 = -0.52f * or1 + g_ap2_r;
            g_ap2_r = flush_denorm(or1 + 0.52f * or2);

            const float hmix = aethel_clamp(haas_p * 1.1f, 0.0f, 0.92f);
            hi_l = hi_l * (1.0f - hmix * 0.55f) + ol2 * (hmix * 0.55f);
            hi_r = hi_r * (1.0f - hmix) + or2 * hmix;
        }
        g_wr = (g_wr + 1u) & kDelayMask;

        // 3. M/S Stereo Width + Side Air Shelf on highs
        const float mid  = 0.5f * (hi_l + hi_r);
        float side = 0.5f * (hi_l - hi_r);

        // Width curve: 0 -> 0.0 (mono), 0.5 -> 1.0 (normal), 1.0 -> 2.1 (super wide)
        const float side_gain = (width_p <= 0.5f)
            ? (width_p * 2.0f)
            : (1.0f + (width_p - 0.5f) * 2.2f);
        side *= side_gain;

        // Subtle mid compensation at extreme width to keep loudness natural
        const float mid_comp = (width_p > 0.5f) ? (1.0f - (width_p - 0.5f) * 0.22f) : 1.0f;

        // Side Air high-shelf boost (silky stereo sparkle above 3.5 kHz)
        g_air_lp = flush_denorm(g_air_lp + air_a * (side - g_air_lp));
        const float side_hp = side - g_air_lp;
        side += side_hp * (air_p * 1.15f);

        const float out_hi_l = mid * mid_comp + side;
        const float out_hi_r = mid * mid_comp - side;

        // Recombine mono bass + wide highs with soft ceiling guard
        out_l[i] = aethel_tanh((lo_l + out_hi_l) * 0.92f) * 1.087f;
        out_r[i] = aethel_tanh((lo_r + out_hi_r) * 0.92f) * 1.087f;
    }
}

} // extern "C"

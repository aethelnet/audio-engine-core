// ============================================================================
// Aethel WASM FX: Pultec Punch & Musical Tilt EQ (pultec_tilt_eq.wasm)
// Classic Pultec Low Boost+Cut Trick + Baxandall 1kHz Tilt + 9.5kHz Air Shelf + Tube Warmth
// Params: [0] Low Punch, [1] Tilt (50%=Flat), [2] Air, [3] Warmth, [4] Output (50%=0dB)
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;

// Stereo ZDF SVF states for Pultec Low Boost (72 Hz) and Low-Mid Mud Dip (245 Hz)
struct SvState { float ic1, ic2; };
static SvState g_lo_l, g_lo_r;
static SvState g_dip_l, g_dip_r;

// 1-pole states for Baxandall Tilt (950 Hz), Air Shelf (9.5 kHz), and DC blocker
static float g_tilt_lp_l = 0.0f, g_tilt_lp_r = 0.0f;
static float g_air_lp_l  = 0.0f, g_air_lp_r  = 0.0f;
static float g_dc_x_l = 0.0f, g_dc_y_l = 0.0f;
static float g_dc_x_r = 0.0f, g_dc_y_r = 0.0f;

static float g_params[5] = {0.42f, 0.54f, 0.32f, 0.25f, 0.50f};
static float g_smooth[5] = {0.42f, 0.54f, 0.32f, 0.25f, 0.50f};
static const char* kParamNames[5] = {"Low Punch", "Tilt", "Air", "Warmth", "Output"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float fast_tan(float x) noexcept {
    const float xc = aethel_clamp(x, 0.001f, 1.35f);
    const float x2 = xc * xc;
    return xc * (15.0f - x2) / (15.0f - 6.0f * x2);
}

static inline float fast_exp2_bipolar(float x) noexcept {
    const float xc = aethel_clamp(x, -2.5f, 2.5f);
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
    g_lo_l  = {0.0f, 0.0f}; g_lo_r  = {0.0f, 0.0f};
    g_dip_l = {0.0f, 0.0f}; g_dip_r = {0.0f, 0.0f};
    g_tilt_lp_l = g_tilt_lp_r = 0.0f;
    g_air_lp_l  = g_air_lp_r  = 0.0f;
    g_dc_x_l = g_dc_y_l = 0.0f;
    g_dc_x_r = g_dc_y_r = 0.0f;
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

    // 1. Pultec Low Boost (~75 Hz, smooth broad Q=0.65 -> k=1.55)
    const float g_lo = fast_tan(75.0f * pi_inv_sr);
    const float a1_lo = 1.0f / (1.0f + g_lo * (g_lo + 1.55f));
    const float a2_lo = g_lo * a1_lo;
    const float a3_lo = g_lo * a2_lo;

    // 2. Pultec Mud Dip (~245 Hz bandpass cut, broad Q=0.85 -> k=1.18)
    const float g_dp = fast_tan(245.0f * pi_inv_sr);
    const float a1_dp = 1.0f / (1.0f + g_dp * (g_dp + 1.18f));
    const float a2_dp = g_dp * a1_dp;
    const float a3_dp = g_dp * a2_dp;

    // 3. Baxandall Tilt pivot (~950 Hz) & Air Shelf (~9.2 kHz)
    const float w_tilt = 6.283185f * 950.0f * inv_sr;
    const float a_tilt = aethel_clamp(w_tilt / (1.0f + w_tilt), 0.02f, 0.7f);
    const float w_air = 6.283185f * 9200.0f * inv_sr;
    const float a_air = aethel_clamp(w_air / (1.0f + w_air), 0.1f, 0.85f);

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        const float punch  = g_smooth[0]; // 0 = flat, 1 = +7.5dB sub + -4dB mud carve
        const float tilt   = (g_smooth[1] - 0.5f) * 2.0f; // -1 dark warm .. +1 bright crisp
        const float air    = g_smooth[2]; // 0..1 silky +8 dB air sheen
        const float warmth = g_smooth[3]; // 0..1 tube transformer harmonics
        const float out_db = (g_smooth[4] - 0.5f) * 12.0f; // -6 dB .. +6 dB trim

        float yl = in_l[i];
        float yr = in_r[i];

        // Stage 1: Pultec Low Trick (simultaneous 75 Hz boost + 245 Hz dip)
        if (punch > 0.002f) {
            const float v3l = yl - g_lo_l.ic2;
            const float v1l = a1_lo * g_lo_l.ic1 + a2_lo * v3l;
            const float v2l = g_lo_l.ic2 + a2_lo * g_lo_l.ic1 + a3_lo * v3l;
            g_lo_l.ic1 = flush_denorm(2.0f * v1l - g_lo_l.ic1);
            g_lo_l.ic2 = flush_denorm(2.0f * v2l - g_lo_l.ic2);

            const float v3r = yr - g_lo_r.ic2;
            const float v1r = a1_lo * g_lo_r.ic1 + a2_lo * v3r;
            const float v2r = g_lo_r.ic2 + a2_lo * g_lo_r.ic1 + a3_lo * v3r;
            g_lo_r.ic1 = flush_denorm(2.0f * v1r - g_lo_r.ic1);
            g_lo_r.ic2 = flush_denorm(2.0f * v2r - g_lo_r.ic2);

            // Low-mid mud carve (bandpass subtraction)
            const float d3l = yl - g_dip_l.ic2;
            const float d1l = a1_dp * g_dip_l.ic1 + a2_dp * d3l;
            const float d2l = g_dip_l.ic2 + a2_dp * g_dip_l.ic1 + a3_dp * d3l;
            g_dip_l.ic1 = flush_denorm(2.0f * d1l - g_dip_l.ic1);
            g_dip_l.ic2 = flush_denorm(2.0f * d2l - g_dip_l.ic2);

            const float d3r = yr - g_dip_r.ic2;
            const float d1r = a1_dp * g_dip_r.ic1 + a2_dp * d3r;
            const float d2r = g_dip_r.ic2 + a2_dp * g_dip_r.ic1 + a3_dp * d3r;
            g_dip_r.ic1 = flush_denorm(2.0f * d1r - g_dip_r.ic1);
            g_dip_r.ic2 = flush_denorm(2.0f * d2r - g_dip_r.ic2);

            yl = yl + v2l * (punch * 1.15f) - d1l * (punch * 0.42f);
            yr = yr + v2r * (punch * 1.15f) - d1r * (punch * 0.42f);
        }

        // Stage 2: Baxandall Musical Tilt (+/- 6 dB complementary around 950 Hz)
        g_tilt_lp_l = flush_denorm(g_tilt_lp_l + a_tilt * (yl - g_tilt_lp_l));
        g_tilt_lp_r = flush_denorm(g_tilt_lp_r + a_tilt * (yr - g_tilt_lp_r));
        const float t_hi_l = yl - g_tilt_lp_l;
        const float t_hi_r = yr - g_tilt_lp_r;
        const float g_t_hi = fast_exp2_bipolar(tilt * 0.85f);  // up to +/-5.1 dB
        const float g_t_lo = 1.0f / g_t_hi;
        yl = g_tilt_lp_l * g_t_lo + t_hi_l * g_t_hi;
        yr = g_tilt_lp_r * g_t_lo + t_hi_r * g_t_hi;

        // Stage 3: Silky 9.2 kHz Air Shelf
        g_air_lp_l = flush_denorm(g_air_lp_l + a_air * (yl - g_air_lp_l));
        g_air_lp_r = flush_denorm(g_air_lp_r + a_air * (yr - g_air_lp_r));
        yl += (yl - g_air_lp_l) * (air * 1.55f);
        yr += (yr - g_air_lp_r) * (air * 1.55f);

        // Stage 4: Subtle Tube/Transformer Warmth (asymmetric even + odd harmonics)
        if (warmth > 0.002f) {
            const float drv = 1.0f + warmth * 2.6f;
            const float bias = warmth * 0.11f;
            const float comp = 1.0f / (1.0f + warmth * 0.58f);
            yl = (aethel_tanh(yl * drv + bias) - aethel_tanh(bias)) * comp;
            yr = (aethel_tanh(yr * drv + bias) - aethel_tanh(bias)) * comp;

            // Gentle DC blocker for asymmetric tube bias
            const float dcl = yl - g_dc_x_l + 0.996f * g_dc_y_l;
            g_dc_x_l = yl; g_dc_y_l = flush_denorm(dcl);
            const float dcr = yr - g_dc_x_r + 0.996f * g_dc_y_r;
            g_dc_x_r = yr; g_dc_y_r = flush_denorm(dcr);
            yl = dcl; yr = dcr;
        }

        // Stage 5: Clean Output Makeup Trim + gentle safety ceiling
        const float out_g = fast_exp2_bipolar(out_db * 0.1660964f);
        out_l[i] = aethel_tanh(yl * out_g * 0.85f) * 1.176f;
        out_r[i] = aethel_tanh(yr * out_g * 0.85f) * 1.176f;
    }
}

} // extern "C"

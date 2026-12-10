// ============================================================================
// Aethel WASM FX: SP-1200 / Decimort Lo-Fi Bitcrusher (lofi_sp1200.wasm)
// Fractional Sample-Rate Decimation + TPDF-Dithered Bit Quantizer + Resonant ZDF LP Filter
// Params: [0] Crush Rate, [1] Bits, [2] Filter, [3] Resonance, [4] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;
static float g_hold_l = 0.0f, g_hold_r = 0.0f;
static float g_phase_acc = 0.0f;

// Stereo ZDF SVF states (SSM2044-inspired analog output filter)
static float g_ic1_l = 0.0f, g_ic2_l = 0.0f;
static float g_ic1_r = 0.0f, g_ic2_r = 0.0f;

static uint32_t g_rng = 0x51200C0Du;

static float g_params[5] = {0.42f, 0.35f, 0.72f, 0.22f, 0.85f};
static float g_smooth[5] = {0.42f, 0.35f, 0.72f, 0.22f, 0.85f};
static const char* kParamNames[5] = {"Crush Rate", "Bits", "Filter", "Resonance", "Mix"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

// Fast accurate tan(x) Pade approximation for x in [0, 1.38] (zero libc)
static inline float fast_tan(float x) noexcept {
    const float xc = aethel_clamp(x, 0.001f, 1.36f);
    const float x2 = xc * xc;
    return xc * (15.0f - x2) / (15.0f - 6.0f * x2);
}

// Fast 2^x for x in [0, 16] (zero libc)
static inline float fast_exp2_pos(float x) noexcept {
    const float xc = aethel_clamp(x, 0.0f, 16.0f);
    const int n = (int)xc;
    const float f = xc - (float)n;
    const float poly = 1.0f + f * (0.693147f + f * (0.240226f + f * 0.055504f));
    return (float)(1u << n) * poly;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    g_hold_l = g_hold_r = 0.0f;
    g_phase_acc = 0.0f;
    g_ic1_l = g_ic2_l = 0.0f;
    g_ic1_r = g_ic2_r = 0.0f;
    g_rng = 0x51200C0Du;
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

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.004f;
        }
        const float crush = g_smooth[0]; // 0 = full SR, 1 = ~800 Hz extreme crunch
        const float bits  = g_smooth[1]; // 0 = clean 16-bit, 1 = crunchy 2.5-bit
        const float filt  = g_smooth[2]; // 0 = 180 Hz dark, 1 = 18 kHz open
        const float reso  = g_smooth[3]; // 0..1 ZDF filter resonance
        const float wet   = g_smooth[4];
        const float dry   = 1.0f - wet;

        const float xl = in_l[i];
        const float xr = in_r[i];

        // 1. Sample-Rate Reduction (exponential sweep from SR down to 750 Hz)
        // Classic SP-1200 sweet spot (~26 kHz -> ~8 kHz) sits right in [0.15 .. 0.55]
        const float sr_ratio = 1.0f / fast_exp2_pos(crush * 6.0f); // 1.0 .. 1/64
        g_phase_acc += sr_ratio;
        if (g_phase_acc >= 1.0f) {
            g_phase_acc -= 1.0f;
            if (g_phase_acc >= 1.0f) g_phase_acc = 0.0f;
            g_hold_l = xl;
            g_hold_r = xr;
        }
        float yl = (crush > 0.004f) ? g_hold_l : xl;
        float yr = (crush > 0.004f) ? g_hold_r : xr;

        // 2. Bit-Depth Quantization with subtle TPDF dither (16-bit -> 2.5-bit)
        if (bits > 0.004f) {
            const float eff_bits = 15.0f - bits * 12.5f; // [15 .. 2.5] bits
            const float levels = fast_exp2_pos(eff_bits - 1.0f); // half-range steps
            const float inv_levels = 1.0f / levels;
            // Subtle triangular dither keeps tails musical instead of harsh gating
            const float dither_l = (aethel_rand_bipolar(g_rng) + aethel_rand_bipolar(g_rng)) * (0.28f * inv_levels);
            const float dither_r = (aethel_rand_bipolar(g_rng) + aethel_rand_bipolar(g_rng)) * (0.28f * inv_levels);
            const float ql = aethel_clamp(yl + dither_l, -1.5f, 1.5f) * levels;
            const float qr = aethel_clamp(yr + dither_r, -1.5f, 1.5f) * levels;
            const float rl = (ql >= 0.0f) ? (float)(int)(ql + 0.5f) : (float)(int)(ql - 0.5f);
            const float rr = (qr >= 0.0f) ? (float)(int)(qr + 0.5f) : (float)(int)(qr - 0.5f);
            yl = rl * inv_levels;
            yr = rr * inv_levels;
        }

        // 3. Resonant Analog Output Lowpass Filter (ZDF SVF, Cytomic topology)
        // Exponential cutoff: 180 Hz -> 18.4 kHz
        const float fc = aethel_clamp(180.0f * fast_exp2_pos(filt * 6.68f), 60.0f, g_sr * 0.43f);
        const float g = fast_tan(3.14159265f * fc * inv_sr);
        const float k = 2.0f - reso * 1.82f; // damping [2.0 .. 0.18] (musical resonance, never explodes)
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1;
        const float a3 = g * a2;

        // Soft analog preamp drive into filter
        const float fl_in = aethel_tanh(yl * (1.0f + bits * 0.45f));
        const float fr_in = aethel_tanh(yr * (1.0f + bits * 0.45f));

        const float v3_l = fl_in - g_ic2_l;
        const float v1_l = a1 * g_ic1_l + a2 * v3_l;
        const float v2_l = g_ic2_l + a2 * g_ic1_l + a3 * v3_l;
        g_ic1_l = flush_denorm(2.0f * v1_l - g_ic1_l);
        g_ic2_l = flush_denorm(2.0f * v2_l - g_ic2_l);

        const float v3_r = fr_in - g_ic2_r;
        const float v1_r = a1 * g_ic1_r + a2 * v3_r;
        const float v2_r = g_ic2_r + a2 * g_ic1_r + a3 * v3_r;
        g_ic1_r = flush_denorm(2.0f * v1_r - g_ic1_r);
        g_ic2_r = flush_denorm(2.0f * v2_r - g_ic2_r);

        // Soft clip resonance peak
        const float out_wet_l = aethel_tanh(v2_l * 1.05f);
        const float out_wet_r = aethel_tanh(v2_r * 1.05f);

        out_l[i] = xl * dry + out_wet_l * wet;
        out_r[i] = xr * dry + out_wet_r * wet;
    }
}

} // extern "C"

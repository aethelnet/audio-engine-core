// ============================================================================
// Aethel WASM Plugin #2: Algorithmic Stereo Plate Reverb (plate_reverb.wasm)
// 4 Stereo Comb Filters + 2 Stereo Allpass Diffusers (zero-alloc, low-gas)
// Params: [0] Size (Decay), [1] Damping, [2] Width, [3] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr int kCombLenL[4] = {1116, 1277, 1422, 1617};
static constexpr int kCombLenR[4] = {1139, 1300, 1445, 1640};
static constexpr int kApLenL[2]   = {556, 441};
static constexpr int kApLenR[2]   = {579, 464};

static float g_c_l0[1116], g_c_l1[1277], g_c_l2[1422], g_c_l3[1617];
static float g_c_r0[1139], g_c_r1[1300], g_c_r2[1445], g_c_r3[1640];
static float g_a_l0[556],  g_a_l1[441];
static float g_a_r0[579],  g_a_r1[464];

static float* const g_comb_l[4] = {g_c_l0, g_c_l1, g_c_l2, g_c_l3};
static float* const g_comb_r[4] = {g_c_r0, g_c_r1, g_c_r2, g_c_r3};
static float* const g_ap_l[2]   = {g_a_l0, g_a_l1};
static float* const g_ap_r[2]   = {g_a_r0, g_a_r1};

static int   g_ci_l[4] = {0, 0, 0, 0};
static int   g_ci_r[4] = {0, 0, 0, 0};
static float g_cf_l[4] = {0, 0, 0, 0};
static float g_cf_r[4] = {0, 0, 0, 0};
static int   g_ai_l[2] = {0, 0};
static int   g_ai_r[2] = {0, 0};

static float g_params[4] = {0.65f, 0.42f, 0.85f, 0.30f};
static const char* kParamNames[4] = {"Room Size", "Damping", "Width", "Mix"};

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t /*sample_rate*/) {
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i < kCombLenL[k]; ++i) g_comb_l[k][i] = 0.0f;
        for (int i = 0; i < kCombLenR[k]; ++i) g_comb_r[k][i] = 0.0f;
        g_ci_l[k] = 0; g_ci_r[k] = 0;
        g_cf_l[k] = 0.0f; g_cf_r[k] = 0.0f;
    }
    for (int k = 0; k < 2; ++k) {
        for (int i = 0; i < kApLenL[k]; ++i) g_ap_l[k][i] = 0.0f;
        for (int i = 0; i < kApLenR[k]; ++i) g_ap_r[k][i] = 0.0f;
        g_ai_l[k] = 0; g_ai_r[k] = 0;
    }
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
    const float fb = 0.55f + g_params[0] * 0.39f; // [0.55 .. 0.94]
    const float damp = g_params[1] * 0.65f;
    const float damp_inv = 1.0f - damp;
    const float width = g_params[2];
    const float w1 = 0.5f * (1.0f + width);
    const float w2 = 0.5f * (1.0f - width);
    const float wet = g_params[3];
    const float dry = 1.0f - wet * 0.45f;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        const float x_l = in_l[i];
        const float x_r = in_r[i];
        const float mono = (x_l + x_r) * 0.14f;

        float acc_l = 0.0f;
        float acc_r = 0.0f;

        for (int k = 0; k < 4; ++k) {
            const int il = g_ci_l[k];
            const float ol = g_comb_l[k][il];
            g_cf_l[k] = ol * damp_inv + g_cf_l[k] * damp;
            if (aethel_abs(g_cf_l[k]) < 1e-12f) g_cf_l[k] = 0.0f;
            g_comb_l[k][il] = mono + g_cf_l[k] * fb;
            g_ci_l[k] = (il + 1 < kCombLenL[k]) ? (il + 1) : 0;
            acc_l += ol;

            const int ir = g_ci_r[k];
            const float or_s = g_comb_r[k][ir];
            g_cf_r[k] = or_s * damp_inv + g_cf_r[k] * damp;
            if (aethel_abs(g_cf_r[k]) < 1e-12f) g_cf_r[k] = 0.0f;
            g_comb_r[k][ir] = mono + g_cf_r[k] * fb;
            g_ci_r[k] = (ir + 1 < kCombLenR[k]) ? (ir + 1) : 0;
            acc_r += or_s;
        }

        // 2 Allpass diffusion stages per channel
        for (int k = 0; k < 2; ++k) {
            const int il = g_ai_l[k];
            const float bl = g_ap_l[k][il];
            const float yl = bl - acc_l;
            g_ap_l[k][il] = acc_l + bl * 0.5f;
            g_ai_l[k] = (il + 1 < kApLenL[k]) ? (il + 1) : 0;
            acc_l = yl;

            const int ir = g_ai_r[k];
            const float br = g_ap_r[k][ir];
            const float yr = br - acc_r;
            g_ap_r[k][ir] = acc_r + br * 0.5f;
            g_ai_r[k] = (ir + 1 < kApLenR[k]) ? (ir + 1) : 0;
            acc_r = yr;
        }

        const float rv_l = acc_l * w1 + acc_r * w2;
        const float rv_r = acc_r * w1 + acc_l * w2;
        out_l[i] = x_l * dry + rv_l * wet;
        out_r[i] = x_r * dry + rv_r * wet;
    }
}

} // extern "C"

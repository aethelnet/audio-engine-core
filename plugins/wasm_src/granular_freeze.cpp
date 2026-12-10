// ============================================================================
// Aethel WASM FX: Granular Micro-Loop & Freeze Cloud (granular_freeze.wasm)
// 1.36s Stereo Capture Buffer + Click-Free Freeze Latch (>50%) + Dual Hann-Windowed Grains
// + Pitch Shift (-12st .. +12st) + Stereo Scatter / Reverse Cloud Texture
// Params: [0] Freeze (>50% Lock), [1] Size, [2] Pitch (50%=0st), [3] Scatter, [4] Mix
// ============================================================================
#include "aethel_wasm_abi.h"

static constexpr uint32_t kBufSize = 65536; // ~1.36 sec @ 48 kHz (512 KB total stereo)
static constexpr uint32_t kBufMask = kBufSize - 1;

static float g_buf_l[kBufSize];
static float g_buf_r[kBufSize];
static uint32_t g_wr = 0;
static float g_sr = 48000.0f;

// 2 overlapping stereo grains (phase B = phase A + 0.5 -> constant-sum Hann overlap!)
struct Grain {
    float pos_l;
    float pos_r;
    float phase; // [0..1)
    float speed; // +pitch or -pitch (reverse!)
};
static Grain g_grains[2];
static uint32_t g_rng = 0x9F2E41A7u;

// Smooth freeze fade & gentle feedback smear for dreamy cloud sustain
static float g_fb_l = 0.0f, g_fb_r = 0.0f;

static float g_params[5] = {0.00f, 0.45f, 0.50f, 0.42f, 0.52f};
static float g_smooth[5] = {0.00f, 0.45f, 0.50f, 0.42f, 0.52f};
static const char* kParamNames[5] = {"Freeze", "Size", "Pitch", "Scatter", "Mix"};

static inline float flush_denorm(float x) noexcept {
    return (aethel_abs(x) < 1e-12f) ? 0.0f : x;
}

static inline float hann01(float t) noexcept {
    return 0.5f * (1.0f + aethel_cos01(t));
}

// Fast 2^x for x in [-1.5, 1.5] (-18st .. +18st)
static inline float fast_exp2_pitch(float x) noexcept {
    const float xc = aethel_clamp(x, -1.5f, 1.5f);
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

static inline float read_wrap(const float* buf, float pos) noexcept {
    // Wrap floating index cleanly into [0, kBufSize)
    int32_t i0 = (int32_t)pos;
    float frac = pos - (float)i0;
    if (frac < 0.0f) { frac += 1.0f; i0 -= 1; }
    const uint32_t idx0 = ((uint32_t)i0) & kBufMask;
    const uint32_t idx1 = (idx0 + 1u) & kBufMask;
    return buf[idx0] + frac * (buf[idx1] - buf[idx0]);
}

static inline void retrigger_grain(int idx, float grain_len, float pitch_ratio, float scatter, bool frozen) noexcept {
    // Anchor readhead comfortably behind write head so forward/pitched grains never cross write seam
    const float safe_back = grain_len * (pitch_ratio > 1.0f ? pitch_ratio : 1.0f) + 64.0f;
    const float max_jitter = frozen ? (g_sr * 0.72f) : (g_sr * 0.42f);
    const float r0 = 0.5f * (aethel_rand_bipolar(g_rng) + 1.0f); // [0..1]
    const float r_stereo = aethel_rand_bipolar(g_rng);           // [-1..1]

    const float back_base = safe_back + r0 * scatter * max_jitter;
    const float stereo_off = r_stereo * scatter * (g_sr * 0.045f); // up to +/- 45ms stereo cloud width

    float p_l = (float)g_wr - back_base;
    float p_r = (float)g_wr - back_base - stereo_off;
    while (p_l < 0.0f) p_l += (float)kBufSize;
    while (p_r < 0.0f) p_r += (float)kBufSize;

    g_grains[idx].pos_l = p_l;
    g_grains[idx].pos_r = p_r;
    // Above 50% Scatter, Grain 1 plays in reverse for lush Microcosm-style shimmer texture!
    const bool rev = (idx == 1) && (scatter > 0.50f);
    g_grains[idx].speed = rev ? -pitch_ratio : pitch_ratio;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate >= 8000 && sample_rate <= 192000) ? (float)sample_rate : 48000.0f;
    for (uint32_t i = 0; i < kBufSize; ++i) {
        g_buf_l[i] = 0.0f;
        g_buf_r[i] = 0.0f;
    }
    g_wr = 0;
    g_fb_l = g_fb_r = 0.0f;
    g_rng = 0x9F2E41A7u;
    g_grains[0] = {0.0f, 0.0f, 0.0f, 1.0f};
    g_grains[1] = {0.0f, 0.0f, 0.5f, 1.0f};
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

    const float ms_to_smp = g_sr * 0.001f;

    float* in_l = g_in_buf;
    float* in_r = g_in_buf + kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        for (int p = 0; p < 5; ++p) {
            g_smooth[p] += (g_params[p] - g_smooth[p]) * 0.003f;
        }
        const bool frozen  = (g_params[0] >= 0.50f);
        const float size_p = g_smooth[1];
        const float pitch_p = g_smooth[2]; // 0 = -12st (0.5x), 0.5 = 0st (1.0x), 1.0 = +12st (2.0x)
        const float scat_p = g_smooth[3];
        const float wet    = g_smooth[4];
        const float dry    = 1.0f - wet * 0.72f;

        // Grain duration: 16 ms (robotic micro-stutter) -> 360 ms (dreamy ambient cloud)
        const float grain_len = (16.0f + size_p * size_p * 344.0f) * ms_to_smp;
        const float phase_inc = 1.0f / grain_len;

        // Gentle center detent near 50% so unison pitch is effortless to dial in!
        float pitch_oct = (pitch_p - 0.5f) * 2.0f; // [-1 .. +1] octaves
        if (aethel_abs(pitch_oct) < 0.045f) pitch_oct = 0.0f;
        const float pitch_ratio = fast_exp2_pitch(pitch_oct);

        const float xl = in_l[i];
        const float xr = in_r[i];

        // Capture buffer updates continuously unless Freeze >= 50%!
        if (!frozen) {
            // Subtle cloud feedback when Scatter is high creates lush cascading trails
            const float fb_amt = scat_p * 0.28f;
            g_buf_l[g_wr] = aethel_tanh(xl + g_fb_l * fb_amt);
            g_buf_r[g_wr] = aethel_tanh(xr + g_fb_r * fb_amt);
            g_wr = (g_wr + 1u) & kBufMask;
        }

        // Synthesize 2 Hann-windowed overlapping stereo grains
        float gl = 0.0f;
        float gr = 0.0f;
        for (int k = 0; k < 2; ++k) {
            Grain& g = g_grains[k];
            const float w = hann01(g.phase);
            gl += read_wrap(g_buf_l, g.pos_l) * w;
            gr += read_wrap(g_buf_r, g.pos_r) * w;

            g.pos_l += g.speed;
            g.pos_r += g.speed;
            if (g.pos_l >= (float)kBufSize) g.pos_l -= (float)kBufSize;
            else if (g.pos_l < 0.0f) g.pos_l += (float)kBufSize;
            if (g.pos_r >= (float)kBufSize) g.pos_r -= (float)kBufSize;
            else if (g.pos_r < 0.0f) g.pos_r += (float)kBufSize;

            g.phase += phase_inc;
            if (g.phase >= 1.0f) {
                g.phase -= 1.0f;
                retrigger_grain(k, grain_len, pitch_ratio, scat_p, frozen);
            }
        }

        g_fb_l = flush_denorm(gl);
        g_fb_r = flush_denorm(gr);

        out_l[i] = xl * dry + gl * wet;
        out_r[i] = xr * dry + gr * wet;
    }
}

} // extern "C"

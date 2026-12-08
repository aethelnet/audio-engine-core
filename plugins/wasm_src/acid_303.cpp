// ============================================================================
// Aethel Sovereign WASM3 Synth #3: Acid 303 Mono Bassline (acid_303.wasm)
// Classic monophonic Saw/Square PolyBLEP synth with exponential portamento slide,
// 4-pole nonlinear diode ladder filter, accent envelope, and warm overdrive.
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;
static float g_params[6] = {0.15f, 0.34f, 0.62f, 0.68f, 0.38f, 0.30f};
static const char* kParamNames[6] = {
    "Saw / Sqr", "Cutoff", "Resonance", "Env Mod", "Decay", "Slide / Drv"
};

static bool g_active = false;
static bool g_gate = false;
static bool g_panic = false;
static float g_cur_freq = 110.0f;
static float g_tgt_freq = 110.0f;
static float g_vel = 0.9f;
static float g_accent = 0.0f;
static float g_phase = 0.0f;
static float g_amp_env = 0.0f;
static float g_flt_env = 0.0f;
static float g_s1 = 0.0f, g_s2 = 0.0f, g_s3 = 0.0f, g_s4 = 0.0f;
static float g_dc = 0.0f;

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate > 1000u) ? (float)sample_rate : 48000.0f;
    g_active = false;
    g_gate = false;
    g_panic = false;
    g_amp_env = 0.0f;
    g_flt_env = 0.0f;
    g_s1 = g_s2 = g_s3 = g_s4 = 0.0f;
    g_dc = 0.0f;
}

AETHEL_EXPORT("sov_get_num_params")
uint32_t sov_get_num_params() { return 6; }

AETHEL_EXPORT("sov_get_param_name")
uint32_t sov_get_param_name(uint32_t id) {
    return (id < 6) ? (uint32_t)(uintptr_t)kParamNames[id] : 0u;
}

AETHEL_EXPORT("sov_set_param")
void sov_set_param(uint32_t id, float value) {
    if (id < 6) g_params[id] = aethel_clamp(value, 0.0f, 1.0f);
}

AETHEL_EXPORT("sov_get_param")
float sov_get_param(uint32_t id) {
    return (id < 6) ? g_params[id] : 0.0f;
}

AETHEL_EXPORT("sov_note_on")
void sov_note_on(float freq_hz, float velocity) {
    const float f = aethel_clamp(freq_hz, 24.0f, 6000.0f);
    const bool legato = (g_active && g_gate && g_amp_env > 0.15f);
    g_tgt_freq = f;
    if (!legato && g_params[5] < 0.08f) {
        g_cur_freq = f;
    } else if (!g_active) {
        g_cur_freq = f;
    }
    g_vel = aethel_clamp(velocity, 0.1f, 1.0f);
    g_accent = (g_vel > 0.85f) ? ((g_vel - 0.85f) / 0.15f) : 0.0f;
    g_active = true;
    g_gate = true;
    g_panic = false;
    if (!legato) {
        g_flt_env = 1.0f;
        if (g_amp_env < 0.05f) g_amp_env = 0.05f;
    } else {
        g_flt_env = (g_flt_env > 0.75f) ? g_flt_env : 0.75f;
    }
}

AETHEL_EXPORT("sov_note_off")
void sov_note_off() {
    g_gate = false;
}

AETHEL_EXPORT("sov_all_notes_off")
void sov_all_notes_off() {
    g_gate = false;
    g_panic = true;
}

AETHEL_EXPORT("sov_process")
void sov_process(uint32_t num_frames) {
    if (num_frames > kAethelMaxBlock) num_frames = kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    if (!g_active) {
        for (uint32_t i = 0; i < num_frames; ++i) {
            out_l[i] = 0.0f;
            out_r[i] = 0.0f;
        }
        return;
    }

    const float inv_sr = 1.0f / g_sr;
    const float morph = g_params[0];
    const float base_cut = 55.0f + g_params[1] * g_params[1] * 7800.0f;
    const float reso = aethel_clamp(g_params[2] * 3.75f, 0.0f, 3.82f);
    const float env_mod = g_params[3] * g_params[3] * 11500.0f;
    const float dec_s = 0.045f + g_params[4] * g_params[4] * 0.92f;
    const float flt_dec_c = aethel_exp_neg(-4.8f / (dec_s * g_sr));
    const float rel_c = aethel_exp_neg(-6.0f / (0.045f * g_sr));
    const float panic_c = aethel_exp_neg(-6.0f / (0.004f * g_sr));
    const float slide_ms = 0.004f + g_params[5] * g_params[5] * 0.14f;
    const float slide_c = 1.0f - aethel_exp_neg(-1.0f / (slide_ms * g_sr));
    const float drive = 1.15f + g_params[5] * 2.4f + g_accent * 0.9f;
    const float att_inc = 1.0f / (0.002f * g_sr);

    for (uint32_t i = 0; i < num_frames; ++i) {
        g_cur_freq += slide_c * (g_tgt_freq - g_cur_freq);

        if (g_panic) {
            g_amp_env *= panic_c;
        } else if (g_gate) {
            g_amp_env += att_inc;
            if (g_amp_env > 1.0f) g_amp_env = 1.0f;
        } else {
            g_amp_env *= rel_c;
        }

        g_flt_env *= flt_dec_c;

        if (g_amp_env < 0.0003f && !g_gate) {
            g_active = false;
            for (uint32_t j = i; j < num_frames; ++j) {
                out_l[j] = 0.0f;
                out_r[j] = 0.0f;
            }
            return;
        }

        // Band-limited PolyBLEP Saw <-> Hollow 303 Square morph
        const float dt = aethel_clamp(g_cur_freq * inv_sr, 0.0002f, 0.45f);
        float saw = (2.0f * g_phase) - 1.0f - aethel_polyblep(g_phase, dt);
        float sqr = (g_phase < 0.42f ? 1.0f : -1.0f) + aethel_polyblep(g_phase, dt);
        float p2 = g_phase + (1.0f - 0.42f);
        if (p2 >= 1.0f) p2 -= 1.0f;
        sqr -= aethel_polyblep(p2, dt);

        g_phase += dt;
        if (g_phase >= 1.0f) g_phase -= 1.0f;

        const float osc = saw * (1.0f - morph) + sqr * morph;

        // 4-pole nonlinear acid diode-ladder lowpass (2x oversampled for crisp resonance stability!)
        const float fc = aethel_clamp(base_cut + (env_mod * (1.0f + g_accent * 0.55f)) * g_flt_env, 45.0f, g_sr * 0.36f);
        const float g_k = aethel_clamp(3.14159265f * fc * inv_sr, 0.002f, 0.78f);
        const float f_coeff = g_k / (1.0f + g_k);

        for (int os = 0; os < 2; ++os) {
            const float x = aethel_tanh((osc - reso * g_s4) * 1.15f);
            g_s1 += f_coeff * (x - g_s1);
            g_s2 += f_coeff * (g_s1 - g_s2);
            g_s3 += f_coeff * (g_s2 - g_s3);
            g_s4 += f_coeff * (g_s3 - g_s4);
        }

        // High-pass DC cleanup + warm acid saturation
        g_dc += 0.0015f * (g_s4 - g_dc);
        const float y = aethel_tanh((g_s4 - g_dc) * drive) * g_amp_env * (0.45f + 0.35f * g_vel);
        out_l[i] = y;
        out_r[i] = y;
    }
}

} // extern "C"

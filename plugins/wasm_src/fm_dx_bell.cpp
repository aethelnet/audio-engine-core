// ============================================================================
// Aethel Sovereign WASM3 Synth #1: DX Stereo 2-Op FM Synth (fm_dx_bell.wasm)
// 4-voice polyphonic phase-modulation synth with harmonic ratio snapping,
// modulator self-feedback, velocity-scaled FM envelope, and stereo spread.
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;
static float g_params[6] = {0.55f, 0.42f, 0.36f, 0.22f, 0.42f, 0.45f};
static const char* kParamNames[6] = {
    "FM Index", "Mod Ratio", "FM Decay", "Feedback", "Release", "Stereo"
};

static constexpr int kVoices = 4;
struct FmVoice {
    bool active;
    bool gate;
    uint32_t age;
    float freq;
    float vel;
    float car_ph_l;
    float car_ph_r;
    float mod_ph;
    float prev_mod;
    float amp_env;
    float fm_env;
    bool panic_fade;
};

static FmVoice g_voices[kVoices];
static uint32_t g_age = 0;

static inline float ratio_from_param(float p) noexcept {
    static constexpr float kRatios[8] = {0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f, 7.0f};
    const float scaled = aethel_clamp(p, 0.0f, 0.999f) * 7.0f;
    const int idx = (int)scaled;
    const float frac = scaled - (float)idx;
    // Slight smooth glide only near edges so harmonic ratios lock crisply in the middle
    if (frac < 0.85f || idx >= 7) return kRatios[idx];
    const float t = (frac - 0.85f) / 0.15f;
    return kRatios[idx] + (kRatios[idx + 1] - kRatios[idx]) * t;
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate > 1000u) ? (float)sample_rate : 48000.0f;
    g_age = 0;
    for (int i = 0; i < kVoices; ++i) {
        g_voices[i] = FmVoice{};
    }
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
    int slot = -1;
    for (int i = 0; i < kVoices; ++i) {
        if (!g_voices[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        uint32_t oldest = 0xFFFFFFFFu;
        slot = 0;
        for (int i = 0; i < kVoices; ++i) {
            if (g_voices[i].age < oldest) { oldest = g_voices[i].age; slot = i; }
        }
    }
    auto& v = g_voices[slot];
    v.active = true;
    v.gate = true;
    v.panic_fade = false;
    v.age = ++g_age;
    v.freq = aethel_clamp(freq_hz, 20.0f, 12000.0f);
    v.vel = aethel_clamp(velocity, 0.05f, 1.0f);
    v.car_ph_l = 0.0f;
    v.car_ph_r = 0.0f;
    v.mod_ph = 0.0f;
    v.prev_mod = 0.0f;
    v.amp_env = 0.001f;
    v.fm_env = 1.0f;
}

AETHEL_EXPORT("sov_note_off")
void sov_note_off() {
    for (int i = 0; i < kVoices; ++i) {
        g_voices[i].gate = false;
    }
}

AETHEL_EXPORT("sov_all_notes_off")
void sov_all_notes_off() {
    for (int i = 0; i < kVoices; ++i) {
        if (g_voices[i].active) {
            g_voices[i].gate = false;
            g_voices[i].panic_fade = true;
        }
    }
}

AETHEL_EXPORT("sov_process")
void sov_process(uint32_t num_frames) {
    if (num_frames > kAethelMaxBlock) num_frames = kAethelMaxBlock;
    float* out_l = g_out_buf;
    float* out_r = g_out_buf + kAethelMaxBlock;

    for (uint32_t i = 0; i < num_frames; ++i) {
        out_l[i] = 0.0f;
        out_r[i] = 0.0f;
    }

    const float inv_sr = 1.0f / g_sr;
    const float fm_idx_max = g_params[0] * g_params[0] * 1.45f; // cycles of PM deviation
    const float mod_ratio = ratio_from_param(g_params[1]);
    const float fm_dec_s = 0.025f + g_params[2] * g_params[2] * 2.1f;
    const float fm_dec_c = aethel_exp_neg(-4.6f / (fm_dec_s * g_sr));
    const float fb_amt = g_params[3] * 0.28f;
    const float rel_s = 0.035f + g_params[4] * g_params[4] * 2.5f;
    const float amp_dec_c = aethel_exp_neg(-3.2f / ((rel_s * 1.35f) * g_sr));
    const float amp_rel_c = aethel_exp_neg(-5.5f / (rel_s * g_sr));
    const float panic_c = aethel_exp_neg(-6.0f / (0.004f * g_sr));
    const float att_inc = 1.0f / (0.0025f * g_sr);
    const float stereo_det = g_params[5] * 0.0045f;

    for (int vi = 0; vi < kVoices; ++vi) {
        auto& v = g_voices[vi];
        if (!v.active) continue;

        const float car_inc_l = v.freq * (1.0f - stereo_det) * inv_sr;
        const float car_inc_r = v.freq * (1.0f + stereo_det) * inv_sr;
        const float mod_inc = v.freq * mod_ratio * inv_sr;
        const float v_idx = fm_idx_max * (0.35f + 0.65f * v.vel);
        const float v_gain = 0.34f * v.vel;

        for (uint32_t i = 0; i < num_frames; ++i) {
            if (v.panic_fade) {
                v.amp_env *= panic_c;
            } else if (v.gate) {
                if (v.amp_env < 0.995f && v.fm_env > 0.92f) {
                    v.amp_env += att_inc;
                    if (v.amp_env > 1.0f) v.amp_env = 1.0f;
                } else {
                    // Natural DX piano/bell sustain decay toward gentle sustain floor
                    const float sus = 0.25f;
                    v.amp_env = sus + (v.amp_env - sus) * amp_dec_c;
                }
            } else {
                v.amp_env *= amp_rel_c;
            }

            v.fm_env *= fm_dec_c;
            if (v.amp_env < 0.00025f && !v.gate) {
                v.active = false;
                break;
            }

            const float mod_s = aethel_sin01(v.mod_ph + v.prev_mod * fb_amt);
            v.prev_mod = mod_s;

            const float pm = mod_s * v_idx * (0.08f + 0.92f * v.fm_env);
            const float sl = aethel_sin01(v.car_ph_l + pm);
            const float sr = aethel_sin01(v.car_ph_r + pm * 0.97f);

            const float g = v.amp_env * v_gain;
            out_l[i] += sl * g;
            out_r[i] += sr * g;

            v.car_ph_l += car_inc_l; if (v.car_ph_l >= 1.0f) v.car_ph_l -= 1.0f;
            v.car_ph_r += car_inc_r; if (v.car_ph_r >= 1.0f) v.car_ph_r -= 1.0f;
            v.mod_ph += mod_inc; if (v.mod_ph >= 1.0f) v.mod_ph -= 1.0f;
        }
    }

    for (uint32_t i = 0; i < num_frames; ++i) {
        out_l[i] = aethel_tanh(out_l[i]);
        out_r[i] = aethel_tanh(out_r[i]);
    }
}

} // extern "C"

// ============================================================================
// Aethel Sovereign WASM3 Synth #2: Karplus-Strong Stereo String (karplus_pluck.wasm)
// 4-voice physical modeling waveguide string with pick-position comb exciter,
// fractional delay tuning, loop damping, acoustic body warmth, and stereo spread.
// ============================================================================
#include "aethel_wasm_abi.h"

static float g_sr = 48000.0f;
static float g_params[6] = {0.68f, 0.74f, 0.28f, 0.32f, 0.38f, 0.50f};
static const char* kParamNames[6] = {
    "Brightness", "Decay", "Pick Pos", "Damping", "Body", "Stereo"
};

static constexpr int kVoices = 4;
static constexpr uint32_t kDelayMax = 2048;
static constexpr uint32_t kDelayMask = kDelayMax - 1u;

struct StringVoice {
    bool active;
    bool gate;
    bool panic_fade;
    uint32_t age;
    float delay_l[kDelayMax];
    float delay_r[kDelayMax];
    uint32_t wr;
    float delay_len_l;
    float delay_len_r;
    float lp_l;
    float lp_r;
    float body_l;
    float body_r;
    float out_env;
    float energy;
    float vel;
};

static StringVoice g_voices[kVoices];
static uint32_t g_age = 0;
static uint32_t g_rng = 0x51A7E91Du;

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    g_sr = (sample_rate > 1000u) ? (float)sample_rate : 48000.0f;
    g_age = 0;
    for (int i = 0; i < kVoices; ++i) {
        g_voices[i].active = false;
        g_voices[i].gate = false;
        g_voices[i].panic_fade = false;
        g_voices[i].wr = 0;
        g_voices[i].lp_l = 0.0f;
        g_voices[i].lp_r = 0.0f;
        g_voices[i].body_l = 0.0f;
        g_voices[i].body_r = 0.0f;
        g_voices[i].out_env = 0.0f;
        g_voices[i].energy = 0.0f;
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
    const float f = aethel_clamp(freq_hz, 28.0f, 4200.0f);
    const float stereo = g_params[5] * 0.0055f;
    const float d_l = aethel_clamp((g_sr / (f * (1.0f - stereo))) - 0.5f, 8.0f, (float)(kDelayMax - 4u));
    const float d_r = aethel_clamp((g_sr / (f * (1.0f + stereo))) - 0.5f, 8.0f, (float)(kDelayMax - 4u));

    v.active = true;
    v.gate = true;
    v.panic_fade = false;
    v.age = ++g_age;
    v.vel = aethel_clamp(velocity, 0.08f, 1.0f);
    v.delay_len_l = d_l;
    v.delay_len_r = d_r;
    v.wr = 0;
    v.lp_l = 0.0f;
    v.lp_r = 0.0f;
    v.body_l = 0.0f;
    v.body_r = 0.0f;
    v.out_env = 1.0f;
    v.energy = 1.0f;

    // Synthesize filtered noise burst + pick-position comb notch directly into the waveguide!
    const uint32_t fill_n = (uint32_t)d_l + 4u;
    const uint32_t safe_n = (fill_n < kDelayMax) ? fill_n : kDelayMax;
    const float bright = 0.14f + g_params[0] * 0.84f;
    const float pick_pos = 0.08f + g_params[2] * 0.42f;
    const uint32_t pick_off = (uint32_t)(d_l * pick_pos);

    float prev_nl = 0.0f;
    float prev_nr = 0.0f;
    float mean_l = 0.0f;
    float mean_r = 0.0f;
    for (uint32_t i = 0; i < safe_n; ++i) {
        const float raw_l = aethel_rand_bipolar(g_rng);
        const float raw_r = raw_l * (1.0f - g_params[5] * 0.55f) + aethel_rand_bipolar(g_rng) * (g_params[5] * 0.55f);
        prev_nl += bright * (raw_l - prev_nl);
        prev_nr += bright * (raw_r - prev_nr);
        v.delay_l[i] = prev_nl * v.vel * 0.72f;
        v.delay_r[i] = prev_nr * v.vel * 0.72f;
        mean_l += v.delay_l[i];
        mean_r += v.delay_r[i];
    }
    // Remove DC + apply authentic pick-position comb filtering
    const float inv_n = 1.0f / (float)(safe_n > 0 ? safe_n : 1u);
    mean_l *= inv_n;
    mean_r *= inv_n;
    for (uint32_t i = 0; i < safe_n; ++i) {
        v.delay_l[i] -= mean_l;
        v.delay_r[i] -= mean_r;
    }
    if (pick_off > 1u && pick_off < safe_n) {
        for (uint32_t i = safe_n - 1u; i >= pick_off; --i) {
            v.delay_l[i] -= v.delay_l[i - pick_off] * 0.65f;
            v.delay_r[i] -= v.delay_r[i - pick_off] * 0.65f;
        }
    }
    v.wr = safe_n & kDelayMask;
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

static inline float read_frac(const float* buf, uint32_t wr, float delay_len) noexcept {
    const int d_int = (int)delay_len;
    const float frac = delay_len - (float)d_int;
    const uint32_t idx0 = (wr - (uint32_t)d_int) & kDelayMask;
    const uint32_t idx1 = (idx0 - 1u) & kDelayMask;
    return buf[idx0] + (buf[idx1] - buf[idx0]) * frac;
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

    const float decay_base = 0.940f + g_params[1] * 0.0585f;
    const float damp_coeff = aethel_clamp(0.08f + (1.0f - g_params[3]) * 0.85f, 0.08f, 0.95f);
    const float body_amt = g_params[4] * 0.55f;
    const float body_c = 0.035f;
    const float panic_c = aethel_exp_neg(-6.0f / (0.004f * g_sr));

    for (int vi = 0; vi < kVoices; ++vi) {
        auto& v = g_voices[vi];
        if (!v.active) continue;

        const float fb = v.gate ? decay_base : (decay_base * 0.985f);

        for (uint32_t i = 0; i < num_frames; ++i) {
            if (v.panic_fade) {
                v.out_env *= panic_c;
                if (v.out_env < 0.0004f) {
                    v.active = false;
                    break;
                }
            }

            const float rd_l = read_frac(v.delay_l, v.wr, v.delay_len_l);
            const float rd_r = read_frac(v.delay_r, v.wr, v.delay_len_r);

            v.lp_l += damp_coeff * (rd_l - v.lp_l);
            v.lp_r += damp_coeff * (rd_r - v.lp_r);

            v.delay_l[v.wr] = v.lp_l * fb;
            v.delay_r[v.wr] = v.lp_r * fb;
            v.wr = (v.wr + 1u) & kDelayMask;

            // Warm acoustic body low-mid resonance
            v.body_l += body_c * (v.lp_l - v.body_l);
            v.body_r += body_c * (v.lp_r - v.body_r);

            const float sl = (v.lp_l + v.body_l * body_amt) * v.out_env * 0.72f;
            const float sr = (v.lp_r + v.body_r * body_amt) * v.out_env * 0.72f;
            out_l[i] += sl;
            out_r[i] += sr;

            const float mag = aethel_abs(sl) + aethel_abs(sr);
            v.energy = v.energy * 0.9992f + mag * 0.0008f;
        }

        if (!v.gate && v.energy < 0.00008f) {
            v.active = false;
        }
    }

    for (uint32_t i = 0; i < num_frames; ++i) {
        out_l[i] = aethel_tanh(out_l[i]);
        out_r[i] = aethel_tanh(out_r[i]);
    }
}

} // extern "C"

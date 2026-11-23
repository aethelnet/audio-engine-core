#include "audio_core/dsp/baxandall.hpp"
#include "audio_core/dsp/buttercomp2.hpp"
#include "audio_core/dsp/clip_only2.hpp"
#include "audio_core/dsp/liquid_ode.hpp"
#include "audio_core/dsp/liquid_vactrol.hpp"
#include "audio_core/dsp/oscillator.hpp"
#include "audio_core/dsp/purest_drive.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

static constexpr size_t kMaxFrames = 4096;
static float g_left_buffer[kMaxFrames];
static float g_right_buffer[kMaxFrames];

// Real-Time C++20 DSP Instances
static audio_core::dsp::Oscillator g_osc;
static audio_core::dsp::LiquidMultimodeFilter g_filter_l;
static audio_core::dsp::LiquidMultimodeFilter g_filter_r;
static audio_core::dsp::LiquidVactrol g_vactrol;
static audio_core::dsp::PurestDrive g_drive;
static audio_core::dsp::Baxandall g_baxandall;
static audio_core::dsp::ButterComp2 g_comp;
static audio_core::dsp::ClipOnly2 g_limiter;

static uint32_t g_sample_rate = 48000;
static bool g_drive_enabled = true;
static bool g_eq_enabled = true;
static bool g_comp_enabled = true;
static bool g_limiter_enabled = true;

// Target parameters
static float g_target_freq = 110.0f;
static float g_target_drive = 0.4f;
static float g_target_ode_cutoff = 1800.0f;
static float g_target_ode_drive = 0.35f;
static float g_vactrol_memory = 0.45f;

// Smoothed parameters (5 ms exponential smoothing)
static float g_smooth_freq = 110.0f;
static float g_smooth_drive = 0.4f;
static float g_smooth_ode_cutoff = 1800.0f;
static float g_smooth_ode_drive = 0.35f;
static float g_smooth_coeff = 0.004f;

// Synthesizer & Filter modes
static bool g_synth_active = false;
static int g_synth_waveform = 0; // 0: Saw, 1: Square, 2: Sine, 3: Triangle
static int g_ode_mode = 1;       // 0: Bypass, 1: LP, 2: HP, 3: BP, 4: Buchla LPG

namespace {

inline audio_core::dsp::Waveform map_waveform(int wf) noexcept {
    switch (wf) {
        case 0: return audio_core::dsp::Waveform::Saw;
        case 1: return audio_core::dsp::Waveform::Square;
        case 2: return audio_core::dsp::Waveform::Sine;
        case 3: return audio_core::dsp::Waveform::Triangle;
        default: return audio_core::dsp::Waveform::Saw;
    }
}

inline void apply_ode_settings(float cutoff_hz, float drive_norm) noexcept {
    using Mode = audio_core::dsp::LiquidMultimodeFilter::Mode;
    const float sr_f = static_cast<float>(g_sample_rate);
    const float clamped_fc = std::clamp(cutoff_hz, 20.0f, sr_f * 0.44f);
    const float filter_drive = 1.0f + std::clamp(drive_norm, 0.0f, 1.0f) * 3.0f;

    if (g_ode_mode == 1) {
        g_filter_l.set_mode(Mode::Lowpass);
        g_filter_r.set_mode(Mode::Lowpass);
        g_filter_l.set_cutoff(clamped_fc);
        g_filter_r.set_cutoff(clamped_fc);
    } else if (g_ode_mode == 2) {
        g_filter_l.set_mode(Mode::Highpass);
        g_filter_r.set_mode(Mode::Highpass);
        g_filter_l.set_cutoff(clamped_fc);
        g_filter_r.set_cutoff(clamped_fc);
    } else if (g_ode_mode == 3) {
        g_filter_l.set_mode(Mode::Bandpass);
        g_filter_r.set_mode(Mode::Bandpass);
        const float f_low = std::clamp(clamped_fc * 0.5f, 20.0f, sr_f * 0.40f);
        const float f_high = std::clamp(clamped_fc * 2.0f, f_low + 40.0f, sr_f * 0.45f);
        g_filter_l.set_bandpass_corners(f_low, f_high);
        g_filter_r.set_bandpass_corners(f_low, f_high);
    }

    g_filter_l.set_drive(filter_drive);
    g_filter_r.set_drive(filter_drive);
}

} // namespace

extern "C" {

void wasm_init(uint32_t sample_rate) {
    g_sample_rate = sample_rate > 0 ? sample_rate : 48000;
    const float sr_f = static_cast<float>(g_sample_rate);

    // 5 ms exponential smoothing time constant
    g_smooth_coeff = 1.0f - std::exp(-1.0f / (0.005f * sr_f));

    g_osc.init(g_sample_rate);
    g_osc.set_waveform(map_waveform(g_synth_waveform));
    g_osc.set_frequency(g_target_freq);

    g_filter_l.set_sample_rate(sr_f);
    g_filter_r.set_sample_rate(sr_f);
    g_filter_l.reset();
    g_filter_r.reset();

    g_vactrol.set_sample_rate(g_sample_rate);
    g_vactrol.reset();
    g_vactrol.set_mode(audio_core::dsp::VactrolMode::BuchlaLPG);
    g_vactrol.set_memory_depth(g_vactrol_memory);
    g_vactrol.set_peak_reduction(0.75f);
    g_vactrol.set_lpg_resonance(0.25f);
    g_vactrol.set_makeup_gain_db(3.0f);

    g_drive.init(g_sample_rate);
    g_baxandall.init(g_sample_rate);
    g_comp.init(g_sample_rate);
    g_limiter.init(g_sample_rate);

    // Snap smoothed state on init
    g_target_drive = 0.4f;
    g_smooth_freq = g_target_freq;
    g_smooth_drive = g_target_drive;
    g_smooth_ode_cutoff = g_target_ode_cutoff;
    g_smooth_ode_drive = g_target_ode_drive;

    apply_ode_settings(g_smooth_ode_cutoff, g_smooth_ode_drive);

    g_drive.set_parameter(0, g_smooth_drive); // 40% saturation
    g_baxandall.set_parameter(0, 3.0f);       // +3dB Bass warmth
    g_baxandall.set_parameter(1, 1.5f);       // +1.5dB Treble sheen
    g_comp.set_parameter(0, 0.35f);           // Smooth compression
    g_comp.set_parameter(1, 1.05f);           // Output makeup
}

float* wasm_get_left_buffer() { return g_left_buffer; }
float* wasm_get_right_buffer() { return g_right_buffer; }

void wasm_set_drive(float amount) {
    g_target_drive = std::clamp(amount, 0.0f, 1.0f);
}

void wasm_set_bass(float db) {
    g_baxandall.set_parameter(0, std::clamp(db, -15.0f, 15.0f));
}

void wasm_set_treble(float db) {
    g_baxandall.set_parameter(1, std::clamp(db, -15.0f, 15.0f));
}

void wasm_set_comp(float amount) {
    g_comp.set_parameter(0, std::clamp(amount, 0.0f, 1.0f));
}

void wasm_set_limiter(int enable) {
    g_limiter_enabled = (enable != 0);
}

void wasm_set_synth(int active, float freq, int waveform) {
    g_synth_active = (active != 0);
    g_target_freq = std::clamp(freq, 20.0f, 20000.0f);
    if (waveform != g_synth_waveform) {
        g_synth_waveform = waveform;
        g_osc.set_waveform(map_waveform(g_synth_waveform));
    }
}

void wasm_set_ode_filter(int mode, float cutoff_hz, float drive) {
    g_ode_mode = std::clamp(mode, 0, 4);
    g_target_ode_cutoff = std::clamp(cutoff_hz, 20.0f, static_cast<float>(g_sample_rate) * 0.44f);
    g_target_ode_drive = std::clamp(drive, 0.0f, 1.0f);
    if (g_ode_mode == 4) {
        g_vactrol.set_mode(audio_core::dsp::VactrolMode::BuchlaLPG);
    }
}

void wasm_set_vactrol_memory(float memory_depth) {
    g_vactrol_memory = std::clamp(memory_depth, 0.0f, 1.0f);
    g_vactrol.set_memory_depth(g_vactrol_memory);
}

void wasm_process(uint32_t frames) {
    if (frames > kMaxFrames) frames = kMaxFrames;
    if (frames == 0) return;

    // Step 5 ms smoothers across the block with per-sample synth/filter updates
    const float c = g_smooth_coeff;

    // 1. PolyBLEP Oscillator Voice
    if (g_synth_active) {
        for (uint32_t i = 0; i < frames; ++i) {
            g_smooth_freq += c * (g_target_freq - g_smooth_freq);
            g_osc.set_frequency(g_smooth_freq);
            const float s = g_osc.process_sample() * 0.35f;
            g_left_buffer[i] = s;
            g_right_buffer[i] = s;
        }
    } else {
        g_smooth_freq += (1.0f - std::pow(1.0f - c, static_cast<float>(frames))) *
                         (g_target_freq - g_smooth_freq);
    }

    // 2. Liquid ODE Filter (modes 1..3) or Buchla 292 LPG Vactrol (mode 4)
    const float block_alpha = 1.0f - std::pow(1.0f - c, static_cast<float>(frames));
    if (g_ode_mode >= 1 && g_ode_mode <= 3) {
        for (uint32_t i = 0; i < frames; ++i) {
            g_smooth_ode_cutoff += c * (g_target_ode_cutoff - g_smooth_ode_cutoff);
            g_smooth_ode_drive += c * (g_target_ode_drive - g_smooth_ode_drive);
            apply_ode_settings(g_smooth_ode_cutoff, g_smooth_ode_drive);
            g_left_buffer[i] = g_filter_l.process_sample(g_left_buffer[i]);
            g_right_buffer[i] = g_filter_r.process_sample(g_right_buffer[i]);
        }
    } else {
        g_smooth_ode_cutoff += block_alpha * (g_target_ode_cutoff - g_smooth_ode_cutoff);
        g_smooth_ode_drive += block_alpha * (g_target_ode_drive - g_smooth_ode_drive);
        if (g_ode_mode == 4) {
            const float cutoff_norm = std::clamp((g_smooth_ode_cutoff - 80.0f) / 11920.0f, 0.0f, 1.0f);
            g_vactrol.set_peak_reduction(std::clamp(0.45f + 0.55f * cutoff_norm, 0.1f, 1.0f));
            g_vactrol.set_lpg_resonance(std::clamp(g_smooth_ode_drive * 0.70f, 0.0f, 0.9f));
            g_vactrol.process_stereo(g_left_buffer, g_right_buffer, frames);
        }
    }

    // Smooth PurestDrive amount across the block
    g_smooth_drive += block_alpha * (g_target_drive - g_smooth_drive);
    g_drive.set_parameter(0, g_smooth_drive);

    // 3. Airwindows Console Chain: PurestDrive -> Baxandall EQ -> ButterComp2 -> ClipOnly2
    if (g_drive_enabled) {
        if (g_smooth_drive > 0.001f) {
            const float in_gain = 1.0f + 3.0f * g_smooth_drive;
            const float out_gain = 1.0f / (1.0f + 1.2f * g_smooth_drive);
            for (uint32_t i = 0; i < frames; ++i) {
                g_left_buffer[i] *= in_gain;
                g_right_buffer[i] *= in_gain;
            }
            g_drive.process_stereo(g_left_buffer, g_right_buffer, frames);
            for (uint32_t i = 0; i < frames; ++i) {
                g_left_buffer[i] *= out_gain;
                g_right_buffer[i] *= out_gain;
            }
        } else {
            g_drive.process_stereo(g_left_buffer, g_right_buffer, frames);
        }
    }
    if (g_eq_enabled) {
        g_baxandall.process_stereo(g_left_buffer, g_right_buffer, frames);
    }
    if (g_comp_enabled) {
        g_comp.process_stereo(g_left_buffer, g_right_buffer, frames);
    }
    if (g_limiter_enabled) {
        g_limiter.process_stereo(g_left_buffer, g_right_buffer, frames);
    }

    // 4. NaN / Inf and Denormal Output Guard
    for (uint32_t i = 0; i < frames; ++i) {
        float l = g_left_buffer[i];
        float r = g_right_buffer[i];
        if (!std::isfinite(l) || std::abs(l) < 1e-20f) l = 0.0f;
        if (!std::isfinite(r) || std::abs(r) < 1e-20f) r = 0.0f;
        g_left_buffer[i] = l;
        g_right_buffer[i] = r;
    }
}

} // extern "C"

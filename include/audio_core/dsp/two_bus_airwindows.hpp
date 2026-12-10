#pragma once

#include "audio_core/types.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace audio_core::dsp {

// ============================================================================
// Authentic Airwindows & Textbook Mastering 2-Bus DSP Collection (Double Precision)
// All Airwindows algorithms faithfully ported from Chris Johnson's MIT-licensed
// LinuxVST reference sources (`airwindows-source/plugins/LinuxVST/src/`), with
// live-bus 32-bit float dither removed (TPDF dither is applied ONLY once at
// 16-bit WAV export via TpdfDither16 below).
//
// Strict Neutral-Default Guarantee:
// - 0-knob hygiene guards (`Infrasonic`, `UltrasonicLite`, `ClipOnly2`) remove
//   only inaudible sub-20Hz rumble, >21kHz ultrasonic aliasing, and > -0.4dBFS
//   illegal digital overs.
// - Every continuous processor (`Sidepass`, `Baxandall3`, `Pressure5`, `TubeV1`,
//   `Sinew`) is 100% transparent at its neutral default and engages smoothly
//   without zipper noise or loudness jumps as you bring it up.
// ============================================================================

struct DoubleBiquadDF1 {
    double b0{1.0}, b1{0.0}, b2{0.0};
    double a1{0.0}, a2{0.0};
    double x1_l{0.0}, x2_l{0.0}, y1_l{0.0}, y2_l{0.0};
    double x1_r{0.0}, x2_r{0.0}, y1_r{0.0}, y2_r{0.0};

    void reset() noexcept {
        x1_l = x2_l = y1_l = y2_l = 0.0;
        x1_r = x2_r = y1_r = y2_r = 0.0;
    }

    void set_highpass(double fc_norm, double Q) noexcept {
        const double fc = std::clamp(fc_norm, 1e-6, 0.49);
        const double K = std::tan(std::numbers::pi * fc);
        const double norm = 1.0 / (1.0 + K / Q + K * K);
        b0 = norm;
        b1 = -2.0 * b0;
        b2 = b0;
        a1 = 2.0 * (K * K - 1.0) * norm;
        a2 = (1.0 - K / Q + K * K) * norm;
    }

    void set_lowpass(double fc_norm, double Q) noexcept {
        const double fc = std::clamp(fc_norm, 1e-6, 0.49);
        const double K = std::tan(std::numbers::pi * fc);
        const double norm = 1.0 / (1.0 + K / Q + K * K);
        b0 = K * K * norm;
        b1 = 2.0 * b0;
        b2 = b0;
        a1 = 2.0 * (K * K - 1.0) * norm;
        a2 = (1.0 - K / Q + K * K) * norm;
    }

    inline void process_sample(double& l, double& r) noexcept {
        const double yl = b0 * l + b1 * x1_l + b2 * x2_l - a1 * y1_l - a2 * y2_l;
        x2_l = x1_l; x1_l = l; y2_l = y1_l; y1_l = yl;
        l = yl;

        const double yr = b0 * r + b1 * x1_r + b2 * x2_r - a1 * y1_r - a2 * y2_r;
        x2_r = x1_r; x1_r = r; y2_r = y1_r; y1_r = yr;
        r = yr;
    }
};

// ----------------------------------------------------------------------------
// 1. Infrasonic (0-knob): Airwindows 20 Hz 10th-Order Butterworth Sub-Hygiene HPF
// Exact 5 cascaded DF1 biquads (Q = 0.50623256 .. 3.19622661). Removes DC offset
// and inaudible sub-20 Hz rumble so bus compressors & clippers never waste headroom.
// ----------------------------------------------------------------------------
class Infrasonic {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        constexpr double kQs[5] = {
            0.50623256, 0.56116312, 0.70710678, 1.10134463, 3.19622661
        };
        const double fc_norm = 20.0 / m_sr;
        for (int i = 0; i < 5; ++i) {
            m_stages[i].set_highpass(fc_norm, kQs[i]);
            m_stages[i].reset();
        }
    }

    void reset() noexcept {
        for (auto& s : m_stages) s.reset();
    }

    void process_stereo(Sample* left, Sample* right, uint32_t frames) noexcept {
        if (!left || !right || frames == 0) return;
        for (uint32_t i = 0; i < frames; ++i) {
            double l = static_cast<double>(left[i]);
            double r = static_cast<double>(right[i]);
            for (int s = 0; s < 5; ++s) {
                m_stages[s].process_sample(l, r);
            }
            left[i]  = static_cast<Sample>(l);
            right[i] = static_cast<Sample>(r);
        }
    }

private:
    double m_sr{48000.0};
    std::array<DoubleBiquadDF1, 5> m_stages{};
};

// ----------------------------------------------------------------------------
// 2. UltrasonicLite (0-knob): Airwindows 21/24 kHz Butterworth Anti-Aliasing Guard
// Exact 2nd-order Butterworth LPF (Q = 0.70710678) at 21 kHz (<88k) or 24 kHz (>=88k).
// Keeps non-linear mastering stages clean of Nyquist foldback without touching <20 kHz.
// ----------------------------------------------------------------------------
class UltrasonicLite {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        const double fc = (m_sr < 88000.0) ? 21000.0 : 24000.0;
        m_stage.set_lowpass(fc / m_sr, 0.70710678);
        m_stage.reset();
    }

    void reset() noexcept { m_stage.reset(); }

    void process_stereo(Sample* left, Sample* right, uint32_t frames) noexcept {
        if (!left || !right || frames == 0) return;
        for (uint32_t i = 0; i < frames; ++i) {
            double l = static_cast<double>(left[i]);
            double r = static_cast<double>(right[i]);
            m_stage.process_sample(l, r);
            left[i]  = static_cast<Sample>(l);
            right[i] = static_cast<Sample>(r);
        }
    }

private:
    double m_sr{48000.0};
    DoubleBiquadDF1 m_stage{};
};

// ----------------------------------------------------------------------------
// 3. Sidepass: Authentic Airwindows M/S Elliptical Bass-Mono Filter
// High-passes ONLY the stereo Side channel (`L - R`), centering sub-bass while
// preserving 100% of upper stereo air. Pure bypass at amount == 0.0.
// Mapped to mastering-usable range (0% = Off, 50% ~= 140 Hz, 100% ~= 1.3 kHz).
// ----------------------------------------------------------------------------
class Sidepass {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        reset();
    }

    void reset() noexcept {
        m_iir_a = 0.0;
        m_iir_b = 0.0;
        m_flip = false;
    }

    // Approximate -3 dB side highpass corner frequency in Hz for UI readout
    [[nodiscard]] static float approx_corner_hz(float amount, double sr = 48000.0) noexcept {
        if (amount <= 0.001f) return 0.0f;
        const double overallscale = sr / 44100.0;
        const double a = static_cast<double>(std::clamp(amount, 0.0f, 1.0f)) * 0.72;
        const double alpha = std::clamp((a * a * a) / overallscale, 1e-6, 0.48);
        // Interleaved 2-branch 1-pole runs at effective half-rate per branch
        return static_cast<float>((alpha * sr) / (4.0 * std::numbers::pi));
    }

    void process_stereo(Sample* left, Sample* right, uint32_t frames, float amount) noexcept {
        if (!left || !right || frames == 0) return;
        const float amt = std::clamp(amount, 0.0f, 1.0f);
        if (amt <= 0.001f) {
            m_iir_a *= 0.99;
            m_iir_b *= 0.99;
            return;
        }

        const double overallscale = m_sr / 44100.0;
        const double a = static_cast<double>(amt) * 0.72;
        const double iir_amount = std::clamp((a * a * a) / overallscale, 1e-6, 0.48);
        const double keep = 1.0 - iir_amount;
        // Smooth onset crossfade over the first 5% of knob travel so 0% -> 1% never clicks
        const double wet = std::min(1.0, static_cast<double>(amt) * 20.0);

        for (uint32_t i = 0; i < frames; ++i) {
            const double in_l = static_cast<double>(left[i]);
            const double in_r = static_cast<double>(right[i]);
            const double mid  = in_l + in_r;
            double side       = in_l - in_r;
            const double dry_side = side;

            if (m_flip) {
                m_iir_a = (m_iir_a * keep) + (side * iir_amount);
                side -= m_iir_a;
            } else {
                m_iir_b = (m_iir_b * keep) + (side * iir_amount);
                side -= m_iir_b;
            }
            m_flip = !m_flip;

            if (wet < 0.9999) {
                side = dry_side + (side - dry_side) * wet;
            }

            left[i]  = static_cast<Sample>((mid + side) * 0.5);
            right[i] = static_cast<Sample>((mid - side) * 0.5);
        }
    }

private:
    double m_sr{48000.0};
    double m_iir_a{0.0};
    double m_iir_b{0.0};
    bool m_flip{false};
};

// ----------------------------------------------------------------------------
// 4. Baxandall3: Authentic Airwindows 2nd-Order Bessel Mastering EQ
// Exact parallel interleaved split (`bassLP + (x - trebleLP)`) using 2nd-order
// Bessel Q = 1/sqrt(3) = 0.57735026919 (maximally flat group delay = zero ringing)
// with gliding hinge frequencies inside Console5 `sin / asin` carrier wave.
// At Bass = 0 dB & Treble = 0 dB: `bassLP + (x - bassLP) = x` -> exact 0.000 dB unity!
// ----------------------------------------------------------------------------
class Baxandall3 {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        reset();
    }

    void reset() noexcept {
        m_h_sLA1 = m_h_sLA2 = m_h_sRA1 = m_h_sRA2 = 0.0;
        m_h_sLB1 = m_h_sLB2 = m_h_sRB1 = m_h_sRB2 = 0.0;
        m_l_sLA1 = m_l_sLA2 = m_l_sRA1 = m_l_sRA2 = 0.0;
        m_l_sLB1 = m_l_sLB2 = m_l_sRB1 = m_l_sRB2 = 0.0;
        m_flip = false;
    }

    void process_stereo(Sample* left, Sample* right, uint32_t frames,
                        float bass_db, float treble_db) noexcept {
        if (!left || !right || frames == 0) return;

        // Exact transparent bypass when both shelves are at 0.0 dB!
        const float max_abs_db = std::max(std::abs(bass_db), std::abs(treble_db));
        if (max_abs_db < 0.01f) {
            return;
        }
        const double onset_wet = std::min(1.0, static_cast<double>(max_abs_db) / 0.15);
        const double onset_dry = 1.0 - onset_wet;

        constexpr double kBesselQ = 0.57735026919; // 1 / sqrt(3): maximally flat group delay
        constexpr double kHalfPi  = std::numbers::pi * 0.5;

        const double bass_gain   = std::pow(10.0, static_cast<double>(std::clamp(bass_db,   -6.0f, 6.0f)) / 20.0);
        const double treble_gain = std::pow(10.0, static_cast<double>(std::clamp(treble_db, -6.0f, 6.0f)) / 20.0);

        // Gliding Airwindows Baxandall3 hinge frequencies:
        // Treble boost glides UP into air; Bass boost glides DOWN into sub/warmth!
        double treble_freq = ((2000.0 * treble_gain) + 200.0) / m_sr;
        treble_freq = std::clamp(treble_freq, 1e-4, 0.45);
        const double Kh = std::tan(std::numbers::pi * treble_freq);
        const double nh = 1.0 / (1.0 + Kh / kBesselQ + Kh * Kh);
        const double h_a0 = Kh * Kh * nh;
        const double h_a1 = 2.0 * h_a0;
        const double h_a2 = h_a0;
        const double h_b1 = 2.0 * (Kh * Kh - 1.0) * nh;
        const double h_b2 = (1.0 - Kh / kBesselQ + Kh * Kh) * nh;

        const double c_norm = std::clamp(0.5 * std::sqrt(bass_gain), 0.0, 0.99);
        const double bass_freq_scale = std::pow((1.0 - c_norm) * 2.0, 2.0);
        double bass_freq = ((2000.0 * bass_freq_scale) + 200.0) / m_sr;
        bass_freq = std::clamp(bass_freq, 1e-4, 0.45);
        const double Kl = std::tan(std::numbers::pi * bass_freq);
        const double nl = 1.0 / (1.0 + Kl / kBesselQ + Kl * Kl);
        const double l_a0 = Kl * Kl * nl;
        const double l_a1 = 2.0 * l_a0;
        const double l_a2 = l_a0;
        const double l_b1 = 2.0 * (Kl * Kl - 1.0) * nl;
        const double l_b2 = (1.0 - Kl / kBesselQ + Kl * Kl) * nl;

        for (uint32_t i = 0; i < frames; ++i) {
            const double dry_l = static_cast<double>(left[i]);
            const double dry_r = static_cast<double>(right[i]);
            double in_l = std::sin(std::clamp(dry_l, -kHalfPi, kHalfPi));
            double in_r = std::sin(std::clamp(dry_r, -kHalfPi, kHalfPi));

            double tr_l, tr_r, bs_l, bs_r;
            if (m_flip) {
                tr_l = (in_l * h_a0) + m_h_sLA1;
                m_h_sLA1 = (in_l * h_a1) - (tr_l * h_b1) + m_h_sLA2;
                m_h_sLA2 = (in_l * h_a2) - (tr_l * h_b2);
                tr_l = in_l - tr_l;

                tr_r = (in_r * h_a0) + m_h_sRA1;
                m_h_sRA1 = (in_r * h_a1) - (tr_r * h_b1) + m_h_sRA2;
                m_h_sRA2 = (in_r * h_a2) - (tr_r * h_b2);
                tr_r = in_r - tr_r;

                bs_l = (in_l * l_a0) + m_l_sLA1;
                m_l_sLA1 = (in_l * l_a1) - (bs_l * l_b1) + m_l_sLA2;
                m_l_sLA2 = (in_l * l_a2) - (bs_l * l_b2);

                bs_r = (in_r * l_a0) + m_l_sRA1;
                m_l_sRA1 = (in_r * l_a1) - (bs_r * l_b1) + m_l_sRA2;
                m_l_sRA2 = (in_r * l_a2) - (bs_r * l_b2);
            } else {
                tr_l = (in_l * h_a0) + m_h_sLB1;
                m_h_sLB1 = (in_l * h_a1) - (tr_l * h_b1) + m_h_sLB2;
                m_h_sLB2 = (in_l * h_a2) - (tr_l * h_b2);
                tr_l = in_l - tr_l;

                tr_r = (in_r * h_a0) + m_h_sRB1;
                m_h_sRB1 = (in_r * h_a1) - (tr_r * h_b1) + m_h_sRB2;
                m_h_sRB2 = (in_r * h_a2) - (tr_r * h_b2);
                tr_r = in_r - tr_r;

                bs_l = (in_l * l_a0) + m_l_sLB1;
                m_l_sLB1 = (in_l * l_a1) - (bs_l * l_b1) + m_l_sLB2;
                m_l_sLB2 = (in_l * l_a2) - (bs_l * l_b2);

                bs_r = (in_r * l_a0) + m_l_sRB1;
                m_l_sRB1 = (in_r * l_a1) - (bs_r * l_b1) + m_l_sRB2;
                m_l_sRB2 = (in_r * l_a2) - (bs_r * l_b2);
            }
            m_flip = !m_flip;

            const double sum_l = (bs_l * bass_gain) + (tr_l * treble_gain);
            const double sum_r = (bs_r * bass_gain) + (tr_r * treble_gain);

            double out_l = std::asin(std::clamp(sum_l, -0.99999, 0.99999));
            double out_r = std::asin(std::clamp(sum_r, -0.99999, 0.99999));
            if (onset_wet < 0.9999) {
                out_l = dry_l * onset_dry + out_l * onset_wet;
                out_r = dry_r * onset_dry + out_r * onset_wet;
            }
            left[i]  = static_cast<Sample>(out_l);
            right[i] = static_cast<Sample>(out_r);
        }
    }

private:
    double m_sr{48000.0};
    double m_h_sLA1{0.0}, m_h_sLA2{0.0}, m_h_sRA1{0.0}, m_h_sRA2{0.0};
    double m_h_sLB1{0.0}, m_h_sLB2{0.0}, m_h_sRB1{0.0}, m_h_sRB2{0.0};
    double m_l_sLA1{0.0}, m_l_sLA2{0.0}, m_l_sRA1{0.0}, m_l_sRA2{0.0};
    double m_l_sLB1{0.0}, m_l_sLB2{0.0}, m_l_sRB1{0.0}, m_l_sRB2{0.0};
    bool m_flip{false};
};

// ----------------------------------------------------------------------------
// 5. Pressure5: Authentic Airwindows Stereo-Linked Vari-Mu Bus Compressor
// Ported from Airwindows Pressure5Proc.cpp (MIT license, Chris Johnson).
// Uses true stereo-linked peak detection (`max(|L|, |R|)`), interleaved A/B
// variable-mu speed/coefficient integrators, slew-responsive Paw/Claw curve,
// and 24 kHz Butterworth ultrasonic guards. True bypass when pressure == 0.0.
// (Final clipping is delegated to the 2-Bus output ClipOnly2/ClipSoftly stage.)
// ----------------------------------------------------------------------------
class Pressure5 {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        const double fc_norm = 24000.0 / m_sr;
        m_use_guard = (fc_norm < 0.495);
        if (m_use_guard) {
            m_fix_a.set_lowpass(fc_norm, 0.70710678);
            m_fix_b.set_lowpass(fc_norm, 0.70710678);
        }
        reset();
    }

    void reset() noexcept {
        m_mu_speed_a = 10000.0;
        m_mu_speed_b = 10000.0;
        m_mu_coeff_a = 1.0;
        m_mu_coeff_b = 1.0;
        m_last_l = 0.0;
        m_last_r = 0.0;
        m_slew_max = 0.0;
        m_flip = false;
        m_fix_a.reset();
        m_fix_b.reset();
        m_gr_db = 0.0f;
    }

    [[nodiscard]] float gain_reduction_db() const noexcept { return m_gr_db; }

    // pressure: [0..1] (0 = bypass)
    // speed_paws: [0..1] (0.5 = balanced neutral, <0.5 = slower/plush, >0.5 = faster/punchy)
    // wet: [0..1] (parallel NY-style mix)
    void process_stereo(Sample* left, Sample* right, uint32_t frames,
                        float pressure, float speed_paws, float wet) noexcept {
        process_stereo_sidechain(left, right, nullptr, nullptr, frames, pressure, speed_paws, wet);
    }

    void process_stereo_sidechain(Sample* left, Sample* right,
                                  const Sample* sc_left, const Sample* sc_right,
                                  uint32_t frames, float pressure, float speed_paws, float wet) noexcept {
        if (!left || !right || frames == 0) return;

        const double A = static_cast<double>(std::clamp(pressure, 0.0f, 1.0f));
        if (A <= 0.001) {
            m_gr_db = 0.0f;
            return;
        }

        const double overallscale = m_sr / 44100.0;
        const double threshold = 1.0 - (A * 0.90); // gentle-to-firm Vari-Mu ceiling
        const double mu_makeup = 1.0 / threshold;
        // Couple Speed (0.10 .. 0.65) and Paw/Claw character gently around neutral 0.5
        const double sp = static_cast<double>(std::clamp(speed_paws, 0.0f, 1.0f));
        const double B = 0.12 + sp * 0.55;
        const double release = (std::pow(1.28 - B, 5.0) * 32768.0) / overallscale;
        const double fastest = std::sqrt(std::max(1.0, release * overallscale)) / overallscale;
        const double mewiness_ref = 0.72;
        const double paws_claws = -(sp - 0.5) * 1.6180339887498948;
        // Smooth onset wet ramp over first 5% of Pressure so 0% -> 1% never jumps
        const double onset = std::min(1.0, A * 20.0);
        const double eff_wet = static_cast<double>(std::clamp(wet, 0.0f, 1.0f)) * onset;
        const double eff_dry = 1.0 - eff_wet;

        double min_coeff = 1.0;

        for (uint32_t i = 0; i < frames; ++i) {
            const double dry_l = static_cast<double>(left[i]);
            const double dry_r = static_cast<double>(right[i]);

            double in_l = dry_l * mu_makeup;
            double in_r = dry_r * mu_makeup;

            if (m_use_guard) {
                m_fix_a.process_sample(in_l, in_r);
            }

            // True stereo-linked peak sensing (uses optional HPF-filtered sidechain if provided!)
            const double det_l = (sc_left  != nullptr) ? (static_cast<double>(sc_left[i])  * mu_makeup) : in_l;
            const double det_r = (sc_right != nullptr) ? (static_cast<double>(sc_right[i]) * mu_makeup) : in_r;
            const double input_sense = std::max(std::abs(det_l), std::abs(det_r));

            double mewiness = std::sin(std::clamp(mewiness_ref + (m_slew_max * paws_claws), -1.5, 1.5));
            const bool positive_mu = (mewiness >= 0.0);
            if (!positive_mu) mewiness = -mewiness;

            if (m_flip) {
                if (input_sense > threshold) {
                    const double mu_vary = threshold / input_sense;
                    const double mu_attack = std::max(1.0, std::sqrt(std::abs(m_mu_speed_a)));
                    m_mu_coeff_a = (m_mu_coeff_a * (mu_attack - 1.0) + std::max(mu_vary, threshold)) / mu_attack;
                } else {
                    const double sp2 = std::max(1.0, m_mu_speed_a * m_mu_speed_a);
                    m_mu_coeff_a = (m_mu_coeff_a * (sp2 - 1.0) + 1.0) / sp2;
                }
                const double new_sp = m_mu_speed_a * (m_mu_speed_a - 1.0) + std::abs(input_sense * release) + fastest;
                m_mu_speed_a = std::clamp(new_sp / std::max(1.0, m_mu_speed_a), 2.0, 200000.0);
                m_mu_coeff_a = std::clamp(m_mu_coeff_a, 0.05, 1.0);
            } else {
                if (input_sense > threshold) {
                    const double mu_vary = threshold / input_sense;
                    const double mu_attack = std::max(1.0, std::sqrt(std::abs(m_mu_speed_b)));
                    m_mu_coeff_b = (m_mu_coeff_b * (mu_attack - 1.0) + std::max(mu_vary, threshold)) / mu_attack;
                } else {
                    const double sp2 = std::max(1.0, m_mu_speed_b * m_mu_speed_b);
                    m_mu_coeff_b = (m_mu_coeff_b * (sp2 - 1.0) + 1.0) / sp2;
                }
                const double new_sp = m_mu_speed_b * (m_mu_speed_b - 1.0) + std::abs(input_sense * release) + fastest;
                m_mu_speed_b = std::clamp(new_sp / std::max(1.0, m_mu_speed_b), 2.0, 200000.0);
                m_mu_coeff_b = std::clamp(m_mu_coeff_b, 0.05, 1.0);
            }

            const double base_c = m_flip ? m_mu_coeff_a : m_mu_coeff_b;
            double coeff = positive_mu ? (base_c * base_c) : std::sqrt(base_c);
            coeff = (coeff * mewiness) + (base_c * (1.0 - mewiness));

            if (coeff < min_coeff) min_coeff = coeff;

            in_l *= coeff;
            in_r *= coeff;
            m_flip = !m_flip;

            if (m_use_guard) {
                m_fix_b.process_sample(in_l, in_r);
            }

            if (eff_wet < 0.9999) {
                in_l = (in_l * eff_wet) + (dry_l * eff_dry);
                in_r = (in_r * eff_wet) + (dry_r * eff_dry);
            }

            m_slew_max = std::max(std::abs(in_l - m_last_l), std::abs(in_r - m_last_r));
            m_last_l = in_l;
            m_last_r = in_r;

            left[i]  = static_cast<Sample>(in_l);
            right[i] = static_cast<Sample>(in_r);
        }

        const float inst_gr = (min_coeff < 0.999)
            ? static_cast<float>(20.0 * std::log10(std::max(min_coeff, 1e-3)))
            : 0.0f;
        m_gr_db = (m_gr_db * 0.75f) + (inst_gr * 0.25f);
    }

private:
    double m_sr{48000.0};
    bool m_use_guard{false};
    DoubleBiquadDF1 m_fix_a{};
    DoubleBiquadDF1 m_fix_b{};
    double m_mu_speed_a{10000.0};
    double m_mu_speed_b{10000.0};
    double m_mu_coeff_a{1.0};
    double m_mu_coeff_b{1.0};
    double m_last_l{0.0};
    double m_last_r{0.0};
    double m_slew_max{0.0};
    bool m_flip{false};
    float m_gr_db{0.0f};
};

// ----------------------------------------------------------------------------
// 6. TubeV1: Authentic Symmetrical Airwindows `Tube` (v1) Push-Pull 2-Bus Warmer
// Ported from Airwindows TubeProc.cpp (MIT license, Chris Johnson), enhanced with:
// - Exact zero-alter bypass at `drive == 0.0`
// - Smooth fractional interpolation between powerfactor integer curves (zero zipper!)
// - Smooth dry/wet onset ramp over `0% .. 25%` so low settings kiss the mix gently!
// ----------------------------------------------------------------------------
class TubeV1 {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        reset();
    }

    void reset() noexcept {
        m_prev_a = m_prev_b = m_prev_c = m_prev_d = 0.0;
    }

    void process_stereo(Sample* left, Sample* right, uint32_t frames, float drive) noexcept {
        if (!left || !right || frames == 0) return;
        const double A = static_cast<double>(std::clamp(drive, 0.0f, 1.0f));
        if (A <= 0.001) return;

        const double overallscale = m_sr / 44100.0;
        const bool high_sr = (overallscale > 1.9);

        // Exact Airwindows Tube v1 +1.76 dB max RMS fill
        const double gain = 1.0 + (A * 0.2246161992650486);
        const double pf_exact = 5.0 * (1.0 - A) + 1.0; // 6.0 (gentle) -> 1.0 (fat)
        const int p_lo = std::clamp(static_cast<int>(std::floor(pf_exact)), 1, 6);
        const int p_hi = std::clamp(p_lo + 1, 1, 6);
        const double p_frac = std::clamp(pf_exact - static_cast<double>(p_lo), 0.0, 1.0);

        // Smooth onset blend so 0% = pure bypass and 1..25% enters silkily without level jump
        const double wet = std::sin(std::min(1.0, A * 4.0) * (std::numbers::pi * 0.5));
        const double dry = 1.0 - wet;

        auto eval_curve = [](double x, int pf) noexcept -> double {
            double factor = x;
            for (int k = 0; k < pf; ++k) factor *= x;
            if ((pf & 1) && x != 0.0) {
                factor = (factor / x) * std::abs(x); // preserve strict symmetry (push-pull odd harmonics)
            }
            const double gain_scale = 1.0 / static_cast<double>(pf + 1);
            const double out_scale  = 1.0 + (1.0 / static_cast<double>(pf));
            return (x - factor * gain_scale) * out_scale;
        };

        for (uint32_t i = 0; i < frames; ++i) {
            const double dry_l = static_cast<double>(left[i]);
            const double dry_r = static_cast<double>(right[i]);
            double in_l = dry_l;
            double in_r = dry_r;

            if (high_sr) {
                const double sl = in_l; in_l = (in_l + m_prev_a) * 0.5; m_prev_a = sl;
                const double sr = in_r; in_r = (in_r + m_prev_b) * 0.5; m_prev_b = sr;
            }

            in_l = std::clamp(in_l * gain, -1.0, 1.0);
            in_r = std::clamp(in_r * gain, -1.0, 1.0);

            double out_l = eval_curve(in_l, p_lo);
            double out_r = eval_curve(in_r, p_lo);
            if (p_hi != p_lo && p_frac > 1e-6) {
                out_l = out_l * (1.0 - p_frac) + eval_curve(in_l, p_hi) * p_frac;
                out_r = out_r * (1.0 - p_frac) + eval_curve(in_r, p_hi) * p_frac;
            }

            if (high_sr) {
                const double sl = out_l; out_l = (out_l + m_prev_c) * 0.5; m_prev_c = sl;
                const double sr = out_r; out_r = (out_r + m_prev_d) * 0.5; m_prev_d = sr;
            }

            left[i]  = static_cast<Sample>(dry_l * dry + out_l * wet);
            right[i] = static_cast<Sample>(dry_r * dry + out_r * wet);
        }
    }

private:
    double m_sr{48000.0};
    double m_prev_a{0.0}, m_prev_b{0.0}, m_prev_c{0.0}, m_prev_d{0.0};
};

// ----------------------------------------------------------------------------
// 7. Sinew: Authentic Airwindows Tape-Head Peak-Dependent Slew Limiter
// Ported from Airwindows SinewProc.cpp (MIT license, Chris Johnson).
// Limits slew rate proportional to `cos(y_{n-1}^2)` — preserves crisp low-level
// transients while gently rounding harsh high-level magnetic tape peaks!
// Pure bypass at `amount == 0.0` (while tracking `last_sinew` for click-free engagement).
// ----------------------------------------------------------------------------
class Sinew {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        reset();
    }

    void reset() noexcept {
        m_last_l = 0.0;
        m_last_r = 0.0;
    }

    void process_stereo(Sample* left, Sample* right, uint32_t frames, float amount) noexcept {
        if (!left || !right || frames == 0) return;
        const double amt = static_cast<double>(std::clamp(amount, 0.0f, 1.0f));
        if (amt <= 0.001) {
            m_last_l = std::clamp(static_cast<double>(left[frames - 1]), -1.0, 1.0);
            m_last_r = std::clamp(static_cast<double>(right[frames - 1]), -1.0, 1.0);
            return;
        }

        const double overallscale = m_sr / 44100.0;
        // Scale 0..1 into Airwindows Sinew's most musical mastering range (0..0.82)
        const double A = amt * 0.82;
        const double thresh = std::pow(1.0 - A, 4.0) / overallscale;
        const double wet = std::min(1.0, amt * 10.0);
        const double dry = 1.0 - wet;

        for (uint32_t i = 0; i < frames; ++i) {
            const double in_l = static_cast<double>(left[i]);
            const double in_r = static_cast<double>(right[i]);

            double tmp_l = in_l;
            const double clamp_l = in_l - m_last_l;
            const double slew_l  = thresh * std::cos(m_last_l * m_last_l);
            if (clamp_l > slew_l) tmp_l = m_last_l + slew_l;
            else if (-clamp_l > slew_l) tmp_l = m_last_l - slew_l;
            m_last_l = std::clamp(tmp_l, -1.0, 1.0);

            double tmp_r = in_r;
            const double clamp_r = in_r - m_last_r;
            const double slew_r  = thresh * std::cos(m_last_r * m_last_r);
            if (clamp_r > slew_r) tmp_r = m_last_r + slew_r;
            else if (-clamp_r > slew_r) tmp_r = m_last_r - slew_r;
            m_last_r = std::clamp(tmp_r, -1.0, 1.0);

            left[i]  = static_cast<Sample>(in_l * dry + tmp_l * wet);
            right[i] = static_cast<Sample>(in_r * dry + tmp_r * wet);
        }
    }

private:
    double m_sr{48000.0};
    double m_last_l{0.0};
    double m_last_r{0.0};
};

// ----------------------------------------------------------------------------
// 8. ClipSoftly: Authentic Airwindows Soft-Knee 1-Sample Lookahead Clipper
// Ported from Airwindows ClipSoftlyProc.cpp (MIT license, Chris Johnson).
// Combines `sin(clamp(x, ±pi/2)) * 0.9549925859` soft saturation with dynamic
// slew rounding (`softSpeed = 1 / |x|`) at the same -0.4 dBFS ceiling as ClipOnly2.
// ----------------------------------------------------------------------------
class ClipSoftly {
public:
    void init(uint32_t sample_rate) noexcept {
        m_sr = sample_rate > 0 ? static_cast<double>(sample_rate) : 48000.0;
        int spacing = static_cast<int>(std::floor(m_sr / 44100.0));
        m_spacing = std::clamp(spacing, 1, 16);
        reset();
    }

    void reset() noexcept {
        m_last_l = 0.0;
        m_last_r = 0.0;
        m_inter_l.fill(0.0);
        m_inter_r.fill(0.0);
    }

    // Keep delay line primed while bypassed so blending 0% -> 1% never clicks!
    void prime_state(double l, double r) noexcept {
        m_last_l = std::clamp(l, -1.0, 1.0);
        m_last_r = std::clamp(r, -1.0, 1.0);
        m_inter_l.fill(m_last_l);
        m_inter_r.fill(m_last_r);
    }

    void process_stereo(Sample* left, Sample* right, uint32_t frames) noexcept {
        if (!left || !right || frames == 0) return;
        constexpr double kHalfPi  = 1.5707963267948966;
        constexpr double kRefClip = 0.9549925859;
        const int spacing = m_spacing;

        for (uint32_t i = 0; i < frames; ++i) {
            double in_l = static_cast<double>(left[i]);
            double in_r = static_cast<double>(right[i]);

            double soft_l = std::abs(in_l);
            soft_l = (soft_l < 1.0) ? 1.0 : (1.0 / soft_l);
            in_l = std::sin(std::clamp(in_l, -kHalfPi, kHalfPi)) * kRefClip;
            in_l = (in_l * soft_l) + (m_last_l * (1.0 - soft_l));

            double soft_r = std::abs(in_r);
            soft_r = (soft_r < 1.0) ? 1.0 : (1.0 / soft_r);
            in_r = std::sin(std::clamp(in_r, -kHalfPi, kHalfPi)) * kRefClip;
            in_r = (in_r * soft_r) + (m_last_r * (1.0 - soft_r));

            m_inter_l[static_cast<size_t>(spacing)] = in_l;
            const double out_l = std::clamp(m_last_l, -1.0, 1.0);
            for (int x = spacing; x > 0; --x) {
                m_inter_l[static_cast<size_t>(x - 1)] = m_inter_l[static_cast<size_t>(x)];
            }
            m_last_l = m_inter_l[0];

            m_inter_r[static_cast<size_t>(spacing)] = in_r;
            const double out_r = std::clamp(m_last_r, -1.0, 1.0);
            for (int x = spacing; x > 0; --x) {
                m_inter_r[static_cast<size_t>(x - 1)] = m_inter_r[static_cast<size_t>(x)];
            }
            m_last_r = m_inter_r[0];

            left[i]  = static_cast<Sample>(out_l);
            right[i] = static_cast<Sample>(out_r);
        }
    }

private:
    double m_sr{48000.0};
    int m_spacing{1};
    double m_last_l{0.0};
    double m_last_r{0.0};
    std::array<double, 17> m_inter_l{};
    std::array<double, 17> m_inter_r{};
};

// ----------------------------------------------------------------------------
// 9. TpdfDither16: Textbook 16-bit Triangular-PDF Dither (WAV Export ONLY!)
// Adds 1 LSB triangular noise (`U1 - U2` in `[-1, +1]` LSB) right before
// int16 quantization to completely linearize quantization distortion.
// NEVER run inside the 32-bit float live audio bus!
// ----------------------------------------------------------------------------
class TpdfDither16 {
public:
    explicit TpdfDither16(uint32_t seed_l = 0x12345678u, uint32_t seed_r = 0x9E3779B9u) noexcept
        : m_rng_l(seed_l), m_rng_r(seed_r) {}

    [[nodiscard]] int16_t quantize_l(float sample) noexcept { return quantize_impl(sample, m_rng_l); }
    [[nodiscard]] int16_t quantize_r(float sample) noexcept { return quantize_impl(sample, m_rng_r); }

private:
    static inline double next_uniform(uint32_t& s) noexcept {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<double>(s) * (1.0 / 4294967296.0); // [0, 1)
    }

    static inline int16_t quantize_impl(float sample, uint32_t& rng) noexcept {
        const double clamped = std::clamp(static_cast<double>(sample), -1.0, 1.0);
        // Triangular PDF in (-1.0, +1.0) LSB (2 LSB peak-to-peak)
        const double tpdf = next_uniform(rng) - next_uniform(rng);
        const double scaled = clamped * 32767.0 + tpdf;
        const long rounded = std::lround(std::clamp(scaled, -32768.0, 32767.0));
        return static_cast<int16_t>(rounded);
    }

    uint32_t m_rng_l;
    uint32_t m_rng_r;
};

} // namespace audio_core::dsp

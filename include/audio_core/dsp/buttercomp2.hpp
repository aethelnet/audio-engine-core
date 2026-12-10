#pragma once

#include "audio_core/insert_slot.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace audio_core::dsp {

// ============================================================================
// ButterComp2: Authentic Airwindows Quad-Interleaved Bipolar-RMS Compressor
// Ported faithfully from Airwindows ButterComp2Proc.cpp (MIT license, Chris Johnson)
// in full double precision without live-bus float dither.
//
// Core mechanics:
// - Splits signal into positive/negative half-waves (`x + 1` / `-x + 1`),
//   integrates squared energy (`target = EMA((x+1)^2)`), and drives two
//   alternating interleaved gain computers (`A/B flip` zipper) with
//   inverse-square law (`calc = (1 / target)^2`) and output-dependent recovery
//   (`divisor = compfactor / (1 + |lastOutput|)`).
// - Unity-calibrated (`outputgain = inputgain`) so quiet signals remain at exact
//   unity gain (no artificial loudness jump when engaging compression), plus
//   optional stereo-link mode for rock-solid 2-Bus center image stability.
// ============================================================================
class ButterComp2 : public IProcessor {
public:
    ButterComp2() = default;

    void init(uint32_t sample_rate) noexcept override {
        m_sample_rate = sample_rate > 0 ? sample_rate : 48000;
        reset();
    }

    void reset() noexcept override {
        m_control_a_pos_l = 1.0; m_control_a_neg_l = 1.0;
        m_control_b_pos_l = 1.0; m_control_b_neg_l = 1.0;
        m_target_pos_l    = 1.0; m_target_neg_l    = 1.0;
        m_last_output_l   = 0.0;

        m_control_a_pos_r = 1.0; m_control_a_neg_r = 1.0;
        m_control_b_pos_r = 1.0; m_control_b_neg_r = 1.0;
        m_target_pos_r    = 1.0; m_target_neg_r    = 1.0;
        m_last_output_r   = 0.0;

        m_flip = false;
        m_gr_db = 0.0f;
    }

    [[nodiscard]] const char* name() const noexcept override {
        return "Airwindows ButterComp2";
    }

    void set_parameter(uint32_t index, float value) noexcept override {
        switch (index) {
            case 0: m_compress    = std::clamp(value, 0.0f, 1.0f); break; // Compress Amount (0 = pure bypass)
            case 1: m_output_gain = std::clamp(value, 0.0f, 2.0f); break; // Output Makeup (1.0 = unity)
            case 2: m_wet         = std::clamp(value, 0.0f, 1.0f); break; // Dry/Wet
            default: break;
        }
    }

    [[nodiscard]] float get_parameter(uint32_t index) const noexcept override {
        switch (index) {
            case 0: return m_compress;
            case 1: return m_output_gain;
            case 2: return m_wet;
            default: return 0.0f;
        }
    }

    [[nodiscard]] uint32_t parameter_count() const noexcept override { return 3; }
    [[nodiscard]] const char* parameter_name(uint32_t index) const noexcept override {
        switch (index) {
            case 0: return "Compress";
            case 1: return "Output";
            case 2: return "Wet";
            default: return "Param";
        }
    }
    [[nodiscard]] float parameter_min(uint32_t /*index*/) const noexcept override { return 0.0f; }
    [[nodiscard]] float parameter_max(uint32_t index) const noexcept override {
        return (index == 1) ? 2.0f : 1.0f;
    }
    [[nodiscard]] float parameter_default(uint32_t index) const noexcept override {
        switch (index) {
            case 0: return 0.0f;
            case 1: return 1.0f;
            case 2: return 1.0f;
            default: return 0.0f;
        }
    }

    // 2-Bus Mastering extensions: stereo-linked gain computer & musical speed trim (0.5 = authentic ButterComp2)
    void set_stereo_link(bool linked) noexcept { m_stereo_link = linked; }
    [[nodiscard]] bool stereo_link() const noexcept { return m_stereo_link; }

    // Speed trim in [0..1]: 0.0 = 0.25x slower (silky master), 0.5 = 1.0x authentic ButterComp2, 1.0 = 4.0x punchier bus glue
    void set_speed(float speed_norm) noexcept { m_speed_norm = std::clamp(speed_norm, 0.0f, 1.0f); }
    [[nodiscard]] float speed() const noexcept { return m_speed_norm; }

    // Live gain reduction telemetry in dB (<= 0.0 dB, e.g. -2.4 dB)
    [[nodiscard]] float gain_reduction_db() const noexcept { return m_gr_db; }

    [[nodiscard]] bool supports_sidechain() const noexcept override { return true; }

    void process_stereo(Sample* left, Sample* right, uint32_t frames) noexcept override {
        process_stereo_sidechain(left, right, nullptr, nullptr, frames);
    }

    void process_stereo_sidechain(Sample* left, Sample* right,
                                  const Sample* sc_left, const Sample* sc_right,
                                  uint32_t frames) noexcept override {
        if (!left || !right || frames == 0) return;

        if (m_compress <= 0.001f && std::abs(m_output_gain - 1.0f) < 1e-4f) {
            m_gr_db = 0.0f;
            return;
        }

        const double overallscale = static_cast<double>(m_sample_rate) / 44100.0;
        const double A = static_cast<double>(m_compress);
        // Authentic Airwindows ButterComp2 drive curve (+14 dB max into bipolar RMS detector)
        const double inputgain = std::pow(10.0, (A * 14.0) / 20.0);
        // Speed multiplier: 0.5 -> 1.0x exact Airwindows ButterComp2 time constant
        const double speed_mul = std::pow(4.0, (static_cast<double>(m_speed_norm) - 0.5) * 2.0);
        const double compfactor = (0.012 * (A / 135.0)) * speed_mul;
        // Unity-calibrated division keeps quiet signals at exact 0 dB when engaging comp (no fake loudness jump)
        const double inv_inputgain = 1.0 / inputgain;
        const double output = static_cast<double>(m_output_gain);
        const double wet = static_cast<double>(m_wet);
        const double dry = 1.0 - wet;

        double min_mult = 1.0;

        for (uint32_t i = 0; i < frames; ++i) {
            const double dry_l = static_cast<double>(left[i]);
            const double dry_r = static_cast<double>(right[i]);

            const double in_l = dry_l * inputgain;
            const double in_r = dry_r * inputgain;

            const double det_l = (sc_left != nullptr) ? (static_cast<double>(sc_left[i]) * inputgain) : in_l;
            const double det_r = (sc_right != nullptr) ? (static_cast<double>(sc_right[i]) * inputgain) : in_r;

            // --- Left Channel Bipolar Inverse-Square RMS Detector ---
            double div_l = (compfactor / (1.0 + std::abs(m_last_output_l))) / overallscale;
            div_l = std::clamp(div_l, 0.0, 0.5);
            const double rem_l = div_l;
            const double keep_l = 1.0 - div_l;

            double in_pos_l = det_l + 1.0;
            if (in_pos_l < 0.0) in_pos_l = 0.0;
            double out_pos_l = std::clamp((in_l + 1.0) * 0.5, 0.0, 1.0);
            in_pos_l *= in_pos_l;
            m_target_pos_l = (m_target_pos_l * keep_l) + (in_pos_l * rem_l);
            const double safe_tp_l = std::max(m_target_pos_l, 0.25);
            const double calc_pos_l = 1.0 / (safe_tp_l * safe_tp_l);

            double in_neg_l = (-det_l) + 1.0;
            if (in_neg_l < 0.0) in_neg_l = 0.0;
            double out_neg_l = std::clamp(((-in_l) + 1.0) * 0.5, 0.0, 1.0);
            in_neg_l *= in_neg_l;
            m_target_neg_l = (m_target_neg_l * keep_l) + (in_neg_l * rem_l);
            const double safe_tn_l = std::max(m_target_neg_l, 0.25);
            const double calc_neg_l = 1.0 / (safe_tn_l * safe_tn_l);

            if (det_l > 0.0) {
                if (m_flip) m_control_a_pos_l = (m_control_a_pos_l * keep_l) + (calc_pos_l * rem_l);
                else        m_control_b_pos_l = (m_control_b_pos_l * keep_l) + (calc_pos_l * rem_l);
            } else {
                if (m_flip) m_control_a_neg_l = (m_control_a_neg_l * keep_l) + (calc_neg_l * rem_l);
                else        m_control_b_neg_l = (m_control_b_neg_l * keep_l) + (calc_neg_l * rem_l);
            }

            // --- Right Channel Bipolar Inverse-Square RMS Detector ---
            double div_r = (compfactor / (1.0 + std::abs(m_last_output_r))) / overallscale;
            div_r = std::clamp(div_r, 0.0, 0.5);
            const double rem_r = div_r;
            const double keep_r = 1.0 - div_r;

            double in_pos_r = det_r + 1.0;
            if (in_pos_r < 0.0) in_pos_r = 0.0;
            double out_pos_r = std::clamp((in_r + 1.0) * 0.5, 0.0, 1.0);
            in_pos_r *= in_pos_r;
            m_target_pos_r = (m_target_pos_r * keep_r) + (in_pos_r * rem_r);
            const double safe_tp_r = std::max(m_target_pos_r, 0.25);
            const double calc_pos_r = 1.0 / (safe_tp_r * safe_tp_r);

            double in_neg_r = (-det_r) + 1.0;
            if (in_neg_r < 0.0) in_neg_r = 0.0;
            double out_neg_r = std::clamp(((-in_r) + 1.0) * 0.5, 0.0, 1.0);
            in_neg_r *= in_neg_r;
            m_target_neg_r = (m_target_neg_r * keep_r) + (in_neg_r * rem_r);
            const double safe_tn_r = std::max(m_target_neg_r, 0.25);
            const double calc_neg_r = 1.0 / (safe_tn_r * safe_tn_r);

            if (det_r > 0.0) {
                if (m_flip) m_control_a_pos_r = (m_control_a_pos_r * keep_r) + (calc_pos_r * rem_r);
                else        m_control_b_pos_r = (m_control_b_pos_r * keep_r) + (calc_pos_r * rem_r);
            } else {
                if (m_flip) m_control_a_neg_r = (m_control_a_neg_r * keep_r) + (calc_neg_r * rem_r);
                else        m_control_b_neg_r = (m_control_b_neg_r * keep_r) + (calc_neg_r * rem_r);
            }

            // Combine alternating A/B bipolar gain multipliers
            double mult_l = m_flip
                ? ((m_control_a_pos_l * out_pos_l) + (m_control_a_neg_l * out_neg_l))
                : ((m_control_b_pos_l * out_pos_l) + (m_control_b_neg_l * out_neg_l));
            double mult_r = m_flip
                ? ((m_control_a_pos_r * out_pos_r) + (m_control_a_neg_r * out_neg_r))
                : ((m_control_b_pos_r * out_pos_r) + (m_control_b_neg_r * out_neg_r));

            mult_l = std::clamp(mult_l, 0.02, 1.5);
            mult_r = std::clamp(mult_r, 0.02, 1.5);

            // Stereo link: apply the deeper gain reduction equally to L and R to preserve stereo center!
            if (m_stereo_link) {
                const double linked = std::min(mult_l, mult_r);
                mult_l = linked;
                mult_r = linked;
            }

            if (mult_l < min_mult) min_mult = mult_l;
            if (mult_r < min_mult) min_mult = mult_r;

            double comp_l = (in_l * mult_l) * inv_inputgain * output;
            double comp_r = (in_r * mult_r) * inv_inputgain * output;

            if (wet < 0.9999) {
                comp_l = (comp_l * wet) + (dry_l * dry);
                comp_r = (comp_r * wet) + (dry_r * dry);
            }

            m_last_output_l = comp_l;
            m_last_output_r = comp_r;
            m_flip = !m_flip;

            left[i]  = static_cast<Sample>(comp_l);
            right[i] = static_cast<Sample>(comp_r);
        }

        const float inst_gr = (min_mult < 0.999)
            ? static_cast<float>(20.0 * std::log10(std::max(min_mult, 1e-3)))
            : 0.0f;
        m_gr_db = (m_gr_db * 0.75f) + (inst_gr * 0.25f);
    }

private:
    uint32_t m_sample_rate{48000};
    float m_compress{0.0f};
    float m_output_gain{1.0f};
    float m_wet{1.0f};
    float m_speed_norm{0.5f};
    bool  m_stereo_link{false};
    float m_gr_db{0.0f};

    double m_control_a_pos_l{1.0};
    double m_control_a_neg_l{1.0};
    double m_control_b_pos_l{1.0};
    double m_control_b_neg_l{1.0};
    double m_target_pos_l{1.0};
    double m_target_neg_l{1.0};
    double m_last_output_l{0.0};

    double m_control_a_pos_r{1.0};
    double m_control_a_neg_r{1.0};
    double m_control_b_pos_r{1.0};
    double m_control_b_neg_r{1.0};
    double m_target_pos_r{1.0};
    double m_target_neg_r{1.0};
    double m_last_output_r{0.0};

    bool m_flip{false};
};

} // namespace audio_core::dsp

#pragma once

#include "audio_core/insert_slot.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace audio_core::dsp {

// ============================================================================
// ClipOnly2: Authentic Airwindows 1-Sample-at-44.1k Lookahead Slew Clipper
// Ported faithfully from Airwindows ClipOnly2Proc.cpp (MIT license, Chris Johnson)
// in full double precision without live-bus float dither.
//
// Below refclip (-0.4 dBFS = 0.9549925859): 100% pure bit-transparent bypass
// (delayed only by `spacing` samples = 1 sample at 44.1/48 kHz = ~0.02 ms).
// Above refclip: rounds BOTH the entry AND exit transitions of clipped peaks
// using the Dottie constant (x = cos(x) = 0.7390851332) to suppress harsh
// high-frequency brickwall aliasing without sacrificing loudness or punch.
// ============================================================================
class ClipOnly2 : public IProcessor {
public:
    ClipOnly2() = default;

    void init(uint32_t sample_rate) noexcept override {
        m_sample_rate = sample_rate > 0 ? sample_rate : 48000;
        const double overallscale = static_cast<double>(m_sample_rate) / 44100.0;
        int spacing = static_cast<int>(std::floor(overallscale));
        if (spacing < 1) spacing = 1;
        if (spacing > 16) spacing = 16;
        m_spacing = spacing;
        reset();
    }

    void reset() noexcept override {
        m_last_l = 0.0;
        m_last_r = 0.0;
        m_was_pos_l = false;
        m_was_neg_l = false;
        m_was_pos_r = false;
        m_was_neg_r = false;
        m_inter_l.fill(0.0);
        m_inter_r.fill(0.0);
        m_clipped_last_block = false;
    }

    [[nodiscard]] const char* name() const noexcept override {
        return "Airwindows ClipOnly2";
    }

    void set_parameter(uint32_t /*index*/, float /*value*/) noexcept override {}
    [[nodiscard]] float get_parameter(uint32_t /*index*/) const noexcept override { return 1.0f; }
    [[nodiscard]] uint32_t parameter_count() const noexcept override { return 0; }

    [[nodiscard]] bool clipped_last_block() const noexcept { return m_clipped_last_block; }
    [[nodiscard]] uint32_t latency_samples() const noexcept override { return static_cast<uint32_t>(m_spacing); }

    void process_stereo(Sample* left, Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0) return;

        // Exact Airwindows ClipOnly2 constants:
        // hardness = 0.7390851332151606 (Dottie number: x == cos(x))
        // softness = 0.2609148667848394 (1.0 - hardness)
        // refclip  = 0.9549925859       (-0.4 dBFS)
        // refclip * hardness = 0.7058208
        // refclip * softness = 0.2491717
        constexpr double kRefClip   = 0.9549925859;
        constexpr double kHardness  = 0.7390851;
        constexpr double kSoftness  = 0.2609148;
        constexpr double kRefHard   = 0.7058208;
        constexpr double kRefSoft   = 0.2491717;

        const int spacing = m_spacing;
        bool clipped = false;

        for (uint32_t i = 0; i < frames; ++i) {
            double in_l = static_cast<double>(left[i]);
            double in_r = static_cast<double>(right[i]);

            // --- Left Channel ---
            if (in_l > 4.0) in_l = 4.0;
            else if (in_l < -4.0) in_l = -4.0;

            if (m_was_pos_l) {
                if (in_l < m_last_l) m_last_l = kRefHard + (in_l * kSoftness);
                else m_last_l = kRefSoft + (m_last_l * kHardness);
            }
            m_was_pos_l = false;
            if (in_l > kRefClip) {
                m_was_pos_l = true;
                clipped = true;
                in_l = kRefHard + (m_last_l * kSoftness);
            }

            if (m_was_neg_l) {
                if (in_l > m_last_l) m_last_l = -kRefHard + (in_l * kSoftness);
                else m_last_l = -kRefSoft + (m_last_l * kHardness);
            }
            m_was_neg_l = false;
            if (in_l < -kRefClip) {
                m_was_neg_l = true;
                clipped = true;
                in_l = -kRefHard + (m_last_l * kSoftness);
            }

            m_inter_l[static_cast<size_t>(spacing)] = in_l;
            const double out_l = std::clamp(m_last_l, -1.0, 1.0);
            for (int x = spacing; x > 0; --x) {
                m_inter_l[static_cast<size_t>(x - 1)] = m_inter_l[static_cast<size_t>(x)];
            }
            m_last_l = m_inter_l[0];

            // --- Right Channel ---
            if (in_r > 4.0) in_r = 4.0;
            else if (in_r < -4.0) in_r = -4.0;

            if (m_was_pos_r) {
                if (in_r < m_last_r) m_last_r = kRefHard + (in_r * kSoftness);
                else m_last_r = kRefSoft + (m_last_r * kHardness);
            }
            m_was_pos_r = false;
            if (in_r > kRefClip) {
                m_was_pos_r = true;
                clipped = true;
                in_r = kRefHard + (m_last_r * kSoftness);
            }

            if (m_was_neg_r) {
                if (in_r > m_last_r) m_last_r = -kRefHard + (in_r * kSoftness);
                else m_last_r = -kRefSoft + (m_last_r * kHardness);
            }
            m_was_neg_r = false;
            if (in_r < -kRefClip) {
                m_was_neg_r = true;
                clipped = true;
                in_r = -kRefHard + (m_last_r * kSoftness);
            }

            m_inter_r[static_cast<size_t>(spacing)] = in_r;
            const double out_r = std::clamp(m_last_r, -1.0, 1.0);
            for (int x = spacing; x > 0; --x) {
                m_inter_r[static_cast<size_t>(x - 1)] = m_inter_r[static_cast<size_t>(x)];
            }
            m_last_r = m_inter_r[0];

            left[i]  = static_cast<Sample>(out_l);
            right[i] = static_cast<Sample>(out_r);
        }

        m_clipped_last_block = clipped;
    }

private:
    uint32_t m_sample_rate{48000};
    int m_spacing{1};
    double m_last_l{0.0};
    double m_last_r{0.0};
    bool m_was_pos_l{false};
    bool m_was_neg_l{false};
    bool m_was_pos_r{false};
    bool m_was_neg_r{false};
    std::array<double, 17> m_inter_l{};
    std::array<double, 17> m_inter_r{};
    bool m_clipped_last_block{false};
};

} // namespace audio_core::dsp

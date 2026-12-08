#pragma once

#include <vector>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <numbers>

namespace audio_core::analysis {

enum class TransientBand : uint8_t {
    Broadband = 0,
    SubBass = 1,      // < 180 Hz (Kicks, 808 sub thumps)
    MidPunch = 2,     // 180 Hz - 3.5 kHz (Snares, Claps, Rimshots, Toms, Plucks)
    HighCrisp = 3     // > 3.5 kHz (Hi-Hats, Shakers, Cymbals, Acoustic Ticks)
};

struct TransientSpan {
    uint32_t start_frame{0};      // Backtracked onset start (zero-crossing aligned)
    uint32_t peak_frame{0};       // Frame of maximum instantaneous impulsive pressure
    uint32_t decay_end_frame{0};  // Frame where transient burst decays into stationary sustain (zero-crossing aligned)
    float strength{0.0f};         // Peak transient energy [0..1]
    float crest_factor{0.0f};     // Peak / RMS ratio within the transient span
    TransientBand band{TransientBand::Broadband};

    bool operator==(const TransientSpan&) const = default;

    [[nodiscard]] uint32_t length_frames() const noexcept {
        return (decay_end_frame > start_frame) ? (decay_end_frame - start_frame) : 0;
    }
};

struct TransientMarker {
    uint32_t sample_offset{0};    // Kept for backward compatibility with existing code & tests
    float strength{0.0f};         // Peak transient energy [0..1]
    uint32_t peak_offset{0};
    uint32_t decay_end_offset{0};
    float crest_factor{0.0f};
    TransientBand band{TransientBand::Broadband};

    [[nodiscard]] TransientSpan to_span() const noexcept {
        return TransientSpan{
            .start_frame = sample_offset,
            .peak_frame = peak_offset ? peak_offset : sample_offset,
            .decay_end_frame = decay_end_offset ? decay_end_offset : (sample_offset + 480),
            .strength = strength,
            .crest_factor = crest_factor,
            .band = band
        };
    }
};

struct AudioAnalysisResult {
    float peak_l{0.0f};
    float peak_r{0.0f};
    float rms_l{0.0f};
    float rms_r{0.0f};
    float dc_offset_l{0.0f};
    float dc_offset_r{0.0f};
    std::vector<TransientMarker> onsets;
    std::vector<TransientSpan> transient_spans;
};

// ============================================================================
// TransientDetector: Multiband Sample-Accurate Audio Analysis & Onset Detection
// Detects drum hits, synth attacks, DC offsets, and slice points for loop rearranging
// ============================================================================
class TransientDetector {
public:
    explicit TransientDetector(uint32_t sample_rate = 48000)
        : m_sample_rate(sample_rate) {}

    void set_sample_rate(uint32_t sr) noexcept {
        if (sr > 0) m_sample_rate = sr;
    }

    void set_min_interval_ms(float ms) noexcept {
        m_min_interval_ms = std::max(2.0f, ms);
    }

    [[nodiscard]] float min_interval_ms() const noexcept {
        return m_min_interval_ms;
    }

    // Full analysis of planar stereo audio data
    [[nodiscard]] AudioAnalysisResult analyze(const float* left, const float* right, uint32_t frames,
                                             float sensitivity = 0.5f) const {
        AudioAnalysisResult result{};
        if (!left || frames == 0) return result;

        const float* r = right ? right : left;

        float peak_l = 0.0f, peak_r = 0.0f;
        double sum_sq_l = 0.0, sum_sq_r = 0.0;
        double sum_l = 0.0, sum_r = 0.0;

        // 1. Basic energy and DC statistics
        for (uint32_t i = 0; i < frames; ++i) {
            float abs_l = std::abs(left[i]);
            float abs_r = std::abs(r[i]);
            if (abs_l > peak_l) peak_l = abs_l;
            if (abs_r > peak_r) peak_r = abs_r;

            sum_sq_l += left[i] * left[i];
            sum_sq_r += r[i] * r[i];
            sum_l += left[i];
            sum_r += r[i];
        }

        result.peak_l = peak_l;
        result.peak_r = peak_r;
        result.rms_l = static_cast<float>(std::sqrt(sum_sq_l / frames));
        result.rms_r = static_cast<float>(std::sqrt(sum_sq_r / frames));
        result.dc_offset_l = static_cast<float>(sum_l / frames);
        result.dc_offset_r = static_cast<float>(sum_r / frames);

        // 2. 3-Band Complementary Filterbank (SubBass < 180Hz, MidPunch 180-3500Hz, HighCrisp > 3500Hz)
        const float sr = static_cast<float>(m_sample_rate);
        const float fc_sub = 180.0f;
        const float fc_high = 3500.0f;

        const float alpha_lp1 = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * fc_sub / sr);
        const float alpha_lp2 = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * fc_high / sr);

        std::vector<float> mono(frames, 0.0f);
        std::vector<float> band_low(frames, 0.0f);
        std::vector<float> band_mid(frames, 0.0f);
        std::vector<float> band_high(frames, 0.0f);
        std::vector<float> odf(frames, 0.0f);

        float s_lp1 = 0.0f;
        float s_lp2 = 0.0f;

        for (uint32_t i = 0; i < frames; ++i) {
            float m = 0.5f * (left[i] + r[i]);
            mono[i] = m;

            // Complementary filterbank: y_low + y_mid + y_high == m exactly
            s_lp1 += alpha_lp1 * (m - s_lp1);
            s_lp2 += alpha_lp2 * (m - s_lp2);

            float y_low = s_lp1;
            float y_high = m - s_lp2;
            float y_mid = s_lp2 - s_lp1;

            band_low[i] = y_low;
            band_mid[i] = y_mid;
            band_high[i] = y_high;
        }

        // 3. Multiband Spectral Flux & Dual-Envelope Tracking
        float env_fast = 0.0f;
        float env_slow = 0.0f;
        const float alpha_fast = 0.15f;
        const float alpha_slow = 0.005f;

        float prev_low = 0.0f, prev_mid = 0.0f, prev_high = 0.0f;

        for (uint32_t i = 0; i < frames; ++i) {
            float cur_low = std::abs(band_low[i]);
            float cur_mid = std::abs(band_mid[i]);
            float cur_high = std::abs(band_high[i]);

            float flux_low = std::max(0.0f, cur_low - prev_low);
            float flux_mid = std::max(0.0f, cur_mid - prev_mid);
            float flux_high = std::max(0.0f, cur_high - prev_high);

            prev_low = cur_low;
            prev_mid = cur_mid;
            prev_high = cur_high;

            // Multiband Onset Function with high-frequency emphasis for crisp ticks
            float composite_signal = cur_mid + 2.0f * flux_mid
                                   + 1.2f * (cur_low + 2.0f * flux_low)
                                   + 2.5f * (cur_high + 3.0f * flux_high);

            env_fast += alpha_fast * (composite_signal - env_fast);
            env_slow += alpha_slow * (composite_signal - env_slow);

            float diff = env_fast - env_slow;
            odf[i] = (diff > 0.0f) ? diff : 0.0f;
        }

        // 4. Adaptive Peak Picking with Inter-Onset-Interval (IOI) Gate
        const float interval_ms = std::max(3.0f, m_min_interval_ms * (1.2f - 0.4f * sensitivity));
        const uint32_t min_interval_samples = static_cast<uint32_t>((m_sample_rate * interval_ms) / 1000.0f);
        const float threshold = std::max(0.008f, (1.0f - sensitivity) * 0.08f);

        uint32_t last_onset = 0;
        bool is_first = true;

        for (uint32_t i = 1; i < frames - 1; ++i) {
            if (odf[i] > threshold && odf[i] > odf[i - 1] && odf[i] >= odf[i + 1]) {
                if (is_first || (i - last_onset) >= min_interval_samples) {
                    // Backtrack to the start of the rise for sample-accurate onset alignment
                    uint32_t onset_start = i;
                    float noise_floor = threshold * 0.2f;
                    while (onset_start > 0 && odf[onset_start] > noise_floor && (i - onset_start) < 200) {
                        onset_start--;
                    }

                    // Snap to exact 0 if within 64 samples of beginning, otherwise snap to nearest zero-crossing
                    if (onset_start < 64) {
                        onset_start = 0;
                    } else {
                        onset_start = find_nearest_zero_crossing(mono.data(), onset_start, 16, frames);
                    }

                    // 1. Peak Frame: highest instantaneous magnitude in onset window
                    uint32_t peak_frame = onset_start;
                    float peak_amp = 0.0f;
                    uint32_t search_end = std::min(frames, onset_start + 400);
                    for (uint32_t s = onset_start; s < search_end; ++s) {
                        float a = std::abs(mono[s]);
                        if (a > peak_amp) {
                            peak_amp = a;
                            peak_frame = s;
                        }
                    }

                    // Advance onset_start if it was located in silence before the actual attack
                    uint32_t first_active = onset_start;
                    while (first_active < peak_frame && std::abs(mono[first_active]) < 1e-4f) {
                        first_active++;
                    }
                    if (first_active > onset_start && first_active <= peak_frame) {
                        onset_start = first_active;
                    }

                    // 2. Decay End Frame: search from peak_frame until amplitude drops below 25% of peak_amp
                    uint32_t max_decay = std::min(frames, peak_frame + std::min(1920u, (m_sample_rate * 40) / 1000));
                    uint32_t decay_end = std::min(frames, peak_frame + std::min(240u, (m_sample_rate * 5) / 1000));
                    float decay_thresh = std::max(0.02f, 0.25f * peak_amp);
                    for (uint32_t s = peak_frame + 64; s < max_decay; ++s) {
                        if (std::abs(mono[s]) <= decay_thresh) {
                            decay_end = s;
                            break;
                        }
                        decay_end = s;
                    }
                    decay_end = find_nearest_zero_crossing(mono.data(), std::min(decay_end, frames - 1), 32, frames);
                    if (decay_end <= peak_frame) decay_end = std::min(frames, peak_frame + 240);
                    decay_end = std::min(decay_end, frames);

                    // 3. Crest factor and energy over [onset_start, decay_end]
                    double span_sum_sq = 0.0;
                    float span_peak = 0.0f;
                    double e_low = 0.0, e_mid = 0.0, e_high = 0.0;

                    for (uint32_t s = onset_start; s < decay_end; ++s) {
                        float val = mono[s];
                        span_sum_sq += val * val;
                        if (std::abs(val) > span_peak) span_peak = std::abs(val);

                        e_low += std::abs(band_low[s]);
                        e_mid += std::abs(band_mid[s]);
                        e_high += std::abs(band_high[s]);
                    }

                    uint32_t span_len = decay_end - onset_start;
                    float span_rms = (span_len > 0) ? static_cast<float>(std::sqrt(span_sum_sq / span_len)) : 0.0f;
                    float crest = (span_rms > 1e-5f) ? (span_peak / span_rms) : 1.0f;

                    // 4. Spectral Band classification
                    TransientBand band = TransientBand::Broadband;
                    if (e_low > 1.2 * (e_mid + e_high) && e_low > 1e-3) {
                        band = TransientBand::SubBass;
                    } else if (e_high > 1.2 * (e_mid + e_low) && e_high > 1e-3) {
                        band = TransientBand::HighCrisp;
                    } else {
                        band = TransientBand::MidPunch;
                    }

                    TransientSpan span{
                        .start_frame = onset_start,
                        .peak_frame = peak_frame,
                        .decay_end_frame = decay_end,
                        .strength = std::min(1.0f, odf[i] / (threshold + 0.1f)),
                        .crest_factor = crest,
                        .band = band
                    };

                    TransientMarker marker{
                        .sample_offset = onset_start,
                        .strength = span.strength,
                        .peak_offset = peak_frame,
                        .decay_end_offset = decay_end,
                        .crest_factor = crest,
                        .band = band
                    };

                    result.onsets.push_back(marker);
                    result.transient_spans.push_back(span);
                    last_onset = i;
                    is_first = false;
                }
            }
        }

        return result;
    }

    // ========================================================================
    // Drum-Safe Musical Slice Detector (Hop-RMS Log-Spectral Flux + Decay Mask)
    // Immune to mid-drum oscillation splits even on long snares, 808s & breaks!
    // Supports selecting only the top `max_slices` strongest musical transients.
    // ========================================================================
    [[nodiscard]] AudioAnalysisResult detect_musical_slices(const float* left, const float* right,
                                                            uint32_t frames,
                                                            float sensitivity = 0.40f,
                                                            float min_gap_ms = 90.0f,
                                                            uint32_t max_slices = 16u) const {
        AudioAnalysisResult result{};
        if (!left || frames < 128u) return result;

        const float* r = right ? right : left;
        const float sr = static_cast<float>(std::max<uint32_t>(8000u, m_sample_rate));
        const float sens = std::clamp(sensitivity, 0.05f, 0.98f);
        const float gap_ms = std::clamp(min_gap_ms, 25.0f, 500.0f);

        // 1. 3-Band Complementary Filterbank on Mono Sum
        const float alpha_lp1 = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * 180.0f / sr);
        const float alpha_lp2 = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * 3500.0f / sr);
        std::vector<float> mono(frames, 0.0f);
        std::vector<float> b_low(frames, 0.0f);
        std::vector<float> b_mid(frames, 0.0f);
        std::vector<float> b_hi(frames, 0.0f);
        float lp1 = 0.0f, lp2 = 0.0f;
        float global_peak = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            const float m = 0.5f * (left[i] + r[i]);
            mono[i] = m;
            global_peak = std::max(global_peak, std::abs(m));
            lp1 += alpha_lp1 * (m - lp1);
            lp2 += alpha_lp2 * (m - lp2);
            b_low[i] = lp1;
            b_mid[i] = lp2 - lp1;
            b_hi[i]  = m - lp2;
        }
        result.peak_l = global_peak;
        result.peak_r = global_peak;
        if (global_peak < 1e-4f) return result;
        const float inv_peak = 1.0f / global_peak;

        // 2. 5 ms Frame-Hop Multiband Log-Compressed RMS Envelope (immune to waveform cycles!)
        const uint32_t hop = std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(sr * 0.005f)));
        const uint32_t win = hop * 2u; // 10 ms overlapping analysis window
        const size_t n_hops = static_cast<size_t>((frames + hop - 1u) / hop);
        if (n_hops < 4) return result;

        std::vector<float> rms_tot(n_hops, 0.0f);
        std::vector<float> e_low(n_hops, 0.0f);
        std::vector<float> e_mid(n_hops, 0.0f);
        std::vector<float> e_hi(n_hops, 0.0f);
        std::vector<float> flux(n_hops, 0.0f);

        for (size_t h = 0; h < n_hops; ++h) {
            const uint32_t s0 = static_cast<uint32_t>(h * hop);
            const uint32_t s1 = std::min(frames, s0 + win);
            const float inv_n = 1.0f / static_cast<float>(std::max<uint32_t>(1u, s1 - s0));
            double sl = 0.0, sm = 0.0, sh = 0.0, st = 0.0;
            for (uint32_t i = s0; i < s1; ++i) {
                const float mn = mono[i] * inv_peak;
                const float yl = b_low[i] * inv_peak;
                const float ym = b_mid[i] * inv_peak;
                const float yh = b_hi[i]  * inv_peak;
                st += mn * mn;
                sl += yl * yl;
                sm += ym * ym;
                sh += yh * yh;
            }
            rms_tot[h] = std::sqrt(static_cast<float>(st) * inv_n);
            e_low[h] = std::sqrt(static_cast<float>(sl) * inv_n);
            e_mid[h] = std::sqrt(static_cast<float>(sm) * inv_n);
            e_hi[h]  = std::sqrt(static_cast<float>(sh) * inv_n);
        }

        // Half-wave rectified log-energy flux (strictly positive on attacks, ZERO on drum decay tails!)
        constexpr float kLogC = 24.0f;
        float max_flux = 0.0f;
        for (size_t h = 0; h < n_hops; ++h) {
            const float l_cur = std::log1p(kLogC * e_low[h]);
            const float m_cur = std::log1p(kLogC * e_mid[h]);
            const float h_cur = std::log1p(kLogC * e_hi[h]);
            const float l_prv = (h > 0) ? std::log1p(kLogC * e_low[h - 1]) : 0.0f;
            const float m_prv = (h > 0) ? std::log1p(kLogC * e_mid[h - 1]) : 0.0f;
            const float h_prv = (h > 0) ? std::log1p(kLogC * e_hi[h - 1])  : 0.0f;

            // Balanced weighting: punchy kicks & snares lead, crisp hats don't swamp drum bodies
            const float fl = std::max(0.0f, l_cur - l_prv) * 1.15f
                           + std::max(0.0f, m_cur - m_prv) * 1.35f
                           + std::max(0.0f, h_cur - h_prv) * 0.90f;
            flux[h] = fl;
            if (fl > max_flux) max_flux = fl;
        }
        if (max_flux < 1e-4f) return result;

        // 3. Adaptive Local Mean + Global Prominence Threshold + Drum-Tail Refractory Gate
        // Low sens (0.10): strict (only big drum hits); High sens (0.90): catches ghost hits too.
        const float rel_floor = (0.44f - 0.38f * sens) * max_flux;
        const float local_mult = 2.65f - 1.35f * sens; // 2.5x at low sens .. 1.3x at high sens
        const int local_rad = std::max(6, static_cast<int>(std::lround(0.14f * sr / static_cast<float>(hop))));
        const int min_gap_hops = std::max(2, static_cast<int>(std::lround((gap_ms * 0.001f) * sr / static_cast<float>(hop))));
        const int tail_guard_hops = std::max(min_gap_hops, static_cast<int>(std::lround(0.11f * sr / static_cast<float>(hop))));

        struct Candidate {
            size_t hop_idx{0};
            float prominence{0.0f};
        };
        std::vector<Candidate> picked;
        int last_hop = -100000;
        float last_hit_rms = 0.0f;

        for (size_t h = 0; h < n_hops; ++h) {
            const float v = flux[h];
            if (v < rel_floor) continue;
            const bool is_local_max =
                (h == 0 || v >= flux[h - 1]) &&
                (h + 1 >= n_hops || v > flux[h + 1]);
            if (!is_local_max) continue;

            // Local neighborhood average flux
            const size_t a = (h > static_cast<size_t>(local_rad)) ? (h - static_cast<size_t>(local_rad)) : 0u;
            const size_t b = std::min(n_hops - 1u, h + static_cast<size_t>(local_rad));
            double sum_loc = 0.0;
            for (size_t k = a; k <= b; ++k) sum_loc += flux[k];
            const float loc_avg = static_cast<float>(sum_loc / static_cast<double>(b - a + 1u));
            const float adapt_thresh = std::max(rel_floor, loc_avg * local_mult);
            if (v < adapt_thresh) continue;

            // Drum-body / decay-tail protection:
            // Reject tiny bumps while still riding down a loud drum hit's decaying tail!
            const int dt_hops = static_cast<int>(h) - last_hop;
            if (dt_hops < min_gap_hops) continue;
            if (dt_hops < tail_guard_hops && h >= 2) {
                const float prev_rms = std::max(rms_tot[h - 1], rms_tot[h - 2]);
                const float cur_rms = (h + 1 < n_hops) ? std::max(rms_tot[h], rms_tot[h + 1]) : rms_tot[h];
                // Require an actual upward energy step if still inside previous drum's loud decay
                if (cur_rms < last_hit_rms * 0.72f && cur_rms < prev_rms * 1.28f) {
                    continue;
                }
            }

            picked.push_back({h, v - loc_avg});
            last_hop = static_cast<int>(h);
            last_hit_rms = std::max(rms_tot[h], (h + 1 < n_hops) ? rms_tot[h + 1] : 0.0f);
        }

        // 4. Keep only Top-N strongest musical transients when capped by `max_slices`!
        const size_t cap = std::clamp<size_t>(max_slices, 1u, 64u);
        if (picked.size() > cap) {
            std::partial_sort(picked.begin(), picked.begin() + static_cast<ptrdiff_t>(cap), picked.end(),
                              [](const Candidate& x, const Candidate& y) { return x.prominence > y.prominence; });
            picked.resize(cap);
            std::sort(picked.begin(), picked.end(),
                      [](const Candidate& x, const Candidate& y) { return x.hop_idx < y.hop_idx; });
        }

        // 5. Sample-Accurate Attack Backtracking & Zero-Crossing Snap
        for (const auto& cand : picked) {
            const uint32_t center = static_cast<uint32_t>(std::min<size_t>(frames - 1u, cand.hop_idx * hop));
            const uint32_t win_end = std::min(frames, center + win);
            uint32_t peak_f = center;
            float peak_a = 0.0f;
            for (uint32_t i = center; i < win_end; ++i) {
                const float a = std::abs(mono[i]);
                if (a > peak_a) { peak_a = a; peak_f = i; }
            }

            // Backtrack up to 12 ms from hit peak to find crisp attack onset (~8% of hit peak)
            const uint32_t bt_limit = static_cast<uint32_t>(std::lround(sr * 0.012f));
            const uint32_t bt_min = (peak_f > bt_limit) ? (peak_f - bt_limit) : 0u;
            const float onset_lvl = std::max(1e-3f, peak_a * 0.08f);
            uint32_t onset = peak_f;
            uint32_t quiet_run = 0;
            for (uint32_t i = peak_f; i > bt_min; --i) {
                if (std::abs(mono[i]) <= onset_lvl) {
                    ++quiet_run;
                    if (quiet_run >= 8u) { onset = i + 4u; break; }
                } else {
                    quiet_run = 0;
                    onset = i;
                }
            }
            if (onset < 96u) {
                onset = 0u;
            } else {
                onset = find_nearest_zero_crossing(mono.data(), onset, 24u, frames);
            }

            // Classify dominant band around this hit
            const size_t h = cand.hop_idx;
            const float el = e_low[h] + ((h + 1 < n_hops) ? e_low[h + 1] : 0.0f);
            const float em = e_mid[h] + ((h + 1 < n_hops) ? e_mid[h + 1] : 0.0f);
            const float eh = e_hi[h]  + ((h + 1 < n_hops) ? e_hi[h + 1]  : 0.0f);
            TransientBand band = TransientBand::MidPunch;
            if (el > 1.15f * (em + eh)) band = TransientBand::SubBass;
            else if (eh > 1.05f * (em + el)) band = TransientBand::HighCrisp;

            if (!result.onsets.empty() && onset <= result.onsets.back().sample_offset + 64u) {
                continue;
            }
            TransientMarker mk{};
            mk.sample_offset = onset;
            mk.peak_offset = peak_f;
            mk.decay_end_offset = std::min(frames, peak_f + hop * 4u);
            mk.strength = std::clamp(flux[h] / max_flux, 0.0f, 1.0f);
            mk.band = band;
            result.onsets.push_back(mk);
            result.transient_spans.push_back(mk.to_span());
        }

        return result;
    }

    // ========================================================================
    // Musical Base-BPM Estimator (Log-Flux Autocorrelation + Tempo Prior)
    // Detects accurate base BPM in [65..175] on drum breaks, loops & stems!
    // ========================================================================
    [[nodiscard]] float estimate_bpm(const float* left, const float* right, uint32_t frames) const {
        if (!left || frames < m_sample_rate / 2u) return 120.0f;
        const float* r = right ? right : left;
        const float sr = static_cast<float>(std::max<uint32_t>(8000u, m_sample_rate));
        const double dur_sec = static_cast<double>(frames) / static_cast<double>(sr);

        // 1. 10 ms hop onset novelty curve (~100 Hz frame rate -> crisp lag resolution)
        const uint32_t hop = std::max<uint32_t>(128u, static_cast<uint32_t>(std::lround(sr * 0.010f)));
        const double hop_rate = static_cast<double>(sr) / static_cast<double>(hop);
        const size_t n_hops = static_cast<size_t>(frames / hop);
        if (n_hops < 40) return 120.0f;

        const float alpha_lp1 = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * 200.0f / sr);
        const float alpha_lp2 = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * 3200.0f / sr);
        std::vector<float> nov(n_hops, 0.0f);
        float lp1 = 0.0f, lp2 = 0.0f;
        float prev_l = 0.0f, prev_m = 0.0f, prev_h = 0.0f;

        for (size_t h = 0; h < n_hops; ++h) {
            const uint32_t s0 = static_cast<uint32_t>(h * hop);
            const uint32_t s1 = std::min(frames, s0 + hop);
            double sl = 0.0, sm = 0.0, sh = 0.0;
            for (uint32_t i = s0; i < s1; ++i) {
                const float m = 0.5f * (left[i] + r[i]);
                lp1 += alpha_lp1 * (m - lp1);
                lp2 += alpha_lp2 * (m - lp2);
                const float yl = lp1;
                const float ym = lp2 - lp1;
                const float yh = m - lp2;
                sl += yl * yl; sm += ym * ym; sh += yh * yh;
            }
            const float inv = 1.0f / static_cast<float>(std::max<uint32_t>(1u, s1 - s0));
            const float el = std::log1p(30.0f * std::sqrt(static_cast<float>(sl) * inv));
            const float em = std::log1p(30.0f * std::sqrt(static_cast<float>(sm) * inv));
            const float eh = std::log1p(30.0f * std::sqrt(static_cast<float>(sh) * inv));
            nov[h] = std::max(0.0f, el - prev_l) * 1.2f
                   + std::max(0.0f, em - prev_m) * 1.4f
                   + std::max(0.0f, eh - prev_h) * 0.8f;
            prev_l = el; prev_m = em; prev_h = eh;
        }

        // Remove mean so silence doesn't bias autocorrelation
        double mean = 0.0;
        for (float v : nov) mean += v;
        mean /= static_cast<double>(n_hops);
        for (float& v : nov) v = std::max(0.0f, v - static_cast<float>(mean * 0.5));

        // 2. Comb-Autocorrelation over musical BPM lags [68 .. 176 BPM]
        const int min_lag = std::max(10, static_cast<int>(std::floor(60.0 * hop_rate / 176.0)));
        const int max_lag = std::min(static_cast<int>(n_hops / 2), static_cast<int>(std::ceil(60.0 * hop_rate / 68.0)));
        if (max_lag <= min_lag + 2) {
            // Very short clip: infer from clean bar lengths (0.5, 1, 2 bars)
            for (double bars : {1.0, 2.0, 0.5, 4.0}) {
                const double cand = (bars * 240.0) / std::max(0.1, dur_sec);
                if (cand >= 75.0 && cand <= 168.0) return static_cast<float>(std::round(cand * 10.0) * 0.1);
            }
            return 120.0f;
        }

        std::vector<double> score(static_cast<size_t>(max_lag + 2), 0.0);
        int best_lag = min_lag;
        double best_score = -1.0;

        for (int lag = min_lag; lag <= max_lag; ++lag) {
            // Sum autocorrelation at 1x, 2x, 3x, 4x beat multiples (comb filter kills half/double-time errors!)
            double comb = 0.0;
            static constexpr double kHarmW[4] = {1.0, 0.65, 0.35, 0.45};
            for (int k = 1; k <= 4; ++k) {
                const int kl = lag * k;
                if (kl >= static_cast<int>(n_hops) - 4) break;
                double acc = 0.0;
                const size_t lim = n_hops - static_cast<size_t>(kl);
                for (size_t i = 0; i < lim; ++i) {
                    acc += static_cast<double>(nov[i]) * static_cast<double>(nov[i + static_cast<size_t>(kl)]);
                }
                comb += kHarmW[k - 1] * (acc / static_cast<double>(lim));
            }
            // Gentle perceptual tempo prior around 120 BPM (wide sigma in octaves)
            const double bpm_cand = 60.0 * hop_rate / static_cast<double>(lag);
            const double oct_dist = std::log2(bpm_cand / 118.0);
            const double prior = std::exp(-0.5 * (oct_dist * oct_dist) / (0.55 * 0.55));
            const double sc = comb * prior;
            score[static_cast<size_t>(lag)] = sc;
            if (sc > best_score) {
                best_score = sc;
                best_lag = lag;
            }
        }

        // Parabolic interpolation around best_lag for sub-frame BPM accuracy
        double refined_lag = static_cast<double>(best_lag);
        if (best_lag > min_lag && best_lag < max_lag) {
            const double y0 = score[static_cast<size_t>(best_lag - 1)];
            const double y1 = score[static_cast<size_t>(best_lag)];
            const double y2 = score[static_cast<size_t>(best_lag + 1)];
            const double denom = (y0 - 2.0 * y1 + y2);
            if (std::abs(denom) > 1e-12) {
                refined_lag += std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
            }
        }
        double est_bpm = 60.0 * hop_rate / std::max(1.0, refined_lag);

        // If the clip itself is a clean trimmed loop (1, 2, 4, 8, 16 bars) within 2.5% of est_bpm,
        // snap to the exact loop BPM for sample-exact bar sync!
        for (double bars : {0.5, 1.0, 2.0, 4.0, 8.0, 16.0}) {
            const double loop_bpm = (bars * 240.0) / std::max(0.1, dur_sec);
            if (loop_bpm >= 65.0 && loop_bpm <= 178.0 && std::abs(loop_bpm - est_bpm) / est_bpm < 0.025) {
                est_bpm = loop_bpm;
                break;
            }
        }

        // Snap near-integers (e.g. 124.04 -> 124.0) while preserving real decimal tempos (e.g. 123.5)
        const double nearest_int = std::round(est_bpm);
        if (std::abs(est_bpm - nearest_int) < 0.22) {
            est_bpm = nearest_int;
        } else {
            est_bpm = std::round(est_bpm * 10.0) * 0.1;
        }
        return static_cast<float>(std::clamp(est_bpm, 50.0, 220.0));
    }

    // Helper: Find nearest zero crossing to avoid clicks during slicing
    [[nodiscard]] static uint32_t find_nearest_zero_crossing(const float* channel, uint32_t center_sample,
                                                             uint32_t max_search_radius, uint32_t total_frames) noexcept {
        if (!channel || total_frames == 0) return 0;

        const uint32_t clamped_center = std::min(center_sample, total_frames - 1);
        uint32_t best_sample = clamped_center;
        float min_abs = std::abs(channel[clamped_center]);

        uint32_t start = (clamped_center > max_search_radius) ? (clamped_center - max_search_radius) : 0;
        uint32_t end = std::min(total_frames - 1, clamped_center + max_search_radius);

        for (uint32_t i = start; i < end; ++i) {
            // Check for true zero-crossing (sign change)
            if ((channel[i] <= 0.0f && channel[i + 1] >= 0.0f) || (channel[i] >= 0.0f && channel[i + 1] <= 0.0f)) {
                return (std::abs(channel[i]) < std::abs(channel[i + 1])) ? i : (i + 1);
            }
            float val = std::abs(channel[i]);
            if (val < min_abs) {
                min_abs = val;
                best_sample = i;
            }
        }
        return best_sample;
    }

private:
    uint32_t m_sample_rate{48000};
    float m_min_interval_ms{10.0f};
};

} // namespace audio_core::analysis

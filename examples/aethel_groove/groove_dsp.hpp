#pragma once

#include "audio_core/clock/timeline_clock.hpp"
#include "audio_core/dsp/buttercomp2.hpp"
#include "audio_core/dsp/clip_only2.hpp"
#include "audio_core/dsp/liquid_ode.hpp"
#include "audio_core/dsp/liquid_vactrol.hpp"
#include "audio_core/dsp/oscillator.hpp"
#include "audio_core/dsp/purest_drive.hpp"
#include "audio_core/insert_slot.hpp"
#include "audio_core/platform/platform_detect.hpp"
#include "audio_core/sampling/audio_clip.hpp"
#include "audio_core/sampling/wav_reader.hpp"
#include "audio_core/sequencer/step_sequencer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace aethel_groove {

// ============================================================================
// Universal Modulator Sources & Destinations (Full Cross-Wiring & Zero Limits)
// ============================================================================
enum class ModSrc : int {
    AmpEnv    = 0, // Channel Amp ADSR
    EnvA      = 1, // Interactive Multi-Point Custom Envelope A (MSEG)
    EnvB      = 2, // Interactive Multi-Point Custom Envelope B (MSEG)
    ClockLfo  = 3, // Clock-Synced Morphing LFO
    Turing    = 4, // Clock-Synced Turing Machine S&H + Buchla Slew
    Vactrol   = 5  // Physical Buchla 292 CdS Photo-Conductance C(t)
};

enum class ModDst : int {
    // FX & Channel Targets (0..4)
    OdeCutoff   = 0,
    OdeDrive    = 1,
    DarkMemory  = 2,
    PurestDrive = 3,
    OutputGain  = 4,
    // Cross-Modulation / Eurorack Meta Targets (5..11)
    EnvALength  = 5, // Modulate ENV A Length/Decay (e.g. Clock LFO or ENV B -> ENV A!)
    EnvACurve   = 6, // Modulate ENV A Curve tension
    EnvBLength  = 7, // Modulate ENV B Length/Decay
    EnvBCurve   = 8, // Modulate ENV B Curve tension
    LfoRate     = 9, // FM on Clock LFO
    LfoMorph    = 10,// Tilt/PWM on Clock LFO
    ChaosSlew   = 11 // Slew modulation on Turing Chaos
};

inline constexpr int kNumModSources = 6;
inline constexpr int kNumModDests = 12;
inline constexpr int kMaxModRoutes = 16;
inline constexpr int kMaxMsegPoints = 12;

inline const char* mod_src_name(int s) noexcept {
    switch (s) {
        case 0: return "AMP ENV (ADSR)";
        case 1: return "ENV A (Multi-Pt)";
        case 2: return "ENV B (Multi-Pt)";
        case 3: return "CLOCK LFO";
        case 4: return "TURING CHAOS";
        case 5: return "VACTROL CdS";
        default: return "None";
    }
}

inline const char* mod_src_short(int s) noexcept {
    switch (s) {
        case 0: return "AMP";
        case 1: return "ENV A";
        case 2: return "ENV B";
        case 3: return "LFO";
        case 4: return "CHAOS";
        case 5: return "VACT";
        default: return "---";
    }
}

inline const char* mod_dst_name(int d) noexcept {
    switch (d) {
        case 0: return "ODE Cutoff";
        case 1: return "ODE Drive / Q";
        case 2: return "Dark Memory";
        case 3: return "PurestDrive";
        case 4: return "Channel Gain";
        case 5: return "ENV A Length/Decay";
        case 6: return "ENV A Curve";
        case 7: return "ENV B Length/Decay";
        case 8: return "ENV B Curve";
        case 9: return "CLOCK LFO Rate";
        case 10: return "CLOCK LFO Morph";
        case 11: return "TURING Slew";
        default: return "None";
    }
}

inline bool mod_dst_is_meta(int d) noexcept { return d >= 5; }

inline constexpr int kNumSyncDivs = 9;
inline constexpr float kSyncDivBeats[kNumSyncDivs] = {
    0.25f, 0.3333333f, 0.5f, 1.0f, 1.5f, 2.0f, 4.0f, 8.0f, 16.0f
};
inline constexpr const char* kSyncDivLabels[kNumSyncDivs] = {
    "1/16", "1/8T", "1/8", "1/4", "3/8", "1/2", "1 Bar", "2 Bars", "4 Bars"
};

struct AtomicModRoute {
    std::atomic<bool> active{false};
    std::atomic<int> source{1};
    std::atomic<int> dest{0};
    std::atomic<float> depth{0.0f};
    std::atomic<int> op{0}; // 0 = ADD, 1 = MUL* (Eurorack VCA scaling!)
};

inline float eval_morph_lfo(int wave, float phase, float morph) noexcept {
    const float p = phase - std::floor(phase);
    const float skew = std::clamp(0.5f + morph * 0.46f, 0.04f, 0.96f);
    switch (wave) {
        case 0: {
            const float wp = (p < skew) ? (0.5f * p / skew) : (0.5f + 0.5f * (p - skew) / (1.0f - skew));
            return std::sin(wp * 2.0f * std::numbers::pi_v<float>);
        }
        case 1:
            if (p < skew) return -1.0f + 2.0f * (p / skew);
            return 1.0f - 2.0f * ((p - skew) / (1.0f - skew));
        case 2:
            return (p < skew) ? 1.0f : -1.0f;
        case 3: {
            const float exp_k = std::pow(2.0f, morph * 2.5f);
            return 1.0f - 2.0f * std::pow(p, exp_k);
        }
        default:
            return std::sin(p * 2.0f * std::numbers::pi_v<float>);
    }
}

inline float apply_curve(float x, float curve) noexcept {
    const float cx = std::clamp(x, 0.0f, 1.0f);
    const float exp_p = std::pow(3.5f, std::clamp(curve, -1.0f, 1.0f));
    return std::pow(cx, exp_p);
}

// ============================================================================
// Lock-Free Cubic Bezier Multi-Point Curve Envelope (FontLab / Illustrator MSEG)
// Up to 12 Bezier nodes with Corner/Smooth/Symmetric handles, De Casteljau
// subdivision, ms OR clock-sync, loop/cycle, and global curve cross-modulation!
// ============================================================================
enum class BezierNodeType : int {
    Corner    = 0, // Square glyph: independent in/out tangent handles (cusp)
    Smooth    = 1, // Circle glyph: collinear tangents, independent lengths
    Symmetric = 2  // Diamond glyph: collinear tangents, equal mirrored lengths
};

struct MsegData {
    std::atomic<int> num_pts{4};
    std::array<std::atomic<float>, kMaxMsegPoints> px{};
    std::array<std::atomic<float>, kMaxMsegPoints> py{};
    std::array<std::atomic<float>, kMaxMsegPoints> in_dx{};   // <= 0 relative to px[i]
    std::array<std::atomic<float>, kMaxMsegPoints> in_dy{};   // relative to py[i]
    std::array<std::atomic<float>, kMaxMsegPoints> out_dx{};  // >= 0 relative to px[i]
    std::array<std::atomic<float>, kMaxMsegPoints> out_dy{};  // relative to py[i]
    std::array<std::atomic<int>,   kMaxMsegPoints> node_type{}; // BezierNodeType

    std::atomic<float> length_ms{240.0f};
    std::atomic<bool> sync{false};
    std::atomic<int> sync_div_idx{3};   // 1/4 note
    std::atomic<float> curve{0.0f};     // Global exp/log tension macro [-1 .. +1]
    std::atomic<bool> loop{false};
    std::atomic<bool> bipolar{false};

    // Live RT telemetry
    std::atomic<float> tel_phase{0.0f};
    std::atomic<float> tel_out{0.0f};
    std::atomic<float> tel_eff_len_ms{240.0f};
    std::atomic<float> tel_eff_curve{0.0f};

    // RT playback state (audio thread only)
    bool rt_running{false};
    double rt_phase{0.0};
    float rt_out{0.0f};

    struct NodeSpec {
        float x, y;
        float idx, idy;
        float odx, ody;
        BezierNodeType type;
    };

    void set_nodes(std::initializer_list<NodeSpec> pts) noexcept {
        int n = 0;
        for (const auto& nd : pts) {
            if (n >= kMaxMsegPoints) break;
            px[n].store(std::clamp(nd.x, 0.0f, 1.0f), std::memory_order_relaxed);
            py[n].store(std::clamp(nd.y, 0.0f, 1.0f), std::memory_order_relaxed);
            in_dx[n].store(std::min(0.0f, nd.idx), std::memory_order_relaxed);
            in_dy[n].store(nd.idy, std::memory_order_relaxed);
            out_dx[n].store(std::max(0.0f, nd.odx), std::memory_order_relaxed);
            out_dy[n].store(nd.ody, std::memory_order_relaxed);
            node_type[n].store(static_cast<int>(nd.type), std::memory_order_relaxed);
            ++n;
        }
        num_pts.store(std::max(2, n), std::memory_order_release);
    }

    void clear_all_handles() noexcept {
        for (int i = 0; i < kMaxMsegPoints; ++i) {
            in_dx[i].store(0.0f, std::memory_order_relaxed);
            in_dy[i].store(0.0f, std::memory_order_relaxed);
            out_dx[i].store(0.0f, std::memory_order_relaxed);
            out_dy[i].store(0.0f, std::memory_order_relaxed);
            node_type[i].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
        }
    }

    void load_preset(int preset_id) noexcept {
        curve.store(0.0f, std::memory_order_relaxed);
        switch (preset_id) {
            case 0: // Punchy Acid Pluck (sharp cusp peak + swooping Bezier decay)
                set_nodes({
                    {0.00f, 0.00f,  0.00f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner},
                    {0.03f, 1.00f,  0.00f,  0.00f,  0.04f, -0.52f, BezierNodeType::Corner},
                    {0.34f, 0.28f, -0.10f,  0.14f,  0.18f, -0.22f, BezierNodeType::Smooth},
                    {1.00f, 0.00f, -0.32f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            case 1: // Double-Peak Bounce (sculpted FontLab smooth peaks)
                set_nodes({
                    {0.00f, 0.00f,  0.00f,  0.00f,  0.01f,  0.70f, BezierNodeType::Corner},
                    {0.08f, 0.98f, -0.04f,  0.00f,  0.10f,  0.00f, BezierNodeType::Smooth},
                    {0.36f, 0.18f, -0.10f,  0.00f,  0.08f,  0.00f, BezierNodeType::Smooth},
                    {0.58f, 0.78f, -0.08f,  0.00f,  0.12f,  0.00f, BezierNodeType::Smooth},
                    {1.00f, 0.00f, -0.22f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            case 2: // 4-Step Staircase (crisp CAD corner nodes, zero tangents)
                set_nodes({
                    {0.00f, 1.00f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.24f, 1.00f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.26f, 0.68f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.49f, 0.68f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.51f, 0.35f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.74f, 0.35f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.76f, 0.12f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {1.00f, 0.00f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner}
                });
                break;
            case 3: // Rising Build-Up S-Ramp (classic Illustrator S-curve)
                set_nodes({
                    {0.00f, 0.00f,  0.00f,  0.00f,  0.34f,  0.00f, BezierNodeType::Corner},
                    {0.58f, 0.34f, -0.18f, -0.14f,  0.18f,  0.14f, BezierNodeType::Symmetric},
                    {0.93f, 1.00f, -0.12f,  0.00f,  0.02f,  0.00f, BezierNodeType::Corner},
                    {1.00f, 0.00f,  0.00f,  0.25f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            case 4: // Organic Wobble Wave (symmetric diamond nodes)
                set_nodes({
                    {0.00f, 0.00f,  0.00f,  0.00f,  0.08f,  0.00f, BezierNodeType::Corner},
                    {0.18f, 0.94f, -0.07f,  0.00f,  0.07f,  0.00f, BezierNodeType::Symmetric},
                    {0.38f, 0.22f, -0.07f,  0.00f,  0.07f,  0.00f, BezierNodeType::Symmetric},
                    {0.58f, 0.84f, -0.07f,  0.00f,  0.07f,  0.00f, BezierNodeType::Symmetric},
                    {0.78f, 0.16f, -0.07f,  0.00f,  0.07f,  0.00f, BezierNodeType::Symmetric},
                    {1.00f, 0.00f, -0.10f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            default: // Classic AD
                set_nodes({
                    {0.00f, 0.00f,  0.00f,  0.00f,  0.02f,  0.50f, BezierNodeType::Corner},
                    {0.08f, 1.00f, -0.03f,  0.00f,  0.15f, -0.60f, BezierNodeType::Corner},
                    {1.00f, 0.00f, -0.40f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
        }
    }

    // Clamp control points of segment [i, i+1] into monotonic X span [x0, x3] and Y in [0, 1]
    void get_clamped_segment(int i, float& x0, float& y0, float& x1, float& y1,
                             float& x2, float& y2, float& x3, float& y3) const noexcept {
        x0 = px[i].load(std::memory_order_relaxed);
        y0 = py[i].load(std::memory_order_relaxed);
        x3 = px[i + 1].load(std::memory_order_relaxed);
        y3 = py[i + 1].load(std::memory_order_relaxed);
        const float span = std::max(1e-4f, x3 - x0);
        const float odx = std::clamp(out_dx[i].load(std::memory_order_relaxed), 0.0f, span);
        const float ody = out_dy[i].load(std::memory_order_relaxed);
        const float idx = std::clamp(in_dx[i + 1].load(std::memory_order_relaxed), -span, 0.0f);
        const float idy = in_dy[i + 1].load(std::memory_order_relaxed);

        x1 = std::clamp(x0 + odx, x0, x3);
        y1 = std::clamp(y0 + ody, 0.0f, 1.0f);
        x2 = std::clamp(x3 + idx, x0, x3);
        y2 = std::clamp(y3 + idy, 0.0f, 1.0f);
    }

    // Guaranteed-monotonic bracketed Newton-Raphson solver for cubic Bezier x(t) = target_x
    static float solve_bezier_t_for_u(float u, float u1, float u2) noexcept {
        if (u <= 0.0f) return 0.0f;
        if (u >= 1.0f) return 1.0f;
        // Fast path for zero/linear X handles
        const float cx = 3.0f * u1;
        const float bx = 3.0f * (u2 - u1) - cx;
        const float ax = 1.0f - cx - bx;
        if (std::abs(ax) < 1e-4f && std::abs(bx) < 1e-4f && std::abs(cx - 1.0f) < 1e-4f) {
            return u;
        }
        float lo = 0.0f;
        float hi = 1.0f;
        float t = u;
        for (int iter = 0; iter < 8; ++iter) {
            const float x_est = ((ax * t + bx) * t + cx) * t;
            const float err = x_est - u;
            if (std::abs(err) < 1e-5f) break;
            if (err < 0.0f) lo = t;
            else hi = t;
            const float dx = (3.0f * ax * t + 2.0f * bx) * t + cx;
            if (dx > 1e-4f) {
                const float next_t = t - err / dx;
                t = (next_t > lo && next_t < hi) ? next_t : 0.5f * (lo + hi);
            } else {
                t = 0.5f * (lo + hi);
            }
        }
        return std::clamp(t, 0.0f, 1.0f);
    }

    float eval_bezier_raw(float phase) const noexcept {
        const int n = std::clamp(num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
        const float p = std::clamp(phase, 0.0f, 1.0f);
        for (int i = 0; i < n - 1; ++i) {
            const float x3 = px[i + 1].load(std::memory_order_relaxed);
            if (p <= x3 || i == n - 2) {
                float sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3;
                get_clamped_segment(i, sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3);
                const float span = std::max(1e-4f, sx3 - sx0);
                // If both handles are collapsed at anchors, pure linear segment!
                const bool zero_h1 = (std::abs(sx1 - sx0) < 1e-5f && std::abs(sy1 - sy0) < 1e-5f);
                const bool zero_h2 = (std::abs(sx2 - sx3) < 1e-5f && std::abs(sy2 - sy3) < 1e-5f);
                const float u = std::clamp((p - sx0) / span, 0.0f, 1.0f);
                if (zero_h1 && zero_h2) {
                    return sy0 + (sy3 - sy0) * u;
                }
                const float u1 = std::clamp((sx1 - sx0) / span, 0.0f, 1.0f);
                const float u2 = std::clamp((sx2 - sx0) / span, 0.0f, 1.0f);
                const float t = solve_bezier_t_for_u(u, u1, u2);
                const float omt = 1.0f - t;
                const float y_bez = omt * omt * omt * sy0
                                  + 3.0f * omt * omt * t * sy1
                                  + 3.0f * omt * t * t * sy2
                                  + t * t * t * sy3;
                return std::clamp(y_bez, 0.0f, 1.0f);
            }
        }
        return py[n - 1].load(std::memory_order_relaxed);
    }

    float eval_at(float phase, float eff_curve) const noexcept {
        const float y_bez = eval_bezier_raw(phase);
        if (std::abs(eff_curve) < 0.002f) return y_bez;
        return apply_curve(y_bez, eff_curve);
    }

    float step_rt(float block_sec, double bpm, bool triggered, float meta_len, float meta_curve) noexcept {
        const bool is_loop = loop.load(std::memory_order_relaxed);
        const bool is_sync = sync.load(std::memory_order_relaxed);
        const float base_ms = is_sync
            ? static_cast<float>((60000.0 / std::max(20.0, bpm)) * static_cast<double>(kSyncDivBeats[std::clamp(sync_div_idx.load(std::memory_order_relaxed), 0, kNumSyncDivs - 1)]))
            : length_ms.load(std::memory_order_relaxed);

        const float eff_ms = std::clamp(base_ms * std::pow(6.0f, meta_len), 8.0f, 16000.0f);
        const float eff_crv = std::clamp(curve.load(std::memory_order_relaxed) + meta_curve, -1.0f, 1.0f);
        tel_eff_len_ms.store(eff_ms, std::memory_order_relaxed);
        tel_eff_curve.store(eff_crv, std::memory_order_relaxed);

        if (triggered) {
            rt_phase = 0.0;
            rt_running = true;
        } else if (is_loop && !rt_running) {
            rt_running = true;
        }

        if (rt_running) {
            rt_phase += static_cast<double>(block_sec) / (static_cast<double>(eff_ms) * 0.001);
            if (rt_phase >= 1.0) {
                if (is_loop) {
                    rt_phase -= std::floor(rt_phase);
                } else {
                    rt_phase = 1.0;
                    rt_running = false;
                }
            }
            const float raw = eval_at(static_cast<float>(rt_phase), eff_crv);
            rt_out = bipolar.load(std::memory_order_relaxed) ? (raw * 2.0f - 1.0f) : raw;
        } else {
            const float end_y = eval_at(1.0f, eff_crv);
            rt_out = bipolar.load(std::memory_order_relaxed) ? (end_y * 2.0f - 1.0f) : end_y;
        }

        tel_phase.store(static_cast<float>(rt_phase), std::memory_order_relaxed);
        tel_out.store(rt_out, std::memory_order_relaxed);
        return rt_out;
    }

    // Clamp a node's handles to stay within adjacent segment spans and [0, 1] Y
    void clamp_node_handles(int idx) noexcept {
        const int n = std::clamp(num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
        if (idx < 0 || idx >= n) return;
        const float x = px[idx].load(std::memory_order_relaxed);
        const float y = py[idx].load(std::memory_order_relaxed);
        if (idx > 0) {
            const float max_in = std::max(0.0f, x - px[idx - 1].load(std::memory_order_relaxed));
            const float ix = std::clamp(in_dx[idx].load(std::memory_order_relaxed), -max_in, 0.0f);
            const float iy = std::clamp(in_dy[idx].load(std::memory_order_relaxed), -y, 1.0f - y);
            in_dx[idx].store(ix, std::memory_order_relaxed);
            in_dy[idx].store(iy, std::memory_order_relaxed);
        } else {
            in_dx[idx].store(0.0f, std::memory_order_relaxed);
            in_dy[idx].store(0.0f, std::memory_order_relaxed);
        }
        if (idx < n - 1) {
            const float max_out = std::max(0.0f, px[idx + 1].load(std::memory_order_relaxed) - x);
            const float ox = std::clamp(out_dx[idx].load(std::memory_order_relaxed), 0.0f, max_out);
            const float oy = std::clamp(out_dy[idx].load(std::memory_order_relaxed), -y, 1.0f - y);
            out_dx[idx].store(ox, std::memory_order_relaxed);
            out_dy[idx].store(oy, std::memory_order_relaxed);
        } else {
            out_dx[idx].store(0.0f, std::memory_order_relaxed);
            out_dy[idx].store(0.0f, std::memory_order_relaxed);
        }
    }

    // FontLab-style Auto-Smooth: synthesize clean collinear Catmull-Rom tangents
    void auto_smooth_node(int idx, BezierNodeType target_type = BezierNodeType::Smooth) noexcept {
        const int n = std::clamp(num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
        if (idx < 0 || idx >= n) return;
        node_type[idx].store(static_cast<int>(target_type), std::memory_order_relaxed);
        const float x = px[idx].load(std::memory_order_relaxed);
        const float y = py[idx].load(std::memory_order_relaxed);
        if (idx == 0) {
            const float span = std::max(0.01f, px[1].load(std::memory_order_relaxed) - x);
            const float dy = py[1].load(std::memory_order_relaxed) - y;
            out_dx[0].store(span * 0.33f, std::memory_order_relaxed);
            out_dy[0].store(dy * 0.33f, std::memory_order_relaxed);
        } else if (idx == n - 1) {
            const float span = std::max(0.01f, x - px[n - 2].load(std::memory_order_relaxed));
            const float dy = y - py[n - 2].load(std::memory_order_relaxed);
            in_dx[idx].store(-span * 0.33f, std::memory_order_relaxed);
            in_dy[idx].store(-dy * 0.33f, std::memory_order_relaxed);
        } else {
            const float xp = px[idx - 1].load(std::memory_order_relaxed);
            const float yp = py[idx - 1].load(std::memory_order_relaxed);
            const float xn = px[idx + 1].load(std::memory_order_relaxed);
            const float yn = py[idx + 1].load(std::memory_order_relaxed);
            const float span_l = std::max(0.01f, x - xp);
            const float span_r = std::max(0.01f, xn - x);
            const float slope = (yn - yp) / std::max(0.02f, xn - xp);
            const float len_l = (target_type == BezierNodeType::Symmetric) ? (std::min(span_l, span_r) * 0.33f) : (span_l * 0.33f);
            const float len_r = (target_type == BezierNodeType::Symmetric) ? len_l : (span_r * 0.33f);
            in_dx[idx].store(-len_l, std::memory_order_relaxed);
            in_dy[idx].store(-len_l * slope, std::memory_order_relaxed);
            out_dx[idx].store(len_r, std::memory_order_relaxed);
            out_dy[idx].store(len_r * slope, std::memory_order_relaxed);
        }
        clamp_node_handles(idx);
    }

    void retract_node_handles(int idx) noexcept {
        const int n = std::clamp(num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
        if (idx < 0 || idx >= n) return;
        in_dx[idx].store(0.0f, std::memory_order_relaxed);
        in_dy[idx].store(0.0f, std::memory_order_relaxed);
        out_dx[idx].store(0.0f, std::memory_order_relaxed);
        out_dy[idx].store(0.0f, std::memory_order_relaxed);
        node_type[idx].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
    }

    // Update one handle while enforcing Smooth (collinear) or Symmetric (mirrored) constraint!
    void set_handle_with_constraint(int idx, bool is_out, float dx, float dy, bool break_corner) noexcept {
        const int n = std::clamp(num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
        if (idx < 0 || idx >= n) return;
        if (break_corner) {
            node_type[idx].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
        }
        const auto nt = static_cast<BezierNodeType>(node_type[idx].load(std::memory_order_relaxed));
        const float x = px[idx].load(std::memory_order_relaxed);
        const float y = py[idx].load(std::memory_order_relaxed);

        if (is_out && idx < n - 1) {
            const float max_out = std::max(0.0f, px[idx + 1].load(std::memory_order_relaxed) - x);
            const float ox = std::clamp(dx, 0.0f, max_out);
            const float oy = std::clamp(dy, -y, 1.0f - y);
            out_dx[idx].store(ox, std::memory_order_relaxed);
            out_dy[idx].store(oy, std::memory_order_relaxed);

            if (idx > 0 && (nt == BezierNodeType::Smooth || nt == BezierNodeType::Symmetric)) {
                const float len = std::hypot(ox, oy);
                if (len > 1e-4f) {
                    const float ux = ox / len;
                    const float uy = oy / len;
                    float opp_len = (nt == BezierNodeType::Symmetric)
                        ? len
                        : std::hypot(in_dx[idx].load(std::memory_order_relaxed), in_dy[idx].load(std::memory_order_relaxed));
                    if (opp_len < 0.01f) opp_len = std::min(len, (x - px[idx - 1].load(std::memory_order_relaxed)) * 0.35f);
                    in_dx[idx].store(-ux * opp_len, std::memory_order_relaxed);
                    in_dy[idx].store(-uy * opp_len, std::memory_order_relaxed);
                    clamp_node_handles(idx);
                }
            }
        } else if (!is_out && idx > 0) {
            const float max_in = std::max(0.0f, x - px[idx - 1].load(std::memory_order_relaxed));
            const float ix = std::clamp(dx, -max_in, 0.0f);
            const float iy = std::clamp(dy, -y, 1.0f - y);
            in_dx[idx].store(ix, std::memory_order_relaxed);
            in_dy[idx].store(iy, std::memory_order_relaxed);

            if (idx < n - 1 && (nt == BezierNodeType::Smooth || nt == BezierNodeType::Symmetric)) {
                const float len = std::hypot(ix, iy);
                if (len > 1e-4f) {
                    const float ux = ix / len;
                    const float uy = iy / len;
                    float opp_len = (nt == BezierNodeType::Symmetric)
                        ? len
                        : std::hypot(out_dx[idx].load(std::memory_order_relaxed), out_dy[idx].load(std::memory_order_relaxed));
                    if (opp_len < 0.01f) opp_len = std::min(len, (px[idx + 1].load(std::memory_order_relaxed) - x) * 0.35f);
                    out_dx[idx].store(-ux * opp_len, std::memory_order_relaxed);
                    out_dy[idx].store(-uy * opp_len, std::memory_order_relaxed);
                    clamp_node_handles(idx);
                }
            }
        }
    }

    // Insert point: if close to existing Bezier curve, performs exact De Casteljau subdivision!
    int insert_point(float x, float y, bool subdivide_if_near = true) noexcept {
        const int n = num_pts.load(std::memory_order_relaxed);
        if (n >= kMaxMsegPoints) return -1;
        const float cx = std::clamp(x, 0.01f, 0.99f);
        const float cy = std::clamp(y, 0.0f, 1.0f);
        int ins = n - 1;
        for (int i = 1; i < n; ++i) {
            if (cx < px[i].load(std::memory_order_relaxed)) { ins = i; break; }
        }

        const int seg = ins - 1;
        float sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3;
        get_clamped_segment(seg, sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3);
        const float span = std::max(1e-4f, sx3 - sx0);
        const float u = std::clamp((cx - sx0) / span, 0.02f, 0.98f);
        const float u1 = std::clamp((sx1 - sx0) / span, 0.0f, 1.0f);
        const float u2 = std::clamp((sx2 - sx0) / span, 0.0f, 1.0f);
        const float t = solve_bezier_t_for_u(u, u1, u2);
        const float omt = 1.0f - t;

        // De Casteljau split of cubic Bezier (sx0..sx3, sy0..sy3) at t
        const float ax = omt * sx0 + t * sx1, ay = omt * sy0 + t * sy1;
        const float bx = omt * sx1 + t * sx2, by = omt * sy1 + t * sy2;
        const float ccx = omt * sx2 + t * sx3, ccy = omt * sy2 + t * sy3;
        const float dx = omt * ax + t * bx, dy = omt * ay + t * by;
        const float ex = omt * bx + t * ccx, ey = omt * by + t * ccy;
        const float fx = omt * dx + t * ex, fy = omt * dy + t * ey;

        const bool do_subdiv = subdivide_if_near && (std::abs(cy - fy) < 0.09f);

        for (int i = n; i > ins; --i) {
            px[i].store(px[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            py[i].store(py[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            in_dx[i].store(in_dx[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            in_dy[i].store(in_dy[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            out_dx[i].store(out_dx[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            out_dy[i].store(out_dy[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            node_type[i].store(node_type[i - 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
        }

        if (do_subdiv) {
            // Exact shape-preserving De Casteljau insertion!
            out_dx[seg].store(ax - sx0, std::memory_order_relaxed);
            out_dy[seg].store(ay - sy0, std::memory_order_relaxed);
            px[ins].store(fx, std::memory_order_relaxed);
            py[ins].store(fy, std::memory_order_relaxed);
            in_dx[ins].store(dx - fx, std::memory_order_relaxed);
            in_dy[ins].store(dy - fy, std::memory_order_relaxed);
            out_dx[ins].store(ex - fx, std::memory_order_relaxed);
            out_dy[ins].store(ey - fy, std::memory_order_relaxed);
            node_type[ins].store(static_cast<int>(BezierNodeType::Smooth), std::memory_order_relaxed);
            in_dx[ins + 1].store(ccx - sx3, std::memory_order_relaxed);
            in_dy[ins + 1].store(ccy - sy3, std::memory_order_relaxed);
            num_pts.store(n + 1, std::memory_order_release);
        } else {
            px[ins].store(cx, std::memory_order_relaxed);
            py[ins].store(cy, std::memory_order_relaxed);
            in_dx[ins].store(0.0f, std::memory_order_relaxed);
            in_dy[ins].store(0.0f, std::memory_order_relaxed);
            out_dx[ins].store(0.0f, std::memory_order_relaxed);
            out_dy[ins].store(0.0f, std::memory_order_relaxed);
            node_type[ins].store(static_cast<int>(BezierNodeType::Smooth), std::memory_order_relaxed);
            num_pts.store(n + 1, std::memory_order_release);
            auto_smooth_node(ins, BezierNodeType::Smooth);
            clamp_node_handles(seg);
            clamp_node_handles(ins + 1);
        }
        return ins;
    }

    bool remove_point(int idx) noexcept {
        const int n = num_pts.load(std::memory_order_relaxed);
        if (n <= 2 || idx <= 0 || idx >= n - 1) return false;
        for (int i = idx; i < n - 1; ++i) {
            px[i].store(px[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            py[i].store(py[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            in_dx[i].store(in_dx[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            in_dy[i].store(in_dy[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            out_dx[i].store(out_dx[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            out_dy[i].store(out_dy[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
            node_type[i].store(node_type[i + 1].load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        num_pts.store(n - 1, std::memory_order_release);
        clamp_node_handles(idx - 1);
        clamp_node_handles(idx);
        return true;
    }
};

// ============================================================================
// LiquidOdeLpgInsert: Real-Time Channel FX + Cross-Wired Multi-Point Mod Engine
// ============================================================================
class LiquidOdeLpgInsert : public audio_core::IProcessor {
public:
    static constexpr size_t kModScopeSize = 128;

    [[nodiscard]] const char* name() const noexcept override { return "Liquid ODE / LPG + Sci-Fi Mod"; }

    void bind_sources(const audio_core::sequencer::StepSequencer* seq,
                      const audio_core::clock::TimelineClock* clk) noexcept {
        m_seq = seq;
        m_clock = clk;
    }

    void init(uint32_t sample_rate) noexcept override {
        m_sample_rate = (sample_rate > 0) ? sample_rate : 48000;
        const float sr = static_cast<float>(m_sample_rate);
        m_smooth_coeff = 1.0f - std::exp(-1.0f / (0.005f * sr));

        m_filter_l.set_sample_rate(sr);
        m_filter_r.set_sample_rate(sr);
        m_filter_l.reset();
        m_filter_r.reset();

        m_vactrol.set_sample_rate(m_sample_rate);
        m_vactrol.reset();
        m_vactrol.set_mode(audio_core::dsp::VactrolMode::BuchlaLPG);
        m_vactrol.set_makeup_gain_db(3.0f);

        m_purest_drive.init(m_sample_rate);
        m_purest_drive.set_parameter(0, m_purest_drive_amt.load(std::memory_order_relaxed));

        m_smooth_cutoff = m_cutoff_hz.load(std::memory_order_relaxed);
        m_smooth_drive = m_drive.load(std::memory_order_relaxed);
        m_smooth_pdrv = m_purest_drive_amt.load(std::memory_order_relaxed);
        m_smooth_out_gain = 1.0f;
        m_lpg_sc_env_l = 0.0f;
        m_lpg_sc_env_r = 0.0f;
        m_lpg_sc_att_coeff = 1.0f - std::exp(-1.0f / (0.002f * sr));
        m_lpg_sc_rel_coeff = 1.0f - std::exp(-1.0f / (0.024f * sr));

        m_env_a.load_preset(0); // Acid Pluck
        m_env_b.load_preset(3); // Rising Build-Up
        m_env_b.sync.store(true, std::memory_order_relaxed);
        m_env_b.sync_div_idx.store(8, std::memory_order_relaxed); // 4 Bars
        m_env_b.loop.store(true, std::memory_order_relaxed);

        const float init_reg[8] = {0.85f, -0.40f, 0.25f, 0.95f, -0.75f, 0.10f, -0.20f, 0.60f};
        for (int i = 0; i < 8; ++i) m_turing_reg[i].store(init_reg[i], std::memory_order_relaxed);
    }

    void reset() noexcept override {
        m_filter_l.reset();
        m_filter_r.reset();
        m_vactrol.reset();
        m_purest_drive.reset();
        m_env_a.rt_running = false; m_env_a.rt_phase = 0.0;
        m_env_b.rt_running = false; m_env_b.rt_phase = 0.0;
        m_lfo_phase = 0.0;
        m_chaos_phase = 0.0;
        m_smooth_pdrv = m_purest_drive_amt.load(std::memory_order_relaxed);
        m_smooth_out_gain = 1.0f;
        m_lpg_sc_env_l = 0.0f;
        m_lpg_sc_env_r = 0.0f;
    }

    // Core FX Parameters
    void set_mode(int mode) noexcept { m_mode.store(std::clamp(mode, 0, 4), std::memory_order_relaxed); }
    [[nodiscard]] int mode() const noexcept { return m_mode.load(std::memory_order_relaxed); }

    void set_cutoff_hz(float hz) noexcept { m_cutoff_hz.store(std::clamp(hz, 40.0f, 18000.0f), std::memory_order_relaxed); }
    [[nodiscard]] float cutoff_hz() const noexcept { return m_cutoff_hz.load(std::memory_order_relaxed); }

    void set_drive(float drive) noexcept { m_drive.store(std::clamp(drive, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float drive() const noexcept { return m_drive.load(std::memory_order_relaxed); }

    void set_memory_depth(float mem) noexcept { m_memory.store(std::clamp(mem, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float memory_depth() const noexcept { return m_memory.load(std::memory_order_relaxed); }

    void set_purest_drive(float drv) noexcept { m_purest_drive_amt.store(std::clamp(drv, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float purest_drive() const noexcept { return m_purest_drive_amt.load(std::memory_order_relaxed); }

    // Interactive Multi-Point Custom Envelopes A & B
    MsegData& env_a() noexcept { return m_env_a; }
    const MsegData& env_a() const noexcept { return m_env_a; }
    MsegData& env_b() noexcept { return m_env_b; }
    const MsegData& env_b() const noexcept { return m_env_b; }

    // Clock LFO
    void set_lfo1(int wave, float rate_hz, bool sync, int sync_div_idx, float morph, bool bipolar, bool key_reset) noexcept {
        m_lfo_wave.store(std::clamp(wave, 0, 3), std::memory_order_relaxed);
        m_lfo_rate_hz.store(std::clamp(rate_hz, 0.05f, 30.0f), std::memory_order_relaxed);
        m_lfo_sync.store(sync, std::memory_order_relaxed);
        m_lfo_div_idx.store(std::clamp(sync_div_idx, 0, kNumSyncDivs - 1), std::memory_order_relaxed);
        m_lfo_morph.store(std::clamp(morph, -1.0f, 1.0f), std::memory_order_relaxed);
        m_lfo_bipolar.store(bipolar, std::memory_order_relaxed);
        m_lfo_key_reset.store(key_reset, std::memory_order_relaxed);
    }
    [[nodiscard]] int lfo_wave() const noexcept { return m_lfo_wave.load(std::memory_order_relaxed); }
    [[nodiscard]] float lfo_rate_hz() const noexcept { return m_lfo_rate_hz.load(std::memory_order_relaxed); }
    [[nodiscard]] bool lfo_sync() const noexcept { return m_lfo_sync.load(std::memory_order_relaxed); }
    [[nodiscard]] int lfo_div_idx() const noexcept { return m_lfo_div_idx.load(std::memory_order_relaxed); }
    [[nodiscard]] float lfo_morph() const noexcept { return m_lfo_morph.load(std::memory_order_relaxed); }
    [[nodiscard]] bool lfo_bipolar() const noexcept { return m_lfo_bipolar.load(std::memory_order_relaxed); }
    [[nodiscard]] bool lfo_key_reset() const noexcept { return m_lfo_key_reset.load(std::memory_order_relaxed); }
    [[nodiscard]] float lfo_phase_telemetry() const noexcept { return m_tel_lfo_phase.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_lfo_morph() const noexcept { return m_tel_eff_lfo_morph.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_lfo_hz() const noexcept { return m_tel_eff_lfo_hz.load(std::memory_order_relaxed); }

    // Turing Chaos S&H + Buchla Slew
    void set_chaos(int sync_div_idx, float lock_prob, float slew_ms, bool bipolar) noexcept {
        m_chaos_div_idx.store(std::clamp(sync_div_idx, 0, kNumSyncDivs - 1), std::memory_order_relaxed);
        m_chaos_lock.store(std::clamp(lock_prob, 0.0f, 1.0f), std::memory_order_relaxed);
        m_chaos_slew_ms.store(std::clamp(slew_ms, 0.0f, 500.0f), std::memory_order_relaxed);
        m_chaos_bipolar.store(bipolar, std::memory_order_relaxed);
    }
    [[nodiscard]] int chaos_div_idx() const noexcept { return m_chaos_div_idx.load(std::memory_order_relaxed); }
    [[nodiscard]] float chaos_lock() const noexcept { return m_chaos_lock.load(std::memory_order_relaxed); }
    [[nodiscard]] float chaos_slew_ms() const noexcept { return m_chaos_slew_ms.load(std::memory_order_relaxed); }
    [[nodiscard]] bool chaos_bipolar() const noexcept { return m_chaos_bipolar.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_chaos_slew_ms() const noexcept { return m_tel_eff_chaos_slew.load(std::memory_order_relaxed); }
    [[nodiscard]] float turing_step(int i) const noexcept { return m_turing_reg[i & 7].load(std::memory_order_relaxed); }
    void set_turing_step(int i, float v) noexcept { m_turing_reg[i & 7].store(std::clamp(v, -1.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] int turing_active_step() const noexcept { return m_tel_turing_step.load(std::memory_order_relaxed); }
    void randomize_turing() noexcept {
        uint32_t s = m_ui_rng;
        for (int i = 0; i < 8; ++i) {
            s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            m_turing_reg[i].store((static_cast<float>(s & 0xFFFFu) / 32767.5f) - 1.0f, std::memory_order_relaxed);
        }
        m_ui_rng = s;
    }

    // Universal Mod Routes
    AtomicModRoute& route(size_t idx) noexcept { return m_routes[idx % kMaxModRoutes]; }
    const AtomicModRoute& route(size_t idx) const noexcept { return m_routes[idx % kMaxModRoutes]; }

    void set_route(size_t idx, bool active, int src, int dst, float depth, int op = 0) noexcept {
        if (idx >= kMaxModRoutes) return;
        m_routes[idx].source.store(std::clamp(src, 0, kNumModSources - 1), std::memory_order_relaxed);
        m_routes[idx].dest.store(std::clamp(dst, 0, kNumModDests - 1), std::memory_order_relaxed);
        m_routes[idx].depth.store(std::clamp(depth, -1.0f, 1.0f), std::memory_order_relaxed);
        m_routes[idx].op.store(std::clamp(op, 0, 1), std::memory_order_relaxed);
        m_routes[idx].active.store(active, std::memory_order_relaxed);
    }

    void bind_quick_route(int src, int dst, float depth) noexcept {
        for (size_t i = 0; i < kMaxModRoutes; ++i) {
            if (m_routes[i].active.load(std::memory_order_relaxed) &&
                m_routes[i].source.load(std::memory_order_relaxed) == src &&
                m_routes[i].dest.load(std::memory_order_relaxed) == dst) {
                m_routes[i].depth.store(std::clamp(depth, -1.0f, 1.0f), std::memory_order_relaxed);
                return;
            }
        }
        for (size_t i = 0; i < kMaxModRoutes; ++i) {
            if (!m_routes[i].active.load(std::memory_order_relaxed)) {
                set_route(i, true, src, dst, depth, 0);
                return;
            }
        }
    }

    void clear_routes_for_dest(int dst) noexcept {
        for (size_t i = 0; i < kMaxModRoutes; ++i) {
            if (m_routes[i].dest.load(std::memory_order_relaxed) == dst) {
                m_routes[i].active.store(false, std::memory_order_relaxed);
            }
        }
    }

    [[nodiscard]] int count_routes_for_src(int src) const noexcept {
        int n = 0;
        for (size_t i = 0; i < kMaxModRoutes; ++i) {
            if (m_routes[i].active.load(std::memory_order_relaxed) &&
                m_routes[i].source.load(std::memory_order_relaxed) == src) ++n;
        }
        return n;
    }

    [[nodiscard]] bool has_mod_for_dest(int dst) const noexcept {
        for (size_t i = 0; i < kMaxModRoutes; ++i) {
            if (m_routes[i].active.load(std::memory_order_relaxed) &&
                m_routes[i].dest.load(std::memory_order_relaxed) == dst) return true;
        }
        return false;
    }

    // Scopes & Telemetry
    void set_inspected_dest(int dst) noexcept { m_inspected_dst.store(std::clamp(dst, 0, kNumModDests - 1), std::memory_order_relaxed); }

    void copy_result_scope(std::array<float, kModScopeSize>& out) const noexcept {
        const uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kModScopeSize; ++i) {
            out[i] = m_result_scope[(wr + i) & (kModScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }

    void copy_src_scope(int src, std::array<float, kModScopeSize>& out) const noexcept {
        if (src < 0 || src >= kNumModSources) { out.fill(0.0f); return; }
        const uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kModScopeSize; ++i) {
            out[i] = m_src_scopes[src][(wr + i) & (kModScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }

    void copy_chaos_scope(std::array<float, kModScopeSize>& out) const noexcept {
        const uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kModScopeSize; ++i) {
            out[i] = m_chaos_scope[(wr + i) & (kModScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }
    void copy_vactrol_scopes(std::array<float, kModScopeSize>& cond_out,
                             std::array<float, kModScopeSize>& trap_out) const noexcept {
        const uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kModScopeSize; ++i) {
            cond_out[i] = m_vact_cond_scope[(wr + i) & (kModScopeSize - 1)].load(std::memory_order_relaxed);
            trap_out[i] = m_vact_trap_scope[(wr + i) & (kModScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }

    [[nodiscard]] float vactrol_conductance() const noexcept { return m_tel_conductance.load(std::memory_order_relaxed); }
    [[nodiscard]] float vactrol_trap_charge() const noexcept { return m_tel_trap.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_cutoff_hz() const noexcept { return m_tel_eff_cutoff.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_drive() const noexcept { return m_tel_eff_drive.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_memory() const noexcept { return m_tel_eff_memory.load(std::memory_order_relaxed); }
    [[nodiscard]] float eff_purest_drive() const noexcept { return m_tel_eff_pdrive.load(std::memory_order_relaxed); }
    [[nodiscard]] float mod_src_telemetry(int src) const noexcept {
        return (src >= 0 && src < kNumModSources) ? m_tel_src[src].load(std::memory_order_relaxed) : 0.0f;
    }

    void set_parameter(uint32_t index, float value) noexcept override {
        switch (index) {
            case 0: set_mode(static_cast<int>(std::lround(value))); break;
            case 1: set_cutoff_hz(value); break;
            case 2: set_drive(value); break;
            case 3: set_memory_depth(value); break;
            case 4: set_purest_drive(value); break;
            default: break;
        }
    }

    [[nodiscard]] float get_parameter(uint32_t index) const noexcept override {
        switch (index) {
            case 0: return static_cast<float>(mode());
            case 1: return cutoff_hz();
            case 2: return drive();
            case 3: return memory_depth();
            case 4: return purest_drive();
            default: return 0.0f;
        }
    }

    [[nodiscard]] uint32_t parameter_count() const noexcept override { return 5; }
    [[nodiscard]] const char* parameter_name(uint32_t index) const noexcept override {
        switch (index) {
            case 0: return "Mode";
            case 1: return "Cutoff";
            case 2: return "ODE Drive";
            case 3: return "Dark Memory";
            case 4: return "PurestDrive";
            default: return "";
        }
    }

    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0) return;
        audio_core::platform::ScopedNoDenormals no_denormals;

        const float sr = static_cast<float>(m_sample_rate);
        const double bpm = m_clock ? m_clock->bpm() : 120.0;

        float amp_val = 0.0f;
        bool block_triggered = false;
        if (m_seq) {
            amp_val = m_seq->amp_env_level();
            const uint64_t tc = m_seq->trigger_counter();
            if (tc != m_seen_trig_counter) { m_seen_trig_counter = tc; block_triggered = true; }
        }
        if (block_triggered && m_lfo_key_reset.load(std::memory_order_relaxed)) {
            m_lfo_phase = 0.0;
        }

        auto eval_dest = [&](int target_dst, const float srcs[kNumModSources]) noexcept -> float {
            float acc = 0.0f;
            bool has_add = false;
            for (size_t i = 0; i < kMaxModRoutes; ++i) {
                if (!m_routes[i].active.load(std::memory_order_relaxed)) continue;
                if (m_routes[i].dest.load(std::memory_order_relaxed) != target_dst) continue;
                const int s = m_routes[i].source.load(std::memory_order_relaxed);
                const float dep = m_routes[i].depth.load(std::memory_order_relaxed);
                const int op = m_routes[i].op.load(std::memory_order_relaxed);
                if (s < 0 || s >= kNumModSources) continue;
                if (op == 0) {
                    acc += srcs[s] * dep;
                    has_add = true;
                } else {
                    const float scale = 1.0f + srcs[s] * dep;
                    acc = has_add ? (acc * scale) : (srcs[s] * dep);
                }
            }
            return std::clamp(acc, -2.0f, 2.0f);
        };

        const int cur_mode = m_mode.load(std::memory_order_relaxed);
        const float base_fc = m_cutoff_hz.load(std::memory_order_relaxed);
        const float base_drv = m_drive.load(std::memory_order_relaxed);
        const float base_mem = m_memory.load(std::memory_order_relaxed);
        const float base_pdrv = m_purest_drive_amt.load(std::memory_order_relaxed);
        const float c = m_smooth_coeff;

        // Track last sub-block values for UI scopes
        float last_all_dst_mods[kNumModDests]{};
        float last_chaos_out_val = m_last_chaos_out;

        // 32-sample sub-block control rate (0.67 ms = 1500 Hz!):
        // Eliminates 94 Hz staircase zipper noise & never skips fast 3-5 ms Bezier pluck peaks!
        static constexpr uint32_t kSubBlock = 32;
        std::array<float, kSubBlock> sc_l{};
        std::array<float, kSubBlock> sc_r{};

        uint32_t offset = 0;
        while (offset < frames) {
            const uint32_t sub_n = std::min(kSubBlock, frames - offset);
            const float sub_sec = static_cast<float>(sub_n) / sr;
            const bool sub_triggered = (offset == 0) && block_triggered;
            audio_core::Sample* sub_l = left + offset;
            audio_core::Sample* sub_r = right + offset;

            float prev_src[kNumModSources] = {
                amp_val, m_env_a.rt_out, m_env_b.rt_out, m_last_lfo_val, m_last_chaos_out, m_last_vactrol_cond
            };

            // Pass 1: Cross-Modulation / Meta-Modulation
            const float meta_ea_len = eval_dest(static_cast<int>(ModDst::EnvALength), prev_src);
            const float meta_ea_crv = eval_dest(static_cast<int>(ModDst::EnvACurve), prev_src);
            const float meta_eb_len = eval_dest(static_cast<int>(ModDst::EnvBLength), prev_src);
            const float meta_eb_crv = eval_dest(static_cast<int>(ModDst::EnvBCurve), prev_src);
            const float meta_l_rate = eval_dest(static_cast<int>(ModDst::LfoRate), prev_src);
            const float meta_l_mrph = eval_dest(static_cast<int>(ModDst::LfoMorph), prev_src);
            const float meta_c_slew = eval_dest(static_cast<int>(ModDst::ChaosSlew), prev_src);

            // Step ENV A & ENV B (Cubic Bezier MSEG at 1500 Hz control rate)
            const float out_ea = m_env_a.step_rt(sub_sec, bpm, sub_triggered, meta_ea_len, meta_ea_crv);
            const float out_eb = m_env_b.step_rt(sub_sec, bpm, sub_triggered, meta_eb_len, meta_eb_crv);

            // Step Clock LFO
            const bool l_sync = m_lfo_sync.load(std::memory_order_relaxed);
            const int l_div = m_lfo_div_idx.load(std::memory_order_relaxed);
            const double base_hz = l_sync
                ? ((bpm / 60.0) / static_cast<double>(kSyncDivBeats[l_div]))
                : static_cast<double>(m_lfo_rate_hz.load(std::memory_order_relaxed));
            const double eff_lfo_hz = std::clamp(base_hz * std::pow(4.0, static_cast<double>(meta_l_rate)), 0.02, 40.0);
            m_tel_eff_lfo_hz.store(static_cast<float>(eff_lfo_hz), std::memory_order_relaxed);
            m_lfo_phase += eff_lfo_hz * static_cast<double>(sub_sec);
            m_lfo_phase -= std::floor(m_lfo_phase);

            const float eff_morph = std::clamp(m_lfo_morph.load(std::memory_order_relaxed) + meta_l_mrph, -1.0f, 1.0f);
            m_tel_eff_lfo_morph.store(eff_morph, std::memory_order_relaxed);
            m_tel_lfo_phase.store(static_cast<float>(m_lfo_phase), std::memory_order_relaxed);

            float lfo_val = eval_morph_lfo(m_lfo_wave.load(std::memory_order_relaxed),
                                           static_cast<float>(m_lfo_phase), eff_morph);
            if (!m_lfo_bipolar.load(std::memory_order_relaxed)) lfo_val = 0.5f * (lfo_val + 1.0f);
            m_last_lfo_val = lfo_val;

            // Step Turing Chaos + Buchla Slew
            const int c_div = m_chaos_div_idx.load(std::memory_order_relaxed);
            const double chaos_hz = (bpm / 60.0) / static_cast<double>(kSyncDivBeats[c_div]);
            m_chaos_phase += chaos_hz * static_cast<double>(sub_sec);
            if (m_chaos_phase >= 1.0) {
                m_chaos_phase -= std::floor(m_chaos_phase);
                m_turing_idx = (m_turing_idx + 1) & 7;
                m_tel_turing_step.store(m_turing_idx, std::memory_order_relaxed);
                m_rng ^= m_rng << 13; m_rng ^= m_rng >> 17; m_rng ^= m_rng << 5;
                const float r01 = static_cast<float>(m_rng & 0xFFFFu) / 65535.0f;
                if (r01 > m_chaos_lock.load(std::memory_order_relaxed)) {
                    m_rng ^= m_rng << 13; m_rng ^= m_rng >> 17; m_rng ^= m_rng << 5;
                    m_turing_reg[m_turing_idx].store((static_cast<float>(m_rng & 0xFFFFu) / 32767.5f) - 1.0f,
                                                     std::memory_order_relaxed);
                }
                m_chaos_target = m_turing_reg[m_turing_idx].load(std::memory_order_relaxed);
            }
            const float eff_slew_ms = std::clamp(m_chaos_slew_ms.load(std::memory_order_relaxed) * std::pow(4.0f, meta_c_slew), 0.0f, 800.0f);
            m_tel_eff_chaos_slew.store(eff_slew_ms, std::memory_order_relaxed);
            if (eff_slew_ms <= 0.5f) {
                m_chaos_slewed = m_chaos_target;
            } else {
                const float alpha = 1.0f - std::exp(-sub_sec / (eff_slew_ms * 0.001f));
                m_chaos_slewed += alpha * (m_chaos_target - m_chaos_slewed);
            }
            const float chaos_out = m_chaos_bipolar.load(std::memory_order_relaxed)
                ? m_chaos_slewed : (0.5f * (m_chaos_slewed + 1.0f));
            m_last_chaos_out = chaos_out;
            last_chaos_out_val = chaos_out;

            float cur_src[kNumModSources] = {
                amp_val, out_ea, out_eb, lfo_val, chaos_out, m_last_vactrol_cond
            };
            for (int s = 0; s < kNumModSources; ++s) {
                m_tel_src[s].store(cur_src[s], std::memory_order_relaxed);
            }

            const float mod_cut  = eval_dest(0, cur_src);
            const float mod_drv  = eval_dest(1, cur_src);
            const float mod_mem  = eval_dest(2, cur_src);
            const float mod_pdrv = eval_dest(3, cur_src);
            const float mod_gain = eval_dest(4, cur_src);

            const float target_fc = std::clamp(base_fc * std::pow(2.0f, mod_cut * 4.0f), 40.0f, sr * 0.44f);
            const float target_drv = std::clamp(base_drv + mod_drv, 0.0f, 1.0f);
            const float target_mem = std::clamp(base_mem + mod_mem, 0.0f, 1.0f);
            const float target_pdrv = std::clamp(base_pdrv + mod_pdrv, 0.0f, 1.0f);
            const float target_gain = std::clamp(1.0f + mod_gain, 0.0f, 2.0f);

            m_tel_eff_cutoff.store(target_fc, std::memory_order_relaxed);
            m_tel_eff_drive.store(target_drv, std::memory_order_relaxed);
            m_tel_eff_memory.store(target_mem, std::memory_order_relaxed);
            m_tel_eff_pdrive.store(target_pdrv, std::memory_order_relaxed);

            // Stage A: Liquid ODE Multimode Filter or Buchla 292 Vactrol LPG
            if (cur_mode >= 1 && cur_mode <= 3) {
                using Mode = audio_core::dsp::LiquidMultimodeFilter::Mode;
                const Mode m = (cur_mode == 1) ? Mode::Lowpass
                             : (cur_mode == 2) ? Mode::Highpass : Mode::Bandpass;
                m_filter_l.set_mode(m);
                m_filter_r.set_mode(m);
                for (uint32_t i = 0; i < sub_n; ++i) {
                    m_smooth_cutoff += c * (target_fc - m_smooth_cutoff);
                    m_smooth_drive += c * (target_drv - m_smooth_drive);
                    const float fc = std::clamp(m_smooth_cutoff, 40.0f, sr * 0.44f);
                    const float drv = 1.0f + m_smooth_drive * 3.0f;
                    if (cur_mode == 3) {
                        const float f_lo = std::clamp(fc * 0.5f, 40.0f, sr * 0.40f);
                        const float f_hi = std::clamp(fc * 2.0f, f_lo + 40.0f, sr * 0.44f);
                        m_filter_l.set_bandpass_corners(f_lo, f_hi);
                        m_filter_r.set_bandpass_corners(f_lo, f_hi);
                    } else {
                        m_filter_l.set_cutoff(fc);
                        m_filter_r.set_cutoff(fc);
                    }
                    m_filter_l.set_drive(drv);
                    m_filter_r.set_drive(drv);
                    sub_l[i] = m_filter_l.process_sample(sub_l[i]);
                    sub_r[i] = m_filter_r.process_sample(sub_r[i]);
                }
                m_last_vactrol_cond = 0.0f;
                m_tel_conductance.store(0.0f, std::memory_order_relaxed);
                m_tel_trap.store(0.0f, std::memory_order_relaxed);
            } else if (cur_mode == 4) {
                const float sub_alpha = 1.0f - std::pow(1.0f - c, static_cast<float>(sub_n));
                m_smooth_cutoff += sub_alpha * (target_fc - m_smooth_cutoff);
                m_smooth_drive += sub_alpha * (target_drv - m_smooth_drive);
                const float fc_norm = std::clamp(std::log(m_smooth_cutoff / 40.0f) / std::log(18000.0f / 40.0f), 0.0f, 1.0f);
                m_vactrol.set_mode(audio_core::dsp::VactrolMode::BuchlaLPG);
                m_vactrol.set_peak_reduction(std::clamp(0.30f + 0.70f * fc_norm, 0.1f, 1.0f));
                m_vactrol.set_lpg_resonance(std::clamp(m_smooth_drive * 0.75f, 0.0f, 0.9f));
                m_vactrol.set_memory_depth(target_mem);

                // Smooth peak-held optical LED sidechain envelope: bridges waveform zero-crossings
                // so the CdS cell rings organically without 2x-audio-rate rectification crackle!
                for (uint32_t i = 0; i < sub_n; ++i) {
                    const float al = std::abs(sub_l[i]);
                    const float ar = std::abs(sub_r[i]);
                    m_lpg_sc_env_l += ((al > m_lpg_sc_env_l) ? m_lpg_sc_att_coeff : m_lpg_sc_rel_coeff) * (al - m_lpg_sc_env_l);
                    m_lpg_sc_env_r += ((ar > m_lpg_sc_env_r) ? m_lpg_sc_att_coeff : m_lpg_sc_rel_coeff) * (ar - m_lpg_sc_env_r);
                    sc_l[i] = m_lpg_sc_env_l * 1.45f;
                    sc_r[i] = m_lpg_sc_env_r * 1.45f;
                }
                m_vactrol.process_stereo(sub_l, sub_r, sub_n, sc_l.data(), sc_r.data());
                m_last_vactrol_cond = m_vactrol.conductance_l();
                m_tel_conductance.store(m_last_vactrol_cond, std::memory_order_relaxed);
                m_tel_trap.store(m_vactrol.trap_charge_l(), std::memory_order_relaxed);
            } else {
                m_smooth_cutoff += (1.0f - std::pow(1.0f - c, static_cast<float>(sub_n))) * (target_fc - m_smooth_cutoff);
                m_smooth_drive += (1.0f - std::pow(1.0f - c, static_cast<float>(sub_n))) * (target_drv - m_smooth_drive);
                m_last_vactrol_cond = 0.0f;
                m_tel_conductance.store(0.0f, std::memory_order_relaxed);
                m_tel_trap.store(0.0f, std::memory_order_relaxed);
            }

            // Stage B & C: Per-sample smoothed PurestDrive + Modulated Output Gain (ZERO zipper jumps!)
            if (target_pdrv > 0.002f || m_smooth_pdrv > 0.002f) {
                for (uint32_t i = 0; i < sub_n; ++i) {
                    m_smooth_pdrv += c * (target_pdrv - m_smooth_pdrv);
                    m_smooth_out_gain += c * (target_gain - m_smooth_out_gain);
                    const float pd = std::clamp(m_smooth_pdrv, 0.0f, 1.0f);
                    const float in_g = 1.0f + 2.2f * pd;
                    const float out_g = (1.0f / (1.0f + 0.9f * pd)) * m_smooth_out_gain;
                    float sl = sub_l[i] * in_g;
                    float sr_s = sub_r[i] * in_g;
                    m_purest_drive.set_parameter(0, pd);
                    m_purest_drive.process_stereo(&sl, &sr_s, 1);
                    sub_l[i] = sl * out_g;
                    sub_r[i] = sr_s * out_g;
                }
            } else {
                for (uint32_t i = 0; i < sub_n; ++i) {
                    m_smooth_pdrv += c * (target_pdrv - m_smooth_pdrv);
                    m_smooth_out_gain += c * (target_gain - m_smooth_out_gain);
                    sub_l[i] *= m_smooth_out_gain;
                    sub_r[i] *= m_smooth_out_gain;
                }
            }

            last_all_dst_mods[0] = mod_cut;
            last_all_dst_mods[1] = mod_drv;
            last_all_dst_mods[2] = mod_mem;
            last_all_dst_mods[3] = mod_pdrv;
            last_all_dst_mods[4] = mod_gain;
            last_all_dst_mods[5] = meta_ea_len;
            last_all_dst_mods[6] = meta_ea_crv;
            last_all_dst_mods[7] = meta_eb_len;
            last_all_dst_mods[8] = meta_eb_crv;
            last_all_dst_mods[9] = meta_l_rate;
            last_all_dst_mods[10] = meta_l_mrph;
            last_all_dst_mods[11] = meta_c_slew;

            offset += sub_n;
        }

        // Update rolling scopes once per audio block (preserves calm UI scope timebase)
        const int insp = std::clamp(m_inspected_dst.load(std::memory_order_relaxed), 0, kNumModDests - 1);
        const uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        const size_t slot = wr & (kModScopeSize - 1);
        m_result_scope[slot].store(last_all_dst_mods[insp], std::memory_order_relaxed);
        for (int s = 0; s < kNumModSources; ++s) {
            m_src_scopes[s][slot].store(m_tel_src[s].load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        m_chaos_scope[slot].store(last_chaos_out_val, std::memory_order_relaxed);
        m_vact_cond_scope[slot].store(m_last_vactrol_cond, std::memory_order_relaxed);
        m_vact_trap_scope[slot].store(m_tel_trap.load(std::memory_order_relaxed), std::memory_order_relaxed);
        m_scope_wr.store(wr + 1, std::memory_order_relaxed);
    }

private:
    const audio_core::sequencer::StepSequencer* m_seq{nullptr};
    const audio_core::clock::TimelineClock* m_clock{nullptr};

    uint32_t m_sample_rate{48000};
    float m_smooth_coeff{0.004f};
    float m_smooth_cutoff{2400.0f};
    float m_smooth_drive{0.25f};
    float m_smooth_pdrv{0.15f};
    float m_smooth_out_gain{1.0f};
    float m_lpg_sc_env_l{0.0f};
    float m_lpg_sc_env_r{0.0f};
    float m_lpg_sc_att_coeff{0.01f};
    float m_lpg_sc_rel_coeff{0.001f};

    std::atomic<int> m_mode{1};
    std::atomic<float> m_cutoff_hz{2400.0f};
    std::atomic<float> m_drive{0.25f};
    std::atomic<float> m_memory{0.45f};
    std::atomic<float> m_purest_drive_amt{0.15f};

    MsegData m_env_a;
    MsegData m_env_b;
    uint64_t m_seen_trig_counter{0};

    // Clock LFO
    std::atomic<int> m_lfo_wave{1};
    std::atomic<float> m_lfo_rate_hz{1.5f};
    std::atomic<bool> m_lfo_sync{true};
    std::atomic<int> m_lfo_div_idx{7}; // 2 Bars
    std::atomic<float> m_lfo_morph{0.0f};
    std::atomic<bool> m_lfo_bipolar{true};
    std::atomic<bool> m_lfo_key_reset{false};
    double m_lfo_phase{0.0};
    float m_last_lfo_val{0.0f};

    // Turing Chaos
    std::atomic<int> m_chaos_div_idx{2}; // 1/8
    std::atomic<float> m_chaos_lock{0.75f};
    std::atomic<float> m_chaos_slew_ms{35.0f};
    std::atomic<bool> m_chaos_bipolar{true};
    double m_chaos_phase{0.0};
    uint32_t m_rng{0xA37E19C5u};
    uint32_t m_ui_rng{0x5F12B931u};
    std::array<std::atomic<float>, 8> m_turing_reg{};
    int m_turing_idx{0};
    float m_chaos_target{0.0f};
    float m_chaos_slewed{0.0f};
    float m_last_chaos_out{0.0f};

    float m_last_vactrol_cond{0.0f};
    std::array<AtomicModRoute, kMaxModRoutes> m_routes{};

    std::atomic<int> m_inspected_dst{0};
    std::array<std::atomic<float>, kModScopeSize> m_result_scope{};
    std::array<std::array<std::atomic<float>, kModScopeSize>, kNumModSources> m_src_scopes{};
    std::array<std::atomic<float>, kModScopeSize> m_chaos_scope{};
    std::array<std::atomic<float>, kModScopeSize> m_vact_cond_scope{};
    std::array<std::atomic<float>, kModScopeSize> m_vact_trap_scope{};
    std::atomic<uint32_t> m_scope_wr{0};

    std::atomic<float> m_tel_conductance{0.0f};
    std::atomic<float> m_tel_trap{0.0f};
    std::atomic<float> m_tel_eff_cutoff{2400.0f};
    std::atomic<float> m_tel_eff_drive{0.25f};
    std::atomic<float> m_tel_eff_memory{0.45f};
    std::atomic<float> m_tel_eff_pdrive{0.15f};
    std::atomic<float> m_tel_lfo_phase{0.0f};
    std::atomic<float> m_tel_eff_lfo_morph{0.0f};
    std::atomic<float> m_tel_eff_lfo_hz{1.5f};
    std::atomic<float> m_tel_eff_chaos_slew{35.0f};
    std::atomic<int> m_tel_turing_step{0};
    std::array<std::atomic<float>, kNumModSources> m_tel_src{};

    audio_core::dsp::LiquidMultimodeFilter m_filter_l;
    audio_core::dsp::LiquidMultimodeFilter m_filter_r;
    audio_core::dsp::LiquidVactrol m_vactrol;
    audio_core::dsp::PurestDrive m_purest_drive;
};

// ============================================================================
// MasterChainInsert: ButterComp2 -> Optional ClipOnly2 -> Lock-Free Scope Tap
// ============================================================================
class MasterChainInsert : public audio_core::IProcessor {
public:
    static constexpr size_t kScopeSize = 512;

    [[nodiscard]] const char* name() const noexcept override { return "Master Chain"; }

    void set_parameter(uint32_t index, float value) noexcept override {
        if (index == 0) set_comp_amount(value);
        else if (index == 1) set_limiter_enabled(value >= 0.5f);
    }

    [[nodiscard]] float get_parameter(uint32_t index) const noexcept override {
        if (index == 0) return comp_amount();
        if (index == 1) return limiter_enabled() ? 1.0f : 0.0f;
        return 0.0f;
    }

    void init(uint32_t sample_rate) noexcept override {
        m_comp.init(sample_rate);
        m_comp.set_parameter(0, m_comp_amount.load(std::memory_order_relaxed));
        m_comp.set_parameter(1, 1.0f);
        m_clipper.init(sample_rate);
    }

    void reset() noexcept override { m_comp.reset(); m_clipper.reset(); }

    void set_comp_amount(float amt) noexcept { m_comp_amount.store(std::clamp(amt, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float comp_amount() const noexcept { return m_comp_amount.load(std::memory_order_relaxed); }

    void set_limiter_enabled(bool enabled) noexcept { m_limiter_enabled.store(enabled, std::memory_order_relaxed); }
    [[nodiscard]] bool limiter_enabled() const noexcept { return m_limiter_enabled.load(std::memory_order_relaxed); }

    [[nodiscard]] float peak_l() const noexcept { return m_peak_l.load(std::memory_order_relaxed); }
    [[nodiscard]] float peak_r() const noexcept { return m_peak_r.load(std::memory_order_relaxed); }

    void copy_scope(std::array<float, kScopeSize>& out) const noexcept {
        const uint32_t wr = m_scope_write.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kScopeSize; ++i) {
            out[i] = m_scope[(wr + i) & (kScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }

    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0) return;
        audio_core::platform::ScopedNoDenormals no_denormals;

        const float comp = m_comp_amount.load(std::memory_order_relaxed);
        if (comp > 0.001f) { m_comp.set_parameter(0, comp); m_comp.process_stereo(left, right, frames); }
        if (m_limiter_enabled.load(std::memory_order_relaxed)) m_clipper.process_stereo(left, right, frames);

        float pk_l = m_peak_l.load(std::memory_order_relaxed) * 0.92f;
        float pk_r = m_peak_r.load(std::memory_order_relaxed) * 0.92f;
        uint32_t wr = m_scope_write.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < frames; ++i) {
            float l = left[i], r = right[i];
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
            left[i] = l; right[i] = r;
            pk_l = std::max(pk_l, std::abs(l));
            pk_r = std::max(pk_r, std::abs(r));
            m_scope[wr & (kScopeSize - 1)].store(0.5f * (l + r), std::memory_order_relaxed);
            ++wr;
        }
        m_scope_write.store(wr, std::memory_order_relaxed);
        m_peak_l.store(pk_l, std::memory_order_relaxed);
        m_peak_r.store(pk_r, std::memory_order_relaxed);
    }

private:
    audio_core::dsp::ButterComp2 m_comp;
    audio_core::dsp::ClipOnly2 m_clipper;
    std::atomic<float> m_comp_amount{0.25f};
    std::atomic<bool> m_limiter_enabled{true};
    std::atomic<float> m_peak_l{0.0f};
    std::atomic<float> m_peak_r{0.0f};
    std::array<std::atomic<float>, kScopeSize> m_scope{};
    std::atomic<uint32_t> m_scope_write{0};
};

inline std::shared_ptr<audio_core::sampling::AudioClip> make_polyblep_voice_clip(
    audio_core::dsp::Waveform wf, uint32_t sample_rate = 48000) {
    constexpr double kRootC3Hz = 130.81278265;
    constexpr uint32_t kExactCycles = 131;
    const uint32_t total_frames = static_cast<uint32_t>(std::lround(
        static_cast<double>(kExactCycles) * (static_cast<double>(sample_rate) / kRootC3Hz)));
    const float exact_hz = static_cast<float>(
        static_cast<double>(kExactCycles) * static_cast<double>(sample_rate) / static_cast<double>(total_frames));

    auto clip = std::make_shared<audio_core::sampling::AudioClip>("PolyBLEP", sample_rate, 2, total_frames);
    audio_core::dsp::Oscillator osc;
    osc.init(sample_rate);
    osc.set_waveform(wf);
    osc.set_frequency(exact_hz);

    float* ch0 = clip->channel(0);
    float* ch1 = clip->channel(1);
    for (uint32_t i = 0; i < total_frames; ++i) {
        const float s = osc.process_sample() * 0.42f;
        ch0[i] = s; ch1[i] = s;
    }
    clip->slices().clear();
    clip->slices().push_back({0, 0, total_frames, 1.0f, 0});
    return clip;
}

inline std::shared_ptr<audio_core::sampling::AudioClip> load_wav_clip(const std::string& filepath) {
    std::vector<std::vector<float>> channels;
    uint32_t sr = 48000;
    if (!audio_core::sampling::WavReader::load_wav(filepath, channels, sr) || channels.empty()) return nullptr;
    const uint32_t frames = static_cast<uint32_t>(channels[0].size());
    if (frames == 0) return nullptr;

    std::string label = std::filesystem::path(filepath).filename().string();
    auto clip = std::make_shared<audio_core::sampling::AudioClip>(label, sr, 2, frames);
    std::copy(channels[0].begin(), channels[0].end(), clip->channel(0));
    const auto& src_r = (channels.size() > 1) ? channels[1] : channels[0];
    std::copy(src_r.begin(), src_r.end(), clip->channel(1));
    clip->slices().clear();
    clip->slices().push_back({0, 0, frames, 1.0f, 0});
    return clip;
}

} // namespace aethel_groove

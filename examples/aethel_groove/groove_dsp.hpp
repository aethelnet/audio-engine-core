#pragma once

#include "audio_core/clock/timeline_clock.hpp"
#include "audio_core/dsp/buttercomp2.hpp"
#include "audio_core/dsp/clip_only2.hpp"
#include "audio_core/dsp/interstage.hpp"
#include "audio_core/dsp/liquid_ode.hpp"
#include "audio_core/dsp/liquid_vactrol.hpp"
#include "audio_core/dsp/oscillator.hpp"
#include "audio_core/dsp/purest_drive.hpp"
#include "audio_core/dsp/two_bus_airwindows.hpp"
#include "audio_core/insert_slot.hpp"
#include "audio_core/platform/platform_detect.hpp"
#include "audio_core/sampling/audio_clip.hpp"
#include "audio_core/sampling/audio_file_loader.hpp"
#include "audio_core/sampling/wav_reader.hpp"
#include "audio_core/sequencer/step_sequencer.hpp"
#include "audio_core/wasm_host.hpp"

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
    ChaosSlew   = 11,// Slew modulation on Turing Chaos
    // Sovereign WASM FX Plugin Slot Targets (12..15)
    WasmP0      = 12,
    WasmP1      = 13,
    WasmP2      = 14,
    WasmP3      = 15,
    // Synth Engine Source Targets (16..19: Native Shape/FM/Osc2Mix/Noise OR WASM Synth P1..P4)
    SynthP0     = 16,
    SynthP1     = 17,
    SynthP2     = 18,
    SynthP3     = 19,
    // Internal SFZ Instrument FX Chain Targets (4 Chains x 5 Targets = 20..39)
    // Per chain c in [0..3]: +0 Cutoff, +1 Drive, +2 Gain, +3 WASM P1, +4 WASM P2
    SfzFx1Cutoff = 20, SfzFx1Drive = 21, SfzFx1Gain = 22, SfzFx1WasmP0 = 23, SfzFx1WasmP1 = 24,
    SfzFx2Cutoff = 25, SfzFx2Drive = 26, SfzFx2Gain = 27, SfzFx2WasmP0 = 28, SfzFx2WasmP1 = 29,
    SfzFx3Cutoff = 30, SfzFx3Drive = 31, SfzFx3Gain = 32, SfzFx3WasmP0 = 33, SfzFx3WasmP1 = 34,
    SfzFx4Cutoff = 35, SfzFx4Drive = 36, SfzFx4Gain = 37, SfzFx4WasmP0 = 38, SfzFx4WasmP1 = 39
};

inline constexpr int kNumModSources  = 6;
inline constexpr int kNumSfzFxChains = 4;
inline constexpr int kSfzFxModBase   = 20;
inline constexpr int kSfzFxModStride = 5;
inline constexpr int kNumModDests    = 40;
inline constexpr int kMaxModRoutes   = 16;
inline constexpr int kMaxMsegPoints  = 12;

inline constexpr int sfz_fx_mod_dst(int chain_idx, int param_slot) noexcept {
    return kSfzFxModBase + chain_idx * kSfzFxModStride + param_slot;
}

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
        case 12: return "WASM FX Param 1";
        case 13: return "WASM FX Param 2";
        case 14: return "WASM FX Param 3";
        case 15: return "WASM FX Param 4";
        case 16: return "Synth Param 1";
        case 17: return "Synth Param 2";
        case 18: return "Synth Param 3";
        case 19: return "Synth Param 4";
        case 20: return "FX 1 Cutoff";
        case 21: return "FX 1 Drive";
        case 22: return "FX 1 Gain";
        case 23: return "FX 1 WASM P1";
        case 24: return "FX 1 WASM P2";
        case 25: return "FX 2 Cutoff";
        case 26: return "FX 2 Drive";
        case 27: return "FX 2 Gain";
        case 28: return "FX 2 WASM P1";
        case 29: return "FX 2 WASM P2";
        case 30: return "FX 3 Cutoff";
        case 31: return "FX 3 Drive";
        case 32: return "FX 3 Gain";
        case 33: return "FX 3 WASM P1";
        case 34: return "FX 3 WASM P2";
        case 35: return "FX 4 Cutoff";
        case 36: return "FX 4 Drive";
        case 37: return "FX 4 Gain";
        case 38: return "FX 4 WASM P1";
        case 39: return "FX 4 WASM P2";
        default: return "None";
    }
}

inline constexpr int kNumAutoPatterns = 32;
enum class AutoParam : int {
    OdeCutoff   = 0,
    OdeDrive    = 1,
    DarkMemory  = 2,
    PurestDrive = 3,
    WasmP0      = 4,
    WasmP1      = 5,
    WasmP2      = 6,
    WasmP3      = 7,
    TrackVol    = 8,
    TrackPan    = 9,
    EnvALength  = 10,
    EnvACurve   = 11,
    EnvBLength  = 12,
    EnvBCurve   = 13,
    LfoRate     = 14,
    LfoMorph    = 15,
    ChaosSlew   = 16,
    SynthP0     = 17,
    SynthP1     = 18,
    SynthP2     = 19,
    SynthP3     = 20
};
inline constexpr int kNumAutoParams = 21;

inline const char* auto_param_name(int p) noexcept {
    switch (p) {
        case 0:  return "ODE Cutoff";
        case 1:  return "ODE Drive / Q";
        case 2:  return "Dark Memory";
        case 3:  return "PurestDrive";
        case 4:  return "WASM Param 1";
        case 5:  return "WASM Param 2";
        case 6:  return "WASM Param 3";
        case 7:  return "WASM Param 4";
        case 8:  return "Track Volume";
        case 9:  return "Track Pan";
        case 10: return "ENV A Length";
        case 11: return "ENV A Curve";
        case 12: return "ENV B Length";
        case 13: return "ENV B Curve";
        case 14: return "CLOCK LFO Rate";
        case 15: return "CLOCK LFO Morph";
        case 16: return "TURING Slew";
        case 17: return "Synth Param 1";
        case 18: return "Synth Param 2";
        case 19: return "Synth Param 3";
        case 20: return "Synth Param 4";
        default: return "Param";
    }
}

inline bool auto_param_is_bipolar(int ap) noexcept {
    return ap == 9 || ap == 11 || ap == 13 || ap == 15;
}

inline int auto_param_to_mod_dst(int ap) noexcept {
    if (ap >= 0 && ap <= 3) return ap;
    if (ap >= 4 && ap <= 7) return 12 + (ap - 4);
    if (ap >= 10 && ap <= 16) return 5 + (ap - 10);
    if (ap >= 17 && ap <= 20) return 16 + (ap - 17);
    return -1;
}

inline int mod_dst_to_auto_param(int dst) noexcept {
    if (dst >= 0 && dst <= 3) return dst;
    if (dst >= 5 && dst <= 11) return 10 + (dst - 5);
    if (dst >= 12 && dst <= 15) return 4 + (dst - 12);
    if (dst >= 16 && dst <= 19) return 17 + (dst - 16);
    return -1;
}

inline bool mod_dst_is_meta(int d) noexcept { return d >= 5 && d <= 11; }
inline bool mod_dst_is_wasm(int d) noexcept { return d >= 12 && d <= 15; }
inline bool mod_dst_is_synth(int d) noexcept { return d >= 16 && d <= 19; }

inline constexpr int kNumSyncDivs = 10;
inline constexpr float kSyncDivBeats[kNumSyncDivs] = {
    0.25f, 0.3333333f, 0.5f, 1.0f, 1.5f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f
};
inline constexpr const char* kSyncDivLabels[kNumSyncDivs] = {
    "1/16", "1/8T", "1/8", "1/4", "3/8", "1/2", "1 Bar", "2 Bars", "4 Bars", "8 Bars"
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

    void copy_from(const MsegData& src) noexcept {
        const int n = std::clamp(src.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
        for (int i = 0; i < n; ++i) {
            px[i].store(src.px[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            py[i].store(src.py[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            in_dx[i].store(src.in_dx[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            in_dy[i].store(src.in_dy[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            out_dx[i].store(src.out_dx[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            out_dy[i].store(src.out_dy[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
            node_type[i].store(src.node_type[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        curve.store(src.curve.load(std::memory_order_relaxed), std::memory_order_relaxed);
        num_pts.store(n, std::memory_order_release);
    }

    void load_flat(float y) noexcept {
        const float cy = std::clamp(y, 0.0f, 1.0f);
        curve.store(0.0f, std::memory_order_relaxed);
        set_nodes({
            {0.00f, cy, 0.0f, 0.0f, 0.0f, 0.0f, BezierNodeType::Corner},
            {1.00f, cy, 0.0f, 0.0f, 0.0f, 0.0f, BezierNodeType::Corner}
        });
    }

    void load_auto_preset(int preset_id, float cur_y = 0.5f) noexcept {
        curve.store(0.0f, std::memory_order_relaxed);
        switch (preset_id) {
            case 0: // Flat at current knob value
                load_flat(cur_y);
                break;
            case 1: // Smooth Ramp Up (0.08 -> 0.95)
                set_nodes({
                    {0.00f, 0.08f,  0.00f,  0.00f,  0.28f,  0.00f, BezierNodeType::Corner},
                    {0.55f, 0.45f, -0.18f, -0.16f,  0.18f,  0.16f, BezierNodeType::Symmetric},
                    {1.00f, 0.95f, -0.22f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            case 2: // Smooth Ramp Down (0.95 -> 0.08)
                set_nodes({
                    {0.00f, 0.95f,  0.00f,  0.00f,  0.24f,  0.00f, BezierNodeType::Corner},
                    {0.48f, 0.48f, -0.18f,  0.18f,  0.18f, -0.18f, BezierNodeType::Symmetric},
                    {1.00f, 0.08f, -0.24f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            case 3: // Symmetrical Arch (swell & return)
                set_nodes({
                    {0.00f, 0.15f,  0.00f,  0.00f,  0.18f,  0.00f, BezierNodeType::Corner},
                    {0.50f, 0.94f, -0.18f,  0.00f,  0.18f,  0.00f, BezierNodeType::Symmetric},
                    {1.00f, 0.15f, -0.18f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            case 4: // 4-Beat Stepped Escalation
                set_nodes({
                    {0.00f, 0.22f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.24f, 0.22f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.26f, 0.48f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.49f, 0.48f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.51f, 0.72f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.74f, 0.72f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {0.76f, 0.96f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner},
                    {1.00f, 0.96f,  0.00f, 0.00f,  0.00f, 0.00f, BezierNodeType::Corner}
                });
                break;
            case 5: // Bar-End Dub Throw / Drop (quiet -> spike on beat 4!)
                set_nodes({
                    {0.00f, 0.12f,  0.00f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner},
                    {0.70f, 0.14f, -0.10f,  0.00f,  0.05f,  0.00f, BezierNodeType::Corner},
                    {0.78f, 0.95f, -0.04f,  0.00f,  0.08f,  0.00f, BezierNodeType::Smooth},
                    {1.00f, 0.18f, -0.10f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
                });
                break;
            default:
                load_flat(cur_y);
                break;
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
            case 5: // Clean Track Automation Sweep (0 -> 1 linear ramp with smooth knee)
                set_nodes({
                    {0.00f, 0.05f,  0.00f,  0.00f,  0.22f,  0.05f, BezierNodeType::Corner},
                    {0.50f, 0.50f, -0.18f, -0.18f,  0.18f,  0.18f, BezierNodeType::Symmetric},
                    {1.00f, 0.98f, -0.22f,  0.00f,  0.00f,  0.00f, BezierNodeType::Corner}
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

    float step_rt(float block_sec, double bpm, bool triggered, float meta_len, float meta_curve,
                  float auto_len_ms = -1.0f, float auto_curve_override = 2.0f) noexcept {
        const bool is_loop = loop.load(std::memory_order_relaxed);
        const bool is_sync = sync.load(std::memory_order_relaxed);
        const int div_idx = std::clamp(sync_div_idx.load(std::memory_order_relaxed), 0, kNumSyncDivs - 1);
        const float base_ms = (auto_len_ms > 0.0f)
            ? auto_len_ms
            : (is_sync
                ? static_cast<float>((60000.0 / std::max(20.0, bpm)) * static_cast<double>(kSyncDivBeats[div_idx]))
                : length_ms.load(std::memory_order_relaxed));

        const float base_crv = (auto_curve_override <= 1.5f)
            ? auto_curve_override
            : curve.load(std::memory_order_relaxed);
        const float eff_ms = std::clamp(base_ms * std::pow(6.0f, meta_len), 8.0f, 32000.0f);
        const float eff_crv = std::clamp(base_crv + meta_curve, -1.0f, 1.0f);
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
// AutoLane: Independent Renoise-Style Per-Pattern Cubic Bezier Automation Lane
// Runs completely in parallel with Note Envelopes (ENV A / ENV B) and LFOs!
// ============================================================================
struct AutoLane {
    std::atomic<bool> enabled{false};
    MsegData mseg;

    AutoLane() noexcept {
        mseg.load_flat(0.5f);
    }

    void copy_from(const AutoLane& other) noexcept {
        mseg.copy_from(other.mseg);
        enabled.store(other.enabled.load(std::memory_order_relaxed), std::memory_order_release);
    }

    void clear(float flat_y = 0.5f) noexcept {
        enabled.store(false, std::memory_order_release);
        mseg.load_flat(flat_y);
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
        m_vactrol.set_makeup_gain_db(6.5f);

        m_purest_drive.init(m_sample_rate);
        m_purest_drive.set_parameter(0, m_purest_drive_amt.load(std::memory_order_relaxed));

        m_smooth_cutoff = m_cutoff_hz.load(std::memory_order_relaxed);
        m_smooth_drive = m_drive.load(std::memory_order_relaxed);
        m_smooth_pdrv = m_purest_drive_amt.load(std::memory_order_relaxed);
        m_smooth_out_gain = 1.0f;
        m_lpg_strike_env = 0.0f;
        m_lpg_strike_decay = std::exp(-1.0f / (0.0085f * sr)); // Crisp 8.5 ms West-Coast Buchla strike impulse!
        m_lpg_sc_env_l = 0.0f;
        m_lpg_sc_env_r = 0.0f;
        m_lpg_sc_slow_l = 0.0f;
        m_lpg_sc_slow_r = 0.0f;
        m_lpg_sc_att_coeff = 1.0f - std::exp(-1.0f / (0.0015f * sr));
        m_lpg_sc_rel_coeff = 1.0f - std::exp(-1.0f / (0.018f * sr));
        m_lpg_sc_slow_coeff = 1.0f - std::exp(-1.0f / (0.090f * sr));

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
        m_lpg_strike_env = 0.0f;
        m_lpg_sc_env_l = 0.0f;
        m_lpg_sc_env_r = 0.0f;
        m_lpg_sc_slow_l = 0.0f;
        m_lpg_sc_slow_r = 0.0f;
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

    // Renoise-Style Independent Per-Pattern Parameter Automation (P1..P8 x 10 Params)
    AutoLane& auto_lane(int pat_idx, int auto_param) noexcept {
        const int p = std::clamp(pat_idx, 0, kNumAutoPatterns - 1);
        const int a = std::clamp(auto_param, 0, kNumAutoParams - 1);
        return m_auto_lanes[p][a];
    }
    const AutoLane& auto_lane(int pat_idx, int auto_param) const noexcept {
        const int p = std::clamp(pat_idx, 0, kNumAutoPatterns - 1);
        const int a = std::clamp(auto_param, 0, kNumAutoParams - 1);
        return m_auto_lanes[p][a];
    }
    [[nodiscard]] bool has_auto_in_pattern(int pat_idx, int auto_param) const noexcept {
        const int p = std::clamp(pat_idx, 0, kNumAutoPatterns - 1);
        const int a = std::clamp(auto_param, 0, kNumAutoParams - 1);
        return m_auto_lanes[p][a].enabled.load(std::memory_order_relaxed);
    }
    [[nodiscard]] int count_auto_in_pattern(int pat_idx) const noexcept {
        const int p = std::clamp(pat_idx, 0, kNumAutoPatterns - 1);
        int cnt = 0;
        for (int a = 0; a < kNumAutoParams; ++a) {
            if (m_auto_lanes[p][a].enabled.load(std::memory_order_relaxed)) ++cnt;
        }
        return cnt;
    }
    void clone_auto_pattern(int src_pat, int dst_pat) noexcept {
        const int sp = std::clamp(src_pat, 0, kNumAutoPatterns - 1);
        const int dp = std::clamp(dst_pat, 0, kNumAutoPatterns - 1);
        if (sp == dp) return;
        for (int a = 0; a < kNumAutoParams; ++a) {
            m_auto_lanes[dp][a].copy_from(m_auto_lanes[sp][a]);
        }
    }
    void clear_auto_pattern(int pat_idx) noexcept {
        const int p = std::clamp(pat_idx, 0, kNumAutoPatterns - 1);
        for (int a = 0; a < kNumAutoParams; ++a) {
            m_auto_lanes[p][a].clear(a == static_cast<int>(AutoParam::TrackVol) ? 1.0f : 0.5f);
        }
    }
    void clear_all_automation() noexcept {
        for (int p = 0; p < kNumAutoPatterns; ++p) clear_auto_pattern(p);
    }
    void shift_auto_patterns_after_delete(int del_pat, int old_count) noexcept {
        const int dp = std::clamp(del_pat, 0, kNumAutoPatterns - 1);
        const int lim = std::clamp(old_count, 1, kNumAutoPatterns);
        for (int p = dp; p < lim - 1; ++p) {
            clone_auto_pattern(p + 1, p);
        }
        if (lim - 1 >= dp) clear_auto_pattern(lim - 1);
    }

    [[nodiscard]] float auto_playhead_phase() const noexcept { return m_tel_auto_phase.load(std::memory_order_relaxed); }
    [[nodiscard]] int auto_active_pattern() const noexcept { return m_tel_auto_pat.load(std::memory_order_relaxed); }
    [[nodiscard]] bool is_auto_param_live(int ap) const noexcept {
        return (ap >= 0 && ap < kNumAutoParams) ? m_tel_auto_live[ap].load(std::memory_order_relaxed) : false;
    }
    [[nodiscard]] float live_auto_param_val(int ap) const noexcept {
        return (ap >= 0 && ap < kNumAutoParams) ? m_tel_auto_val[ap].load(std::memory_order_relaxed) : 0.5f;
    }
    [[nodiscard]] bool is_auto_wasm_active(int wp) const noexcept {
        return (wp >= 0 && wp < 4) ? m_tel_auto_live[4 + wp].load(std::memory_order_relaxed) : false;
    }
    [[nodiscard]] float auto_wasm_val(int wp) const noexcept {
        return (wp >= 0 && wp < 4) ? m_tel_auto_val[4 + wp].load(std::memory_order_relaxed) : 0.0f;
    }
    [[nodiscard]] bool is_auto_synth_active(int sp) const noexcept {
        return (sp >= 0 && sp < 4) ? m_tel_auto_live[17 + sp].load(std::memory_order_relaxed) : false;
    }
    [[nodiscard]] float auto_synth_val(int sp) const noexcept {
        return (sp >= 0 && sp < 4) ? m_tel_auto_val[17 + sp].load(std::memory_order_relaxed) : 0.0f;
    }
    [[nodiscard]] bool is_auto_vol_active() const noexcept { return m_tel_auto_live[8].load(std::memory_order_relaxed); }
    [[nodiscard]] float auto_vol_val() const noexcept { return m_tel_auto_val[8].load(std::memory_order_relaxed); }
    [[nodiscard]] bool is_auto_pan_active() const noexcept { return m_tel_auto_live[9].load(std::memory_order_relaxed); }
    [[nodiscard]] float auto_pan_val() const noexcept { return m_tel_auto_val[9].load(std::memory_order_relaxed); }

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
    [[nodiscard]] float wasm_mod_offset(int param_idx) const noexcept {
        return (param_idx >= 0 && param_idx < 4) ? m_tel_wasm_mod[param_idx].load(std::memory_order_relaxed) : 0.0f;
    }
    [[nodiscard]] float synth_mod_offset(int param_idx) const noexcept {
        return (param_idx >= 0 && param_idx < 4) ? m_tel_synth_mod[param_idx].load(std::memory_order_relaxed) : 0.0f;
    }
    [[nodiscard]] float sfz_fx_mod_offset(int chain_idx, int param_slot) const noexcept {
        if (chain_idx < 0 || chain_idx >= kNumSfzFxChains || param_slot < 0 || param_slot >= kSfzFxModStride) return 0.0f;
        return m_tel_sfz_fx_mod[static_cast<size_t>(chain_idx * kSfzFxModStride + param_slot)].load(std::memory_order_relaxed);
    }

    // Per-Envelope SFZ Trigger Bus Filter (-1 = Any hit on track, 0 = Main/Dry, 1..4 = FX Chain 1..4)
    void set_env_a_trig_bus(int bus) noexcept { m_env_a_trig_bus.store(std::clamp(bus, -1, 4), std::memory_order_relaxed); }
    [[nodiscard]] int env_a_trig_bus() const noexcept { return m_env_a_trig_bus.load(std::memory_order_relaxed); }
    void set_env_b_trig_bus(int bus) noexcept { m_env_b_trig_bus.store(std::clamp(bus, -1, 4), std::memory_order_relaxed); }
    [[nodiscard]] int env_b_trig_bus() const noexcept { return m_env_b_trig_bus.load(std::memory_order_relaxed); }

    static constexpr uint32_t kModSubBlock = 32;
    static constexpr size_t kMaxPrestepSlices = 128;

    struct PrestepModSlice {
        uint32_t n_samples{0};
        bool any_triggered{false};
        float sub_base_fc{2400.0f};
        float sub_base_drv{0.25f};
        float sub_base_mem{0.45f};
        float sub_base_pdrv{0.15f};
        float dst[kNumModDests]{};
        float chaos_out{0.0f};
    };

    // Zero-Latency Sub-Block Modulator Pre-Stepping (called by GrooveSynthEngine::render_stereo at exact
    // sample-accurate note/bus trigger boundaries!). LiquidOdeLpgInsert::process_stereo consumes these exact
    // cached slices in the same audio block — ZERO latency, ZERO double-stepping, 100% phase-locked!
    void pre_step_mod_slice(uint32_t frames, const uint64_t* sfz_bus_trigs, float cur_amp_val,
                            size_t* out_first_idx = nullptr, size_t* out_count = nullptr) noexcept {
        if (out_first_idx) *out_first_idx = m_prestep_count;
        if (out_count) *out_count = 0;
        if (frames == 0) return;

        bool trig_any = false;
        if (m_seq) {
            const uint64_t tc = m_seq->trigger_counter();
            if (tc != m_seen_trig_counter) { m_seen_trig_counter = tc; trig_any = true; }
        }
        bool bus_changed[5]{false, false, false, false, false};
        if (sfz_bus_trigs) {
            for (int b = 0; b < 5; ++b) {
                if (sfz_bus_trigs[b] != m_seen_sfz_bus_trig[static_cast<size_t>(b)]) {
                    m_seen_sfz_bus_trig[static_cast<size_t>(b)] = sfz_bus_trigs[b];
                    bus_changed[b] = true;
                }
            }
        }
        const int bus_a = m_env_a_trig_bus.load(std::memory_order_relaxed);
        const int bus_b = m_env_b_trig_bus.load(std::memory_order_relaxed);
        const bool trig_a = (bus_a >= 0 && bus_a < 5 && sfz_bus_trigs) ? bus_changed[bus_a] : trig_any;
        const bool trig_b = (bus_b >= 0 && bus_b < 5 && sfz_bus_trigs) ? bus_changed[bus_b] : trig_any;

        if (trig_any && m_lfo_key_reset.load(std::memory_order_relaxed)) {
            m_lfo_phase = 0.0;
        }

        const size_t needed_slices = (static_cast<size_t>(frames) + kModSubBlock - 1u) / kModSubBlock;
        if (m_prestep_count + needed_slices > kMaxPrestepSlices) {
            m_prestep_count = 0;
            m_prestep_sample_accum = 0;
        }
        const size_t start_idx = m_prestep_count;
        uint32_t offset = 0;
        while (offset < frames) {
            const uint32_t sub_n = std::min(kModSubBlock, frames - offset);
            PrestepModSlice tmp{};
            step_one_mod_subblock(sub_n, m_prestep_sample_accum, cur_amp_val,
                                  (offset == 0) && trig_any,
                                  (offset == 0) && trig_a,
                                  (offset == 0) && trig_b,
                                  tmp);
            m_prestep_sample_accum += sub_n;
            if (m_prestep_count < kMaxPrestepSlices) {
                m_prestep_buf[m_prestep_count++] = tmp;
            }
            offset += sub_n;
        }
        if (out_first_idx) *out_first_idx = start_idx;
        if (out_count) *out_count = m_prestep_count - start_idx;
    }

    [[nodiscard]] const PrestepModSlice& prestep_slice(size_t idx) const noexcept {
        return m_prestep_buf[std::min(idx, kMaxPrestepSlices - 1)];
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
        if (!left || !right || frames == 0) {
            m_prestep_count = 0;
            m_prestep_sample_accum = 0;
            return;
        }
        audio_core::platform::ScopedNoDenormals no_denormals;

        const float sr = static_cast<float>(m_sample_rate);
        const int cur_mode = m_mode.load(std::memory_order_relaxed);
        const float c = m_smooth_coeff;

        // Track last sub-block values for UI scopes
        float last_all_dst_mods[kNumModDests]{};
        float last_chaos_out_val = m_last_chaos_out;

        // 32-sample sub-block control rate (0.67 ms = 1500 Hz!):
        // If GrooveSynthEngine already pre-stepped exact sample-accurate trigger slices for this block,
        // consume them 1:1 with ZERO double-stepping! Otherwise (Sample tracks / bypassed synth), step live.
        static constexpr uint32_t kSubBlock = kModSubBlock;
        std::array<float, kSubBlock> sc_l{};
        std::array<float, kSubBlock> sc_r{};

        const bool use_prestep = (m_prestep_count > 0);
        size_t pre_idx = 0;
        float live_amp_val = 0.0f;
        bool live_block_trig = false;
        if (!use_prestep && m_seq) {
            live_amp_val = m_seq->amp_env_level();
            const uint64_t tc = m_seq->trigger_counter();
            if (tc != m_seen_trig_counter) { m_seen_trig_counter = tc; live_block_trig = true; }
            if (live_block_trig && m_lfo_key_reset.load(std::memory_order_relaxed)) {
                m_lfo_phase = 0.0;
            }
        }

        uint32_t offset = 0;
        while (offset < frames) {
            PrestepModSlice slice{};
            if (use_prestep && pre_idx < m_prestep_count) {
                slice = m_prestep_buf[pre_idx++];
                if (slice.n_samples == 0) continue;
                if (offset + slice.n_samples > frames) slice.n_samples = frames - offset;
            } else {
                const uint32_t sub_n = std::min(kSubBlock, frames - offset);
                const bool trig0 = (offset == 0) && live_block_trig;
                step_one_mod_subblock(sub_n, offset, live_amp_val, trig0, trig0, trig0, slice);
            }

            const uint32_t sub_n = slice.n_samples;
            const bool sub_triggered = slice.any_triggered;
            audio_core::Sample* sub_l = left + offset;
            audio_core::Sample* sub_r = right + offset;
            last_chaos_out_val = slice.chaos_out;

            const float target_fc = std::clamp(slice.sub_base_fc * std::pow(2.0f, slice.dst[0] * 4.0f), 40.0f, sr * 0.44f);
            const float target_drv = std::clamp(slice.sub_base_drv + slice.dst[1], 0.0f, 1.0f);
            const float target_mem = std::clamp(slice.sub_base_mem + slice.dst[2], 0.0f, 1.0f);
            const float target_pdrv = std::clamp(slice.sub_base_pdrv + slice.dst[3], 0.0f, 1.0f);
            const float target_gain = std::clamp(1.0f + slice.dst[4], 0.0f, 2.0f);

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
                // Calibrate Peak Reduction at 0.50 -> drive*1.6 = sc * 4.32, so sc in [0.03 .. 0.25]
                // drives CdS conductance smoothly through [0.10 .. 0.96] WITHOUT clipping flat at 20 kHz!
                m_vactrol.set_peak_reduction(0.50f);
                m_vactrol.set_lpg_resonance(std::clamp(0.18f + m_smooth_drive * 0.75f, 0.0f, 0.93f));
                m_vactrol.set_memory_depth(target_mem);

                // Authentic West-Coast Buchla 292 Strike ("Ping") LED Excitation:
                // Every note hit pings the Vactrol LED with a crisp 8.5 ms impulse scaled by Cutoff/Strike
                // + velocity, plus a subtle transient-flux follower so drum loops ping it organically too!
                const float strike_peak_lum = 0.14f + 0.88f * (fc_norm * fc_norm * 0.65f + fc_norm * 0.35f);
                if (sub_triggered) {
                    const float vel = m_seq ? std::clamp(m_seq->last_velocity(), 0.25f, 1.0f) : 0.9f;
                    m_lpg_strike_env = std::max(m_lpg_strike_env, (strike_peak_lum * vel) / 4.32f);
                }

                for (uint32_t i = 0; i < sub_n; ++i) {
                    const float al = std::abs(sub_l[i]);
                    const float ar = std::abs(sub_r[i]);
                    m_lpg_sc_env_l += ((al > m_lpg_sc_env_l) ? m_lpg_sc_att_coeff : m_lpg_sc_rel_coeff) * (al - m_lpg_sc_env_l);
                    m_lpg_sc_env_r += ((ar > m_lpg_sc_env_r) ? m_lpg_sc_att_coeff : m_lpg_sc_rel_coeff) * (ar - m_lpg_sc_env_r);
                    m_lpg_sc_slow_l += m_lpg_sc_slow_coeff * (al - m_lpg_sc_slow_l);
                    m_lpg_sc_slow_r += m_lpg_sc_slow_coeff * (ar - m_lpg_sc_slow_r);
                    const float trans_l = std::max(0.0f, m_lpg_sc_env_l - m_lpg_sc_slow_l * 0.85f) * (strike_peak_lum / 4.32f) * 1.4f;
                    const float trans_r = std::max(0.0f, m_lpg_sc_env_r - m_lpg_sc_slow_r * 0.85f) * (strike_peak_lum / 4.32f) * 1.4f;
                    sc_l[i] = std::min(0.28f, std::max(m_lpg_strike_env, trans_l));
                    sc_r[i] = std::min(0.28f, std::max(m_lpg_strike_env, trans_r));
                    m_lpg_strike_env *= m_lpg_strike_decay;
                }
                m_vactrol.process_stereo(sub_l, sub_r, sub_n, sc_l.data(), sc_r.data());
                m_last_vactrol_cond = std::clamp(m_vactrol.conductance_l(), 0.0f, 1.0f);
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

            for (int d = 0; d < kNumModDests; ++d) {
                last_all_dst_mods[d] = slice.dst[d];
            }

            offset += sub_n;
        }

        m_prestep_count = 0;
        m_prestep_sample_accum = 0;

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
    [[nodiscard]] float eval_dest_rt(int target_dst, const float srcs[kNumModSources]) const noexcept {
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
    }

    void step_one_mod_subblock(uint32_t sub_n, uint64_t blk_offset, float amp_val,
                               bool trig_any, bool trig_a, bool trig_b,
                               PrestepModSlice& out) noexcept {
        const float sr = static_cast<float>(std::max(1u, m_sample_rate));
        const float sub_sec = static_cast<float>(sub_n) / sr;
        const double bpm = m_clock ? m_clock->bpm() : 120.0;
        const double spb = m_clock ? std::max(1.0, m_clock->samples_per_beat())
                                   : (static_cast<double>(m_sample_rate) * 60.0 / std::max(20.0, bpm));
        const bool clk_playing = m_clock ? m_clock->is_playing() : false;
        const uint64_t cur_pos = m_clock ? m_clock->sample_position() : 0;
        const uint32_t cur_pat = m_seq
            ? std::min<uint32_t>(m_seq->effective_pattern_index(), static_cast<uint32_t>(kNumAutoPatterns - 1))
            : 0u;
        const uint32_t pat_steps = m_seq ? std::max<uint32_t>(1u, m_seq->effective_pattern(cur_pat).num_steps) : 16u;
        const double pat_beats = static_cast<double>(pat_steps) / 4.0;
        m_tel_auto_pat.store(static_cast<int>(cur_pat), std::memory_order_relaxed);

        float prev_src[kNumModSources] = {
            amp_val, m_env_a.rt_out, m_env_b.rt_out, m_last_lfo_val, m_last_chaos_out, m_last_vactrol_cond
        };

        // Pass 0: Independent Per-Pattern Parameter Automation
        double pat_phase_d = 0.0;
        if (clk_playing && pat_beats > 0.0) {
            const double sub_beats = static_cast<double>(cur_pos + blk_offset) / spb;
            pat_phase_d = std::fmod(sub_beats, pat_beats) / pat_beats;
            if (pat_phase_d < 0.0) pat_phase_d += 1.0;
        }
        const float pat_phase = static_cast<float>(std::clamp(pat_phase_d, 0.0, 1.0));
        m_tel_auto_phase.store(pat_phase, std::memory_order_relaxed);

        float sub_base_fc = m_cutoff_hz.load(std::memory_order_relaxed);
        float sub_base_drv = m_drive.load(std::memory_order_relaxed);
        float sub_base_mem = m_memory.load(std::memory_order_relaxed);
        float sub_base_pdrv = m_purest_drive_amt.load(std::memory_order_relaxed);
        float auto_ea_len_ms = -1.0f, auto_ea_crv = 2.0f;
        float auto_eb_len_ms = -1.0f, auto_eb_crv = 2.0f;
        double auto_lfo_hz = -1.0;
        float auto_lfo_mrph = 2.0f;
        float auto_chaos_slew_ms = -1.0f;

        for (int ap = 0; ap < kNumAutoParams; ++ap) {
            auto& lane = m_auto_lanes[cur_pat][ap];
            if (lane.enabled.load(std::memory_order_acquire)) {
                const float av = lane.mseg.eval_bezier_raw(pat_phase);
                lane.mseg.tel_phase.store(pat_phase, std::memory_order_relaxed);
                lane.mseg.tel_out.store(av, std::memory_order_relaxed);
                m_tel_auto_live[ap].store(true, std::memory_order_relaxed);
                m_tel_auto_val[ap].store(av, std::memory_order_relaxed);
                switch (ap) {
                    case 0:  sub_base_fc = 40.0f * std::pow(16000.0f / 40.0f, av); break;
                    case 1:  sub_base_drv = av; break;
                    case 2:  sub_base_mem = av; break;
                    case 3:  sub_base_pdrv = av; break;
                    case 10: auto_ea_len_ms = 15.0f * std::pow(5000.0f / 15.0f, av); break;
                    case 11: auto_ea_crv = av * 2.0f - 1.0f; break;
                    case 12: auto_eb_len_ms = 15.0f * std::pow(5000.0f / 15.0f, av); break;
                    case 13: auto_eb_crv = av * 2.0f - 1.0f; break;
                    case 14: auto_lfo_hz = 0.05 * std::pow(25.0 / 0.05, static_cast<double>(av)); break;
                    case 15: auto_lfo_mrph = av * 2.0f - 1.0f; break;
                    case 16: auto_chaos_slew_ms = av * 400.0f; break;
                    default: break;
                }
            } else {
                m_tel_auto_live[ap].store(false, std::memory_order_relaxed);
            }
        }

        // Pass 1: Cross-Modulation / Meta-Modulation
        const float meta_ea_len = eval_dest_rt(static_cast<int>(ModDst::EnvALength), prev_src);
        const float meta_ea_crv = eval_dest_rt(static_cast<int>(ModDst::EnvACurve), prev_src);
        const float meta_eb_len = eval_dest_rt(static_cast<int>(ModDst::EnvBLength), prev_src);
        const float meta_eb_crv = eval_dest_rt(static_cast<int>(ModDst::EnvBCurve), prev_src);
        const float meta_l_rate = eval_dest_rt(static_cast<int>(ModDst::LfoRate), prev_src);
        const float meta_l_mrph = eval_dest_rt(static_cast<int>(ModDst::LfoMorph), prev_src);
        const float meta_c_slew = eval_dest_rt(static_cast<int>(ModDst::ChaosSlew), prev_src);

        // Step ENV A & ENV B (with optional per-bus SFZ trigger isolation!)
        const float out_ea = m_env_a.step_rt(sub_sec, bpm, trig_a, meta_ea_len, meta_ea_crv, auto_ea_len_ms, auto_ea_crv);
        const float out_eb = m_env_b.step_rt(sub_sec, bpm, trig_b, meta_eb_len, meta_eb_crv, auto_eb_len_ms, auto_eb_crv);

        // Step Clock LFO
        const bool l_sync = m_lfo_sync.load(std::memory_order_relaxed);
        const int l_div = m_lfo_div_idx.load(std::memory_order_relaxed);
        const double base_hz = (auto_lfo_hz > 0.0)
            ? auto_lfo_hz
            : (l_sync
                ? ((bpm / 60.0) / static_cast<double>(kSyncDivBeats[l_div]))
                : static_cast<double>(m_lfo_rate_hz.load(std::memory_order_relaxed)));
        const double eff_lfo_hz = std::clamp(base_hz * std::pow(4.0, static_cast<double>(meta_l_rate)), 0.02, 40.0);
        m_tel_eff_lfo_hz.store(static_cast<float>(eff_lfo_hz), std::memory_order_relaxed);
        m_lfo_phase += eff_lfo_hz * static_cast<double>(sub_sec);
        m_lfo_phase -= std::floor(m_lfo_phase);

        const float base_lfo_mrph = (auto_lfo_mrph <= 1.5f)
            ? auto_lfo_mrph : m_lfo_morph.load(std::memory_order_relaxed);
        const float eff_morph = std::clamp(base_lfo_mrph + meta_l_mrph, -1.0f, 1.0f);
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
        const float base_slew_ms = (auto_chaos_slew_ms >= 0.0f)
            ? auto_chaos_slew_ms : m_chaos_slew_ms.load(std::memory_order_relaxed);
        const float eff_slew_ms = std::clamp(base_slew_ms * std::pow(4.0f, meta_c_slew), 0.0f, 800.0f);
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

        float cur_src[kNumModSources] = {
            amp_val, out_ea, out_eb, lfo_val, chaos_out, m_last_vactrol_cond
        };
        for (int s = 0; s < kNumModSources; ++s) {
            m_tel_src[s].store(cur_src[s], std::memory_order_relaxed);
        }

        out.n_samples = sub_n;
        out.any_triggered = trig_any;
        out.sub_base_fc = sub_base_fc;
        out.sub_base_drv = sub_base_drv;
        out.sub_base_mem = sub_base_mem;
        out.sub_base_pdrv = sub_base_pdrv;
        out.chaos_out = chaos_out;

        out.dst[0] = eval_dest_rt(0, cur_src);
        out.dst[1] = eval_dest_rt(1, cur_src);
        out.dst[2] = eval_dest_rt(2, cur_src);
        out.dst[3] = eval_dest_rt(3, cur_src);
        out.dst[4] = eval_dest_rt(4, cur_src);
        out.dst[5] = meta_ea_len;
        out.dst[6] = meta_ea_crv;
        out.dst[7] = meta_eb_len;
        out.dst[8] = meta_eb_crv;
        out.dst[9] = meta_l_rate;
        out.dst[10] = meta_l_mrph;
        out.dst[11] = meta_c_slew;
        for (int d = 12; d < kNumModDests; ++d) {
            out.dst[d] = eval_dest_rt(d, cur_src);
        }

        for (int p = 0; p < 4; ++p) {
            m_tel_wasm_mod[p].store(out.dst[12 + p], std::memory_order_relaxed);
            m_tel_synth_mod[p].store(out.dst[16 + p], std::memory_order_relaxed);
        }
        for (int k = 0; k < kNumSfzFxChains * kSfzFxModStride; ++k) {
            m_tel_sfz_fx_mod[static_cast<size_t>(k)].store(out.dst[kSfzFxModBase + k], std::memory_order_relaxed);
        }
    }
    const audio_core::sequencer::StepSequencer* m_seq{nullptr};
    const audio_core::clock::TimelineClock* m_clock{nullptr};

    uint32_t m_sample_rate{48000};
    float m_smooth_coeff{0.004f};
    float m_smooth_cutoff{2400.0f};
    float m_smooth_drive{0.25f};
    float m_smooth_pdrv{0.15f};
    float m_smooth_out_gain{1.0f};
    float m_lpg_strike_env{0.0f};
    float m_lpg_strike_decay{0.997f};
    float m_lpg_sc_env_l{0.0f};
    float m_lpg_sc_env_r{0.0f};
    float m_lpg_sc_slow_l{0.0f};
    float m_lpg_sc_slow_r{0.0f};
    float m_lpg_sc_att_coeff{0.01f};
    float m_lpg_sc_rel_coeff{0.001f};
    float m_lpg_sc_slow_coeff{0.0002f};

    std::atomic<int> m_mode{1};
    std::atomic<float> m_cutoff_hz{2400.0f};
    std::atomic<float> m_drive{0.25f};
    std::atomic<float> m_memory{0.45f};
    std::atomic<float> m_purest_drive_amt{0.15f};

    MsegData m_env_a;
    MsegData m_env_b;
    std::array<std::array<AutoLane, kNumAutoParams>, kNumAutoPatterns> m_auto_lanes{};
    std::atomic<float> m_tel_auto_phase{0.0f};
    std::atomic<int> m_tel_auto_pat{0};
    std::array<std::atomic<bool>, kNumAutoParams> m_tel_auto_live{};
    std::array<std::atomic<float>, kNumAutoParams> m_tel_auto_val{};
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
    std::array<std::atomic<float>, 4> m_tel_wasm_mod{};
    std::array<std::atomic<float>, 4> m_tel_synth_mod{};
    std::array<std::atomic<float>, kNumSfzFxChains * kSfzFxModStride> m_tel_sfz_fx_mod{};

    // Per-Envelope SFZ Trigger Bus Isolation & Zero-Latency Pre-Step Cache
    std::atomic<int> m_env_a_trig_bus{-1};
    std::atomic<int> m_env_b_trig_bus{-1};
    std::array<uint64_t, 5> m_seen_sfz_bus_trig{};
    std::array<PrestepModSlice, kMaxPrestepSlices> m_prestep_buf{};
    size_t m_prestep_count{0};
    uint64_t m_prestep_sample_accum{0};

    audio_core::dsp::LiquidMultimodeFilter m_filter_l;
    audio_core::dsp::LiquidMultimodeFilter m_filter_r;
    audio_core::dsp::LiquidVactrol m_vactrol;
    audio_core::dsp::PurestDrive m_purest_drive;
};

// ============================================================================
// WasmFxBridge: Lock-Free, Single-Writer RT Sovereign WASM3 FX Insert Adapter
// - UI writes base params to atomics (never touches IM3Runtime on UI thread!)
// - Audio thread combines base + channel Modulator offsets (ENV A/B/LFO/Chaos/Vactrol)
//   and runs sandboxed .wasm DSP with Gas Limit Watchdog & NaN/Inf protection!
// ============================================================================
class WasmFxBridge : public audio_core::IProcessor {
public:
    static constexpr int kMaxParams = 40;

    bool load_plugin(const std::string& filepath, uint32_t sample_rate) {
        auto plug = std::make_unique<audio_core::WasmDspPlugin>();
        if (!plug->load_from_file(filepath)) return false;
        plug->set_gas_limit_per_frame(12000.0);
        if (!plug->init(sample_rate)) return false;

        const uint32_t n = std::min<uint32_t>(plug->get_num_parameters(), static_cast<uint32_t>(kMaxParams));
        m_num_params = static_cast<int>(n);
        m_pushed_valid.fill(false);
        for (int i = 0; i < m_num_params; ++i) {
            std::string pname = plug->get_parameter_name(static_cast<uint32_t>(i));
            m_param_names[i] = pname.empty() ? ("Param " + std::to_string(i + 1)) : std::move(pname);
            const float def_v = std::clamp(plug->get_parameter(static_cast<uint32_t>(i)), 0.0f, 1.0f);
            m_base_params[i].store(def_v, std::memory_order_relaxed);
            m_eff_params[i].store(def_v, std::memory_order_relaxed);
            m_pushed_params[i] = def_v;
            m_pushed_valid[i] = true;
        }
        m_filepath = filepath;
        m_plugin_name = std::filesystem::path(filepath).stem().string();
        m_plugin = std::move(plug);
        m_sample_rate = sample_rate;
        return true;
    }

    void bind_mod_source(const LiquidOdeLpgInsert* mod_src) noexcept {
        m_mod_source = mod_src;
    }

    void init(uint32_t sample_rate) noexcept override {
        m_sample_rate = (sample_rate > 0) ? sample_rate : 48000;
        if (m_plugin && m_plugin->is_loaded()) {
            m_plugin->init(m_sample_rate);
        }
    }

    void reset() noexcept override {
        if (m_plugin) m_plugin->clear_fault();
    }

    [[nodiscard]] const char* name() const noexcept override { return m_plugin_name.c_str(); }
    [[nodiscard]] const std::string& plugin_name() const noexcept { return m_plugin_name; }
    [[nodiscard]] const std::string& filepath() const noexcept { return m_filepath; }
    [[nodiscard]] int num_params() const noexcept { return m_num_params; }
    [[nodiscard]] const std::string& param_label(int idx) const noexcept {
        static const std::string kEmpty;
        return (idx >= 0 && idx < m_num_params) ? m_param_names[idx] : kEmpty;
    }

    void set_bypassed(bool byp) noexcept { m_bypassed.store(byp, std::memory_order_relaxed); }
    [[nodiscard]] bool is_bypassed() const noexcept { return m_bypassed.load(std::memory_order_relaxed); }

    void set_parameter(uint32_t index, float value) noexcept override {
        if (index < static_cast<uint32_t>(kMaxParams)) {
            m_base_params[index].store(std::clamp(value, 0.0f, 1.0f), std::memory_order_relaxed);
        }
    }

    [[nodiscard]] float get_parameter(uint32_t index) const noexcept override {
        return (index < static_cast<uint32_t>(kMaxParams))
            ? m_base_params[index].load(std::memory_order_relaxed) : 0.0f;
    }

    [[nodiscard]] float eff_parameter(int index) const noexcept {
        return (index >= 0 && index < kMaxParams)
            ? m_eff_params[index].load(std::memory_order_relaxed) : 0.0f;
    }

    [[nodiscard]] uint32_t parameter_count() const noexcept override {
        return static_cast<uint32_t>(m_num_params);
    }

    [[nodiscard]] const char* parameter_name(uint32_t index) const noexcept override {
        return (index < static_cast<uint32_t>(m_num_params)) ? m_param_names[index].c_str() : "";
    }

    [[nodiscard]] bool has_fault() const noexcept override {
        return m_has_fault.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t trap_count() const noexcept {
        return m_trap_count.load(std::memory_order_relaxed);
    }

    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0) return;
        if (!m_plugin || !m_plugin->is_loaded() || m_bypassed.load(std::memory_order_relaxed)) return;
        audio_core::platform::ScopedNoDenormals no_denormals;

        // Single-writer RT parameter update: Pattern Automation base + live cross-modulation on top!
        // Only push across WASM boundary when value actually changed (0 overhead for 37-param ConsoleX steady state!)
        for (int p = 0; p < m_num_params; ++p) {
            const float base = (p < 4 && m_mod_source && m_mod_source->is_auto_wasm_active(p))
                ? m_mod_source->auto_wasm_val(p)
                : m_base_params[p].load(std::memory_order_relaxed);
            const float mod = (p < 4 && m_mod_source) ? m_mod_source->wasm_mod_offset(p) : 0.0f;
            const float eff = std::clamp(base + mod, 0.0f, 1.0f);
            m_eff_params[p].store(eff, std::memory_order_relaxed);
            if (!m_pushed_valid[p] || std::abs(eff - m_pushed_params[p]) > 1e-6f) {
                m_plugin->set_parameter(static_cast<uint32_t>(p), eff);
                m_pushed_params[p] = eff;
                m_pushed_valid[p] = true;
            }
        }

        m_plugin->process_stereo(left, right, left, right, frames);

        const bool fault = m_plugin->has_fault();
        m_has_fault.store(fault, std::memory_order_relaxed);
        m_trap_count.store(m_plugin->trap_count(), std::memory_order_relaxed);

        for (uint32_t i = 0; i < frames; ++i) {
            if (!std::isfinite(left[i])) left[i] = 0.0f;
            if (!std::isfinite(right[i])) right[i] = 0.0f;
        }
    }

    // Explicit-modulation RT entry point (used by Internal SFZ FX Chains 1..4 so ENV A/B/LFO/Chaos
    // modulate each chain's WASM3 plugin at 0ms sub-block resolution without colliding with Track WASM FX!)
    void process_stereo_with_mods(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames,
                                  const float* mod_offsets, int num_mods) noexcept {
        if (!left || !right || frames == 0) return;
        if (!m_plugin || !m_plugin->is_loaded() || m_bypassed.load(std::memory_order_relaxed)) return;
        audio_core::platform::ScopedNoDenormals no_denormals;

        for (int p = 0; p < m_num_params; ++p) {
            const float base = m_base_params[p].load(std::memory_order_relaxed);
            const float mod = (mod_offsets && p < num_mods) ? mod_offsets[p] : 0.0f;
            const float eff = std::clamp(base + mod, 0.0f, 1.0f);
            m_eff_params[p].store(eff, std::memory_order_relaxed);
            if (!m_pushed_valid[p] || std::abs(eff - m_pushed_params[p]) > 1e-6f) {
                m_plugin->set_parameter(static_cast<uint32_t>(p), eff);
                m_pushed_params[p] = eff;
                m_pushed_valid[p] = true;
            }
        }

        m_plugin->process_stereo(left, right, left, right, frames);

        const bool fault = m_plugin->has_fault();
        m_has_fault.store(fault, std::memory_order_relaxed);
        m_trap_count.store(m_plugin->trap_count(), std::memory_order_relaxed);

        for (uint32_t i = 0; i < frames; ++i) {
            if (!std::isfinite(left[i])) left[i] = 0.0f;
            if (!std::isfinite(right[i])) right[i] = 0.0f;
        }
    }

private:
    std::unique_ptr<audio_core::WasmDspPlugin> m_plugin;
    const LiquidOdeLpgInsert* m_mod_source{nullptr};
    uint32_t m_sample_rate{48000};
    std::string m_plugin_name{"WASM FX"};
    std::string m_filepath;
    int m_num_params{0};
    std::array<std::string, kMaxParams> m_param_names{};
    std::array<std::atomic<float>, kMaxParams> m_base_params{};
    std::array<std::atomic<float>, kMaxParams> m_eff_params{};
    std::array<float, kMaxParams> m_pushed_params{};
    std::array<bool, kMaxParams> m_pushed_valid{};
    std::atomic<bool> m_bypassed{false};
    std::atomic<bool> m_has_fault{false};
    std::atomic<uint64_t> m_trap_count{0};
};

// ============================================================================
// WasmFxRackInsert: RT-Safe Serial Multi-Stage WASM3 / Airwindows FX Chain
// Mounted on Track Slot 3 (and Master Bus Slot 1) so complex Renoise chains
// (e.g. DrumSlam -> MV -> DoublePaul -> Melt -> Focus -> ToTape6) run 1:1
// in exact serial order with ZERO dropped plugins and ZERO RT allocations!
// ============================================================================
class WasmFxRackInsert : public audio_core::IProcessor {
public:
    static constexpr size_t kMaxStages = 8;

    void init(uint32_t sample_rate) noexcept override {
        m_sample_rate = (sample_rate > 0u) ? sample_rate : 48000u;
        const size_t n = m_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n && i < kMaxStages; ++i) {
            if (m_stages[i]) m_stages[i]->init(m_sample_rate);
        }
    }

    void reset() noexcept override {
        const size_t n = m_count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n && i < kMaxStages; ++i) {
            if (m_stages[i]) m_stages[i]->reset();
        }
    }

    [[nodiscard]] const char* name() const noexcept override { return "WASM FX Rack"; }
    void set_parameter(uint32_t, float) noexcept override {}
    [[nodiscard]] float get_parameter(uint32_t) const noexcept override { return 0.0f; }
    [[nodiscard]] uint32_t parameter_count() const noexcept override { return 0; }

    void set_bypassed(bool byp) noexcept { m_bypassed.store(byp, std::memory_order_relaxed); }
    [[nodiscard]] bool is_bypassed() const noexcept { return m_bypassed.load(std::memory_order_relaxed); }
    [[nodiscard]] size_t count() const noexcept { return m_count.load(std::memory_order_acquire); }

    [[nodiscard]] std::shared_ptr<WasmFxBridge> stage(size_t idx) const noexcept {
        return (idx < m_count.load(std::memory_order_acquire) && idx < kMaxStages) ? m_stages[idx] : nullptr;
    }

    // Mutators: call while audio render is paused (via GrooveApp::with_audio_paused)
    bool push_stage(std::shared_ptr<WasmFxBridge> bridge) {
        const size_t n = m_count.load(std::memory_order_relaxed);
        if (!bridge || n >= kMaxStages) return false;
        m_stages[n] = std::move(bridge);
        m_count.store(n + 1u, std::memory_order_release);
        return true;
    }

    bool remove_stage(size_t idx) {
        const size_t n = m_count.load(std::memory_order_relaxed);
        if (idx >= n) return false;
        for (size_t i = idx; i + 1u < n; ++i) {
            m_stages[i] = std::move(m_stages[i + 1u]);
        }
        m_stages[n - 1u].reset();
        m_count.store(n - 1u, std::memory_order_release);
        return true;
    }

    void clear_stages() {
        m_count.store(0u, std::memory_order_release);
        for (auto& s : m_stages) s.reset();
    }

    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0u || m_bypassed.load(std::memory_order_relaxed)) return;
        const size_t n = m_count.load(std::memory_order_acquire);
        if (n == 0u) return;
        for (size_t i = 0; i < n && i < kMaxStages; ++i) {
            if (m_stages[i] && !m_stages[i]->is_bypassed()) {
                m_stages[i]->process_stereo_with_mods(left, right, frames, nullptr, 0);
            }
        }
    }

private:
    uint32_t m_sample_rate{48000};
    std::array<std::shared_ptr<WasmFxBridge>, kMaxStages> m_stages{};
    std::atomic<size_t> m_count{0};
    std::atomic<bool> m_bypassed{false};
};

// ============================================================================
// TrackAutoGainPanInsert: Post-FX Per-Pattern Volume Trim & Stereo Pan Stage
// Mounted on Track Slot 2 (post ODE + post WASM FX -> smoothly fades tails!)
// ============================================================================
class TrackAutoGainPanInsert : public audio_core::IProcessor {
public:
    [[nodiscard]] const char* name() const noexcept override { return "Track Auto Vol/Pan"; }
    void bind_source(const LiquidOdeLpgInsert* src) noexcept { m_src = src; }

    void init(uint32_t sample_rate) noexcept override {
        const float sr = static_cast<float>(sample_rate > 0 ? sample_rate : 48000);
        m_coeff = 1.0f - std::exp(-1.0f / (0.005f * sr));
        m_vol = 1.0f;
        m_pan = 0.0f;
    }

    void reset() noexcept override {
        m_vol = 1.0f;
        m_pan = 0.0f;
    }

    void set_parameter(uint32_t, float) noexcept override {}
    [[nodiscard]] float get_parameter(uint32_t) const noexcept override { return 0.0f; }

    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0 || !m_src) return;
        const bool vol_on = m_src->is_auto_vol_active();
        const bool pan_on = m_src->is_auto_pan_active();
        const float tgt_vol = vol_on ? std::clamp(m_src->auto_vol_val(), 0.0f, 1.0f) : 1.0f;
        const float tgt_pan = pan_on ? std::clamp(m_src->auto_pan_val() * 2.0f - 1.0f, -1.0f, 1.0f) : 0.0f;

        if (!vol_on && !pan_on && std::abs(m_vol - 1.0f) < 1e-4f && std::abs(m_pan) < 1e-4f) {
            m_vol = 1.0f;
            m_pan = 0.0f;
            return;
        }

        const float c = m_coeff;
        constexpr float kHalfPi = std::numbers::pi_v<float> * 0.5f;
        constexpr float kSqrt2 = 1.41421356f;
        for (uint32_t i = 0; i < frames; ++i) {
            m_vol += c * (tgt_vol - m_vol);
            m_pan += c * (tgt_pan - m_pan);
            const float theta = (m_pan * 0.5f + 0.5f) * kHalfPi;
            const float gl = m_vol * std::cos(theta) * kSqrt2;
            const float gr = m_vol * std::sin(theta) * kSqrt2;
            left[i] *= gl;
            right[i] *= gr;
        }
    }

private:
    const LiquidOdeLpgInsert* m_src{nullptr};
    float m_coeff{0.004f};
    float m_vol{1.0f};
    float m_pan{0.0f};
};

// ============================================================================
// MasterChainInsert: Authentic Airwindows + Textbook Mastering 2-Bus Console
//
// Signal-Flow Order (Console Buss decode runs right before Slot 0 in MixerGraph):
//   1. Infrasonic     (0-knob 20 Hz 10th-order Butterworth HPF, DEFAULT ON)
//   2. Sidepass       (M/S Bass-Mono elliptical HPF, DEFAULT 0% = bypass)
//   3. Stereo Width   (M/S width 0%..150%, DEFAULT 100% = unchanged)
//   4. Baxandall3     (2nd-order Bessel shelving EQ ±6 dB, DEFAULT 0/0 dB = bypass)
//   5. Bus Comp       (Stereo-linked ButterComp2 <-> Pressure5, DEFAULT 0% = bypass)
//   6. Tube v1        (Symmetrical push-pull fatness, DEFAULT 0% = bypass)
//   7. Interstage     (Analog transformer slew coupling blend, DEFAULT 0% = bypass)
//   8. Sinew          (Peak-dependent tape-head slew limiter, DEFAULT 0% = bypass)
//   9. UltrasonicLite (0-knob 21/24 kHz Butterworth anti-aliasing guard, DEFAULT ON)
//  10. Pre-Clip Drive (0..+12 dB ceiling drive, DEFAULT 0 dB = unity)
//  11. Final Clipper  (ClipOnly2 / ClipSoftly / Off, DEFAULT ClipOnly2 = pure bypass < -0.4 dBFS)
//  12. Live Peak/RMS/GR Telemetry + Lock-Free Oscilloscope Tap
// ============================================================================
enum class TwoBusCompMode : int {
    ButterComp2 = 0, // Transparent Quad-Interleaved Bipolar-RMS Glue
    Pressure5   = 1  // Stereo-Linked Vari-Mu Punch
};

enum class TwoBusClipMode : int {
    Off        = 0,  // Unclipped 32-bit float output
    ClipOnly2  = 1,  // 1-sample-at-44.1k lookahead slew clipper (-0.4 dBFS)
    ClipSoftly = 2   // Soft sine-knee slew clipper (-0.4 dBFS)
};

class MasterChainInsert : public audio_core::IProcessor {
public:
    static constexpr size_t kScopeSize = 512;

    [[nodiscard]] const char* name() const noexcept override { return "Master 2-Bus Chain"; }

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
        m_sample_rate = sample_rate > 0 ? sample_rate : 48000;
        m_infrasonic.init(m_sample_rate);
        m_sidepass.init(m_sample_rate);
        m_bax3.init(m_sample_rate);
        m_comp_sc_hpf_biquad.reset();
        m_last_sc_hpf_norm = -1.0f;
        m_comp.init(m_sample_rate);
        m_comp.set_stereo_link(true);
        m_comp.set_parameter(0, m_comp_amount.load(std::memory_order_relaxed));
        m_comp.set_parameter(1, 1.0f);
        m_comp.set_parameter(2, m_comp_mix.load(std::memory_order_relaxed));
        m_comp.set_speed(m_comp_speed.load(std::memory_order_relaxed));
        m_pressure5.init(m_sample_rate);
        m_tube.init(m_sample_rate);
        m_interstage.init(m_sample_rate);
        m_sinew.init(m_sample_rate);
        m_ultrasonic.init(m_sample_rate);
        m_clipper.init(m_sample_rate);
        m_clip_soft.init(m_sample_rate);
    }

    void reset() noexcept override {
        m_infrasonic.reset();
        m_sidepass.reset();
        m_bax3.reset();
        m_comp_sc_hpf_biquad.reset();
        m_comp.reset();
        m_pressure5.reset();
        m_tube.reset();
        m_interstage.reset();
        m_sinew.reset();
        m_ultrasonic.reset();
        m_clipper.reset();
        m_clip_soft.reset();
        m_comp_gr_db.store(0.0f, std::memory_order_relaxed);
    }

    // Helper: map normalized [0..1] Comp Sidechain HPF -> 0 Hz (Off) or 20..250 Hz log sweep
    [[nodiscard]] static float comp_sc_hpf_hz(float norm) noexcept {
        const float n = std::clamp(norm, 0.0f, 1.0f);
        if (n <= 0.001f) return 0.0f;
        return 20.0f * std::pow(250.0f / 20.0f, n);
    }

    // --- 0-Knob Silent Hygiene Guards (Default ON) ---
    void set_infrasonic_enabled(bool en) noexcept { m_infrasonic_en.store(en, std::memory_order_relaxed); }
    [[nodiscard]] bool infrasonic_enabled() const noexcept { return m_infrasonic_en.load(std::memory_order_relaxed); }

    void set_ultrasonic_enabled(bool en) noexcept { m_ultrasonic_en.store(en, std::memory_order_relaxed); }
    [[nodiscard]] bool ultrasonic_enabled() const noexcept { return m_ultrasonic_en.load(std::memory_order_relaxed); }

    // --- 2-Bus A/B Bypass (Default OFF = Active) ---
    void set_chain_bypass(bool byp) noexcept { m_chain_bypass.store(byp, std::memory_order_relaxed); }
    [[nodiscard]] bool chain_bypass() const noexcept { return m_chain_bypass.load(std::memory_order_relaxed); }

    // --- Stage 2: Sidepass Bass-Mono & M/S Stereo Width ---
    void set_sidepass(float amt) noexcept { m_sidepass_amt.store(std::clamp(amt, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float sidepass() const noexcept { return m_sidepass_amt.load(std::memory_order_relaxed); }

    void set_stereo_width(float w) noexcept { m_stereo_width.store(std::clamp(w, 0.0f, 1.5f), std::memory_order_relaxed); }
    [[nodiscard]] float stereo_width() const noexcept { return m_stereo_width.load(std::memory_order_relaxed); }

    // --- Stage 3: Baxandall3 Bessel Mastering EQ (±6 dB, Default 0.0 dB) ---
    void set_bax_bass_db(float db) noexcept { m_bax_bass_db.store(std::clamp(db, -6.0f, 6.0f), std::memory_order_relaxed); }
    [[nodiscard]] float bax_bass_db() const noexcept { return m_bax_bass_db.load(std::memory_order_relaxed); }

    void set_bax_treble_db(float db) noexcept { m_bax_treble_db.store(std::clamp(db, -6.0f, 6.0f), std::memory_order_relaxed); }
    [[nodiscard]] float bax_treble_db() const noexcept { return m_bax_treble_db.load(std::memory_order_relaxed); }

    // --- Stage 4: Stereo-Linked Bus Compressor (ButterComp2 <-> Pressure5, K9 SC-HPF .. K12 Mix) ---
    void set_comp_mode(TwoBusCompMode m) noexcept { m_comp_mode.store(static_cast<int>(m), std::memory_order_relaxed); }
    [[nodiscard]] TwoBusCompMode comp_mode() const noexcept {
        return static_cast<TwoBusCompMode>(std::clamp(m_comp_mode.load(std::memory_order_relaxed), 0, 1));
    }

    void set_comp_sc_hpf(float norm) noexcept { m_comp_sc_hpf.store(std::clamp(norm, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float comp_sc_hpf() const noexcept { return m_comp_sc_hpf.load(std::memory_order_relaxed); }

    void set_comp_amount(float amt) noexcept { m_comp_amount.store(std::clamp(amt, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float comp_amount() const noexcept { return m_comp_amount.load(std::memory_order_relaxed); }

    void set_comp_speed(float sp) noexcept { m_comp_speed.store(std::clamp(sp, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float comp_speed() const noexcept { return m_comp_speed.load(std::memory_order_relaxed); }

    void set_comp_mix(float mix) noexcept { m_comp_mix.store(std::clamp(mix, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float comp_mix() const noexcept { return m_comp_mix.load(std::memory_order_relaxed); }

    // --- Stage 5: Analog Color (Tube v1 -> Interstage -> Sinew) ---
    void set_tube_drive(float v) noexcept { m_tube_drive.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float tube_drive() const noexcept { return m_tube_drive.load(std::memory_order_relaxed); }

    void set_interstage_blend(float v) noexcept { m_interstage_blend.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float interstage_blend() const noexcept { return m_interstage_blend.load(std::memory_order_relaxed); }

    void set_sinew_amount(float v) noexcept { m_sinew_amount.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float sinew_amount() const noexcept { return m_sinew_amount.load(std::memory_order_relaxed); }

    // --- Stage 7: Pre-Clip Drive (K13), Continuous Clip Softness (K14), Output Trim (K15) ---
    void set_pre_clip_db(float db) noexcept { m_pre_clip_db.store(std::clamp(db, 0.0f, 12.0f), std::memory_order_relaxed); }
    [[nodiscard]] float pre_clip_db() const noexcept { return m_pre_clip_db.load(std::memory_order_relaxed); }

    // Continuous Clip Knee/Softness: 0.0 = 100% transparent ClipOnly2 <-> 1.0 = 100% soft-knee ClipSoftly
    void set_clip_softness(float s) noexcept { m_clip_softness.store(std::clamp(s, 0.0f, 1.0f), std::memory_order_relaxed); }
    [[nodiscard]] float clip_softness() const noexcept { return m_clip_softness.load(std::memory_order_relaxed); }

    // Phase-pure post-clipper Output Trim (-12..+6 dB, Default 0.0 dB) for honest loudness-matched A/B!
    void set_output_trim_db(float db) noexcept { m_output_trim_db.store(std::clamp(db, -12.0f, 6.0f), std::memory_order_relaxed); }
    [[nodiscard]] float output_trim_db() const noexcept { return m_output_trim_db.load(std::memory_order_relaxed); }

    void set_clip_mode(TwoBusClipMode m) noexcept {
        if (m == TwoBusClipMode::Off) {
            m_clip_enabled.store(false, std::memory_order_relaxed);
        } else {
            m_clip_enabled.store(true, std::memory_order_relaxed);
            set_clip_softness(m == TwoBusClipMode::ClipSoftly ? 1.0f : 0.0f);
        }
    }
    [[nodiscard]] TwoBusClipMode clip_mode() const noexcept {
        if (!m_clip_enabled.load(std::memory_order_relaxed)) return TwoBusClipMode::Off;
        return (clip_softness() >= 0.5f) ? TwoBusClipMode::ClipSoftly : TwoBusClipMode::ClipOnly2;
    }

    // Legacy compatibility helpers (enable/disable final safety clipper)
    void set_limiter_enabled(bool enabled) noexcept {
        m_clip_enabled.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] bool limiter_enabled() const noexcept {
        return m_clip_enabled.load(std::memory_order_relaxed);
    }

    // --- Live Metering Telemetry ---
    [[nodiscard]] float peak_l() const noexcept { return m_peak_l.load(std::memory_order_relaxed); }
    [[nodiscard]] float peak_r() const noexcept { return m_peak_r.load(std::memory_order_relaxed); }
    [[nodiscard]] float rms_l() const noexcept { return m_rms_l.load(std::memory_order_relaxed); }
    [[nodiscard]] float rms_r() const noexcept { return m_rms_r.load(std::memory_order_relaxed); }
    [[nodiscard]] float comp_gr_db() const noexcept { return m_comp_gr_db.load(std::memory_order_relaxed); }
    [[nodiscard]] bool clip_active() const noexcept { return m_clip_active.load(std::memory_order_relaxed); }

    void copy_scope(std::array<float, kScopeSize>& out) const noexcept {
        const uint32_t wr = m_scope_write.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kScopeSize; ++i) {
            out[i] = m_scope[(wr + i) & (kScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }

    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (!left || !right || frames == 0) return;
        audio_core::platform::ScopedNoDenormals no_denormals;

        const bool bypassed = m_chain_bypass.load(std::memory_order_relaxed);
        bool clipped_now = false;
        float gr_db = 0.0f;

        if (!bypassed) {
            // 1. Infrasonic 20 Hz 10th-order Butterworth sub-hygiene (default ON)
            if (m_infrasonic_en.load(std::memory_order_relaxed)) {
                m_infrasonic.process_stereo(left, right, frames);
            }

            // 2. Sidepass Bass-Mono (default 0% = pure bypass) + M/S Stereo Width (default 100%)
            const float sp = m_sidepass_amt.load(std::memory_order_relaxed);
            if (sp > 0.001f) {
                m_sidepass.process_stereo(left, right, frames, sp);
            }
            const float width = m_stereo_width.load(std::memory_order_relaxed);
            if (std::abs(width - 1.0f) > 0.001f) {
                for (uint32_t i = 0; i < frames; ++i) {
                    const float mid  = 0.5f * (left[i] + right[i]);
                    const float side = 0.5f * (left[i] - right[i]) * width;
                    left[i]  = mid + side;
                    right[i] = mid - side;
                }
            }

            // 3. Baxandall3 2nd-order Bessel Mastering EQ (default 0/0 dB = pure bypass)
            const float bass_db   = m_bax_bass_db.load(std::memory_order_relaxed);
            const float treble_db = m_bax_treble_db.load(std::memory_order_relaxed);
            if (std::abs(bass_db) >= 0.01f || std::abs(treble_db) >= 0.01f) {
                m_bax3.process_stereo(left, right, frames, bass_db, treble_db);
            }

            // 4. Stereo-Linked Bus Compressor with Sidechain-HPF (ButterComp2 <-> Pressure5, default 0% = bypass)
            const float comp_amt    = m_comp_amount.load(std::memory_order_relaxed);
            const float comp_speed  = m_comp_speed.load(std::memory_order_relaxed);
            const float comp_mix    = m_comp_mix.load(std::memory_order_relaxed);
            const float comp_sc_hpf = m_comp_sc_hpf.load(std::memory_order_relaxed);
            if (comp_amt > 0.001f) {
                const bool use_sc_hpf = (comp_sc_hpf > 0.001f);
                if (use_sc_hpf && std::abs(comp_sc_hpf - m_last_sc_hpf_norm) > 1e-4f) {
                    const double fc = static_cast<double>(comp_sc_hpf_hz(comp_sc_hpf));
                    m_comp_sc_hpf_biquad.set_highpass(fc / static_cast<double>(m_sample_rate), 0.70710678);
                    m_last_sc_hpf_norm = comp_sc_hpf;
                }
                if (comp_mode() == TwoBusCompMode::ButterComp2) {
                    m_comp.set_stereo_link(true);
                    m_comp.set_parameter(0, comp_amt);
                    m_comp.set_speed(comp_speed);
                    m_comp.set_parameter(1, 1.0f);
                    m_comp.set_parameter(2, comp_mix);
                    if (!use_sc_hpf) {
                        m_comp.process_stereo(left, right, frames);
                    } else {
                        constexpr uint32_t kChunk = 256;
                        std::array<audio_core::Sample, kChunk> sc_l{};
                        std::array<audio_core::Sample, kChunk> sc_r{};
                        uint32_t offset = 0;
                        while (offset < frames) {
                            const uint32_t n = std::min(kChunk, frames - offset);
                            for (uint32_t k = 0; k < n; ++k) {
                                double dl = static_cast<double>(left[offset + k]);
                                double dr = static_cast<double>(right[offset + k]);
                                m_comp_sc_hpf_biquad.process_sample(dl, dr);
                                sc_l[k] = static_cast<audio_core::Sample>(dl);
                                sc_r[k] = static_cast<audio_core::Sample>(dr);
                            }
                            m_comp.process_stereo_sidechain(left + offset, right + offset, sc_l.data(), sc_r.data(), n);
                            offset += n;
                        }
                    }
                    gr_db = m_comp.gain_reduction_db();
                } else {
                    if (!use_sc_hpf) {
                        m_pressure5.process_stereo(left, right, frames, comp_amt, comp_speed, comp_mix);
                    } else {
                        constexpr uint32_t kChunk = 256;
                        std::array<audio_core::Sample, kChunk> sc_l{};
                        std::array<audio_core::Sample, kChunk> sc_r{};
                        uint32_t offset = 0;
                        while (offset < frames) {
                            const uint32_t n = std::min(kChunk, frames - offset);
                            for (uint32_t k = 0; k < n; ++k) {
                                double dl = static_cast<double>(left[offset + k]);
                                double dr = static_cast<double>(right[offset + k]);
                                m_comp_sc_hpf_biquad.process_sample(dl, dr);
                                sc_l[k] = static_cast<audio_core::Sample>(dl);
                                sc_r[k] = static_cast<audio_core::Sample>(dr);
                            }
                            m_pressure5.process_stereo_sidechain(left + offset, right + offset, sc_l.data(), sc_r.data(),
                                                                 n, comp_amt, comp_speed, comp_mix);
                            offset += n;
                        }
                    }
                    gr_db = m_pressure5.gain_reduction_db();
                }
            }

            // 5. Analog Color: Symmetrical Tube v1 -> Interstage Transformer -> Sinew Tape-Slew
            const float tube = m_tube_drive.load(std::memory_order_relaxed);
            if (tube > 0.001f) {
                m_tube.process_stereo(left, right, frames, tube);
            }

            const float istg = m_interstage_blend.load(std::memory_order_relaxed);
            if (istg > 0.001f) {
                if (istg >= 0.999f) {
                    m_interstage.process_stereo(left, right, frames);
                } else {
                    // Zero-allocation stack-chunked parallel blend (Interstage is 0-sample latency!)
                    constexpr uint32_t kChunk = 256;
                    std::array<audio_core::Sample, kChunk> tmp_l{};
                    std::array<audio_core::Sample, kChunk> tmp_r{};
                    const float dry = 1.0f - istg;
                    uint32_t offset = 0;
                    while (offset < frames) {
                        const uint32_t n = std::min(kChunk, frames - offset);
                        for (uint32_t k = 0; k < n; ++k) {
                            tmp_l[k] = left[offset + k];
                            tmp_r[k] = right[offset + k];
                        }
                        m_interstage.process_stereo(tmp_l.data(), tmp_r.data(), n);
                        for (uint32_t k = 0; k < n; ++k) {
                            left[offset + k]  = left[offset + k]  * dry + tmp_l[k] * istg;
                            right[offset + k] = right[offset + k] * dry + tmp_r[k] * istg;
                        }
                        offset += n;
                    }
                }
            }

            const float sinew = m_sinew_amount.load(std::memory_order_relaxed);
            if (sinew > 0.001f) {
                m_sinew.process_stereo(left, right, frames, sinew);
            }

            // 6. UltrasonicLite 21/24 kHz Butterworth anti-aliasing guard (default ON)
            if (m_ultrasonic_en.load(std::memory_order_relaxed)) {
                m_ultrasonic.process_stereo(left, right, frames);
            }

            // 7. Pre-Clip Drive -> Continuous Phase-Aligned Clipper (ClipOnly2 <-> ClipSoftly) -> Output Trim
            const float drive_db = m_pre_clip_db.load(std::memory_order_relaxed);
            if (drive_db > 0.01f) {
                const float lin = std::pow(10.0f, drive_db / 20.0f);
                for (uint32_t i = 0; i < frames; ++i) {
                    left[i]  *= lin;
                    right[i] *= lin;
                }
            }

            if (m_clip_enabled.load(std::memory_order_relaxed)) {
                const float soft = m_clip_softness.load(std::memory_order_relaxed);
                if (soft <= 0.001f) {
                    m_clipper.process_stereo(left, right, frames);
                    m_clip_soft.prime_state(left[frames - 1], right[frames - 1]);
                    clipped_now = m_clipper.clipped_last_block();
                } else if (soft >= 0.999f) {
                    for (uint32_t i = 0; i < frames; ++i) {
                        if (std::abs(left[i]) > 0.955f || std::abs(right[i]) > 0.955f) {
                            clipped_now = true;
                            break;
                        }
                    }
                    m_clip_soft.process_stereo(left, right, frames);
                } else {
                    // Exact latency-matched (1-sample-at-44.1k) & ceiling-matched (-0.4 dBFS) blend!
                    constexpr uint32_t kChunk = 256;
                    std::array<audio_core::Sample, kChunk> soft_l{};
                    std::array<audio_core::Sample, kChunk> soft_r{};
                    const float hard = 1.0f - soft;
                    uint32_t offset = 0;
                    while (offset < frames) {
                        const uint32_t n = std::min(kChunk, frames - offset);
                        for (uint32_t k = 0; k < n; ++k) {
                            soft_l[k] = left[offset + k];
                            soft_r[k] = right[offset + k];
                        }
                        m_clipper.process_stereo(left + offset, right + offset, n);
                        m_clip_soft.process_stereo(soft_l.data(), soft_r.data(), n);
                        if (m_clipper.clipped_last_block()) clipped_now = true;
                        for (uint32_t k = 0; k < n; ++k) {
                            left[offset + k]  = left[offset + k]  * hard + soft_l[k] * soft;
                            right[offset + k] = right[offset + k] * hard + soft_r[k] * soft;
                        }
                        offset += n;
                    }
                }
            }

            // 8. Phase-Pure Post-Clipper Output Trim (-12..+6 dB, Default 0.0 dB)
            const float trim_db = m_output_trim_db.load(std::memory_order_relaxed);
            if (std::abs(trim_db) > 0.01f) {
                const float trim_lin = std::pow(10.0f, trim_db / 20.0f);
                for (uint32_t i = 0; i < frames; ++i) {
                    left[i]  *= trim_lin;
                    right[i] *= trim_lin;
                }
            }
        }

        m_comp_gr_db.store(gr_db, std::memory_order_relaxed);
        m_clip_active.store(clipped_now, std::memory_order_relaxed);

        // Live Peak, True RMS, NaN Guard & Lock-Free Oscilloscope Tap
        float pk_l = m_peak_l.load(std::memory_order_relaxed) * 0.92f;
        float pk_r = m_peak_r.load(std::memory_order_relaxed) * 0.92f;
        double sum_sq_l = 0.0;
        double sum_sq_r = 0.0;
        uint32_t wr = m_scope_write.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < frames; ++i) {
            float l = left[i], r = right[i];
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(r)) r = 0.0f;
            left[i] = l; right[i] = r;
            pk_l = std::max(pk_l, std::abs(l));
            pk_r = std::max(pk_r, std::abs(r));
            sum_sq_l += static_cast<double>(l) * static_cast<double>(l);
            sum_sq_r += static_cast<double>(r) * static_cast<double>(r);
            m_scope[wr & (kScopeSize - 1)].store(0.5f * (l + r), std::memory_order_relaxed);
            ++wr;
        }
        const float block_rms_l = static_cast<float>(std::sqrt(sum_sq_l / static_cast<double>(frames)));
        const float block_rms_r = static_cast<float>(std::sqrt(sum_sq_r / static_cast<double>(frames)));
        const float prev_rms_l = m_rms_l.load(std::memory_order_relaxed);
        const float prev_rms_r = m_rms_r.load(std::memory_order_relaxed);
        m_rms_l.store(prev_rms_l * 0.80f + block_rms_l * 0.20f, std::memory_order_relaxed);
        m_rms_r.store(prev_rms_r * 0.80f + block_rms_r * 0.20f, std::memory_order_relaxed);
        m_scope_write.store(wr, std::memory_order_relaxed);
        m_peak_l.store(pk_l, std::memory_order_relaxed);
        m_peak_r.store(pk_r, std::memory_order_relaxed);
    }

private:
    uint32_t m_sample_rate{48000};
    audio_core::dsp::Infrasonic m_infrasonic;
    audio_core::dsp::Sidepass m_sidepass;
    audio_core::dsp::Baxandall3 m_bax3;
    audio_core::dsp::DoubleBiquadDF1 m_comp_sc_hpf_biquad{};
    float m_last_sc_hpf_norm{-1.0f};
    audio_core::dsp::ButterComp2 m_comp;
    audio_core::dsp::Pressure5 m_pressure5;
    audio_core::dsp::TubeV1 m_tube;
    audio_core::dsp::Interstage m_interstage;
    audio_core::dsp::Sinew m_sinew;
    audio_core::dsp::UltrasonicLite m_ultrasonic;
    audio_core::dsp::ClipOnly2 m_clipper;
    audio_core::dsp::ClipSoftly m_clip_soft;

    // Strict Neutral Defaults: Hygiene guards ON, all continuous controls transparent!
    std::atomic<bool>  m_infrasonic_en{true};
    std::atomic<bool>  m_ultrasonic_en{true};
    std::atomic<bool>  m_chain_bypass{false};
    std::atomic<float> m_sidepass_amt{0.0f};
    std::atomic<float> m_stereo_width{1.0f};
    std::atomic<float> m_bax_bass_db{0.0f};
    std::atomic<float> m_bax_treble_db{0.0f};
    std::atomic<int>   m_comp_mode{static_cast<int>(TwoBusCompMode::ButterComp2)};
    std::atomic<float> m_comp_sc_hpf{0.0f};
    std::atomic<float> m_comp_amount{0.0f};
    std::atomic<float> m_comp_speed{0.5f};
    std::atomic<float> m_comp_mix{1.0f};
    std::atomic<float> m_tube_drive{0.0f};
    std::atomic<float> m_interstage_blend{0.0f};
    std::atomic<float> m_sinew_amount{0.0f};
    std::atomic<float> m_pre_clip_db{0.0f};
    std::atomic<bool>  m_clip_enabled{true};
    std::atomic<float> m_clip_softness{0.0f};
    std::atomic<float> m_output_trim_db{0.0f};

    std::atomic<float> m_peak_l{0.0f};
    std::atomic<float> m_peak_r{0.0f};
    std::atomic<float> m_rms_l{0.0f};
    std::atomic<float> m_rms_r{0.0f};
    std::atomic<float> m_comp_gr_db{0.0f};
    std::atomic<bool>  m_clip_active{false};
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
    return audio_core::sampling::load_audio_clip(filepath, true);
}

} // namespace aethel_groove

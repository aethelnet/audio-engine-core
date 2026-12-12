#pragma once

#include "groove_dsp.hpp"
#include "phrase_library.hpp"
#include "renoise_importer.hpp"
#include "synth_engine.hpp"

#include "audio_core/mixer_graph.hpp"
#include "audio_core/sampling/loop_analyzer.hpp"
#include "audio_core/sequencer/step_sequencer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace aethel_groove {

enum class Perspective : int {
    FlRack = 0,
    RenoiseTracker = 1,
    Modulation = 2,
    Mixer = 3,
    SampleEditor = 4,
    SynthEditor = 5,
    LoopDeck = 6,
    PhraseEditor = 7
};

enum class ChannelKind : int {
    SampleSlot = 0,
    SynthVoice = 1
};

enum class GraphLane : int {
    Velocity = 0,
    Pitch = 1,
    Cutoff = 2,
    Ratchet = 3,
    Probability = 4,
    Delay = 5,
    Reverse = 6,
    Slice = 7
};

inline constexpr int kMaxChannels = 16;
inline constexpr int kInitialChannels = 6;
inline constexpr int kMaxPatterns = 32;
inline constexpr int kInitialPatterns = 8;
inline constexpr int kRootMidiNote = 48; // C-3 -> pitch_ratio 1.0

inline float midi_to_pitch_ratio(int midi_note) noexcept {
    return std::pow(2.0f, static_cast<float>(midi_note - kRootMidiNote) / 12.0f);
}

inline int pitch_ratio_to_midi(float ratio) noexcept {
    const float clamped = std::clamp(ratio, 0.125f, 8.0f);
    return kRootMidiNote + static_cast<int>(std::lround(12.0f * std::log2(clamped)));
}

inline std::string midi_to_note_name(int midi_note) {
    static constexpr const char* kNames[12] = {
        "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"
    };
    const int n = std::clamp(midi_note, 0, 127);
    const int octave = (n / 12) - 1;
    return std::string(kNames[n % 12]) + std::to_string(octave);
}

// ============================================================================
// Scale Lock (Tonleiter) Utilities
// ============================================================================
inline constexpr int kNumScaleTypes = 11;
inline constexpr const char* kRootNames[12] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};
inline constexpr const char* kScaleNames[kNumScaleTypes] = {
    "Off (Chrom)", "Minor", "Major", "Dorian", "Phrygian",
    "Pent Min", "Pent Maj", "Harm Min", "Blues", "Whole Tone",
    "Mixolydian"
};
inline constexpr uint16_t kScaleMasks[kNumScaleTypes] = {
    0b111111111111, // 0: Chromatic (Off)
    0b010110101101, // 1: Natural Minor  (0,2,3,5,7,8,10)
    0b101010110101, // 2: Major          (0,2,4,5,7,9,11)
    0b011010101101, // 3: Dorian         (0,2,3,5,7,9,10)
    0b010110101011, // 4: Phrygian       (0,1,3,5,7,8,10)
    0b010010101001, // 5: Pent Minor     (0,3,5,7,10)
    0b001010010101, // 6: Pent Major     (0,2,4,7,9)
    0b100110101101, // 7: Harmonic Minor (0,2,3,5,7,8,11)
    0b010011101001, // 8: Blues          (0,3,5,6,7,10)
    0b010101010101, // 9: Whole Tone     (0,2,4,6,8,10)
    0b011010110101  // 10: Mixolydian    (0,2,4,5,7,9,10)
};

inline bool is_note_in_scale(int midi, int root, int scale_type) noexcept {
    if (scale_type <= 0 || scale_type >= kNumScaleTypes) return true;
    const int pc = ((midi - root) % 12 + 12) % 12;
    return ((kScaleMasks[scale_type] >> pc) & 1u) != 0;
}

inline int quantize_midi_to_scale(int midi, int root, int scale_type) noexcept {
    const int m = std::clamp(midi, 12, 96);
    if (scale_type <= 0 || scale_type >= kNumScaleTypes) return m;
    if (is_note_in_scale(m, root, scale_type)) return m;
    for (int d = 1; d <= 6; ++d) {
        if (m - d >= 12 && is_note_in_scale(m - d, root, scale_type)) return m - d;
        if (m + d <= 96 && is_note_in_scale(m + d, root, scale_type)) return m + d;
    }
    return m;
}

inline int step_midi_in_scale(int midi, int delta_degrees, int root, int scale_type) noexcept {
    int cur = quantize_midi_to_scale(midi, root, scale_type);
    if (delta_degrees == 0) return cur;
    if (scale_type <= 0 || scale_type >= kNumScaleTypes) {
        return std::clamp(cur + delta_degrees, 12, 96);
    }
    const int dir = (delta_degrees > 0) ? 1 : -1;
    int rem = std::abs(delta_degrees);
    while (rem > 0) {
        int next = cur + dir;
        while (next >= 12 && next <= 96 && !is_note_in_scale(next, root, scale_type)) {
            next += dir;
        }
        if (next < 12 || next > 96) break;
        cur = next;
        --rem;
    }
    return cur;
}

// ============================================================================
// Shared Tracker <-> FL Rack Rectangular Range Selection & Clipboard
// ============================================================================
struct PatternSelection {
    bool active{false};
    int ch_start{0}, ch_end{0};
    int row_start{0}, row_end{0};
    int anchor_ch{0}, anchor_row{0};

    void clear() noexcept { active = false; }

    void set_from_anchor(int ac, int ar, int cc, int cr) noexcept {
        active = true;
        anchor_ch = std::clamp(ac, 0, kMaxChannels - 1);
        anchor_row = std::clamp(ar, 0, 63);
        const int c2 = std::clamp(cc, 0, kMaxChannels - 1);
        const int r2 = std::clamp(cr, 0, 63);
        ch_start = std::min(anchor_ch, c2);
        ch_end   = std::max(anchor_ch, c2);
        row_start = std::min(anchor_row, r2);
        row_end   = std::max(anchor_row, r2);
    }

    [[nodiscard]] bool contains(int c, int r) const noexcept {
        return active && c >= ch_start && c <= ch_end && r >= row_start && r <= row_end;
    }

    [[nodiscard]] int width_ch() const noexcept { return active ? (ch_end - ch_start + 1) : 0; }
    [[nodiscard]] int height_rows() const noexcept { return active ? (row_end - row_start + 1) : 0; }
};

struct PatternClipboard {
    int width_ch{0};
    int height_rows{0};
    std::vector<audio_core::sequencer::StepTrigger> steps; // row-major: r * width_ch + c

    [[nodiscard]] bool empty() const noexcept { return width_ch <= 0 || height_rows <= 0 || steps.empty(); }
};

inline const char* waveform_label(audio_core::dsp::Waveform wf) noexcept {
    switch (wf) {
        case audio_core::dsp::Waveform::Saw: return "SAW";
        case audio_core::dsp::Waveform::Square: return "SQR";
        case audio_core::dsp::Waveform::Triangle: return "TRI";
        case audio_core::dsp::Waveform::Sine: return "SIN";
    }
    return "SAW";
}

struct CadColorPreset {
    const char* name;
    float r, g, b;
};

static constexpr int kNumCadColors = 12;
inline constexpr CadColorPreset kCadPalette[kNumCadColors] = {
    {"Cobalt",    0.12f, 0.38f, 0.85f},
    {"Vermilion", 0.84f, 0.30f, 0.20f},
    {"Ochre",     0.85f, 0.50f, 0.10f},
    {"Teal",      0.12f, 0.58f, 0.52f},
    {"Emerald",   0.16f, 0.62f, 0.35f},
    {"Iris",      0.48f, 0.36f, 0.78f},
    {"Magenta",   0.74f, 0.26f, 0.52f},
    {"Cerulean",  0.16f, 0.52f, 0.74f},
    {"Olive",     0.44f, 0.54f, 0.20f},
    {"Crimson",   0.72f, 0.20f, 0.28f},
    {"Slate",     0.32f, 0.38f, 0.48f},
    {"Copper",    0.66f, 0.40f, 0.22f},
};

struct PatternMeta {
    std::string name;      // Optional custom pattern name, e.g. "Drop A"
    std::string section;   // Optional Renoise-style section header above this pattern, e.g. "INTRO", "DROP"
    int color_idx{-1};     // -1 = neutral CAD default, 0..kNumCadColors-1 = palette swatch

    bool operator==(const PatternMeta& o) const noexcept {
        return name == o.name && section == o.section && color_idx == o.color_idx;
    }
    bool operator!=(const PatternMeta& o) const noexcept { return !(*this == o); }
};

struct GrooveChannel {
    int index{0};
    ChannelKind kind{ChannelKind::SampleSlot};
    std::string label;
    std::string custom_name; // User-assigned track name (empty = automatic WAV / Synth label)
    std::string wav_path;
    std::string wav_filename;
    audio_core::dsp::Waveform synth_waveform{audio_core::dsp::Waveform::Saw};
    float accent_rgb[3]{0.12f, 0.38f, 0.85f};

    audio_core::Track* track{nullptr};
    std::shared_ptr<audio_core::sequencer::StepSequencer> seq;
    std::shared_ptr<ChannelSynthEngine> synth;
    std::shared_ptr<LiquidOdeLpgInsert> ode_lpg;
    std::shared_ptr<WasmFxBridge> wasm_fx;
    std::shared_ptr<WasmFxRackInsert> wasm_fx_rack;
    std::shared_ptr<TrackAutoGainPanInsert> auto_vol_pan;
    std::string wasm_fx_path;
    int synth_preset_idx{0};

    // 2 live quick-access FX/WASM parameters pinned onto this track's CAD Mixer strip
    // Uses ModDst IDs: 0=ODE Cutoff, 1=ODE Drive, 2=Dark Memory, 3=PurestDrive, 12..15=WASM P1..P4, -1=Empty
    static constexpr int kNumMixerPins = 2;
    std::array<int, kNumMixerPins> mixer_pins{0, 3};
    std::vector<uint8_t> slice_bands; // Optional transient band classification per slice (for CAD waveform tags)

    // Per-Channel Sample Tuning, Base BPM Sync, Slice-Keys & 1-Level Destructive Undo Snapshot
    int sample_tune_semitones{0}; // -24 .. +24
    int sample_tune_cents{0};     // -100 .. +100
    float sample_base_bpm{120.0f};
    bool sample_bpm_sync{false};
    bool sample_keys_as_slices{true}; // Renoise Slice->Keys: Z..M/Q..U play & write 0S01..0S16!
    std::shared_ptr<audio_core::sampling::AudioClip> undo_clip;
    uint32_t undo_start_frame{0};
    uint32_t undo_end_frame{0};
    uint32_t undo_loop_start{0};
    uint32_t undo_loop_end{0};
};

struct HoverDialTarget {
    bool active{false};
    std::string label;
    std::function<std::string(struct GrooveApp&, int delta)> adjust;
};

struct TwoBusSnapshot {
    std::string name{"Clean"};
    // 15 Continuous 2-Bus Mastering Parameters (1:1 with BeatStep K1..K15; K16 = Master Vol!)
    float console_depth{0.0f};   // K1:  0..1 (0 = linear bypass, 0.74 = 1.0x native, 1.0 = 1.35x hot)
    float sidepass{0.0f};        // K2:  0..1 (0 = pure bypass)
    float width{1.0f};           // K3:  0..1.5 (1.0 = 100% unchanged)
    float bax_bass{0.0f};        // K4:  -6..+6 dB
    float bax_treble{0.0f};      // K5:  -6..+6 dB
    float tube{0.0f};            // K6:  0..1
    float sinew{0.0f};           // K7:  0..1
    float interstage{0.0f};      // K8:  0..1
    float comp_sc_hpf{0.0f};     // K9:  0..1 (0 = Off, 0.01..1 = 20..250 Hz Sidechain HPF)
    float comp_amt{0.0f};        // K10: 0..1
    float comp_speed{0.5f};      // K11: 0..1
    float comp_mix{1.0f};        // K12: 0..1
    float pre_clip_db{0.0f};     // K13: 0..12 dB
    float clip_softness{0.0f};   // K14: 0..1 (0 = pure ClipOnly2 <-> 1 = soft ClipSoftly)
    float output_trim_db{0.0f};  // K15: -12..+6 dB phase-pure post-clipper gain trim
    // Setup / Hardware-Model Choices (switched via UI or Snapshot recall, NEVER via endless encoder!)
    audio_core::dsp::ConsoleType console_type{audio_core::dsp::ConsoleType::Purest};
    TwoBusCompMode comp_mode{TwoBusCompMode::ButterComp2};
    bool clip_enabled{true};
    bool infrasonic{true};
    bool ultrasonic{true};

    bool operator==(const TwoBusSnapshot& o) const noexcept {
        auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-4f; };
        return name == o.name && feq(console_depth, o.console_depth) && feq(sidepass, o.sidepass) &&
               feq(width, o.width) && feq(bax_bass, o.bax_bass) && feq(bax_treble, o.bax_treble) &&
               feq(tube, o.tube) && feq(sinew, o.sinew) && feq(interstage, o.interstage) &&
               feq(comp_sc_hpf, o.comp_sc_hpf) && feq(comp_amt, o.comp_amt) && feq(comp_speed, o.comp_speed) &&
               feq(comp_mix, o.comp_mix) && feq(pre_clip_db, o.pre_clip_db) && feq(clip_softness, o.clip_softness) &&
               feq(output_trim_db, o.output_trim_db) && console_type == o.console_type &&
               comp_mode == o.comp_mode && clip_enabled == o.clip_enabled &&
               infrasonic == o.infrasonic && ultrasonic == o.ultrasonic;
    }
    bool operator!=(const TwoBusSnapshot& o) const noexcept { return !(*this == o); }
};

// ============================================================================
// Universal Full-State Undo / Redo Snapshot (EVERY Parameter & Musical Action!)
// Sparse step & automation storage keeps snapshots tiny (~20-40 KB) & <0.05ms!
// ============================================================================
struct MsegUndo {
    float length_ms{240.0f};
    bool sync{false};
    int sync_div_idx{3};
    float curve{0.0f};
    bool loop{false};
    bool bipolar{false};
    int num_pts{2};
    struct Pt {
        float px{0.0f}, py{0.0f}, in_dx{0.0f}, in_dy{0.0f}, out_dx{0.0f}, out_dy{0.0f};
        int node_type{0};
        bool operator==(const Pt& o) const noexcept {
            auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-4f; };
            return feq(px, o.px) && feq(py, o.py) && feq(in_dx, o.in_dx) && feq(in_dy, o.in_dy) &&
                   feq(out_dx, o.out_dx) && feq(out_dy, o.out_dy) && node_type == o.node_type;
        }
    };
    std::array<Pt, kMaxMsegPoints> pts{};

    static MsegUndo capture(const MsegData& m) noexcept {
        MsegUndo u{};
        u.length_ms = m.length_ms.load(std::memory_order_relaxed);
        u.sync = m.sync.load(std::memory_order_relaxed);
        u.sync_div_idx = m.sync_div_idx.load(std::memory_order_relaxed);
        u.curve = m.curve.load(std::memory_order_relaxed);
        u.loop = m.loop.load(std::memory_order_relaxed);
        u.bipolar = m.bipolar.load(std::memory_order_relaxed);
        u.num_pts = std::clamp(m.num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
        for (int i = 0; i < u.num_pts; ++i) {
            u.pts[i] = Pt{
                m.px[i].load(std::memory_order_relaxed),
                m.py[i].load(std::memory_order_relaxed),
                m.in_dx[i].load(std::memory_order_relaxed),
                m.in_dy[i].load(std::memory_order_relaxed),
                m.out_dx[i].load(std::memory_order_relaxed),
                m.out_dy[i].load(std::memory_order_relaxed),
                m.node_type[i].load(std::memory_order_relaxed)
            };
        }
        return u;
    }

    void restore(MsegData& m) const noexcept {
        m.length_ms.store(length_ms, std::memory_order_relaxed);
        m.sync.store(sync, std::memory_order_relaxed);
        m.sync_div_idx.store(sync_div_idx, std::memory_order_relaxed);
        m.curve.store(curve, std::memory_order_relaxed);
        m.loop.store(loop, std::memory_order_relaxed);
        m.bipolar.store(bipolar, std::memory_order_relaxed);
        m.clear_all_handles();
        const int n = std::clamp(num_pts, 2, kMaxMsegPoints);
        for (int i = 0; i < n; ++i) {
            m.px[i].store(pts[i].px, std::memory_order_relaxed);
            m.py[i].store(pts[i].py, std::memory_order_relaxed);
            m.in_dx[i].store(pts[i].in_dx, std::memory_order_relaxed);
            m.in_dy[i].store(pts[i].in_dy, std::memory_order_relaxed);
            m.out_dx[i].store(pts[i].out_dx, std::memory_order_relaxed);
            m.out_dy[i].store(pts[i].out_dy, std::memory_order_relaxed);
            m.node_type[i].store(pts[i].node_type, std::memory_order_relaxed);
        }
        m.num_pts.store(n, std::memory_order_release);
    }

    bool operator==(const MsegUndo& o) const noexcept {
        if (std::abs(length_ms - o.length_ms) > 1e-3f || sync != o.sync || sync_div_idx != o.sync_div_idx ||
            std::abs(curve - o.curve) > 1e-4f || loop != o.loop || bipolar != o.bipolar || num_pts != o.num_pts) {
            return false;
        }
        for (int i = 0; i < num_pts; ++i) {
            if (!(pts[i] == o.pts[i])) return false;
        }
        return true;
    }
    bool operator!=(const MsegUndo& o) const noexcept { return !(*this == o); }
};

struct AutoLaneUndo {
    int pat_idx{0};
    int param_idx{0};
    MsegUndo mseg{};
    bool operator==(const AutoLaneUndo& o) const noexcept {
        return pat_idx == o.pat_idx && param_idx == o.param_idx && mseg == o.mseg;
    }
    bool operator!=(const AutoLaneUndo& o) const noexcept { return !(*this == o); }
};

struct ModRouteUndo {
    bool active{false};
    int source{0};
    int dest{0};
    float depth{0.0f};
    int op{0};
    bool operator==(const ModRouteUndo& o) const noexcept {
        return active == o.active && source == o.source && dest == o.dest &&
               std::abs(depth - o.depth) < 1e-4f && op == o.op;
    }
    bool operator!=(const ModRouteUndo& o) const noexcept { return !(*this == o); }
};

struct PatternUndo {
    uint32_t num_steps{16};
    audio_core::sequencer::StepSubdivision subdivision{audio_core::sequencer::StepSubdivision::Sixteenth};
    audio_core::sequencer::PlayDirection direction{audio_core::sequencer::PlayDirection::Forward};
    float swing{0.0f};
    float gate{1.0f};
    int8_t alias_source{-1};
    std::vector<std::pair<uint8_t, audio_core::sequencer::StepTrigger>> active_steps;

    bool operator==(const PatternUndo& o) const noexcept {
        return num_steps == o.num_steps && subdivision == o.subdivision && direction == o.direction &&
               std::abs(swing - o.swing) < 1e-4f && std::abs(gate - o.gate) < 1e-4f &&
               alias_source == o.alias_source && active_steps == o.active_steps;
    }
    bool operator!=(const PatternUndo& o) const noexcept { return !(*this == o); }
};

inline bool audio_slices_equal(const std::vector<audio_core::sampling::AudioSlice>& a,
                               const std::vector<audio_core::sampling::AudioSlice>& b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].slice_id != b[i].slice_id || a[i].start_frame != b[i].start_frame ||
            a[i].end_frame != b[i].end_frame || std::abs(a[i].gain - b[i].gain) > 1e-4f ||
            a[i].choke_group != b[i].choke_group) return false;
    }
    return true;
}

inline bool rt_phrases_equal(const audio_core::sequencer::RtPhrase& a,
                             const audio_core::sequencer::RtPhrase& b) noexcept {
    if (a.num_lines != b.num_lines || a.lpb != b.lpb || a.num_cols != b.num_cols ||
        a.loop != b.loop || std::abs(a.swing - b.swing) > 1e-4f || std::abs(a.gate - b.gate) > 1e-4f ||
        a.mode != b.mode || std::strncmp(a.name, b.name, sizeof(a.name)) != 0) return false;
    const uint32_t nl = std::min(a.num_lines, audio_core::sequencer::RtPhrase::kMaxLines);
    for (uint32_t li = 0; li < nl; ++li) {
        for (size_t ci = 0; ci < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++ci) {
            const auto& na = a.lines[li].cols[ci];
            const auto& nb = b.lines[li].cols[ci];
            if (na.active != nb.active || na.note_off != nb.note_off || na.note_offset != nb.note_offset ||
                na.slice_id != nb.slice_id || na.is_slice != nb.is_slice ||
                std::abs(na.velocity - nb.velocity) > 1e-4f || std::abs(na.pan - nb.pan) > 1e-4f ||
                na.probability != nb.probability || na.ratchet != nb.ratchet || na.reverse != nb.reverse ||
                std::abs(na.delay - nb.delay) > 1e-4f || std::abs(na.cutoff - nb.cutoff) > 1e-2f) return false;
        }
    }
    return true;
}

inline bool loop_decks_equal(const audio_core::sequencer::LoopDeckConfig& a,
                             const audio_core::sequencer::LoopDeckConfig& b) noexcept {
    if (a.enabled != b.enabled || std::abs(a.loop_bars - b.loop_bars) > 1e-4f ||
        a.num_slices != b.num_slices || a.use_clip_transients != b.use_clip_transients ||
        std::abs(a.slip_beats - b.slip_beats) > 1e-4f) return false;
    const uint8_t ns = std::clamp<uint8_t>(a.num_slices, 1, audio_core::sequencer::LoopDeckConfig::kMaxSlots);
    for (uint8_t i = 0; i < ns; ++i) {
        const auto& sa = a.slots[i];
        const auto& sb = b.slots[i];
        if (sa.source_slice != sb.source_slice || sa.muted != sb.muted || sa.reverse != sb.reverse ||
            sa.pitch_semi != sb.pitch_semi || std::abs(sa.gain - sb.gain) > 1e-4f ||
            sa.stutter != sb.stutter || std::abs(sa.filter_cutoff - sb.filter_cutoff) > 1e-2f) return false;
    }
    return true;
}

struct ChannelUndo {
    // Track Identity & Polyphony
    ChannelKind kind{ChannelKind::SampleSlot};
    std::string custom_name;
    float accent_rgb[3]{0.12f, 0.38f, 0.85f};
    std::array<int, GrooveChannel::kNumMixerPins> mixer_pins{0, 3};
    audio_core::dsp::Waveform synth_waveform{audio_core::dsp::Waveform::Saw};
    int synth_preset_idx{0};
    uint8_t note_cols{1};

    // Mixer Strip
    bool active{true};
    float gain{0.85f};
    float pan{0.0f};
    bool muted{false};
    bool solo{false};

    // Sample & Clip State (preserving shared_ptr lets Undo restore even destructive Reverse/Norm/Trim!)
    std::string wav_path;
    std::string wav_filename;
    std::shared_ptr<audio_core::sampling::AudioClip> clip_ptr;
    std::vector<audio_core::sampling::AudioSlice> slices;
    std::vector<uint8_t> slice_bands;
    uint32_t sample_start_frame{0};
    uint32_t sample_end_frame{0};
    audio_core::sequencer::LoopMode loop_mode{audio_core::sequencer::LoopMode::Off};
    uint32_t loop_start_frame{0};
    uint32_t loop_end_frame{0};
    float loop_crossfade_ms{6.0f};
    float beat_sync_bars{0.0f};
    bool slice_play_through{false};
    bool loop_clip{false};
    audio_core::sequencer::VoiceMode voice_mode{audio_core::sequencer::VoiceMode::Monophonic};
    audio_core::sequencer::WarpMode warp_mode{audio_core::sequencer::WarpMode::Repitch};
    int sample_tune_semitones{0};
    int sample_tune_cents{0};
    float sample_base_bpm{120.0f};
    bool sample_bpm_sync{false};
    bool sample_keys_as_slices{true};

    // Amp ADSR Envelope
    bool amp_env_enabled{false};
    float env_attack_ms{2.0f};
    float env_decay_ms{180.0f};
    float env_sustain{0.55f};
    float env_release_ms{160.0f};

    // ODE LPG / Filter / Drive / LFO / Chaos / MSEG / Mod Routes / Automation Lanes
    int ode_mode{0};
    float ode_cutoff{1800.0f};
    float ode_drive{0.25f};
    float ode_memory{0.0f};
    float ode_purest{0.0f};
    int lfo_wave{0};
    float lfo_rate{1.5f};
    bool lfo_sync{true};
    int lfo_div{6};
    float lfo_morph{0.0f};
    bool lfo_bipolar{true};
    bool lfo_key_reset{false};
    int chaos_div{2};
    float chaos_lock{0.75f};
    float chaos_slew{35.0f};
    bool chaos_bipolar{true};
    MsegUndo env_a{};
    MsegUndo env_b{};
    std::array<ModRouteUndo, kMaxModRoutes> routes{};
    std::vector<AutoLaneUndo> auto_lanes;

    // WASM FX Insert
    std::string wasm_fx_path;
    bool wasm_fx_bypass{false};
    std::vector<float> wasm_fx_params;

    // Synth Engine (Native + WASM3 + SFZ)
    bool has_synth{false};
    int synth_engine_mode{0};
    int osc1_wave{1}, osc1_oct{0}, osc2_wave{0}, osc2_semi{0}, sub_oct{1}, voice_mode_syn{0}, unison_voices{1}, drone_midi{48};
    bool hard_sync{false}, sub_square{false}, drone_hold{false};
    float osc1_shape{0.5f}, osc2_fine{7.0f}, osc2_mix{0.0f}, fm_amount{0.0f}, sub_level{0.0f}, noise_level{0.0f};
    float glide_ms{0.0f}, unison_detune{0.25f}, stereo_width{0.65f}, mod_env_decay_ms{120.0f}, pitch_env_semi{0.0f}, fm_env_amt{0.0f};
    std::string wasm_synth_path;
    std::vector<float> wasm_synth_params;
    std::string sfz_path;
    std::vector<std::pair<uint8_t, float>> sfz_ccs;

    // Phrases & Loop Deck
    uint8_t active_phrase_id{0};
    std::array<audio_core::sequencer::RtPhrase, audio_core::sequencer::StepSequencer::kMaxPhrases> phrases{};
    audio_core::sequencer::LoopDeckConfig loop_deck{};

    // Patterns (0 .. num_patterns - 1)
    std::vector<PatternUndo> patterns;

    bool mixer_equal(const ChannelUndo& o) const noexcept {
        return active == o.active && std::abs(gain - o.gain) < 1e-4f &&
               std::abs(pan - o.pan) < 1e-4f && muted == o.muted && solo == o.solo &&
               mixer_pins == o.mixer_pins;
    }
    bool ode_equal(const ChannelUndo& o) const noexcept {
        auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-3f; };
        return ode_mode == o.ode_mode && feq(ode_cutoff, o.ode_cutoff) && feq(ode_drive, o.ode_drive) &&
               feq(ode_memory, o.ode_memory) && feq(ode_purest, o.ode_purest);
    }
    bool mod_equal(const ChannelUndo& o) const noexcept {
        auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-3f; };
        return lfo_wave == o.lfo_wave && feq(lfo_rate, o.lfo_rate) && lfo_sync == o.lfo_sync &&
               lfo_div == o.lfo_div && feq(lfo_morph, o.lfo_morph) && lfo_bipolar == o.lfo_bipolar &&
               lfo_key_reset == o.lfo_key_reset && chaos_div == o.chaos_div && feq(chaos_lock, o.chaos_lock) &&
               feq(chaos_slew, o.chaos_slew) && chaos_bipolar == o.chaos_bipolar &&
               env_a == o.env_a && env_b == o.env_b && routes == o.routes;
    }
    bool synth_equal(const ChannelUndo& o) const noexcept {
        auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-3f; };
        if (has_synth != o.has_synth || synth_engine_mode != o.synth_engine_mode ||
            synth_waveform != o.synth_waveform || synth_preset_idx != o.synth_preset_idx ||
            osc1_wave != o.osc1_wave || osc1_oct != o.osc1_oct || osc2_wave != o.osc2_wave ||
            osc2_semi != o.osc2_semi || sub_oct != o.sub_oct || voice_mode_syn != o.voice_mode_syn ||
            unison_voices != o.unison_voices || hard_sync != o.hard_sync || sub_square != o.sub_square ||
            drone_hold != o.drone_hold || !feq(osc1_shape, o.osc1_shape) || !feq(osc2_fine, o.osc2_fine) ||
            !feq(osc2_mix, o.osc2_mix) || !feq(fm_amount, o.fm_amount) || !feq(sub_level, o.sub_level) ||
            !feq(noise_level, o.noise_level) || !feq(glide_ms, o.glide_ms) || !feq(unison_detune, o.unison_detune) ||
            !feq(stereo_width, o.stereo_width) || !feq(mod_env_decay_ms, o.mod_env_decay_ms) ||
            !feq(pitch_env_semi, o.pitch_env_semi) || !feq(fm_env_amt, o.fm_env_amt) ||
            wasm_synth_path != o.wasm_synth_path || sfz_path != o.sfz_path ||
            wasm_synth_params.size() != o.wasm_synth_params.size() || sfz_ccs.size() != o.sfz_ccs.size() ||
            amp_env_enabled != o.amp_env_enabled || !feq(env_attack_ms, o.env_attack_ms) ||
            !feq(env_decay_ms, o.env_decay_ms) || !feq(env_sustain, o.env_sustain) || !feq(env_release_ms, o.env_release_ms)) {
            return false;
        }
        for (size_t i = 0; i < wasm_synth_params.size(); ++i) {
            if (!feq(wasm_synth_params[i], o.wasm_synth_params[i])) return false;
        }
        for (size_t i = 0; i < sfz_ccs.size(); ++i) {
            if (sfz_ccs[i].first != o.sfz_ccs[i].first || !feq(sfz_ccs[i].second, o.sfz_ccs[i].second)) return false;
        }
        return true;
    }
    bool sample_equal(const ChannelUndo& o) const noexcept {
        return wav_path == o.wav_path && wav_filename == o.wav_filename && clip_ptr == o.clip_ptr &&
               audio_slices_equal(slices, o.slices) && slice_bands == o.slice_bands &&
               sample_start_frame == o.sample_start_frame && sample_end_frame == o.sample_end_frame &&
               loop_mode == o.loop_mode && loop_start_frame == o.loop_start_frame && loop_end_frame == o.loop_end_frame &&
               std::abs(loop_crossfade_ms - o.loop_crossfade_ms) < 1e-2f &&
               std::abs(beat_sync_bars - o.beat_sync_bars) < 1e-4f &&
               slice_play_through == o.slice_play_through && loop_clip == o.loop_clip &&
               voice_mode == o.voice_mode && warp_mode == o.warp_mode &&
               sample_tune_semitones == o.sample_tune_semitones && sample_tune_cents == o.sample_tune_cents &&
               std::abs(sample_base_bpm - o.sample_base_bpm) < 1e-2f &&
               sample_bpm_sync == o.sample_bpm_sync && sample_keys_as_slices == o.sample_keys_as_slices;
    }
    bool wasm_fx_equal(const ChannelUndo& o) const noexcept {
        if (wasm_fx_path != o.wasm_fx_path || wasm_fx_bypass != o.wasm_fx_bypass ||
            wasm_fx_params.size() != o.wasm_fx_params.size()) return false;
        for (size_t i = 0; i < wasm_fx_params.size(); ++i) {
            if (std::abs(wasm_fx_params[i] - o.wasm_fx_params[i]) > 1e-4f) return false;
        }
        return true;
    }
    bool phrases_equal(const ChannelUndo& o) const noexcept {
        if (active_phrase_id != o.active_phrase_id) return false;
        for (size_t i = 0; i < phrases.size(); ++i) {
            if (!rt_phrases_equal(phrases[i], o.phrases[i])) return false;
        }
        return true;
    }
    bool operator==(const ChannelUndo& o) const noexcept {
        return kind == o.kind && custom_name == o.custom_name && note_cols == o.note_cols &&
               std::abs(accent_rgb[0] - o.accent_rgb[0]) < 1e-3f &&
               std::abs(accent_rgb[1] - o.accent_rgb[1]) < 1e-3f &&
               std::abs(accent_rgb[2] - o.accent_rgb[2]) < 1e-3f &&
               mixer_equal(o) && sample_equal(o) && ode_equal(o) && mod_equal(o) &&
               auto_lanes == o.auto_lanes && wasm_fx_equal(o) && synth_equal(o) &&
               phrases_equal(o) && loop_decks_equal(loop_deck, o.loop_deck) && patterns == o.patterns;
    }
    bool operator!=(const ChannelUndo& o) const noexcept { return !(*this == o); }
};

struct UndoSnapshot {
    std::string label;
    int pat_idx{0};
    int num_steps{16};
    int time_sig_num{4};
    int time_sig_den{4};
    int steps_per_beat{4};
    float bpm{124.0f};
    float swing{0.0f};
    int scale_root{9};
    int scale_type{0};
    int num_channels{kInitialChannels};
    int num_patterns{kInitialPatterns};
    bool song_mode{false};
    std::vector<int> song_chain{0};
    int song_play_idx{0};
    std::vector<PatternMeta> pattern_meta;

    // Master & 2-Bus Chain
    float master_volume{0.85f};
    audio_core::dsp::ConsoleType console_type{audio_core::dsp::ConsoleType::Purest};
    float console_depth{0.0f};
    bool infrasonic{true}, ultrasonic{true}, chain_bypass{false}, limiter_enabled{true};
    float sidepass{0.0f}, stereo_width{1.0f}, bax_bass{0.0f}, bax_treble{0.0f};
    TwoBusCompMode comp_mode{TwoBusCompMode::ButterComp2};
    float comp_sc_hpf{0.0f}, comp_amount{0.0f}, comp_speed{0.5f}, comp_mix{1.0f};
    float tube_drive{0.0f}, interstage{0.0f}, sinew{0.0f}, pre_clip_db{0.0f}, clip_softness{0.0f}, output_trim_db{0.0f};
    float two_bus_morph{0.0f};
    std::array<TwoBusSnapshot, 4> two_bus_snaps{};

    std::vector<ChannelUndo> channels;

    bool two_bus_equal(const UndoSnapshot& o) const noexcept {
        auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-4f; };
        return console_type == o.console_type && feq(console_depth, o.console_depth) &&
               infrasonic == o.infrasonic && ultrasonic == o.ultrasonic && chain_bypass == o.chain_bypass &&
               limiter_enabled == o.limiter_enabled && feq(sidepass, o.sidepass) &&
               feq(stereo_width, o.stereo_width) && feq(bax_bass, o.bax_bass) && feq(bax_treble, o.bax_treble) &&
               comp_mode == o.comp_mode && feq(comp_sc_hpf, o.comp_sc_hpf) && feq(comp_amount, o.comp_amount) &&
               feq(comp_speed, o.comp_speed) && feq(comp_mix, o.comp_mix) && feq(tube_drive, o.tube_drive) &&
               feq(interstage, o.interstage) && feq(sinew, o.sinew) && feq(pre_clip_db, o.pre_clip_db) &&
               feq(clip_softness, o.clip_softness) && feq(output_trim_db, o.output_trim_db) &&
               feq(two_bus_morph, o.two_bus_morph) && two_bus_snaps == o.two_bus_snaps;
    }

    bool state_equals(const UndoSnapshot& o) const noexcept {
        auto feq = [](float a, float b) noexcept { return std::abs(a - b) < 1e-4f; };
        return num_steps == o.num_steps && time_sig_num == o.time_sig_num && time_sig_den == o.time_sig_den &&
               steps_per_beat == o.steps_per_beat && feq(bpm, o.bpm) && feq(swing, o.swing) &&
               scale_root == o.scale_root && scale_type == o.scale_type &&
               num_channels == o.num_channels && num_patterns == o.num_patterns &&
               song_mode == o.song_mode && song_chain == o.song_chain &&
               pattern_meta == o.pattern_meta && feq(master_volume, o.master_volume) &&
               two_bus_equal(o) && channels == o.channels;
    }
};

// ============================================================================
// Pattern Matrix Multi-Cell Selection & 2D Clipboard (Copy / Paste / Alias)
// ============================================================================
struct MatrixSelection {
    bool active{false};
    int anchor_pat{0};
    int anchor_ch{0};
    int pat_start{0};
    int pat_end{0};
    int ch_start{0};
    int ch_end{0};

    void clear() noexcept { active = false; }
    void set_from_anchor(int ap, int ac, int ep, int ec) noexcept {
        active = true;
        anchor_pat = ap;
        anchor_ch = ac;
        pat_start = std::min(ap, ep);
        pat_end   = std::max(ap, ep);
        ch_start  = std::min(ac, ec);
        ch_end    = std::max(ac, ec);
    }
    [[nodiscard]] bool contains(int p, int c) const noexcept {
        return active && p >= pat_start && p <= pat_end && c >= ch_start && c <= ch_end;
    }
    [[nodiscard]] int width_ch() const noexcept { return active ? (ch_end - ch_start + 1) : 0; }
    [[nodiscard]] int height_pats() const noexcept { return active ? (pat_end - pat_start + 1) : 0; }
};

struct MatrixCellClip {
    std::array<audio_core::sequencer::StepTrigger, audio_core::sequencer::Pattern::kMaxSteps> steps{};
    uint32_t num_steps{16};
    audio_core::sequencer::StepSubdivision subdivision{audio_core::sequencer::StepSubdivision::Sixteenth};
    audio_core::sequencer::PlayDirection direction{audio_core::sequencer::PlayDirection::Forward};
    float swing{0.0f};
    float gate{1.0f};
    int src_pat{0};
    int src_ch{0};
    int resolved_src_pat{0};
    std::vector<AutoLaneUndo> auto_lanes;
};

struct MatrixClipboard {
    int width_ch{0};
    int height_pats{0};
    std::vector<MatrixCellClip> cells;
    [[nodiscard]] bool empty() const noexcept { return width_ch <= 0 || height_pats <= 0 || cells.empty(); }
};

inline constexpr int kNumConsoleTypes = 7;

inline audio_core::dsp::ConsoleType console_from_order(int idx) noexcept {
    using CT = audio_core::dsp::ConsoleType;
    switch (std::clamp(idx, 0, kNumConsoleTypes - 1)) {
        case 0: return CT::Bypass;
        case 1: return CT::Purest;
        case 2: return CT::Spiral;
        case 3: return CT::InvSquare;
        case 4: return CT::Console1;
        case 5: return CT::BShifty;
        case 6: return CT::ConsoleZero;
        default: return CT::Bypass;
    }
}

inline int console_to_order(audio_core::dsp::ConsoleType t) noexcept {
    using CT = audio_core::dsp::ConsoleType;
    switch (t) {
        case CT::Bypass:      return 0;
        case CT::Purest:      return 1;
        case CT::Spiral:      return 2;
        case CT::InvSquare:   return 3;
        case CT::Console1:    return 4;
        case CT::BShifty:     return 5;
        case CT::ConsoleZero: return 6;
    }
    return 0;
}

inline const char* console_type_short_name(audio_core::dsp::ConsoleType t) noexcept {
    using CT = audio_core::dsp::ConsoleType;
    switch (t) {
        case CT::Bypass:      return "OFF";
        case CT::Purest:      return "Purest C5/8";
        case CT::Spiral:      return "Spiral C7";
        case CT::InvSquare:   return "InvSq C6";
        case CT::Console1:    return "Console1";
        case CT::BShifty:     return "PurestC3";
        case CT::ConsoleZero: return "CZero Tube";
    }
    return "OFF";
}

inline const char* comp_mode_short_name(TwoBusCompMode m) noexcept {
    return (m == TwoBusCompMode::Pressure5) ? "Pressure5" : "ButterComp2";
}

inline const char* clip_mode_short_name(TwoBusClipMode m) noexcept {
    switch (m) {
        case TwoBusClipMode::Off:        return "OFF";
        case TwoBusClipMode::ClipOnly2:  return "ClipOnly2";
        case TwoBusClipMode::ClipSoftly: return "ClipSoftly";
    }
    return "ClipOnly2";
}

struct GrooveApp {
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kBlockFrames = 512;
    static constexpr int kNumTwoBusSnapshots = 4;

    // Single-threaded inline RT execution -> zero futex wakeups / zero RT priority inversion!
    audio_core::MixerGraph mixer{kBlockFrames, false};
    std::array<GrooveChannel, kMaxChannels> channels{};
    int num_channels{kInitialChannels};
    std::shared_ptr<MasterChainInsert> master_chain;
    std::shared_ptr<WasmFxRackInsert> master_wasm_rack;
    int wasm_fx_browser_mode{0}; // 0 = replace primary WASM FX slot, 1 = append to serial WASM FX Rack
    audio_core::dsp::ConsoleType console_type{audio_core::dsp::ConsoleType::Purest};
    float console_depth{0.0f}; // K1 continuous Console Summing Depth (0.0 = exact bypass -> 1.0 = 1.35x hot!)
    std::array<TwoBusSnapshot, kNumTwoBusSnapshots> two_bus_snaps{};
    float two_bus_morph{0.0f}; // 0.0=Snap A .. 0.333=B .. 0.667=C .. 1.0=D
    int two_bus_last_morph_zone{0};

    Perspective view{Perspective::FlRack};
    Perspective last_seq_view{Perspective::FlRack};
    Perspective last_inst_view{Perspective::SampleEditor};
    bool is_playing{false};
    bool rec_armed{false};
    float bpm{124.0f};
    float swing{0.08f};
    int num_steps{16};
    int time_sig_num{4};
    int time_sig_den{4};
    int steps_per_beat{4};
    int num_patterns{kInitialPatterns};
    int active_pattern{0};

    int selected_ch{4};
    int selected_step{0};
    int seq_page{0}; // Active 16-step hardware page (0=1..16, 1=17..32, 2=33..48, 3=49..64)
    int phrase_edit_slot{0};
    int phrase_cursor_row{0};
    int phrase_cursor_col{0};
    int phrase_lib_cat{0};
    int phrase_lib_selected{-1};
    char phrase_lib_search[64]{};
    bool phrase_lib_auto_preview{true};
    bool phrase_lib_fit_scale{true};
    std::vector<std::filesystem::path> phrase_user_files;
    std::vector<std::string> phrase_vault_folders{"Drums", "Bass", "Chords", "Melody", "Sketchpad"};
    std::string phrase_save_folder{"Sketchpad"};
    std::string phrase_loaded_user_path;
    int brush_midi{kRootMidiNote}; // Active "Brush Note": last played/picked note used when tapping new steps!
    HoverDialTarget hover_dial{}; // Optional "Speed-Dial" mouse-hover grab target for Big Dial

    void set_brush_midi(int midi) noexcept {
        brush_midi = std::clamp(midi, 12, 96);
    }

    [[nodiscard]] int effective_brush_midi() const noexcept {
        return (scale_type > 0) ? quantize_midi_to_scale(brush_midi, scale_root, scale_type) : brush_midi;
    }

    void clear_hover_dial() noexcept {
        hover_dial.active = false;
        hover_dial.label.clear();
        hover_dial.adjust = nullptr;
    }

    void set_hover_dial(std::string lbl, std::function<std::string(GrooveApp&, int)> fn) {
        hover_dial.active = true;
        hover_dial.label = std::move(lbl);
        hover_dial.adjust = std::move(fn);
    }

    // ------------------------------------------------------------------------
    // 2-Bus Console Summing Synchronization & Snapshot-Morph (A <-> B <-> C <-> D)
    // ------------------------------------------------------------------------
    void apply_console_routing() noexcept {
        const bool bypassed = (master_chain && master_chain->chain_bypass());
        const bool active = (!bypassed && console_type != audio_core::dsp::ConsoleType::Bypass && console_depth > 0.001f);
        const auto routed_type = active ? console_type : audio_core::dsp::ConsoleType::Bypass;
        const float routed_depth = active ? std::clamp(console_depth * 1.35f, 0.02f, 1.35f) : 0.0f;
        for (int c = 0; c < kMaxChannels; ++c) {
            if (channels[c].track) {
                channels[c].track->set_console_type(routed_type);
                channels[c].track->set_console_depth(routed_depth);
            }
        }
        mixer.master_bus().set_console_type(routed_type);
        mixer.master_bus().set_console_depth(routed_depth);
    }

    void set_console_type(audio_core::dsp::ConsoleType t) noexcept {
        console_type = (t == audio_core::dsp::ConsoleType::Bypass) ? audio_core::dsp::ConsoleType::Purest : t;
        if (t == audio_core::dsp::ConsoleType::Bypass) console_depth = 0.0f;
        apply_console_routing();
    }

    void set_console_depth(float norm) noexcept {
        console_depth = std::clamp(norm, 0.0f, 1.0f);
        if (console_type == audio_core::dsp::ConsoleType::Bypass && console_depth > 0.001f) {
            console_type = audio_core::dsp::ConsoleType::Purest;
        }
        apply_console_routing();
    }

    void set_two_bus_bypass(bool byp) noexcept {
        if (master_chain) master_chain->set_chain_bypass(byp);
        apply_console_routing();
    }

    void init_default_two_bus_snapshots() {
        using CT = audio_core::dsp::ConsoleType;
        // Snap A: Clean Hygiene (100% neutral defaults — silent sub/ultrasonic/clip cleanup only!)
        TwoBusSnapshot a{};
        a.name = "Clean";
        a.console_type = CT::Purest;
        a.console_depth = 0.0f;
        a.comp_mode = TwoBusCompMode::ButterComp2;
        a.clip_enabled = true;
        a.clip_softness = 0.0f;
        a.infrasonic = true;
        a.ultrasonic = true;

        // Snap B: Warm Console Glue (gentle Purest summing, subtle Bessel polish & ButterComp2)
        TwoBusSnapshot b{};
        b.name = "Glue";
        b.console_type = CT::Purest;
        b.console_depth = 0.55f;
        b.sidepass = 0.28f;
        b.width = 1.03f;
        b.bax_bass = 0.6f;
        b.bax_treble = 0.5f;
        b.tube = 0.12f;
        b.interstage = 0.28f;
        b.sinew = 0.12f;
        b.comp_mode = TwoBusCompMode::ButterComp2;
        b.comp_sc_hpf = 0.38f; // ~52 Hz kick-clean sidechain
        b.comp_amt = 0.24f;
        b.comp_speed = 0.45f;
        b.comp_mix = 1.0f;
        b.pre_clip_db = 0.8f;
        b.clip_enabled = true;
        b.clip_softness = 0.15f;
        b.output_trim_db = 0.0f;
        b.infrasonic = true;
        b.ultrasonic = true;

        // Snap C: Vari-Mu Punch (Spiral Console7 + Pressure5 stereo-linked Vari-Mu + warm tube)
        TwoBusSnapshot c{};
        c.name = "Punch";
        c.console_type = CT::Spiral;
        c.console_depth = 0.74f;
        c.sidepass = 0.40f;
        c.width = 1.08f;
        c.bax_bass = 1.2f;
        c.bax_treble = 0.9f;
        c.tube = 0.28f;
        c.interstage = 0.48f;
        c.sinew = 0.22f;
        c.comp_mode = TwoBusCompMode::Pressure5;
        c.comp_sc_hpf = 0.52f; // ~74 Hz
        c.comp_amt = 0.34f;
        c.comp_speed = 0.62f;
        c.comp_mix = 0.85f;
        c.pre_clip_db = 2.4f;
        c.clip_enabled = true;
        c.clip_softness = 0.45f;
        c.output_trim_db = -0.6f;
        c.infrasonic = true;
        c.ultrasonic = true;

        // Snap D: Hot Analog Club (ConsoleZero Tube + dense Vari-Mu + Interstage + soft clipper knee)
        TwoBusSnapshot d{};
        d.name = "Hot";
        d.console_type = CT::ConsoleZero;
        d.console_depth = 0.92f;
        d.sidepass = 0.50f;
        d.width = 1.12f;
        d.bax_bass = 2.0f;
        d.bax_treble = 1.4f;
        d.tube = 0.48f;
        d.interstage = 0.68f;
        d.sinew = 0.36f;
        d.comp_mode = TwoBusCompMode::Pressure5;
        d.comp_sc_hpf = 0.62f; // ~96 Hz
        d.comp_amt = 0.50f;
        d.comp_speed = 0.72f;
        d.comp_mix = 0.78f;
        d.pre_clip_db = 4.6f;
        d.clip_enabled = true;
        d.clip_softness = 0.85f;
        d.output_trim_db = -1.2f;
        d.infrasonic = true;
        d.ultrasonic = true;

        two_bus_snaps = {a, b, c, d};
        two_bus_morph = 0.0f;
        two_bus_last_morph_zone = 0;
    }

    void capture_two_bus_snapshot(int idx) {
        if (!master_chain || idx < 0 || idx >= kNumTwoBusSnapshots) return;
        auto& sn = two_bus_snaps[idx];
        sn.console_depth  = console_depth;
        sn.sidepass       = master_chain->sidepass();
        sn.width          = master_chain->stereo_width();
        sn.bax_bass       = master_chain->bax_bass_db();
        sn.bax_treble     = master_chain->bax_treble_db();
        sn.tube           = master_chain->tube_drive();
        sn.interstage     = master_chain->interstage_blend();
        sn.sinew          = master_chain->sinew_amount();
        sn.comp_mode      = master_chain->comp_mode();
        sn.comp_sc_hpf    = master_chain->comp_sc_hpf();
        sn.comp_amt       = master_chain->comp_amount();
        sn.comp_speed     = master_chain->comp_speed();
        sn.comp_mix       = master_chain->comp_mix();
        sn.pre_clip_db    = master_chain->pre_clip_db();
        sn.clip_enabled   = master_chain->limiter_enabled();
        sn.clip_softness  = master_chain->clip_softness();
        sn.output_trim_db = master_chain->output_trim_db();
        sn.console_type   = console_type;
        sn.infrasonic     = master_chain->infrasonic_enabled();
        sn.ultrasonic     = master_chain->ultrasonic_enabled();
        char buf[64];
        std::snprintf(buf, sizeof(buf), "2-Bus Captured -> Snap %c (%s)", 'A' + idx, sn.name.c_str());
        status_banner = buf;
    }

    void recall_two_bus_snapshot(int idx) {
        if (!master_chain || idx < 0 || idx >= kNumTwoBusSnapshots) return;
        const auto& sn = two_bus_snaps[idx];
        two_bus_morph = static_cast<float>(idx) / static_cast<float>(kNumTwoBusSnapshots - 1);
        two_bus_last_morph_zone = idx;
        master_chain->set_infrasonic_enabled(sn.infrasonic);
        master_chain->set_ultrasonic_enabled(sn.ultrasonic);
        master_chain->set_sidepass(sn.sidepass);
        master_chain->set_stereo_width(sn.width);
        master_chain->set_bax_bass_db(sn.bax_bass);
        master_chain->set_bax_treble_db(sn.bax_treble);
        master_chain->set_comp_mode(sn.comp_mode);
        master_chain->set_comp_sc_hpf(sn.comp_sc_hpf);
        master_chain->set_comp_amount(sn.comp_amt);
        master_chain->set_comp_speed(sn.comp_speed);
        master_chain->set_comp_mix(sn.comp_mix);
        master_chain->set_tube_drive(sn.tube);
        master_chain->set_interstage_blend(sn.interstage);
        master_chain->set_sinew_amount(sn.sinew);
        master_chain->set_pre_clip_db(sn.pre_clip_db);
        master_chain->set_limiter_enabled(sn.clip_enabled);
        master_chain->set_clip_softness(sn.clip_softness);
        master_chain->set_output_trim_db(sn.output_trim_db);
        console_type = (sn.console_type == audio_core::dsp::ConsoleType::Bypass)
            ? audio_core::dsp::ConsoleType::Purest : sn.console_type;
        console_depth = sn.console_depth;
        apply_console_routing();
        char buf[64];
        std::snprintf(buf, sizeof(buf), "2-Bus Snap %c (%s)", 'A' + idx, sn.name.c_str());
        status_banner = buf;
    }

    void apply_two_bus_morph(float t) {
        if (!master_chain) return;
        two_bus_morph = std::clamp(t, 0.0f, 1.0f);
        const float scaled = two_bus_morph * static_cast<float>(kNumTwoBusSnapshots - 1);
        const int i0 = std::clamp(static_cast<int>(std::floor(scaled)), 0, kNumTwoBusSnapshots - 2);
        const int i1 = i0 + 1;
        const float f = std::clamp(scaled - static_cast<float>(i0), 0.0f, 1.0f);
        auto lerp = [f](float a, float b) noexcept { return a + (b - a) * f; };

        const auto& s0 = two_bus_snaps[i0];
        const auto& s1 = two_bus_snaps[i1];

        console_depth = lerp(s0.console_depth, s1.console_depth);
        master_chain->set_sidepass(lerp(s0.sidepass, s1.sidepass));
        master_chain->set_stereo_width(lerp(s0.width, s1.width));
        master_chain->set_bax_bass_db(lerp(s0.bax_bass, s1.bax_bass));
        master_chain->set_bax_treble_db(lerp(s0.bax_treble, s1.bax_treble));
        master_chain->set_comp_sc_hpf(lerp(s0.comp_sc_hpf, s1.comp_sc_hpf));
        master_chain->set_comp_amount(lerp(s0.comp_amt, s1.comp_amt));
        master_chain->set_comp_speed(lerp(s0.comp_speed, s1.comp_speed));
        master_chain->set_comp_mix(lerp(s0.comp_mix, s1.comp_mix));
        master_chain->set_tube_drive(lerp(s0.tube, s1.tube));
        master_chain->set_interstage_blend(lerp(s0.interstage, s1.interstage));
        master_chain->set_sinew_amount(lerp(s0.sinew, s1.sinew));
        master_chain->set_pre_clip_db(lerp(s0.pre_clip_db, s1.pre_clip_db));
        master_chain->set_clip_softness(lerp(s0.clip_softness, s1.clip_softness));
        master_chain->set_output_trim_db(lerp(s0.output_trim_db, s1.output_trim_db));

        // Update discrete character models cleanly when crossing snapshot zones
        const int zone = std::clamp(static_cast<int>(std::lround(scaled)), 0, kNumTwoBusSnapshots - 1);
        if (zone != two_bus_last_morph_zone) {
            two_bus_last_morph_zone = zone;
            const auto& sz = two_bus_snaps[zone];
            master_chain->set_infrasonic_enabled(sz.infrasonic);
            master_chain->set_ultrasonic_enabled(sz.ultrasonic);
            master_chain->set_comp_mode(sz.comp_mode);
            master_chain->set_limiter_enabled(sz.clip_enabled);
            console_type = (sz.console_type == audio_core::dsp::ConsoleType::Bypass)
                ? audio_core::dsp::ConsoleType::Purest : sz.console_type;
        }
        apply_console_routing();
    }

    void reset_two_bus_neutral() {
        if (!master_chain) return;
        master_chain->set_infrasonic_enabled(true);
        master_chain->set_ultrasonic_enabled(true);
        master_chain->set_chain_bypass(false);
        master_chain->set_sidepass(0.0f);
        master_chain->set_stereo_width(1.0f);
        master_chain->set_bax_bass_db(0.0f);
        master_chain->set_bax_treble_db(0.0f);
        master_chain->set_comp_mode(TwoBusCompMode::ButterComp2);
        master_chain->set_comp_sc_hpf(0.0f);
        master_chain->set_comp_amount(0.0f);
        master_chain->set_comp_speed(0.5f);
        master_chain->set_comp_mix(1.0f);
        master_chain->set_tube_drive(0.0f);
        master_chain->set_interstage_blend(0.0f);
        master_chain->set_sinew_amount(0.0f);
        master_chain->set_pre_clip_db(0.0f);
        master_chain->set_limiter_enabled(true);
        master_chain->set_clip_softness(0.0f);
        master_chain->set_output_trim_db(0.0f);
        console_type = audio_core::dsp::ConsoleType::Purest;
        console_depth = 0.0f;
        apply_console_routing();
        two_bus_morph = 0.0f;
        two_bus_last_morph_zone = 0;
        status_banner = "2-Bus Reset -> Clean Hygiene (Neutral)";
    }

    [[nodiscard]] int active_track_steps(int ch_idx = -1) const noexcept {
        const int c = std::clamp((ch_idx < 0) ? selected_ch : ch_idx, 0, std::max(0, num_channels - 1));
        return std::clamp(static_cast<int>(channels[c].seq->pattern(active_pattern).num_steps),
                          1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
    }

    [[nodiscard]] int active_track_num_pages(int ch_idx = -1) const noexcept {
        return std::max(1, (active_track_steps(ch_idx) + 15) / 16);
    }

    void clamp_seq_page() noexcept {
        const int max_p = std::max(0, active_track_num_pages(selected_ch) - 1);
        seq_page = std::clamp(seq_page, 0, max_p);
    }

    void sync_page_to_step(int step_idx) noexcept {
        if (step_idx >= 0) {
            seq_page = step_idx / 16;
            clamp_seq_page();
        }
    }

    static constexpr int steps_per_beat_for(audio_core::sequencer::StepSubdivision sub) noexcept {
        switch (sub) {
            case audio_core::sequencer::StepSubdivision::Quarter:          return 1;
            case audio_core::sequencer::StepSubdivision::Eighth:           return 2;
            case audio_core::sequencer::StepSubdivision::EighthTriplet:    return 3;
            case audio_core::sequencer::StepSubdivision::Sixteenth:        return 4;
            case audio_core::sequencer::StepSubdivision::SixteenthTriplet: return 6;
            case audio_core::sequencer::StepSubdivision::ThirtySecond:     return 8;
        }
        return 4;
    }

    // Non-destructive Bar-Preserving Grid Zoom!
    // Switching 1/16 (16 steps = 1 bar) -> 1/32 scales to 32 steps (STILL 1 FULL BAR, 2 Pages!)
    // and maps every existing note cleanly onto its exact musical beat position (with Undo!).
    bool zoom_track_grid(int ch_idx, audio_core::sequencer::StepSubdivision new_sub) {
        const int c = std::clamp(ch_idx, 0, std::max(0, num_channels - 1));
        auto& pat = channels[c].seq->pattern(active_pattern);
        if (pat.subdivision == new_sub) return false;

        const int old_spb = steps_per_beat_for(pat.subdivision);
        const int new_spb = steps_per_beat_for(new_sub);
        const int old_len = std::clamp(static_cast<int>(pat.num_steps), 1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
        const int new_len = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(old_len) * static_cast<double>(new_spb) / static_cast<double>(old_spb))),
            1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));

        push_undo("Grid Zoom");
        const auto old_steps = pat.steps;
        pat.clear();

        for (int i = 0; i < old_len; ++i) {
            const auto& src = old_steps[i];
            if (!src.active && !src.note_off) continue;
            const double exact_pos = (static_cast<double>(i) + static_cast<double>(src.micro_timing)) *
                                     static_cast<double>(new_spb) / static_cast<double>(old_spb);
            const int dst = std::clamp(static_cast<int>(std::floor(exact_pos + 1e-6)), 0, new_len - 1);
            const float frac = static_cast<float>(exact_pos - static_cast<double>(dst));

            if (!pat.steps[dst].active && !pat.steps[dst].note_off) {
                pat.steps[dst] = src;
                pat.steps[dst].micro_timing = std::clamp(frac, -0.5f, 0.5f);
            } else if (src.active && pat.steps[dst].active && frac > 0.25f && pat.steps[dst].ratchet_count == 1) {
                // Preserve 1/32 double-hits as an x2 ratchet when zooming back out to 1/16!
                pat.steps[dst].ratchet_count = 2;
            }
        }

        pat.subdivision = new_sub;
        pat.num_steps = static_cast<uint32_t>(new_len);
        selected_step = std::clamp(
            static_cast<int>(std::lround(static_cast<double>(selected_step) * static_cast<double>(new_spb) / static_cast<double>(old_spb))),
            0, new_len - 1);
        tracker_row = std::clamp(selected_step, 0, std::max(0, std::max(num_steps, new_len) - 1));
        sync_page_to_step(selected_step);

        const char* sub_nm = (new_sub == audio_core::sequencer::StepSubdivision::Quarter) ? "1/4"
                           : (new_sub == audio_core::sequencer::StepSubdivision::Eighth) ? "1/8"
                           : (new_sub == audio_core::sequencer::StepSubdivision::ThirtySecond) ? "1/32"
                           : "1/16";
        const int pages = std::max(1, (new_len + 15) / 16);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "CH%d Grid Zoom -> %s (%d steps, %d %s — bar length preserved)",
                      c + 1, sub_nm, new_len, pages, (pages == 1) ? "page" : "pages");
        status_banner = buf;
        return true;
    }
    int selected_mod_src{1}; // Start focused on ENV A (Multi-Point Custom Envelope!)
    int inspected_mod_dst{0}; // Target shown in Combined Result Waveform strip
    int mod_tab_submode{0};  // 0 = MODULATORS (Voice/Cycle), 1 = AUTOMATION (Per-Pattern P1..P8)
    int selected_auto_param{0}; // AutoParam 0..9
    AutoLane auto_clipboard{};
    bool auto_clipboard_has_data{false};

    // Sample, Slice & SFZ Region Editor UI State
    int sample_sel_slice{0};
    int sfz_sel_region{0};
    bool sfz_auto_follow{true};
    int sfz_last_followed_region{-1};
    int sfz_drag_handle{0}; // 0=none, 1=offset, 2=end, 3=loop_start, 4=loop_end
    int sfz_workbench_submode{0};      // 0 = Regions & Waveform, 1 = Internal FX Chains (1..4)
    bool sfz_route_all_key_layers{true}; // Route all velocity/RR layers on the same key together!
    float sample_detect_sens{0.40f};
    float sample_min_gap_ms{95.0f};
    int sample_max_slices{16};       // Top-N transient cap (8 / 16 / 32 / 64) -> zero visual overload!
    int sample_pad_bank{0};          // MPC 16-Pad Bank (0=A:1-16, 1=B:17-32, 2=C:33-48, 3=D:49-64)
    float sample_zoom{1.0f};
    float sample_scroll{0.0f};
    bool sample_click_audition{false}; // Click waveform selects only by default; toggle ON or Alt+Click / Enter to play
    bool auto_beatmatch_loops{true};   // Auto-detect BPM/Bars + WSOLA pitch-preserving loop sync on loop drop!
    bool sample_has_sel{false};
    uint32_t sample_sel_start{0};
    uint32_t sample_sel_end{0};
    uint32_t sample_rng{0x9E3779B9u};

    // FL Graph Editor state
    bool show_graph_editor{true};
    GraphLane graph_lane{GraphLane::Cutoff};

    // Renoise Tracker cursor & editing state (with per-track Polyphonic Note Column cursor!)
    int tracker_row{0};
    int tracker_ch{4};
    int tracker_note_col{0};
    int tracker_octave{3};
    int tracker_edit_step{1};
    bool tracker_auto_scroll{true};

    // Global Polyphonic Computer MIDI Keyboard state (supports multi-key chords!)
    static constexpr int kNumPianoKeys = 24;
    int held_key_index{-1};
    int held_key_midi{-1};
    std::array<int, kNumPianoKeys> held_keys_midi{};
    int chord_entry_row{-1};
    int chord_entry_col_next{0};
    int rec_note_on_step{-1};

    // Global Scale Lock (Tonleiter)
    int scale_root{9}; // A (matches A-minor starter groove)
    int scale_type{0}; // 0 = Off (Chromatic), 1 = Minor, 2 = Major, ...

    // Shared Range Selection & Clipboard (Tracker <-> FL Rack)
    PatternSelection selection{};
    PatternClipboard clipboard{};
    bool fl_select_mode{false};
    bool tracker_select_mode{false};

    // Renoise Pattern Matrix, 2D Selection/Clipboard, Drag-Copy/Alias & Song Sequence Chain
    bool show_matrix{true};
    bool matrix_has_focus{false};
    bool matrix_drag_alias_mode{false};
    MatrixSelection matrix_sel{};
    MatrixClipboard matrix_clip{};
    bool song_mode{false};
    std::vector<int> song_chain{0};
    int song_play_idx{0};
    int song_last_seen_pat{-1};
    std::array<PatternMeta, kMaxPatterns> pattern_meta{};
    std::array<audio_core::sequencer::StepTrigger, audio_core::sequencer::Pattern::kMaxSteps> matrix_block_clip{};
    bool matrix_block_has_data{false};

    static std::string sanitize_single_line(const std::string& raw, size_t max_len = 28) {
        std::string s;
        s.reserve(std::min(raw.size(), max_len));
        for (char ch : raw) {
            if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
            if (static_cast<unsigned char>(ch) < 32u) continue;
            s.push_back(ch);
            if (s.size() >= max_len) break;
        }
        while (!s.empty() && s.front() == ' ') s.erase(s.begin());
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }

    static void default_channel_rgb(int idx, float out[3]) noexcept {
        static constexpr float kBase[6][3] = {
            {0.84f, 0.30f, 0.20f}, {0.85f, 0.50f, 0.10f}, {0.12f, 0.58f, 0.52f},
            {0.48f, 0.36f, 0.78f}, {0.12f, 0.38f, 0.85f}, {0.16f, 0.62f, 0.35f},
        };
        static constexpr float kExtra[10][3] = {
            {0.18f, 0.50f, 0.72f}, {0.72f, 0.36f, 0.52f}, {0.32f, 0.58f, 0.24f}, {0.74f, 0.48f, 0.16f}, {0.38f, 0.44f, 0.76f},
            {0.14f, 0.56f, 0.62f}, {0.68f, 0.28f, 0.32f}, {0.46f, 0.52f, 0.20f}, {0.58f, 0.34f, 0.68f}, {0.26f, 0.46f, 0.60f}
        };
        if (idx >= 0 && idx < 6) {
            out[0] = kBase[idx][0]; out[1] = kBase[idx][1]; out[2] = kBase[idx][2];
        } else {
            const int ec = std::max(0, idx - 6) % 10;
            out[0] = kExtra[ec][0]; out[1] = kExtra[ec][1]; out[2] = kExtra[ec][2];
        }
    }

    [[nodiscard]] bool is_sfz_channel(int c) const noexcept {
        return (c >= 0 && c < kMaxChannels &&
                channels[c].kind == ChannelKind::SynthVoice &&
                channels[c].synth && channels[c].synth->is_sfz_active());
    }

    [[nodiscard]] bool is_sfz_drum_kit(int c) const noexcept {
        return is_sfz_channel(c) && channels[c].synth->is_sfz_drum_kit();
    }

    [[nodiscard]] std::string channel_display_name(int c, bool include_prefix = true,
                                                   bool include_ode = false, size_t max_chars = 0) const {
        if (c < 0 || c >= kMaxChannels) return "CH?";
        const auto& ch = channels[c];
        const bool is_sfz = is_sfz_channel(c);
        const std::string pfx = (is_sfz ? "Z" : ((ch.kind == ChannelKind::SampleSlot) ? "S" : "CH")) + std::to_string(c + 1);
        std::string res;
        if (!ch.custom_name.empty()) {
            res = include_prefix ? (pfx + " " + ch.custom_name) : ch.custom_name;
        } else if (is_sfz) {
            res = include_prefix ? (pfx + " " + ch.synth->sfz_name()) : ch.synth->sfz_name();
        } else if (ch.kind == ChannelKind::SampleSlot) {
            if (ch.wav_filename.empty()) {
                res = include_prefix ? (pfx + (include_ode ? " [Drop Audio/SFZ]" : " [WAV]")) : "[WAV]";
            } else {
                res = include_prefix ? (pfx + " " + ch.wav_filename) : ch.wav_filename;
            }
        } else if (ch.synth && ch.synth->engine_mode() == SynthEngineMode::WasmSynth && ch.synth->has_wasm_synth()) {
            res = include_prefix ? (pfx + " " + ch.synth->wasm_name()) : ch.synth->wasm_name();
        } else {
            const char* wf_tag = osc_wave_label(ch.synth ? ch.synth->osc1_wave.load(std::memory_order_relaxed) : static_cast<int>(ch.synth_waveform));
            if (include_ode) {
                const char* mode_tag = (ch.ode_lpg && ch.ode_lpg->mode() == 4) ? "LPG" : "ODE";
                res = include_prefix ? (pfx + " " + std::string(wf_tag) + " · " + mode_tag)
                                     : (std::string(wf_tag) + " · " + mode_tag);
            } else {
                res = include_prefix ? (pfx + " " + std::string(wf_tag)) : std::string(wf_tag);
            }
        }
        if (max_chars > 2 && res.size() > max_chars) {
            res = res.substr(0, max_chars - 1) + "~";
        }
        return res;
    }

    [[nodiscard]] std::string channel_short_pill(int c) const {
        if (c < 0 || c >= kMaxChannels) return "CH?";
        const auto& ch = channels[c];
        const bool is_sfz = is_sfz_channel(c);
        const std::string pfx = (is_sfz ? "Z" : ((ch.kind == ChannelKind::SampleSlot) ? "S" : "CH")) + std::to_string(c + 1);
        if (!ch.custom_name.empty()) {
            std::string sub = ch.custom_name;
            if (sub.size() > 7) sub = sub.substr(0, 6) + "~";
            return std::to_string(c + 1) + ":" + sub;
        }
        return pfx;
    }

    [[nodiscard]] std::string pattern_display_name(int p, bool short_form = false, size_t max_chars = 0) const {
        const int idx = std::clamp(p, 0, kMaxPatterns - 1);
        const std::string base = "P" + std::to_string(idx + 1);
        const std::string& nm = pattern_meta[idx].name;
        std::string res = nm.empty() ? base : (short_form ? (base + " " + nm) : (base + " · " + nm));
        if (max_chars > 2 && res.size() > max_chars) {
            res = res.substr(0, max_chars - 1) + "~";
        }
        return res;
    }

    [[nodiscard]] bool any_pattern_has_name() const noexcept {
        for (int p = 0; p < num_patterns; ++p) {
            if (!pattern_meta[p].name.empty()) return true;
        }
        return false;
    }

    // Universal Full-State Auto-Diff Undo / Redo Stack (Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z)
    static constexpr size_t kMaxUndo = 100;
    std::vector<UndoSnapshot> undo_stack;
    std::vector<UndoSnapshot> redo_stack;
    UndoSnapshot undo_baseline{};
    bool undo_baseline_ready{false};
    std::string pending_undo_label;
    bool undo_force_commit{false};
    bool undo_gesture_was_active{false};
    bool undo_debounce_pending{false};
    std::chrono::steady_clock::time_point undo_debounce_until{};
    std::chrono::steady_clock::time_point undo_last_poll{};

    // Discovered Sovereign & Airwindows WASM3 FX & Synth Plugins
    struct WasmPluginEntry {
        std::filesystem::path path;
        std::string name;
        std::string category;
        std::string description;
        bool is_airwindows{false};
        bool recommended{false};
        int num_params{-1};
    };
    std::vector<std::filesystem::path> wasm_catalog;
    std::vector<WasmPluginEntry> wasm_fx_entries;
    std::vector<std::filesystem::path> wasm_synth_catalog;
    char wasm_fx_search[64]{};
    int wasm_fx_cat_idx{0};
    bool wasm_fx_only_recommended{false};

    // Named Multi-Project Management (~/Music/AethelProjects/*.aethel — synced cross-device!)
    struct ProjectEntry {
        std::string name;
        std::string path;
        std::string mtime_str;
        std::filesystem::file_time_type mtime{};
        uint64_t bytes{0};
    };
    std::string active_project_name;
    std::string active_project_path;
    char project_save_name[96]{};
    char project_search[64]{};
    std::vector<ProjectEntry> project_entries;

    // Sample browser & Right Inspector state
    bool show_browser{false};
    bool show_inspector{true};
    std::string browser_dir;
    std::vector<std::filesystem::path> browser_dirs;
    std::vector<std::filesystem::path> browser_wavs;
    char browser_search[64]{};
    std::string browser_last_query;
    std::string browser_last_search_dir;
    std::vector<std::filesystem::path> browser_search_results;
    std::string status_banner{"SPACE: Play | ESC: Stop Voices | Ctrl+F11/F12: -/+Oct | TAB/F1-F6: Views | ?: Keys"};

    // Multi-Device Ergonomic UI Scale (80% .. 150% razor-sharp HiDPI pre-baked TrueType tiers!)
    static constexpr int kNumUiScales = 6;
    static constexpr int kDefaultUiScaleIdx = 2; // 100%
    static constexpr float kUiScaleValues[kNumUiScales] = {0.80f, 0.90f, 1.00f, 1.15f, 1.30f, 1.50f};
    static constexpr const char* kUiScaleLabels[kNumUiScales] = {"80%", "90%", "100%", "115%", "130%", "150%"};
    int ui_scale_idx{kDefaultUiScaleIdx};
    float ui_scale{1.0f};
    void* mono_font{nullptr}; // Crisp monospace ImFont* for Tracker & numeric alignment
    std::function<void(int)> apply_ui_scale_cb;

    [[nodiscard]] float sc(float px) const noexcept { return std::round(px * ui_scale); }
    [[nodiscard]] float sm_btn_h() const noexcept { return std::round(23.0f * ui_scale); }
    [[nodiscard]] float btn_h() const noexcept { return std::round(26.0f * ui_scale); }
    [[nodiscard]] float hero_btn_h() const noexcept { return std::round(29.0f * ui_scale); }

    static std::string ui_prefs_path() {
        return (std::filesystem::path(config_dir_path()) / "ui_prefs.txt").string();
    }

    void save_ui_prefs() const {
        std::ostringstream out;
        out << "AETHEL_UI_PREFS_V2\n";
        out << "UI_SCALE_IDX " << ui_scale_idx << "\n";
        out << "SHOW_MATRIX " << (show_matrix ? 1 : 0) << "\n";
        out << "SHOW_INSPECTOR " << (show_inspector ? 1 : 0) << "\n";
        out << "SHOW_GRAPH " << (show_graph_editor ? 1 : 0) << "\n";
        write_text_atomic(ui_prefs_path(), out.str());
    }

    bool load_ui_prefs() {
        std::ifstream in(ui_prefs_path());
        if (!in.is_open()) return false;
        std::string hdr;
        if (!std::getline(in, hdr)) return false;
        const bool is_v1 = (hdr == "AETHEL_UI_PREFS_V1");
        const bool is_v2 = (hdr == "AETHEL_UI_PREFS_V2");
        if (!is_v1 && !is_v2) return false;
        std::string line;
        bool got_scale = false;
        while (std::getline(in, line)) {
            std::istringstream iss(line);
            std::string tag;
            iss >> tag;
            if (tag == "UI_SCALE_IDX") {
                int idx = kDefaultUiScaleIdx;
                if (iss >> idx) {
                    if (is_v1) idx += 1; // V1 started at 90% (idx 0); V2 adds 80% at idx 0
                    ui_scale_idx = std::clamp(idx, 0, kNumUiScales - 1);
                    ui_scale = kUiScaleValues[ui_scale_idx];
                    got_scale = true;
                }
            } else if (tag == "SHOW_MATRIX") {
                int v = 1; if (iss >> v) show_matrix = (v != 0);
            } else if (tag == "SHOW_INSPECTOR") {
                int v = 1; if (iss >> v) show_inspector = (v != 0);
            } else if (tag == "SHOW_GRAPH") {
                int v = 1; if (iss >> v) show_graph_editor = (v != 0);
            }
        }
        return got_scale;
    }

    void set_ui_scale_index(int idx, bool persist = true) {
        ui_scale_idx = std::clamp(idx, 0, kNumUiScales - 1);
        ui_scale = kUiScaleValues[ui_scale_idx];
        if (apply_ui_scale_cb) apply_ui_scale_cb(ui_scale_idx);
        if (persist) save_ui_prefs();
        status_banner = std::string("UI Zoom: ") + kUiScaleLabels[ui_scale_idx] + " (Ctrl+ / Ctrl- / Ctrl+0)";
    }

    // Crash-Safe Atomic Autosave State (every 20s when dirty + on clean exit)
    std::chrono::steady_clock::time_point last_autosave_tp{std::chrono::steady_clock::now()};
    size_t last_autosave_hash{0};
    std::string autosave_badge{"Autosave: ready"};

    std::string audio_driver_label{"Initializing..."};
    std::function<std::vector<std::pair<std::string, std::string>>()> list_output_sinks;
    std::function<std::string()> get_active_sink_display;
    std::function<bool(const std::string&)> set_output_sink;
    std::function<std::string()> get_active_cue_sink_display;
    std::function<bool(const std::string&)> set_cue_output_sink;
    std::function<void(bool)> set_audio_render_paused;

    void init() {
        mixer.clock().set_sample_rate(kSampleRate);
        mixer.clock().set_bpm(bpm);
        mixer.clock().set_playing(false);

        master_chain = std::make_shared<MasterChainInsert>();
        master_chain->init(kSampleRate);
        init_default_two_bus_snapshots();
        mixer.master_bus().slot(0).set_processor(master_chain);
        master_wasm_rack = std::make_shared<WasmFxRackInsert>();
        master_wasm_rack->init(kSampleRate);
        mixer.master_bus().slot(1).set_processor(master_wasm_rack);
        mixer.set_master_volume(0.85f);

        struct InitSpec {
            const char* name;
            ChannelKind kind;
            audio_core::dsp::Waveform wf;
            int ode_mode;
            float cutoff;
            float drive;
            float mem;
            float pdrive;
            float env_a, env_d, env_s, env_r;
            float r, g, b;
        };

        static constexpr float kExtraColors[10][3] = {
            {0.18f, 0.50f, 0.72f}, {0.72f, 0.36f, 0.52f}, {0.32f, 0.58f, 0.24f}, {0.74f, 0.48f, 0.16f}, {0.38f, 0.44f, 0.76f},
            {0.14f, 0.56f, 0.62f}, {0.68f, 0.28f, 0.32f}, {0.46f, 0.52f, 0.20f}, {0.58f, 0.34f, 0.68f}, {0.26f, 0.46f, 0.60f}
        };

        const std::array<InitSpec, kInitialChannels> specs = {{
            {"S1 · SAMPLE 1",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.84f, 0.30f, 0.20f},
            {"S2 · SAMPLE 2",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.85f, 0.50f, 0.10f},
            {"S3 · SAMPLE 3",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.12f, 0.58f, 0.52f},
            {"S4 · SAMPLE 4",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.48f, 0.36f, 0.78f},
            {"CH5 · ACID SAW",  ChannelKind::SynthVoice, audio_core::dsp::Waveform::Saw,      1,   720.0f, 0.45f, 0.40f, 0.32f, 2.0f, 190.0f, 0.55f, 110.0f, 0.12f, 0.38f, 0.85f},
            {"CH6 · LPG PLUCK", ChannelKind::SynthVoice, audio_core::dsp::Waveform::Saw,      4,  1100.0f, 0.55f, 0.75f, 0.25f, 1.0f, 460.0f, 0.55f, 380.0f, 0.16f, 0.62f, 0.35f},
        }};

        num_channels = kInitialChannels;
        for (int i = 0; i < kMaxChannels; ++i) {
            auto& ch = channels[i];
            const bool has_spec = (i < kInitialChannels);
            ch.index = i;
            ch.kind = has_spec ? specs[i].kind : ChannelKind::SynthVoice;
            ch.label = has_spec ? std::string(specs[i].name) : ("CH" + std::to_string(i + 1) + " · TRACK");
            ch.synth_waveform = has_spec ? specs[i].wf : audio_core::dsp::Waveform::Saw;
            if (has_spec) {
                ch.accent_rgb[0] = specs[i].r;
                ch.accent_rgb[1] = specs[i].g;
                ch.accent_rgb[2] = specs[i].b;
            } else {
                const int ec = (i - kInitialChannels) % 10;
                ch.accent_rgb[0] = kExtraColors[ec][0];
                ch.accent_rgb[1] = kExtraColors[ec][1];
                ch.accent_rgb[2] = kExtraColors[ec][2];
            }

            ch.track = mixer.allocate_track(ch.label);
            ch.track->route_to_master();
            ch.track->set_gain(0.85f);
            ch.track->set_active(i < num_channels);

            std::shared_ptr<audio_core::sampling::AudioClip> initial_clip = nullptr;
            if (ch.kind == ChannelKind::SynthVoice) {
                initial_clip = make_polyblep_voice_clip(ch.synth_waveform, kSampleRate);
            }
            ch.seq = std::make_shared<audio_core::sequencer::StepSequencer>(initial_clip);
            ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Monophonic);
            if (has_spec) {
                ch.seq->set_amp_adsr(specs[i].env_a, specs[i].env_d, specs[i].env_s, specs[i].env_r);
            } else {
                ch.seq->set_amp_adsr(2.0f, 180.0f, 0.55f, 140.0f);
            }
            ch.seq->set_amp_env_enabled(ch.kind == ChannelKind::SynthVoice);
            ch.seq->set_loop_clip(ch.kind == ChannelKind::SynthVoice);
            ch.seq->set_live_synth(ch.kind == ChannelKind::SynthVoice, ch.synth_waveform);
            for (int p = 0; p < kMaxPatterns; ++p) {
                ch.seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
                ch.seq->pattern(p).swing = swing;
            }
            ch.track->set_sequencer(ch.seq);
            ch.track->enable_sequencer(true);

            ch.ode_lpg = std::make_shared<LiquidOdeLpgInsert>();
            ch.ode_lpg->bind_sources(ch.seq.get(), &mixer.clock());
            ch.ode_lpg->init(kSampleRate);
            ch.synth = std::make_shared<ChannelSynthEngine>();
            ch.synth->bind_sources(ch.seq.get(), ch.ode_lpg.get());
            ch.synth->init(kSampleRate);
            ch.synth->set_basic_waveform(ch.synth_waveform);
            ch.seq->set_synth_engine(ch.synth);
            if (has_spec) {
                ch.ode_lpg->set_mode(specs[i].ode_mode);
                ch.ode_lpg->set_cutoff_hz(specs[i].cutoff);
                ch.ode_lpg->set_drive(specs[i].drive);
                ch.ode_lpg->set_memory_depth(specs[i].mem);
                ch.ode_lpg->set_purest_drive(specs[i].pdrive);
            } else {
                ch.ode_lpg->set_mode(1);
                ch.ode_lpg->set_cutoff_hz(2400.0f);
                ch.ode_lpg->set_drive(0.25f);
                ch.ode_lpg->set_memory_depth(0.45f);
                ch.ode_lpg->set_purest_drive(0.15f);
            }
            ch.track->slot(0).set_processor(ch.ode_lpg);
            ch.auto_vol_pan = std::make_shared<TrackAutoGainPanInsert>();
            ch.auto_vol_pan->bind_source(ch.ode_lpg.get());
            ch.auto_vol_pan->init(kSampleRate);
            ch.track->slot(2).set_processor(ch.auto_vol_pan);
            ch.wasm_fx_rack = std::make_shared<WasmFxRackInsert>();
            ch.wasm_fx_rack->init(kSampleRate);
            ch.track->slot(3).set_processor(ch.wasm_fx_rack);
        }

        // Default Cross-Wired Eurorack Patch on CH5 (ACID SAW):
        //   - ENV A (Multi-Point Acid Pluck) -> ODE Cutoff (+65%)
        //   - CLOCK LFO (2 Bars)             -> ENV A Length/Decay (+72%)  [LFO modulating Env Decay!]
        //   - ENV B (4-Bar Looping Build-Up) -> ENV A Curve (-45%) & ODE Drive (+30%)  [Env-to-Env!]
        channels[4].ode_lpg->env_a().load_preset(0);
        channels[4].ode_lpg->env_a().length_ms.store(190.0f, std::memory_order_relaxed);
        channels[4].ode_lpg->env_a().curve.store(0.0f, std::memory_order_relaxed);
        channels[4].ode_lpg->env_b().load_preset(3);
        channels[4].ode_lpg->env_b().sync.store(true, std::memory_order_relaxed);
        channels[4].ode_lpg->env_b().sync_div_idx.store(8, std::memory_order_relaxed); // 4 Bars
        channels[4].ode_lpg->env_b().loop.store(true, std::memory_order_relaxed);
        channels[4].ode_lpg->set_lfo1(1, 0.5f, true, 7, 0.0f, true, false); // 2 Bars Var-Tri
        channels[4].ode_lpg->set_route(0, true, static_cast<int>(ModSrc::EnvA),     static_cast<int>(ModDst::OdeCutoff), 0.65f, 0);
        channels[4].ode_lpg->set_route(1, true, static_cast<int>(ModSrc::ClockLfo), static_cast<int>(ModDst::EnvALength), 0.72f, 0);
        channels[4].ode_lpg->set_route(2, true, static_cast<int>(ModSrc::EnvB),     static_cast<int>(ModDst::EnvACurve), -0.45f, 0);
        channels[4].ode_lpg->set_route(3, true, static_cast<int>(ModSrc::EnvB),     static_cast<int>(ModDst::OdeDrive),   0.30f, 0);

        // CH6 Buchla LPG Pluck:
        //   - VACTROL CdS -> PurestDrive (+32%)
        //   - CLOCK LFO (1 Bar) -> Dark Memory (+38%)
        channels[5].ode_lpg->set_lfo1(0, 0.5f, true, 6, 0.0f, true, false);
        channels[5].ode_lpg->set_route(0, true, static_cast<int>(ModSrc::Vactrol),  static_cast<int>(ModDst::PurestDrive), 0.32f, 0);
        channels[5].ode_lpg->set_route(1, true, static_cast<int>(ModSrc::ClockLfo), static_cast<int>(ModDst::DarkMemory),  0.38f, 0);

        // Starter Native Multi-Osc Synth patches on CH5 (Acid Saw Bass) & CH6 (Buchla FM Pluck)
        channels[4].synth->apply_preset(0, channels[4].seq.get());
        channels[4].synth_preset_idx = 0;
        channels[5].synth->apply_preset(1, channels[5].seq.get());
        channels[5].synth_preset_idx = 1;

        seed_starter_synth_pattern();
        apply_console_routing();
        init_browser_directory();
        refresh_wasm_catalog();
        refresh_phrase_user_files();

        // Preload our tiny 2.6 KB Stereo Plate Reverb .wasm on CH6 LPG Pluck if available!
        for (const auto& wp : wasm_catalog) {
            if (wp.filename() == "plate_reverb.wasm") {
                if (load_wasm_fx(5, wp.string()) && channels[5].wasm_fx) {
                    channels[5].wasm_fx->set_parameter(3, 0.24f); // tasteful 24% wet space
                    channels[5].mixer_pins = {0, 15}; // Pin ODE Cutoff + WASM Reverb Mix to CH6 Mixer strip!
                }
                break;
            }
        }

        // Crash-Safe Startup Auto-Restore: automatically open the newest state
        // between manual Save (default_kit.txt) and Autosave (autosave_session.txt)!
        const std::string kit_p = default_kit_path();
        const std::string auto_p = autosave_path();
        const bool has_kit = std::filesystem::exists(kit_p);
        const bool has_auto = std::filesystem::exists(auto_p);
        bool loaded_any = false;
        if (has_kit && has_auto) {
            std::error_code ec1, ec2;
            const auto t_kit = std::filesystem::last_write_time(kit_p, ec1);
            const auto t_auto = std::filesystem::last_write_time(auto_p, ec2);
            const bool prefer_auto = (!ec1 && !ec2 && t_auto > t_kit);
            if (prefer_auto && load_kit(auto_p)) {
                status_banner = "Restored last autosave session -> " + auto_p;
                autosave_badge = "Autosave: restored";
                loaded_any = true;
            } else if (load_kit(kit_p)) {
                status_banner = "Loaded saved kit: " + kit_p;
                loaded_any = true;
            } else if (!prefer_auto && load_kit(auto_p)) {
                status_banner = "Restored last autosave session -> " + auto_p;
                autosave_badge = "Autosave: restored";
                loaded_any = true;
            }
        } else if (has_auto && load_kit(auto_p)) {
            status_banner = "Restored last autosave session -> " + auto_p;
            autosave_badge = "Autosave: restored";
            loaded_any = true;
        } else if (has_kit && load_kit(kit_p)) {
            status_banner = "Loaded saved kit: " + kit_p;
            loaded_any = true;
        }
        (void)loaded_any;
        held_keys_midi.fill(-1);
        last_autosave_hash = std::hash<std::string>{}(serialize_kit_to_string());
        last_autosave_tp = std::chrono::steady_clock::now();
        init_undo_baseline();
    }

    void seed_starter_synth_pattern() {
        // Musical A-minor Acid + Buchla 292 LPG starter pattern with explicit OFF sustain spans
        // Sample slots S1..S4 intentionally start empty (no fake synthetic drums)
        auto& acid_p0 = channels[4].seq->pattern(0);
        acid_p0.clear();
        struct NoteStep { int step; int midi; float vel; uint8_t ratchet; float cutoff; };
        const NoteStep acid_notes[] = {
            { 0, 33, 0.95f, 1, 20000.0f}, // A1 (held 0..2 -> OFF on 2)
            { 3, 45, 0.85f, 1, 20000.0f}, // A2
            { 6, 40, 0.82f, 1, 20000.0f}, // E2 (held 6..8 -> OFF on 8)
            { 9, 33, 0.95f, 1, 20000.0f}, // A1
            {11, 43, 0.84f, 1, 20000.0f}, // G2
            {12, 45, 0.90f, 2, 20000.0f}, // A2 (2x ratchet)
            {14, 48, 0.85f, 1, 20000.0f}, // C3
        };
        for (const auto& ns : acid_notes) {
            acid_p0.set_step(ns.step, 0, ns.vel, midi_to_pitch_ratio(ns.midi),
                             100, false, 0.0f, 0.0f, 0.0f, 1,
                             ns.cutoff, 0.707f, audio_core::dsp::FilterType::Lowpass,
                             0.0f, 0.0f, 0.0f, 0.0f, ns.ratchet, 0.82f);
        }
        acid_p0.set_note_off(2);
        acid_p0.set_note_off(5);
        acid_p0.set_note_off(8);
        acid_p0.set_note_off(15);

        auto& lpg_p0 = channels[5].seq->pattern(0);
        lpg_p0.clear();
        const NoteStep lpg_notes[] = {
            { 0, 57, 0.90f, 1, 20000.0f}, // A3
            { 4, 60, 0.78f, 1, 20000.0f}, // C4
            { 7, 64, 0.82f, 2, 20000.0f}, // E4 (2x Buchla ring)
            {10, 67, 0.74f, 1, 20000.0f}, // G4
            {13, 64, 0.86f, 3, 20000.0f}, // E4 (3x ratchet burst)
        };
        for (const auto& ns : lpg_notes) {
            lpg_p0.set_step(ns.step, 0, ns.vel, midi_to_pitch_ratio(ns.midi),
                            100, false, 0.0f, 0.0f, 0.0f, 0,
                            ns.cutoff, 0.707f, audio_core::dsp::FilterType::Lowpass,
                            0.0f, 0.0f, 0.0f, 0.0f, ns.ratchet, 0.78f);
        }
        lpg_p0.set_note_off(2);
        lpg_p0.set_note_off(6);
        lpg_p0.set_note_off(12);
    }

    void set_playing(bool play) {
        is_playing = play;
        mixer.clock().set_playing(play);
        if (!play) {
            mixer.clock().set_sample_position(0);
            for (auto& ch : channels) {
                ch.seq->stop();
            }
        }
    }

    void sync_swing_meta() {
        for (auto& ch : channels) {
            for (int p = 0; p < kMaxPatterns; ++p) {
                ch.seq->pattern(p).swing = swing;
            }
        }
    }

    void sync_pattern_meta() {
        num_steps = std::clamp(num_steps, 4, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
        steps_per_beat = std::clamp(steps_per_beat, 2, 8);
        selected_step = std::clamp(selected_step, 0, num_steps - 1);
        tracker_row = std::clamp(tracker_row, 0, num_steps - 1);
        for (auto& ch : channels) {
            for (int p = 0; p < kMaxPatterns; ++p) {
                ch.seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
                ch.seq->pattern(p).swing = swing;
            }
        }
    }

    void set_pattern_steps_and_sig(int steps, int sig_num, int sig_den, int grp) {
        num_steps = std::clamp(steps, 4, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
        time_sig_num = std::clamp(sig_num, 2, 16);
        time_sig_den = (sig_den == 8 || sig_den == 16) ? sig_den : 4;
        steps_per_beat = std::clamp(grp, 2, 8);
        selection.clear();
        sync_pattern_meta();
        char b[80];
        std::snprintf(b, sizeof(b), "Sequencer: %d/%d  (%d Steps, Beat Grp %d)",
                      time_sig_num, time_sig_den, num_steps, steps_per_beat);
        status_banner = b;
    }

    // Smart 4-Tab Architecture (F1 Sequencer | F2 Instrument | F3 Mod/Auto | F4 Mixer):
    // Remembers last sub-view when returning from another tab; pressing again toggles sub-view!
    void switch_to_tab_group(int group) {
        const bool in_seq  = (view == Perspective::FlRack || view == Perspective::RenoiseTracker);
        const bool in_inst = (view == Perspective::SampleEditor || view == Perspective::LoopDeck ||
                              view == Perspective::SynthEditor  || view == Perspective::PhraseEditor);
        if (in_seq)  last_seq_view = view;
        if (in_inst) last_inst_view = view;

        if (group == 0) {
            if (in_seq) {
                view = (view == Perspective::FlRack) ? Perspective::RenoiseTracker : Perspective::FlRack;
            } else {
                view = (last_seq_view == Perspective::RenoiseTracker) ? Perspective::RenoiseTracker : Perspective::FlRack;
            }
            last_seq_view = view;
        } else if (group == 1) {
            if (in_inst) {
                if (view == Perspective::SampleEditor) view = Perspective::LoopDeck;
                else if (view == Perspective::LoopDeck) view = Perspective::SynthEditor;
                else if (view == Perspective::SynthEditor) view = Perspective::PhraseEditor;
                else view = Perspective::SampleEditor;
            } else {
                view = (last_inst_view == Perspective::LoopDeck || last_inst_view == Perspective::SynthEditor ||
                        last_inst_view == Perspective::PhraseEditor)
                    ? last_inst_view : Perspective::SampleEditor;
            }
            last_inst_view = view;
        } else if (group == 2) {
            if (view == Perspective::Modulation) {
                mod_tab_submode = (mod_tab_submode == 0) ? 1 : 0;
            } else {
                view = Perspective::Modulation;
            }
        } else if (group == 3) {
            view = Perspective::Mixer;
        }
    }

    void select_pattern(int idx, bool immediate) {
        active_pattern = std::clamp(idx, 0, std::max(0, num_patterns - 1));
        for (auto& ch : channels) {
            if (immediate || !is_playing) {
                ch.seq->switch_pattern_immediate(static_cast<uint32_t>(active_pattern));
            } else {
                ch.seq->queue_pattern_switch(static_cast<uint32_t>(active_pattern),
                                             audio_core::sequencer::PatternSwitchMode::BarQuantized);
            }
        }
    }

    int add_pattern(bool clone_current = false) {
        if (num_patterns >= kMaxPatterns) {
            status_banner = "Max pattern limit reached (" + std::to_string(kMaxPatterns) + " patterns)";
            return -1;
        }
        const int src = active_pattern;
        const int new_idx = num_patterns++;
        pattern_meta[new_idx] = PatternMeta{};
        for (int c = 0; c < kMaxChannels; ++c) {
            channels[c].seq->pattern(new_idx).clear();
            channels[c].seq->pattern(new_idx).num_steps = static_cast<uint32_t>(num_steps);
            channels[c].seq->pattern(new_idx).swing = swing;
            channels[c].ode_lpg->clear_auto_pattern(new_idx);
        }
        if (clone_current) {
            clone_pattern(src, new_idx);
        }
        select_pattern(new_idx, !is_playing);
        status_banner = (clone_current ? ("Cloned P" + std::to_string(src + 1) + " -> new P")
                                       : "Added Pattern P") + std::to_string(new_idx + 1) +
                        " (" + std::to_string(num_patterns) + "/" + std::to_string(kMaxPatterns) + ")";
        return new_idx;
    }

    bool delete_pattern(int pat_idx) {
        if (num_patterns <= 1) return false;
        const int del = std::clamp(pat_idx, 0, num_patterns - 1);
        const int old_cnt = num_patterns;
        with_audio_paused([&]() {
            for (int c = 0; c < kMaxChannels; ++c) {
                // Before deleting `del`, promote the first alias of `del` into the new independent master!
                int promoted = -1;
                for (int p = 0; p < old_cnt; ++p) {
                    if (p == del) continue;
                    if (channels[c].seq->pattern(p).alias_source == static_cast<int8_t>(del)) {
                        if (promoted < 0) {
                            promoted = p;
                            channels[c].seq->pattern(p) = channels[c].seq->pattern(del);
                            channels[c].seq->pattern(p).alias_source = -1;
                            channels[c].ode_lpg->clone_auto_pattern(del, p);
                        } else {
                            channels[c].seq->pattern(p).alias_source = static_cast<int8_t>(promoted);
                        }
                    }
                }
                for (int p = del; p < old_cnt - 1; ++p) {
                    channels[c].seq->pattern(p) = channels[c].seq->pattern(p + 1);
                }
                channels[c].seq->pattern(old_cnt - 1).clear();
                channels[c].seq->pattern(old_cnt - 1).num_steps = static_cast<uint32_t>(num_steps);
                channels[c].seq->pattern(old_cnt - 1).swing = swing;
                // Remap alias_source indices after deletion shift
                for (int p = 0; p < old_cnt - 1; ++p) {
                    auto& pat = channels[c].seq->pattern(p);
                    if (pat.alias_source > static_cast<int8_t>(del)) {
                        --pat.alias_source;
                    } else if (pat.alias_source == static_cast<int8_t>(del) || pat.alias_source == static_cast<int8_t>(p)) {
                        pat.alias_source = -1;
                    }
                }
                channels[c].ode_lpg->shift_auto_patterns_after_delete(del, old_cnt);
            }
        });
        for (int p = del; p < old_cnt - 1; ++p) {
            pattern_meta[p] = pattern_meta[p + 1];
        }
        pattern_meta[old_cnt - 1] = PatternMeta{};
        --num_patterns;
        for (auto& sp : song_chain) {
            if (sp > del) --sp;
            sp = std::clamp(sp, 0, num_patterns - 1);
        }
        active_pattern = std::clamp(active_pattern, 0, num_patterns - 1);
        select_pattern(active_pattern, true);
        status_banner = "Deleted P" + std::to_string(del + 1) + " (" + std::to_string(num_patterns) + " patterns)";
        return true;
    }

    // ------------------------------------------------------------------------
    // Dynamic Track Management (+ Track / - Track, 1 .. kMaxChannels)
    // ------------------------------------------------------------------------
    int add_track(ChannelKind kind) {
        if (num_channels >= kMaxChannels) return -1;
        const int idx = num_channels++;
        auto& ch = channels[idx];
        ch.custom_name.clear();
        default_channel_rgb(idx, ch.accent_rgb);
        ch.track->set_active(true);
        ch.track->set_gain(0.85f);
        ch.track->set_pan(0.0f);
        ch.track->set_mute(false);
        ch.track->set_solo(false);
        for (int p = 0; p < kMaxPatterns; ++p) {
            ch.seq->pattern(p).clear();
            ch.seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
            ch.seq->pattern(p).swing = swing;
        }
        ch.seq->switch_pattern_immediate(static_cast<uint32_t>(active_pattern));
        if (kind == ChannelKind::SynthVoice) {
            set_synth_waveform(idx, audio_core::dsp::Waveform::Saw);
            ch.ode_lpg->set_mode(1);
            ch.ode_lpg->set_cutoff_hz(1800.0f);
        } else {
            ch.kind = ChannelKind::SampleSlot;
            ch.wav_path.clear();
            ch.wav_filename.clear();
            ch.seq->set_live_synth(false);
            ch.seq->set_loop_clip(false);
            ch.seq->set_amp_env_enabled(false);
            ch.ode_lpg->set_mode(0);
            show_browser = true;
            show_matrix = false;
        }
        selected_ch = idx;
        tracker_ch = idx;
        status_banner = "Added Track CH" + std::to_string(idx + 1) +
                        ((kind == ChannelKind::SynthVoice) ? " (PolyBLEP Synth)" : " (Sample Slot)");
        return idx;
    }

    bool remove_last_track() {
        if (num_channels <= 1) return false;
        const int idx = num_channels - 1;
        channels[idx].seq->stop();
        channels[idx].track->set_active(false);
        --num_channels;
        if (selected_ch >= num_channels) selected_ch = num_channels - 1;
        if (tracker_ch >= num_channels) tracker_ch = num_channels - 1;
        selection.clear();
        status_banner = "Removed Track CH" + std::to_string(idx + 1);
        return true;
    }

    // ------------------------------------------------------------------------
    // Universal Full-State Auto-Diff Undo / Redo Engine (Ctrl+Z / Ctrl+Y)
    // Logs EVERY action & EVERY parameter change with gesture coalescing!
    // ------------------------------------------------------------------------
    UndoSnapshot capture_snapshot(const std::string& label = "") const {
        UndoSnapshot s{};
        s.label = label;
        s.pat_idx = active_pattern;
        s.num_steps = num_steps;
        s.time_sig_num = time_sig_num;
        s.time_sig_den = time_sig_den;
        s.steps_per_beat = steps_per_beat;
        s.bpm = bpm;
        s.swing = swing;
        s.scale_root = scale_root;
        s.scale_type = scale_type;
        s.num_channels = num_channels;
        s.num_patterns = num_patterns;
        s.song_mode = song_mode;
        s.song_chain = song_chain;
        s.song_play_idx = song_play_idx;
        s.pattern_meta.assign(pattern_meta.begin(), pattern_meta.begin() + std::clamp(num_patterns, 1, kMaxPatterns));

        // Master & 2-Bus Chain
        s.master_volume = mixer.master_volume();
        s.console_type = console_type;
        s.console_depth = console_depth;
        if (master_chain) {
            s.infrasonic = master_chain->infrasonic_enabled();
            s.ultrasonic = master_chain->ultrasonic_enabled();
            s.chain_bypass = master_chain->chain_bypass();
            s.limiter_enabled = master_chain->limiter_enabled();
            s.sidepass = master_chain->sidepass();
            s.stereo_width = master_chain->stereo_width();
            s.bax_bass = master_chain->bax_bass_db();
            s.bax_treble = master_chain->bax_treble_db();
            s.comp_mode = master_chain->comp_mode();
            s.comp_sc_hpf = master_chain->comp_sc_hpf();
            s.comp_amount = master_chain->comp_amount();
            s.comp_speed = master_chain->comp_speed();
            s.comp_mix = master_chain->comp_mix();
            s.tube_drive = master_chain->tube_drive();
            s.interstage = master_chain->interstage_blend();
            s.sinew = master_chain->sinew_amount();
            s.pre_clip_db = master_chain->pre_clip_db();
            s.clip_softness = master_chain->clip_softness();
            s.output_trim_db = master_chain->output_trim_db();
        }
        s.two_bus_morph = two_bus_morph;
        s.two_bus_snaps = two_bus_snaps;

        const int nc = std::clamp(num_channels, 1, kMaxChannels);
        const int np = std::clamp(num_patterns, 1, kMaxPatterns);
        s.channels.resize(static_cast<size_t>(nc));
        for (int c = 0; c < nc; ++c) {
            const auto& ch = channels[c];
            auto& cu = s.channels[static_cast<size_t>(c)];
            cu.kind = ch.kind;
            cu.custom_name = ch.custom_name;
            cu.accent_rgb[0] = ch.accent_rgb[0];
            cu.accent_rgb[1] = ch.accent_rgb[1];
            cu.accent_rgb[2] = ch.accent_rgb[2];
            cu.mixer_pins = ch.mixer_pins;
            cu.synth_waveform = ch.synth_waveform;
            cu.synth_preset_idx = ch.synth_preset_idx;
            cu.note_cols = ch.seq ? ch.seq->note_cols() : 1u;

            if (ch.track) {
                cu.active = ch.track->is_active();
                cu.gain = ch.track->gain();
                cu.pan = ch.track->pan();
                cu.muted = ch.track->is_muted();
                cu.solo = ch.track->is_solo();
            }

            cu.wav_path = ch.wav_path;
            cu.wav_filename = ch.wav_filename;
            cu.slice_bands = ch.slice_bands;
            cu.sample_tune_semitones = ch.sample_tune_semitones;
            cu.sample_tune_cents = ch.sample_tune_cents;
            cu.sample_base_bpm = ch.sample_base_bpm;
            cu.sample_bpm_sync = ch.sample_bpm_sync;
            cu.sample_keys_as_slices = ch.sample_keys_as_slices;

            if (ch.seq) {
                cu.clip_ptr = ch.seq->clip();
                if (cu.clip_ptr) cu.slices = cu.clip_ptr->slices();
                cu.sample_start_frame = ch.seq->sample_start_frame();
                cu.sample_end_frame = ch.seq->sample_end_frame();
                cu.loop_mode = ch.seq->loop_mode();
                cu.loop_start_frame = ch.seq->loop_start_frame();
                cu.loop_end_frame = ch.seq->loop_end_frame();
                cu.loop_crossfade_ms = ch.seq->loop_crossfade_ms();
                cu.beat_sync_bars = ch.seq->beat_sync_bars();
                cu.slice_play_through = ch.seq->is_slice_play_through();
                cu.loop_clip = ch.seq->is_loop_clip();
                cu.voice_mode = ch.seq->voice_mode();
                cu.warp_mode = ch.seq->warp_mode();
                cu.amp_env_enabled = ch.seq->is_amp_env_enabled();
                cu.env_attack_ms = ch.seq->env_attack_ms();
                cu.env_decay_ms = ch.seq->env_decay_ms();
                cu.env_sustain = ch.seq->env_sustain();
                cu.env_release_ms = ch.seq->env_release_ms();
                cu.active_phrase_id = ch.seq->active_phrase_id();
                for (size_t pi = 0; pi < audio_core::sequencer::StepSequencer::kMaxPhrases; ++pi) {
                    cu.phrases[pi] = ch.seq->phrase(pi);
                }
                cu.loop_deck = ch.seq->loop_deck();

                cu.patterns.resize(static_cast<size_t>(np));
                for (int p = 0; p < np; ++p) {
                    const auto& pat = ch.seq->pattern(static_cast<size_t>(p));
                    auto& pu = cu.patterns[static_cast<size_t>(p)];
                    pu.num_steps = pat.num_steps;
                    pu.subdivision = pat.subdivision;
                    pu.direction = pat.direction;
                    pu.swing = pat.swing;
                    pu.gate = pat.gate;
                    pu.alias_source = pat.alias_source;
                    for (uint8_t st_i = 0; st_i < audio_core::sequencer::Pattern::kMaxSteps; ++st_i) {
                        if (pat.steps[st_i].has_any_content()) {
                            pu.active_steps.emplace_back(st_i, pat.steps[st_i]);
                        }
                    }
                }
            }

            if (ch.ode_lpg) {
                cu.ode_mode = ch.ode_lpg->mode();
                cu.ode_cutoff = ch.ode_lpg->cutoff_hz();
                cu.ode_drive = ch.ode_lpg->drive();
                cu.ode_memory = ch.ode_lpg->memory_depth();
                cu.ode_purest = ch.ode_lpg->purest_drive();
                cu.lfo_wave = ch.ode_lpg->lfo_wave();
                cu.lfo_rate = ch.ode_lpg->lfo_rate_hz();
                cu.lfo_sync = ch.ode_lpg->lfo_sync();
                cu.lfo_div = ch.ode_lpg->lfo_div_idx();
                cu.lfo_morph = ch.ode_lpg->lfo_morph();
                cu.lfo_bipolar = ch.ode_lpg->lfo_bipolar();
                cu.lfo_key_reset = ch.ode_lpg->lfo_key_reset();
                cu.chaos_div = ch.ode_lpg->chaos_div_idx();
                cu.chaos_lock = ch.ode_lpg->chaos_lock();
                cu.chaos_slew = ch.ode_lpg->chaos_slew_ms();
                cu.chaos_bipolar = ch.ode_lpg->chaos_bipolar();
                cu.env_a = MsegUndo::capture(ch.ode_lpg->env_a());
                cu.env_b = MsegUndo::capture(ch.ode_lpg->env_b());
                for (size_t r = 0; r < kMaxModRoutes; ++r) {
                    const auto& rt = ch.ode_lpg->route(r);
                    cu.routes[r] = ModRouteUndo{
                        rt.active.load(std::memory_order_relaxed),
                        rt.source.load(std::memory_order_relaxed),
                        rt.dest.load(std::memory_order_relaxed),
                        rt.depth.load(std::memory_order_relaxed),
                        rt.op.load(std::memory_order_relaxed)
                    };
                }
                for (int pat_i = 0; pat_i < kNumAutoPatterns; ++pat_i) {
                    for (int ap = 0; ap < kNumAutoParams; ++ap) {
                        const auto& lane = ch.ode_lpg->auto_lane(pat_i, ap);
                        if (lane.enabled.load(std::memory_order_relaxed)) {
                            cu.auto_lanes.push_back(AutoLaneUndo{pat_i, ap, MsegUndo::capture(lane.mseg)});
                        }
                    }
                }
            }

            cu.wasm_fx_path = ch.wasm_fx_path;
            if (ch.wasm_fx) {
                cu.wasm_fx_bypass = ch.wasm_fx->is_bypassed();
                const int nfp = ch.wasm_fx->num_params();
                cu.wasm_fx_params.resize(static_cast<size_t>(std::max(0, nfp)));
                for (int p = 0; p < nfp; ++p) {
                    cu.wasm_fx_params[static_cast<size_t>(p)] = ch.wasm_fx->get_parameter(static_cast<uint32_t>(p));
                }
            }

            if (ch.synth) {
                const auto& sy = *ch.synth;
                cu.has_synth = true;
                cu.synth_engine_mode = static_cast<int>(sy.engine_mode());
                cu.osc1_wave = sy.osc1_wave.load(std::memory_order_relaxed);
                cu.osc1_oct = sy.osc1_oct.load(std::memory_order_relaxed);
                cu.osc1_shape = sy.osc1_shape.load(std::memory_order_relaxed);
                cu.osc2_wave = sy.osc2_wave.load(std::memory_order_relaxed);
                cu.osc2_semi = sy.osc2_semi.load(std::memory_order_relaxed);
                cu.osc2_fine = sy.osc2_fine.load(std::memory_order_relaxed);
                cu.osc2_mix = sy.osc2_mix.load(std::memory_order_relaxed);
                cu.fm_amount = sy.fm_amount.load(std::memory_order_relaxed);
                cu.hard_sync = sy.hard_sync.load(std::memory_order_relaxed);
                cu.sub_level = sy.sub_level.load(std::memory_order_relaxed);
                cu.sub_oct = sy.sub_oct.load(std::memory_order_relaxed);
                cu.sub_square = sy.sub_square.load(std::memory_order_relaxed);
                cu.noise_level = sy.noise_level.load(std::memory_order_relaxed);
                cu.voice_mode_syn = sy.voice_mode.load(std::memory_order_relaxed);
                cu.glide_ms = sy.glide_ms.load(std::memory_order_relaxed);
                cu.unison_voices = sy.unison_voices.load(std::memory_order_relaxed);
                cu.unison_detune = sy.unison_detune.load(std::memory_order_relaxed);
                cu.stereo_width = sy.stereo_width.load(std::memory_order_relaxed);
                cu.mod_env_decay_ms = sy.mod_env_decay_ms.load(std::memory_order_relaxed);
                cu.pitch_env_semi = sy.pitch_env_semi.load(std::memory_order_relaxed);
                cu.fm_env_amt = sy.fm_env_amt.load(std::memory_order_relaxed);
                cu.drone_hold = sy.drone_hold.load(std::memory_order_relaxed);
                cu.drone_midi = sy.drone_midi.load(std::memory_order_relaxed);
                if (sy.has_wasm_synth()) {
                    cu.wasm_synth_path = sy.wasm_path();
                    const int nwp = sy.wasm_num_params();
                    cu.wasm_synth_params.resize(static_cast<size_t>(std::max(0, nwp)));
                    for (int p = 0; p < nwp; ++p) cu.wasm_synth_params[static_cast<size_t>(p)] = sy.wasm_param(p);
                }
                if (sy.has_sfz()) {
                    cu.sfz_path = sy.sfz_path();
                    auto inst = sy.sfz().instrument();
                    if (inst) {
                        for (size_t m = 0; m < std::min<size_t>(inst->cc_macros.size(), 16); ++m) {
                            const uint8_t ccn = static_cast<uint8_t>(std::clamp(inst->cc_macros[m].cc_num, 0, 127));
                            cu.sfz_ccs.emplace_back(ccn, sy.sfz_cc_base(ccn));
                        }
                    }
                }
            }
        }
        return s;
    }

    static std::string describe_state_diff(const UndoSnapshot& before, const UndoSnapshot& after) {
        if (std::abs(before.bpm - after.bpm) > 1e-3f) {
            char b[64];
            std::snprintf(b, sizeof(b), "Tempo %.1f -> %.1f BPM", before.bpm, after.bpm);
            return b;
        }
        if (std::abs(before.swing - after.swing) > 1e-3f) {
            char b[48];
            std::snprintf(b, sizeof(b), "Swing %.0f%% -> %.0f%%", before.swing * 100.0f, after.swing * 100.0f);
            return b;
        }
        if (before.num_steps != after.num_steps || before.time_sig_num != after.time_sig_num ||
            before.time_sig_den != after.time_sig_den || before.steps_per_beat != after.steps_per_beat) {
            return "Meter " + std::to_string(after.time_sig_num) + "/" + std::to_string(after.time_sig_den) +
                   " (" + std::to_string(after.num_steps) + "st)";
        }
        if (before.scale_root != after.scale_root || before.scale_type != after.scale_type) {
            return (after.scale_type > 0)
                ? (std::string("Scale: ") + kRootNames[std::clamp(after.scale_root, 0, 11)] + " " +
                   kScaleNames[std::clamp(after.scale_type, 0, kNumScaleTypes - 1)])
                : "Scale: Off";
        }
        if (before.num_patterns != after.num_patterns) {
            return (after.num_patterns > before.num_patterns)
                ? ("Add Pattern P" + std::to_string(after.num_patterns))
                : "Delete Pattern";
        }
        if (before.num_channels != after.num_channels) {
            return (after.num_channels > before.num_channels)
                ? ("Add Track CH" + std::to_string(after.num_channels))
                : "Remove Track";
        }
        if (before.song_mode != after.song_mode || before.song_chain != after.song_chain) {
            return "Edit Song Sequence";
        }
        if (before.pattern_meta != after.pattern_meta) {
            return "Edit Pattern Meta";
        }
        if (std::abs(before.master_volume - after.master_volume) > 1e-4f) {
            char b[48];
            std::snprintf(b, sizeof(b), "Master Vol %.0f%%", after.master_volume * 100.0f);
            return b;
        }
        if (!before.two_bus_equal(after)) {
            return "Edit 2-Bus Master";
        }
        const size_t nc = std::min(before.channels.size(), after.channels.size());
        for (size_t c = 0; c < nc; ++c) {
            const auto& bc = before.channels[c];
            const auto& ac = after.channels[c];
            if (bc == ac) continue;
            const std::string pfx = "CH" + std::to_string(c + 1);
            if (bc.note_cols != ac.note_cols) {
                return pfx + " Poly Columns (" + std::to_string(ac.note_cols) + ")";
            }
            if (bc.custom_name != ac.custom_name ||
                std::abs(bc.accent_rgb[0] - ac.accent_rgb[0]) > 1e-3f ||
                std::abs(bc.accent_rgb[1] - ac.accent_rgb[1]) > 1e-3f ||
                std::abs(bc.accent_rgb[2] - ac.accent_rgb[2]) > 1e-3f) {
                return pfx + " Name / Color";
            }
            if (!bc.mixer_equal(ac)) {
                if (bc.muted != ac.muted) return pfx + (ac.muted ? " Mute" : " Unmute");
                if (bc.solo != ac.solo) return pfx + (ac.solo ? " Solo" : " Unsolo");
                if (std::abs(bc.gain - ac.gain) > 1e-4f) return pfx + " Volume";
                if (std::abs(bc.pan - ac.pan) > 1e-4f) return pfx + " Pan";
                return pfx + " Mixer Pin";
            }
            if (!bc.ode_equal(ac)) return pfx + " Filter / ODE";
            if (!bc.wasm_fx_equal(ac)) return pfx + " WASM FX";
            if (!bc.synth_equal(ac)) return pfx + " Synth / Env";
            if (!bc.mod_equal(ac)) return pfx + " Mod Matrix / LFO";
            if (bc.auto_lanes != ac.auto_lanes) return pfx + " Automation";
            if (!bc.sample_equal(ac)) return pfx + " Sample / Slices";
            if (!bc.phrases_equal(ac)) return pfx + " Phrases";
            if (!loop_decks_equal(bc.loop_deck, ac.loop_deck)) return pfx + " Loop Deck";
            if (bc.patterns != ac.patterns) {
                for (size_t p = 0; p < std::min(bc.patterns.size(), ac.patterns.size()); ++p) {
                    if (bc.patterns[p].alias_source != ac.patterns[p].alias_source) {
                        return pfx + " Pattern Alias P" + std::to_string(p + 1);
                    }
                }
                return pfx + " Pattern Edit";
            }
            return pfx + " Parameter";
        }
        return "Parameter Change";
    }

    void restore_snapshot(const UndoSnapshot& s) {
        num_steps = std::clamp(s.num_steps, 4, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
        time_sig_num = std::clamp(s.time_sig_num, 2, 16);
        time_sig_den = (s.time_sig_den == 8 || s.time_sig_den == 16) ? s.time_sig_den : 4;
        steps_per_beat = std::clamp(s.steps_per_beat, 2, 8);
        bpm = std::clamp(s.bpm, 40.0f, 240.0f);
        mixer.clock().set_bpm(bpm);
        swing = std::clamp(s.swing, 0.0f, 1.0f);
        scale_root = std::clamp(s.scale_root, 0, 11);
        scale_type = std::clamp(s.scale_type, 0, kNumScaleTypes - 1);
        num_channels = std::clamp(s.num_channels, 1, kMaxChannels);
        num_patterns = std::clamp(s.num_patterns, 1, kMaxPatterns);
        active_pattern = std::clamp(s.pat_idx, 0, num_patterns - 1);
        song_mode = s.song_mode;
        song_chain = s.song_chain.empty() ? std::vector<int>{0} : s.song_chain;
        song_play_idx = std::clamp(s.song_play_idx, 0, static_cast<int>(song_chain.size()) - 1);
        for (int p = 0; p < kMaxPatterns; ++p) {
            pattern_meta[p] = (static_cast<size_t>(p) < s.pattern_meta.size()) ? s.pattern_meta[static_cast<size_t>(p)] : PatternMeta{};
        }

        // Master & 2-Bus Chain (lock-free atomic restore!)
        mixer.set_master_volume(s.master_volume);
        console_type = s.console_type;
        console_depth = s.console_depth;
        if (master_chain) {
            master_chain->set_infrasonic_enabled(s.infrasonic);
            master_chain->set_ultrasonic_enabled(s.ultrasonic);
            master_chain->set_chain_bypass(s.chain_bypass);
            master_chain->set_limiter_enabled(s.limiter_enabled);
            master_chain->set_sidepass(s.sidepass);
            master_chain->set_stereo_width(s.stereo_width);
            master_chain->set_bax_bass_db(s.bax_bass);
            master_chain->set_bax_treble_db(s.bax_treble);
            master_chain->set_comp_mode(s.comp_mode);
            master_chain->set_comp_sc_hpf(s.comp_sc_hpf);
            master_chain->set_comp_amount(s.comp_amount);
            master_chain->set_comp_speed(s.comp_speed);
            master_chain->set_comp_mix(s.comp_mix);
            master_chain->set_tube_drive(s.tube_drive);
            master_chain->set_interstage_blend(s.interstage);
            master_chain->set_sinew_amount(s.sinew);
            master_chain->set_pre_clip_db(s.pre_clip_db);
            master_chain->set_clip_softness(s.clip_softness);
            master_chain->set_output_trim_db(s.output_trim_db);
        }
        two_bus_morph = s.two_bus_morph;
        two_bus_snaps = s.two_bus_snaps;
        apply_console_routing();

        for (int c = 0; c < kMaxChannels; ++c) {
            auto& ch = channels[c];
            if (c >= num_channels || static_cast<size_t>(c) >= s.channels.size()) {
                if (ch.seq) ch.seq->stop();
                if (ch.track) ch.track->set_active(false);
                continue;
            }
            const auto& cu = s.channels[static_cast<size_t>(c)];
            ch.kind = cu.kind;
            ch.custom_name = cu.custom_name;
            ch.accent_rgb[0] = cu.accent_rgb[0];
            ch.accent_rgb[1] = cu.accent_rgb[1];
            ch.accent_rgb[2] = cu.accent_rgb[2];
            ch.mixer_pins = cu.mixer_pins;
            ch.synth_waveform = cu.synth_waveform;
            ch.synth_preset_idx = cu.synth_preset_idx;

            if (ch.track) {
                ch.track->set_active(cu.active);
                ch.track->set_gain(cu.gain);
                ch.track->set_pan(cu.pan);
                ch.track->set_mute(cu.muted);
                ch.track->set_solo(cu.solo);
            }

            ch.wav_path = cu.wav_path;
            ch.wav_filename = cu.wav_filename;
            ch.slice_bands = cu.slice_bands;
            ch.sample_tune_semitones = cu.sample_tune_semitones;
            ch.sample_tune_cents = cu.sample_tune_cents;
            ch.sample_base_bpm = cu.sample_base_bpm;
            ch.sample_bpm_sync = cu.sample_bpm_sync;
            ch.sample_keys_as_slices = cu.sample_keys_as_slices;

            if (ch.seq) {
                if (ch.seq->clip() != cu.clip_ptr) {
                    swap_clip_safely(ch, cu.clip_ptr);
                }
                if (cu.clip_ptr && !audio_slices_equal(cu.clip_ptr->slices(), cu.slices)) {
                    with_audio_paused([&]() {
                        cu.clip_ptr->slices() = cu.slices;
                    });
                }
                ch.seq->set_live_synth(cu.kind == ChannelKind::SynthVoice, cu.synth_waveform);
                ch.seq->set_sample_region(cu.sample_start_frame, cu.sample_end_frame);
                ch.seq->set_loop_mode(cu.loop_mode);
                ch.seq->set_loop_region(cu.loop_start_frame, cu.loop_end_frame);
                ch.seq->set_loop_crossfade_ms(cu.loop_crossfade_ms);
                ch.seq->set_beat_sync_bars(cu.beat_sync_bars);
                ch.seq->set_slice_play_through(cu.slice_play_through);
                ch.seq->set_loop_clip(cu.loop_clip);
                ch.seq->set_voice_mode(cu.voice_mode);
                ch.seq->set_warp_mode(cu.warp_mode);
                ch.seq->set_note_cols(cu.note_cols);
                sample_set_tune(c, cu.sample_tune_semitones, cu.sample_tune_cents);
                sample_set_base_bpm(c, cu.sample_base_bpm);
                sample_set_bpm_sync(c, cu.sample_bpm_sync);

                ch.seq->set_amp_env_enabled(cu.amp_env_enabled);
                ch.seq->set_amp_adsr(cu.env_attack_ms, cu.env_decay_ms, cu.env_sustain, cu.env_release_ms);
                ch.seq->set_active_phrase_id(cu.active_phrase_id);
                for (size_t pi = 0; pi < audio_core::sequencer::StepSequencer::kMaxPhrases; ++pi) {
                    ch.seq->phrase(pi) = cu.phrases[pi];
                }
                ch.seq->loop_deck() = cu.loop_deck;

                for (int p = 0; p < kMaxPatterns; ++p) {
                    auto& pat = ch.seq->pattern(static_cast<size_t>(p));
                    pat.clear();
                    if (static_cast<size_t>(p) < cu.patterns.size()) {
                        const auto& pu = cu.patterns[static_cast<size_t>(p)];
                        pat.num_steps = std::clamp<uint32_t>(pu.num_steps ? pu.num_steps : static_cast<uint32_t>(num_steps),
                                                             1u, static_cast<uint32_t>(audio_core::sequencer::Pattern::kMaxSteps));
                        pat.subdivision = pu.subdivision;
                        pat.direction = pu.direction;
                        pat.swing = pu.swing;
                        pat.gate = (pu.gate > 0.01f) ? pu.gate : 1.0f;
                        pat.alias_source = pu.alias_source;
                        for (const auto& [st_i, st] : pu.active_steps) {
                            if (st_i < audio_core::sequencer::Pattern::kMaxSteps) pat.steps[st_i] = st;
                        }
                    } else {
                        pat.num_steps = static_cast<uint32_t>(num_steps);
                        pat.swing = swing;
                    }
                }
                ch.seq->switch_pattern_immediate(static_cast<uint32_t>(active_pattern));
            }

            if (ch.ode_lpg) {
                ch.ode_lpg->set_mode(cu.ode_mode);
                ch.ode_lpg->set_cutoff_hz(cu.ode_cutoff);
                ch.ode_lpg->set_drive(cu.ode_drive);
                ch.ode_lpg->set_memory_depth(cu.ode_memory);
                ch.ode_lpg->set_purest_drive(cu.ode_purest);
                ch.ode_lpg->set_lfo1(cu.lfo_wave, cu.lfo_rate, cu.lfo_sync, cu.lfo_div, cu.lfo_morph, cu.lfo_bipolar, cu.lfo_key_reset);
                ch.ode_lpg->set_chaos(cu.chaos_div, cu.chaos_lock, cu.chaos_slew, cu.chaos_bipolar);
                cu.env_a.restore(ch.ode_lpg->env_a());
                cu.env_b.restore(ch.ode_lpg->env_b());
                for (size_t r = 0; r < kMaxModRoutes; ++r) {
                    const auto& rt = cu.routes[r];
                    ch.ode_lpg->set_route(r, rt.active, rt.source, rt.dest, rt.depth, rt.op);
                }
                ch.ode_lpg->clear_all_automation();
                for (const auto& al : cu.auto_lanes) {
                    if (al.pat_idx >= 0 && al.pat_idx < kNumAutoPatterns && al.param_idx >= 0 && al.param_idx < kNumAutoParams) {
                        auto& lane = ch.ode_lpg->auto_lane(al.pat_idx, al.param_idx);
                        al.mseg.restore(lane.mseg);
                        lane.enabled.store(true, std::memory_order_release);
                    }
                }
            }

            // WASM FX (only reload if plugin path actually changed!)
            if (cu.wasm_fx_path != ch.wasm_fx_path) {
                if (cu.wasm_fx_path.empty()) unload_wasm_fx(c);
                else if (std::filesystem::exists(cu.wasm_fx_path)) load_wasm_fx(c, cu.wasm_fx_path);
            }
            if (ch.wasm_fx) {
                ch.wasm_fx->set_bypassed(cu.wasm_fx_bypass);
                for (size_t p = 0; p < cu.wasm_fx_params.size(); ++p) {
                    ch.wasm_fx->set_parameter(static_cast<uint32_t>(p), cu.wasm_fx_params[p]);
                }
            }

            // Synth Engine (lock-free atomic restore; only reload WASM/SFZ if path changed!)
            if (cu.has_synth && ch.synth) {
                auto& sy = *ch.synth;
                sy.osc1_wave.store(cu.osc1_wave, std::memory_order_relaxed);
                sy.osc1_oct.store(cu.osc1_oct, std::memory_order_relaxed);
                sy.osc1_shape.store(cu.osc1_shape, std::memory_order_relaxed);
                sy.osc2_wave.store(cu.osc2_wave, std::memory_order_relaxed);
                sy.osc2_semi.store(cu.osc2_semi, std::memory_order_relaxed);
                sy.osc2_fine.store(cu.osc2_fine, std::memory_order_relaxed);
                sy.osc2_mix.store(cu.osc2_mix, std::memory_order_relaxed);
                sy.fm_amount.store(cu.fm_amount, std::memory_order_relaxed);
                sy.hard_sync.store(cu.hard_sync, std::memory_order_relaxed);
                sy.sub_level.store(cu.sub_level, std::memory_order_relaxed);
                sy.sub_oct.store(cu.sub_oct, std::memory_order_relaxed);
                sy.sub_square.store(cu.sub_square, std::memory_order_relaxed);
                sy.noise_level.store(cu.noise_level, std::memory_order_relaxed);
                sy.voice_mode.store(cu.voice_mode_syn, std::memory_order_relaxed);
                sy.glide_ms.store(cu.glide_ms, std::memory_order_relaxed);
                sy.unison_voices.store(cu.unison_voices, std::memory_order_relaxed);
                sy.unison_detune.store(cu.unison_detune, std::memory_order_relaxed);
                sy.stereo_width.store(cu.stereo_width, std::memory_order_relaxed);
                sy.mod_env_decay_ms.store(cu.mod_env_decay_ms, std::memory_order_relaxed);
                sy.pitch_env_semi.store(cu.pitch_env_semi, std::memory_order_relaxed);
                sy.fm_env_amt.store(cu.fm_env_amt, std::memory_order_relaxed);
                sy.drone_hold.store(cu.drone_hold, std::memory_order_relaxed);
                sy.drone_midi.store(cu.drone_midi, std::memory_order_relaxed);
                if (cu.wasm_synth_path != sy.wasm_path()) {
                    if (cu.wasm_synth_path.empty()) unload_wasm_synth(c);
                    else if (std::filesystem::exists(cu.wasm_synth_path)) load_wasm_synth(c, cu.wasm_synth_path);
                }
                for (size_t p = 0; p < cu.wasm_synth_params.size(); ++p) {
                    sy.set_wasm_param(static_cast<int>(p), cu.wasm_synth_params[p]);
                }
                if (cu.sfz_path != sy.sfz_path()) {
                    if (cu.sfz_path.empty()) {
                        with_audio_paused([&]() { sy.unload_sfz_instrument(); });
                    } else if (std::filesystem::exists(cu.sfz_path)) {
                        load_sfz_into_channel(c, cu.sfz_path, false);
                    }
                }
                for (const auto& [ccn, ccv] : cu.sfz_ccs) sy.set_sfz_cc_base(ccn, ccv);
                sy.set_engine_mode(static_cast<SynthEngineMode>(std::clamp(cu.synth_engine_mode, 0, 2)));
            }
        }
        selected_ch = std::clamp(selected_ch, 0, num_channels - 1);
        tracker_ch = std::clamp(tracker_ch, 0, num_channels - 1);
        tracker_note_col = std::clamp(tracker_note_col, 0, static_cast<int>(channels[tracker_ch].seq->note_cols()) - 1);
        clamp_seq_page();
    }

    void init_undo_baseline() {
        undo_stack.clear();
        redo_stack.clear();
        undo_baseline = capture_snapshot("Initial");
        undo_baseline_ready = true;
        pending_undo_label.clear();
        undo_force_commit = false;
        undo_gesture_was_active = false;
        undo_debounce_pending = false;
        undo_last_poll = std::chrono::steady_clock::now();
    }

    void hint_undo_label(const std::string& label) {
        if (pending_undo_label.empty()) pending_undo_label = label;
    }

    bool commit_pending_undo(const std::string& override_label = "") {
        if (!undo_baseline_ready) {
            init_undo_baseline();
            return false;
        }
        UndoSnapshot cur = capture_snapshot();
        if (cur.state_equals(undo_baseline)) {
            if (!override_label.empty()) pending_undo_label = override_label;
            undo_force_commit = false;
            return false;
        }
        std::string lbl = !override_label.empty() ? override_label
                        : (!pending_undo_label.empty() ? pending_undo_label : describe_state_diff(undo_baseline, cur));
        undo_baseline.label = lbl;
        undo_stack.push_back(std::move(undo_baseline));
        if (undo_stack.size() > kMaxUndo) undo_stack.erase(undo_stack.begin());
        redo_stack.clear();
        undo_baseline = std::move(cur);
        pending_undo_label.clear();
        undo_force_commit = false;
        undo_debounce_pending = false;
        return true;
    }

    // Backwards-compatible explicit action boundary: flushes any prior edit cleanly & tags the upcoming edit!
    void push_undo(const std::string& label) {
        if (!undo_baseline_ready) init_undo_baseline();
        commit_pending_undo();
        pending_undo_label = label;
        undo_force_commit = true;
    }

    // Automatic Frame-Level Parameter & Action Logger (called once per frame at end of UI pass!)
    void poll_auto_undo(bool gesture_active, bool discrete_input, bool continuous_input) {
        if (!undo_baseline_ready) {
            init_undo_baseline();
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (gesture_active) {
            undo_gesture_was_active = true;
            undo_debounce_pending = false;
            return;
        }
        if (continuous_input) {
            undo_debounce_pending = true;
            undo_debounce_until = now + std::chrono::milliseconds(350);
            return;
        }
        const bool gesture_ended = undo_gesture_was_active;
        undo_gesture_was_active = false;
        const bool debounce_fired = undo_debounce_pending && (now >= undo_debounce_until);
        const bool periodic_check = (std::chrono::duration_cast<std::chrono::milliseconds>(now - undo_last_poll).count() >= 180);
        if (gesture_ended || undo_force_commit || discrete_input || debounce_fired || periodic_check) {
            undo_last_poll = now;
            if (debounce_fired) undo_debounce_pending = false;
            commit_pending_undo();
        }
    }

    bool undo() {
        commit_pending_undo();
        if (undo_stack.empty()) return false;
        UndoSnapshot prev = std::move(undo_stack.back());
        undo_stack.pop_back();
        const std::string lbl = prev.label;
        UndoSnapshot cur = capture_snapshot(lbl);
        redo_stack.push_back(std::move(cur));
        restore_snapshot(prev);
        undo_baseline = std::move(prev);
        pending_undo_label.clear();
        undo_force_commit = false;
        status_banner = "Undo: " + lbl + " (" + std::to_string(undo_stack.size()) + " left)";
        return true;
    }

    bool redo() {
        commit_pending_undo();
        if (redo_stack.empty()) return false;
        UndoSnapshot next = std::move(redo_stack.back());
        redo_stack.pop_back();
        const std::string lbl = next.label;
        UndoSnapshot cur = capture_snapshot(lbl);
        undo_stack.push_back(std::move(cur));
        restore_snapshot(next);
        undo_baseline = std::move(next);
        pending_undo_label.clear();
        undo_force_commit = false;
        status_banner = "Redo: " + lbl;
        return true;
    }

    void jump_to_undo_index(size_t target_depth) {
        commit_pending_undo();
        while (undo_stack.size() > target_depth) {
            if (!undo()) break;
        }
    }

    // ------------------------------------------------------------------------
    // Phrase Library, User Clip Vault (Folders/Save/Fork/Duplicate), Capture & Mutators
    // ------------------------------------------------------------------------
    static std::filesystem::path phrase_vault_root() {
        if (const char* home = std::getenv("HOME"); home && *home) {
            return std::filesystem::path(home) / "Music" / "Phrases";
        }
        return std::filesystem::path("phrases");
    }

    static std::string sanitize_vault_name(const std::string& raw, const std::string& fallback = "Clip") {
        std::string out;
        out.reserve(std::min<size_t>(raw.size(), 44));
        for (unsigned char c : raw) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == ' ') {
                out.push_back(static_cast<char>(c));
            }
        }
        while (!out.empty() && out.front() == ' ') out.erase(out.begin());
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (out.empty()) return fallback;
        if (out.size() > 40) out.resize(40);
        return out;
    }

    std::string phrase_file_folder_label(const std::filesystem::path& file_path) const {
        const auto vroot = phrase_vault_root();
        std::error_code ec;
        auto rel = std::filesystem::relative(file_path, vroot, ec);
        if (!ec && !rel.empty() && rel.native().rfind("..", 0) != 0) {
            if (rel.has_parent_path() && !rel.parent_path().empty() && rel.parent_path() != ".") {
                return rel.parent_path().generic_string();
            }
            return "Root";
        }
        return "External / MIDI";
    }

    void refresh_phrase_user_files() {
        phrase_user_files.clear();
        phrase_vault_folders = {"Drums", "Bass", "Chords", "Melody", "Sketchpad"};
        const auto vroot = phrase_vault_root();
        std::vector<std::filesystem::path> roots;
        roots.push_back(vroot);
        if (const char* home = std::getenv("HOME"); home && *home) {
            roots.push_back(std::filesystem::path(home) / "Music" / "MIDI");
            roots.push_back(std::filesystem::path(home) / ".config" / "aethel_groove" / "phrases");
        }
        std::error_code ec;
        if (std::filesystem::is_directory(vroot, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(vroot, ec)) {
                if (ec) break;
                if (entry.is_directory(ec)) {
                    const std::string fn = entry.path().filename().string();
                    if (!fn.empty() && fn[0] != '.' &&
                        std::find(phrase_vault_folders.begin(), phrase_vault_folders.end(), fn) == phrase_vault_folders.end()) {
                        phrase_vault_folders.push_back(fn);
                    }
                }
            }
        }
        for (const auto& r : roots) {
            if (!std::filesystem::is_directory(r, ec)) continue;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(
                     r, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec) break;
                if (!entry.is_regular_file(ec)) continue;
                std::string ext = entry.path().extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
                    return static_cast<char>(std::tolower(ch));
                });
                if (ext == ".mid" || ext == ".midi" || ext == ".xrnp") {
                    phrase_user_files.push_back(entry.path());
                    if (phrase_user_files.size() >= 512) break;
                }
            }
        }
        std::sort(phrase_user_files.begin(), phrase_user_files.end());
    }

    bool create_phrase_vault_folder(const std::string& raw_name) {
        const std::string clean = sanitize_vault_name(raw_name, "");
        if (clean.empty()) return false;
        std::error_code ec;
        const auto dir = phrase_vault_root() / clean;
        std::filesystem::create_directories(dir, ec);
        if (ec) return false;
        phrase_save_folder = clean;
        refresh_phrase_user_files();
        status_banner = "Created Vault folder: " + clean;
        return true;
    }

    std::filesystem::path unique_vault_xrnp_path(const std::filesystem::path& dir,
                                                 const std::string& base_stem,
                                                 bool force_version_suffix) const {
        std::error_code ec;
        const std::string clean = sanitize_vault_name(base_stem, "Clip");
        auto candidate = dir / (clean + ".xrnp");
        if (!force_version_suffix && !std::filesystem::exists(candidate, ec)) {
            return candidate;
        }
        // Strip existing _vN suffix so repeated variations become _v2, _v3, _v4 cleanly
        std::string root = clean;
        const size_t pos = root.rfind("_v");
        if (pos != std::string::npos && pos + 2 < root.size()) {
            bool all_dig = true;
            for (size_t k = pos + 2; k < root.size(); ++k) {
                if (!std::isdigit(static_cast<unsigned char>(root[k]))) { all_dig = false; break; }
            }
            if (all_dig) root = root.substr(0, pos);
        }
        for (int v = 2; v <= 99; ++v) {
            auto c = dir / (root + "_v" + std::to_string(v) + ".xrnp");
            if (!std::filesystem::exists(c, ec)) return c;
        }
        return dir / (root + "_var.xrnp");
    }

    std::filesystem::path save_phrase_to_vault(int ch_idx, int slot_idx,
                                               const std::string& folder,
                                               const std::string& custom_name = "",
                                               bool force_variation = false) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int sl = std::clamp(slot_idx, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1);
        auto& ph = channels[c].seq->phrase(static_cast<size_t>(sl));
        const std::string clean_folder = sanitize_vault_name(folder, "Sketchpad");
        const auto dir = phrase_vault_root() / clean_folder;
        const std::string stem = custom_name.empty() ? std::string(ph.name[0] ? ph.name : "Clip") : custom_name;
        const auto target = unique_vault_xrnp_path(dir, stem, force_variation);
        ph.set_name(target.stem().string().c_str());
        if (!export_phrase_to_xrnp(ph, target.string())) {
            status_banner = "Failed to save clip to Vault.";
            return {};
        }
        phrase_save_folder = clean_folder;
        phrase_loaded_user_path = target.string();
        refresh_phrase_user_files();
        status_banner = "Saved clip -> " + clean_folder + "/" + target.filename().string();
        return target;
    }

    bool fork_preset_to_vault(size_t preset_idx, const std::string& folder) {
        const auto& lib = get_phrase_library();
        if (preset_idx >= lib.size()) return false;
        const auto& pr = lib[preset_idx];
        const int c = std::clamp(selected_ch, 0, num_channels - 1);
        const uint16_t n_slices = (channels[c].seq->clip() && !channels[c].seq->clip()->slices().empty())
            ? static_cast<uint16_t>(channels[c].seq->clip()->slices().size())
            : 16u;
        audio_core::sequencer::RtPhrase tmp{};
        pr.build(tmp, n_slices);
        if (phrase_lib_fit_scale && pr.is_melodic && scale_type > 0) {
            fit_phrase_to_active_scale(tmp);
        }
        const std::string clean_folder = sanitize_vault_name(folder, "Sketchpad");
        const auto dir = phrase_vault_root() / clean_folder;
        const auto target = unique_vault_xrnp_path(dir, pr.name, false);
        tmp.set_name(target.stem().string().c_str());
        if (!export_phrase_to_xrnp(tmp, target.string())) return false;
        phrase_save_folder = clean_folder;
        phrase_loaded_user_path = target.string();
        refresh_phrase_user_files();
        import_phrase_file(c, phrase_edit_slot, target.string(), true);
        status_banner = "Forked to Vault: " + clean_folder + "/" + target.filename().string();
        return true;
    }

    bool duplicate_user_phrase_file(const std::filesystem::path& src) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(src, ec)) return false;
        const auto dst = unique_vault_xrnp_path(src.parent_path(), src.stem().string(), true);
        if (src.extension() == ".xrnp") {
            audio_core::sequencer::RtPhrase tmp{};
            if (import_xrnp_file_to_phrase(src.string(), tmp)) {
                tmp.set_name(dst.stem().string().c_str());
                if (export_phrase_to_xrnp(tmp, dst.string())) {
                    phrase_loaded_user_path = dst.string();
                    refresh_phrase_user_files();
                    status_banner = "Duplicated -> " + dst.filename().string();
                    return true;
                }
            }
        }
        const auto raw_dst = src.parent_path() / (dst.stem().string() + src.extension().string());
        std::filesystem::copy_file(src, raw_dst, ec);
        if (ec) return false;
        phrase_loaded_user_path = raw_dst.string();
        refresh_phrase_user_files();
        status_banner = "Duplicated -> " + raw_dst.filename().string();
        return true;
    }

    bool move_user_phrase_file(const std::filesystem::path& src, const std::string& target_folder) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(src, ec)) return false;
        const std::string clean_folder = sanitize_vault_name(target_folder, "Sketchpad");
        const auto dst_dir = phrase_vault_root() / clean_folder;
        std::filesystem::create_directories(dst_dir, ec);
        if (ec) return false;
        auto dst = dst_dir / src.filename();
        if (std::filesystem::exists(dst, ec)) {
            dst = unique_vault_xrnp_path(dst_dir, src.stem().string(), true);
            if (src.extension() != ".xrnp") {
                dst = dst_dir / (dst.stem().string() + src.extension().string());
            }
        }
        std::filesystem::rename(src, dst, ec);
        if (ec) {
            ec.clear();
            std::filesystem::copy_file(src, dst, ec);
            if (!ec) std::filesystem::remove(src, ec);
        }
        if (ec) return false;
        if (phrase_loaded_user_path == src.string()) phrase_loaded_user_path = dst.string();
        refresh_phrase_user_files();
        status_banner = "Moved -> " + clean_folder + "/" + dst.filename().string();
        return true;
    }

    bool rename_user_phrase_file(const std::filesystem::path& src, const std::string& new_stem) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(src, ec)) return false;
        const std::string clean = sanitize_vault_name(new_stem, "");
        if (clean.empty()) return false;
        const auto dst = src.parent_path() / (clean + src.extension().string());
        if (dst == src || std::filesystem::exists(dst, ec)) return false;
        std::filesystem::rename(src, dst, ec);
        if (ec) return false;
        if (dst.extension() == ".xrnp") {
            audio_core::sequencer::RtPhrase tmp{};
            if (import_xrnp_file_to_phrase(dst.string(), tmp)) {
                tmp.set_name(clean.c_str());
                export_phrase_to_xrnp(tmp, dst.string());
            }
        }
        if (phrase_loaded_user_path == src.string()) phrase_loaded_user_path = dst.string();
        refresh_phrase_user_files();
        status_banner = "Renamed -> " + dst.filename().string();
        return true;
    }

    bool delete_user_phrase_file(const std::filesystem::path& src) {
        std::error_code ec;
        const auto vroot = std::filesystem::weakly_canonical(phrase_vault_root(), ec);
        const auto target = std::filesystem::weakly_canonical(src, ec);
        if (ec) return false;
        // Safety rail: only ever delete files inside ~/Music/Phrases!
        const std::string rs = vroot.string();
        const std::string ts = target.string();
        if (ts.size() <= rs.size() || ts.compare(0, rs.size(), rs) != 0) return false;
        if (!std::filesystem::remove(target, ec)) return false;
        if (phrase_loaded_user_path == src.string()) phrase_loaded_user_path.clear();
        refresh_phrase_user_files();
        status_banner = "Deleted clip: " + src.filename().string();
        return true;
    }

    bool capture_pattern_to_phrase(int ch_idx, int slot_idx) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int sl = std::clamp(slot_idx, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1);
        auto& ch = channels[c];
        const auto& pat = effective_pattern_for_edit(c, active_pattern);
        const uint32_t nl = std::clamp<uint32_t>(
            pat.num_steps > 0u ? pat.num_steps : static_cast<uint32_t>(num_steps),
            1u, audio_core::sequencer::RtPhrase::kMaxLines);

        push_undo("Capture Pattern -> Phrase");
        auto& ph = ch.seq->phrase(static_cast<size_t>(sl));
        ph.clear();
        const std::string nm = channel_display_name(c, false, false, 18) + " P" + std::to_string(active_pattern + 1);
        ph.set_name(nm.c_str());
        ph.num_lines = nl;
        ph.lpb = static_cast<uint8_t>(std::clamp(steps_per_beat_for(pat.subdivision), 1, 16));
        ph.loop = true;
        ph.swing = pat.swing;

        const bool is_drum = is_sfz_drum_kit(c);
        const bool is_sliced = (ch.kind == ChannelKind::SampleSlot && ch.seq->clip() && ch.seq->clip()->slices().size() > 1);
        ph.mode = is_sliced ? audio_core::sequencer::PhraseMode::Slices
                            : (is_drum ? audio_core::sequencer::PhraseMode::Direct
                                       : audio_core::sequencer::PhraseMode::Transposed);
        ph.gate = (is_drum || is_sliced) ? 0.99f : std::clamp(pat.gate, 0.05f, 1.0f);

        auto ratio_to_offset = [](float pr) -> int8_t {
            const double semis = 12.0 * std::log2(std::max(0.0625, static_cast<double>(pr)));
            return static_cast<int8_t>(std::clamp<int>(static_cast<int>(std::lround(semis)), -36, 36));
        };

        uint8_t max_col = 1;
        const size_t pat_cols = std::min<size_t>(
            std::max<size_t>(1u, static_cast<size_t>(ch.seq->note_cols())),
            audio_core::sequencer::PhraseSlotLine::kMaxCols);
        for (uint32_t li = 0; li < nl; ++li) {
            const auto& st = pat.steps[li];
            for (size_t ci = 0; ci < pat_cols; ++ci) {
                if (ci == 0) {
                    if (st.note_off && !st.active) {
                        ph.set_off(li, 0);
                    } else if (st.active) {
                        const float dly = std::clamp(st.micro_timing * 2.0f, 0.0f, 0.90f);
                        if (is_sliced) {
                            ph.set_slice(li, 0, static_cast<uint16_t>(st.slice_id),
                                         st.velocity, st.probability, st.ratchet_count,
                                         st.reverse, dly, st.filter_cutoff);
                        } else {
                            ph.set_note(li, 0, ratio_to_offset(st.pitch_ratio),
                                        st.velocity, st.probability, st.ratchet_count,
                                        st.reverse, dly, st.filter_cutoff);
                        }
                        ph.lines[li].cols[0].pan = std::clamp(st.pan, -1.0f, 1.0f);
                    }
                } else {
                    const auto& ex = st.poly_notes[ci - 1];
                    if (ex.note_off && !ex.active) {
                        ph.set_off(li, ci);
                        max_col = std::max<uint8_t>(max_col, static_cast<uint8_t>(ci + 1));
                    } else if (ex.active) {
                        const float dly = std::clamp(ex.micro_timing * 2.0f, 0.0f, 0.90f);
                        if (is_sliced) {
                            ph.set_slice(li, ci, static_cast<uint16_t>(ex.slice_id),
                                         ex.velocity, st.probability, 1,
                                         st.reverse, dly, st.filter_cutoff);
                        } else {
                            ph.set_note(li, ci, ratio_to_offset(ex.pitch_ratio),
                                        ex.velocity, st.probability, 1,
                                        st.reverse, dly, st.filter_cutoff);
                        }
                        max_col = std::max<uint8_t>(max_col, static_cast<uint8_t>(ci + 1));
                    }
                }
            }
        }
        ph.num_cols = max_col;
        phrase_edit_slot = sl;
        status_banner = "Captured CH" + std::to_string(c + 1) + " P" + std::to_string(active_pattern + 1) + " -> Z0" + std::to_string(sl + 1);
        return ph.has_any_active();
    }

    int clone_phrase_to_next_slot(int ch_idx, int src_slot) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int nmax = static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases);
        const int s = std::clamp(src_slot, 0, nmax - 1);
        int dst = (s + 1) % nmax;
        for (int k = 1; k < nmax; ++k) {
            const int cand = (s + k) % nmax;
            if (!channels[c].seq->phrase(static_cast<size_t>(cand)).has_any_active()) {
                dst = cand;
                break;
            }
        }
        push_undo("Clone Phrase Z0" + std::to_string(s + 1) + " -> Z0" + std::to_string(dst + 1));
        auto src_copy = channels[c].seq->phrase(static_cast<size_t>(s));
        std::string nm(src_copy.name[0] ? src_copy.name : "Phrase");
        if (nm.size() < 26) nm += " v2";
        src_copy.set_name(nm.c_str());
        channels[c].seq->phrase(static_cast<size_t>(dst)) = src_copy;
        phrase_edit_slot = dst;
        channels[c].seq->set_active_phrase_id(static_cast<uint8_t>(dst + 1));
        status_banner = "Cloned Z0" + std::to_string(s + 1) + " -> Z0" + std::to_string(dst + 1) + " (ready to vary!)";
        return dst;
    }

    int mutate_phrase_slot(int ch_idx, int slot_idx, const std::string& op, bool clone_first = false) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        int sl = std::clamp(slot_idx, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1);
        if (clone_first) {
            sl = clone_phrase_to_next_slot(c, sl);
        }
        auto& ph = channels[c].seq->phrase(static_cast<size_t>(sl));
        const uint32_t nl = std::clamp<uint32_t>(ph.num_lines, 1u, audio_core::sequencer::RtPhrase::kMaxLines);
        push_undo("Vary Phrase: " + op);

        if (op == "rotate_right" || op == "rotate_left") {
            const int dir = (op == "rotate_right") ? 1 : -1;
            std::array<audio_core::sequencer::PhraseSlotLine, audio_core::sequencer::RtPhrase::kMaxLines> tmp{};
            for (uint32_t i = 0; i < nl; ++i) {
                const uint32_t dst = static_cast<uint32_t>((static_cast<int>(i) + dir + static_cast<int>(nl)) % static_cast<int>(nl));
                tmp[dst] = ph.lines[i];
            }
            for (uint32_t i = 0; i < nl; ++i) ph.lines[i] = tmp[i];
            status_banner = (dir > 0) ? "Rotated phrase +1 step" : "Rotated phrase -1 step";
        } else if (op == "reverse_lines") {
            for (uint32_t i = 0; i < nl / 2; ++i) {
                std::swap(ph.lines[i], ph.lines[nl - 1 - i]);
            }
            status_banner = "Reversed phrase line order";
        } else if (op == "double_time") {
            ph.lpb = static_cast<uint8_t>(std::min<int>(16, static_cast<int>(ph.lpb) * 2));
            status_banner = "Double-Time (LPB " + std::to_string(ph.lpb) + ")";
        } else if (op == "half_time") {
            ph.lpb = static_cast<uint8_t>(std::max<int>(1, static_cast<int>(ph.lpb) / 2));
            status_banner = "Half-Time (LPB " + std::to_string(ph.lpb) + ")";
        } else if (op == "humanize") {
            for (uint32_t i = 0; i < nl; ++i) {
                for (size_t col = 0; col < ph.num_cols; ++col) {
                    auto& n = ph.lines[i].cols[col];
                    if (!n.active) continue;
                    const uint32_t h = (i * 2654435761u) ^ (static_cast<uint32_t>(col + 1) * 40503u) ^ 0x9E3779B9u;
                    const float dv = (static_cast<float>((h % 21u)) - 10.0f) * 0.009f; // +-9%
                    n.velocity = std::clamp(n.velocity + dv, 0.14f, 1.0f);
                    if (i % 2 == 1) {
                        const float dd = 0.02f + static_cast<float>((h >> 8) % 6u) * 0.012f;
                        n.delay = std::clamp(n.delay + dd, 0.0f, 0.35f);
                    }
                }
            }
            if (ph.swing < 0.08f) ph.swing = 0.12f;
            status_banner = "Humanized velocities & micro-timing";
        } else if (op == "ghost_notes") {
            // Find representative pitch/drum from existing phrase
            int8_t ghost_off = -10; // GM Snare (38-48) fallback for drums
            bool is_sl = (ph.mode == audio_core::sequencer::PhraseMode::Slices);
            uint16_t ghost_slice = 1;
            for (uint32_t i = 0; i < nl; ++i) {
                if (ph.lines[i].cols[0].active) {
                    ghost_off = ph.lines[i].cols[0].note_offset;
                    ghost_slice = ph.lines[i].cols[0].slice_id;
                    break;
                }
            }
            int added = 0;
            for (uint32_t i = 1; i < nl; i += 2) {
                auto& n = ph.lines[i].cols[0];
                if (!n.active && !n.note_off && ((i * 7u + 3u) % 5u) < 2u) {
                    if (is_sl) ph.set_slice(i, 0, ghost_slice, 0.38f, 70, 1, false, 0.08f);
                    else ph.set_note(i, 0, ghost_off, 0.36f, 72, 1, false, 0.06f);
                    ++added;
                }
            }
            status_banner = "Added " + std::to_string(added) + " probabilistic ghost notes";
        } else if (op == "thin_out") {
            int removed = 0;
            for (uint32_t i = 1; i < nl; ++i) {
                if (i % std::max<uint32_t>(1u, ph.lpb) == 0) continue; // Keep downbeats!
                for (size_t col = 0; col < ph.num_cols; ++col) {
                    auto& n = ph.lines[i].cols[col];
                    if (n.active && (n.velocity < 0.72f || ((i + col) % 4 == 3))) {
                        n = audio_core::sequencer::PhraseSlotNote{};
                        ++removed;
                    }
                }
            }
            status_banner = "Thinned out " + std::to_string(removed) + " secondary hits (Breakdown)";
        } else if (op == "oct_up" || op == "oct_down") {
            const int delta = (op == "oct_up") ? 12 : -12;
            for (uint32_t i = 0; i < nl; ++i) {
                for (size_t col = 0; col < ph.num_cols; ++col) {
                    auto& n = ph.lines[i].cols[col];
                    if (n.active && !n.is_slice) {
                        n.note_offset = static_cast<int8_t>(std::clamp<int>(n.note_offset + delta, -36, 36));
                    }
                }
            }
            status_banner = (delta > 0) ? "Shifted phrase +1 Octave" : "Shifted phrase -1 Octave";
        } else if (op == "invert") {
            int pivot = 0;
            bool found = false;
            for (uint32_t i = 0; i < nl && !found; ++i) {
                if (ph.lines[i].cols[0].active && !ph.lines[i].cols[0].is_slice) {
                    pivot = ph.lines[i].cols[0].note_offset;
                    found = true;
                }
            }
            if (found) {
                for (uint32_t i = 0; i < nl; ++i) {
                    for (size_t col = 0; col < ph.num_cols; ++col) {
                        auto& n = ph.lines[i].cols[col];
                        if (n.active && !n.is_slice) {
                            const int inv = 2 * pivot - static_cast<int>(n.note_offset);
                            n.note_offset = static_cast<int8_t>(std::clamp(inv, -36, 36));
                        }
                    }
                }
                if (phrase_lib_fit_scale && scale_type > 0) fit_phrase_to_active_scale(ph);
                status_banner = "Inverted melodic contour (B-section variation)";
            }
        } else if (op == "ratchet_fill") {
            const uint32_t start = (nl > 2) ? (nl - 2) : 0;
            for (uint32_t i = start; i < nl; ++i) {
                auto& n = ph.lines[i].cols[0];
                if (n.active) {
                    n.ratchet = (i == nl - 1) ? 3u : 2u;
                } else if (i == nl - 1) {
                    if (ph.mode == audio_core::sequencer::PhraseMode::Slices) ph.set_slice(i, 0, 0, 0.80f, 100, 2);
                    else ph.set_note(i, 0, (ph.mode == audio_core::sequencer::PhraseMode::Direct) ? -10 : 0, 0.78f, 100, 2);
                }
            }
            status_banner = "Added turnaround ratchet fill on final beat";
        }
        return sl;
    }

    void fit_phrase_to_active_scale(audio_core::sequencer::RtPhrase& ph) const noexcept {
        if (scale_type <= 0 || ph.mode != audio_core::sequencer::PhraseMode::Transposed) return;
        const int root_shift = (scale_root > 6) ? (scale_root - 12) : scale_root; // Stay centered near C-3!
        const uint32_t nl = std::min(ph.num_lines, audio_core::sequencer::RtPhrase::kMaxLines);
        for (uint32_t li = 0; li < nl; ++li) {
            for (size_t ci = 0; ci < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++ci) {
                auto& n = ph.lines[li].cols[ci];
                if (!n.active || n.is_slice) continue;
                const int shifted = std::clamp(kRootMidiNote + static_cast<int>(n.note_offset) + root_shift, 12, 96);
                const int snapped = quantize_midi_to_scale(shifted, scale_root, scale_type);
                n.note_offset = static_cast<int8_t>(std::clamp(snapped - kRootMidiNote, -36, 36));
            }
        }
    }

    void apply_phrase_preset(int ch_idx, int slot_idx, size_t preset_idx, bool auto_arm = true, bool auto_audition = false) {
        const auto& lib = get_phrase_library();
        if (preset_idx >= lib.size()) return;
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int sl = std::clamp(slot_idx, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1);
        const auto& pr = lib[preset_idx];
        auto& ch = channels[c];

        push_undo(std::string("Phrase: ") + pr.name);
        const uint16_t n_slices = (ch.seq->clip() && !ch.seq->clip()->slices().empty())
            ? static_cast<uint16_t>(ch.seq->clip()->slices().size())
            : static_cast<uint16_t>(std::max<uint8_t>(4u, ch.seq->loop_deck().num_slices));

        audio_core::sequencer::RtPhrase built{};
        pr.build(built, n_slices);
        if (phrase_lib_fit_scale && pr.is_melodic && scale_type > 0) {
            fit_phrase_to_active_scale(built);
        }
        ch.seq->phrase(static_cast<size_t>(sl)) = built;
        ch.seq->request_phrase_reset();
        // Automatically enable polyphonic voice mode if phrase uses multi-column chords or drum hits!
        if (built.num_cols > 1) {
            ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
            if (ch.kind == ChannelKind::SynthVoice && ch.synth) {
                ch.synth->voice_mode.store(static_cast<int>(SynthVoiceMode::Poly), std::memory_order_relaxed);
            }
        }
        phrase_edit_slot = sl;
        phrase_lib_selected = static_cast<int>(preset_idx);
        phrase_cursor_row = 0;
        phrase_cursor_col = 0;
        if (auto_arm) {
            ch.seq->set_active_phrase_id(static_cast<uint8_t>(sl + 1));
        }
        if (auto_audition && !ch.seq->is_loop_deck_enabled()) {
            ch.seq->trigger_note_off();
            audition_channel(c, kRootMidiNote, 0.92f, true);
        }
        status_banner = std::string("Loaded Phrase Z0") + std::to_string(sl + 1) + ": " + pr.name;
    }

    bool import_phrase_file(int ch_idx, int slot_idx, const std::string& path, bool auto_arm = true) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int sl = std::clamp(slot_idx, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1);
        std::string ext = std::filesystem::path(path).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char x) {
            return static_cast<char>(std::tolower(x));
        });
        audio_core::sequencer::RtPhrase tmp{};
        bool ok = false;
        if (ext == ".mid" || ext == ".midi") {
            ok = import_midi_file_to_phrase(path, tmp, is_sfz_drum_kit(c));
        } else if (ext == ".xrnp") {
            ok = import_xrnp_file_to_phrase(path, tmp);
        }
        if (!ok) {
            status_banner = "Could not import phrase file: " + std::filesystem::path(path).filename().string();
            return false;
        }
        push_undo("Import Phrase " + std::filesystem::path(path).stem().string());
        auto& ch = channels[c];
        ch.seq->phrase(static_cast<size_t>(sl)) = tmp;
        ch.seq->request_phrase_reset();
        if (tmp.num_cols > 1) {
            ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
            if (ch.kind == ChannelKind::SynthVoice && ch.synth) {
                ch.synth->voice_mode.store(static_cast<int>(SynthVoiceMode::Poly), std::memory_order_relaxed);
            }
        }
        phrase_edit_slot = sl;
        phrase_cursor_row = 0;
        phrase_cursor_col = 0;
        phrase_loaded_user_path = path;
        if (auto_arm) ch.seq->set_active_phrase_id(static_cast<uint8_t>(sl + 1));
        status_banner = "Imported -> Z0" + std::to_string(sl + 1) + ": " + std::string(tmp.name);
        return true;
    }

    // Bake active Phrase directly into the channel's active Pattern (polyphonic + Undoable!)
    void stamp_phrase_to_pattern(int ch_idx, int slot_idx, int root_midi = kRootMidiNote) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int sl = std::clamp(slot_idx, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1);
        auto& ch = channels[c];
        const auto& ph = ch.seq->phrase(static_cast<size_t>(sl));
        if (!ph.has_any_active()) {
            status_banner = "Phrase Z0" + std::to_string(sl + 1) + " is empty";
            return;
        }
        push_undo(std::string("Stamp Phrase -> P") + std::to_string(active_pattern + 1));
        auto& pat = effective_pattern_for_edit(c, active_pattern);
        const int8_t preserved_alias = pat.alias_source;
        pat.clear();
        pat.alias_source = preserved_alias;

        const uint32_t nl = std::clamp<uint32_t>(ph.num_lines, 1u, static_cast<uint32_t>(audio_core::sequencer::Pattern::kMaxSteps));
        pat.num_steps = nl;
        pat.swing = ph.swing;
        pat.gate = ph.gate;
        if (ph.lpb <= 1) pat.subdivision = audio_core::sequencer::StepSubdivision::Quarter;
        else if (ph.lpb == 2) pat.subdivision = audio_core::sequencer::StepSubdivision::Eighth;
        else if (ph.lpb == 3) pat.subdivision = audio_core::sequencer::StepSubdivision::EighthTriplet;
        else if (ph.lpb == 6) pat.subdivision = audio_core::sequencer::StepSubdivision::SixteenthTriplet;
        else if (ph.lpb >= 8) pat.subdivision = audio_core::sequencer::StepSubdivision::ThirtySecond;
        else pat.subdivision = audio_core::sequencer::StepSubdivision::Sixteenth;

        uint8_t max_col_used = 1u;
        for (uint32_t li = 0; li < nl; ++li) {
            for (size_t ci = 0; ci < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++ci) {
                const auto& cn = ph.lines[li].cols[ci];
                if (!cn.active && !cn.note_off) continue;
                max_col_used = std::max<uint8_t>(max_col_used, static_cast<uint8_t>(ci + 1u));
                if (cn.note_off && !cn.active) {
                    pat.set_note_off_col(li, ci);
                    continue;
                }
                const uint32_t sid = (ph.mode == audio_core::sequencer::PhraseMode::Slices || cn.is_slice)
                    ? static_cast<uint32_t>(cn.slice_id) : 0u;
                const int effective_root = (ph.mode == audio_core::sequencer::PhraseMode::Direct)
                    ? kRootMidiNote : root_midi;
                const float pr = (ph.mode == audio_core::sequencer::PhraseMode::Slices || cn.is_slice)
                    ? 1.0f
                    : midi_to_pitch_ratio(std::clamp(effective_root + static_cast<int>(cn.note_offset), 12, 96));
                const float mt = std::clamp(cn.delay * 0.5f, 0.0f, 0.48f);
                if (ci == 0) {
                    pat.set_step(li, sid, cn.velocity, pr, cn.probability, cn.reverse, cn.pan, mt, 0.0f, 0,
                                 cn.cutoff, 0.707f, audio_core::dsp::FilterType::Lowpass, 0.0f, 0.0f, 0.0f, 0.0f,
                                 std::clamp<uint8_t>(cn.ratchet, 1u, 8u), 0.85f);
                } else {
                    pat.set_note_col(li, ci, sid, cn.velocity, pr, mt);
                }
            }
        }
        set_track_note_cols(c, static_cast<int>(max_col_used));
        if (max_col_used > 1u) {
            ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
        }
        // Turn off sub-sequencer Phrase arm so stamped notes play directly without double-triggering!
        ch.seq->set_active_phrase_id(0);
        if (static_cast<int>(nl) > num_steps && nl <= 64) {
            // Keep track polyrhythmic length cleanly without forcing global num_steps unless empty
        }
        status_banner = std::string("Stamped '") + ph.name + "' -> CH" + std::to_string(c + 1) +
                        " P" + std::to_string(active_pattern + 1) + " (" + std::to_string(nl) + "st, " +
                        std::to_string(max_col_used) + "v)";
    }

    // ------------------------------------------------------------------------
    // Track Polyphony (1..4 Renoise Note Columns per Track)
    // ------------------------------------------------------------------------
    void set_track_note_cols(int ch_idx, int cols) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const uint8_t nc = static_cast<uint8_t>(std::clamp(cols, 1, static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols)));
        channels[c].seq->set_note_cols(nc);
        if (nc > 1 && channels[c].kind == ChannelKind::SynthVoice && channels[c].synth) {
            channels[c].synth->voice_mode.store(static_cast<int>(SynthVoiceMode::Poly), std::memory_order_relaxed);
        }
        if (tracker_ch == c) {
            tracker_note_col = std::clamp(tracker_note_col, 0, static_cast<int>(nc) - 1);
        }
        status_banner = "CH" + std::to_string(c + 1) + " Polyphony: " + std::to_string(nc) +
                        (nc == 1 ? " Note Column" : " Note Columns (Poly)");
    }

    [[nodiscard]] audio_core::sequencer::Pattern& effective_pattern_for_edit(int ch_idx, int pat_idx) noexcept {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        return channels[c].seq->effective_pattern(static_cast<size_t>(p));
    }

    [[nodiscard]] const audio_core::sequencer::Pattern& effective_pattern_for_view(int ch_idx, int pat_idx) const noexcept {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        return channels[c].seq->effective_pattern(static_cast<size_t>(p));
    }

    // ------------------------------------------------------------------------
    // Mixer Strip Parameter Pinning (2 live FX/WASM/Synth macros per channel)
    // ------------------------------------------------------------------------
    static bool is_pinnable_dst(int dst) noexcept {
        return (dst >= 0 && dst <= 3) || (dst >= 12 && dst <= 19);
    }

    std::string channel_dst_label(int ch_idx, int dst) const {
        if (dst == -1) return "(Empty)";
        if (ch_idx >= 0 && ch_idx < kMaxChannels) {
            const auto& ch = channels[ch_idx];
            if (dst >= 12 && dst <= 15 && ch.wasm_fx && (dst - 12) < ch.wasm_fx->num_params()) {
                return "WASM: " + ch.wasm_fx->param_label(dst - 12);
            }
            if (dst >= 16 && dst <= 19 && ch.synth) {
                return "Synth: " + ch.synth->synth_mod_param_label(dst - 16);
            }
            if (dst >= kSfzFxModBase && dst < kSfzFxModBase + kNumSfzFxChains * kSfzFxModStride && ch.synth) {
                return ch.synth->sfz_fx_mod_param_label(dst);
            }
        }
        return mod_dst_name(dst);
    }

    void pin_param_to_mixer(int ch_idx, int slot, int dst) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return;
        if (slot < 0 || slot >= GrooveChannel::kNumMixerPins) return;
        if (dst != -1 && !is_pinnable_dst(dst)) return;
        auto& ch = channels[ch_idx];
        const int other = 1 - slot;
        if (dst != -1 && ch.mixer_pins[other] == dst) {
            ch.mixer_pins[other] = ch.mixer_pins[slot];
        }
        ch.mixer_pins[slot] = dst;
        if (dst == -1) {
            status_banner = "Cleared CH" + std::to_string(ch_idx + 1) + " Mixer Slot " + std::to_string(slot + 1);
        } else {
            status_banner = "Pinned [" + channel_dst_label(ch_idx, dst) + "] -> CH" +
                            std::to_string(ch_idx + 1) + " Mixer Slot " + std::to_string(slot + 1);
        }
    }

    // ------------------------------------------------------------------------
    // Renoise-Style Per-Pattern Automation Helpers (Independent of ENV A / B!)
    // ------------------------------------------------------------------------
    std::string auto_param_display_name(int ch_idx, int ap) const {
        if (ch_idx >= 0 && ch_idx < kMaxChannels) {
            const auto& ch = channels[ch_idx];
            if (ap >= 4 && ap <= 7 && ch.wasm_fx && (ap - 4) < ch.wasm_fx->num_params()) {
                return "WASM: " + ch.wasm_fx->param_label(ap - 4);
            }
            if (ap >= 17 && ap <= 20 && ch.synth) {
                return "Synth: " + ch.synth->synth_mod_param_label(ap - 17);
            }
        }
        return auto_param_name(ap);
    }

    float current_auto_param_norm(int ch_idx, int ap) const noexcept {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return 0.5f;
        const auto& ch = channels[ch_idx];
        auto mseg_len_norm = [&](const MsegData& m) -> float {
            const float ms = m.sync.load(std::memory_order_relaxed)
                ? static_cast<float>((60000.0 / std::max(20.0f, bpm)) *
                    kSyncDivBeats[std::clamp(m.sync_div_idx.load(std::memory_order_relaxed), 0, kNumSyncDivs - 1)])
                : m.length_ms.load(std::memory_order_relaxed);
            return std::clamp(std::log(std::max(15.0f, ms) / 15.0f) / std::log(5000.0f / 15.0f), 0.0f, 1.0f);
        };
        switch (ap) {
            case 0: return std::clamp(std::log(std::max(40.0f, ch.ode_lpg->cutoff_hz()) / 40.0f) / std::log(16000.0f / 40.0f), 0.0f, 1.0f);
            case 1: return ch.ode_lpg->drive();
            case 2: return ch.ode_lpg->memory_depth();
            case 3: return ch.ode_lpg->purest_drive();
            case 4: case 5: case 6: case 7:
                return (ch.wasm_fx && (ap - 4) < ch.wasm_fx->num_params())
                    ? ch.wasm_fx->get_parameter(static_cast<uint32_t>(ap - 4)) : 0.5f;
            case 8: return 1.0f; // Track Volume Trim starts at 100% unity -> zero audio jump!
            case 9: return std::clamp(0.5f * (ch.track->pan() + 1.0f), 0.0f, 1.0f);
            case 10: return mseg_len_norm(ch.ode_lpg->env_a());
            case 11: return std::clamp(0.5f * (ch.ode_lpg->env_a().curve.load(std::memory_order_relaxed) + 1.0f), 0.0f, 1.0f);
            case 12: return mseg_len_norm(ch.ode_lpg->env_b());
            case 13: return std::clamp(0.5f * (ch.ode_lpg->env_b().curve.load(std::memory_order_relaxed) + 1.0f), 0.0f, 1.0f);
            case 14: {
                const float hz = ch.ode_lpg->lfo_sync()
                    ? static_cast<float>((std::max(20.0f, bpm) / 60.0f) /
                        kSyncDivBeats[std::clamp(ch.ode_lpg->lfo_div_idx(), 0, kNumSyncDivs - 1)])
                    : ch.ode_lpg->lfo_rate_hz();
                return std::clamp(std::log(std::max(0.05f, hz) / 0.05f) / std::log(25.0f / 0.05f), 0.0f, 1.0f);
            }
            case 15: return std::clamp(0.5f * (ch.ode_lpg->lfo_morph() + 1.0f), 0.0f, 1.0f);
            case 16: return std::clamp(ch.ode_lpg->chaos_slew_ms() / 400.0f, 0.0f, 1.0f);
            case 17: case 18: case 19: case 20:
                return ch.synth ? ch.synth->synth_mod_param_base(ap - 17) : 0.5f;
            default: return 0.5f;
        }
    }

    static std::string format_auto_param_value(int ap, float norm) {
        const float n = std::clamp(norm, 0.0f, 1.0f);
        char buf[32];
        if (ap == 0) {
            const float hz = 40.0f * std::pow(16000.0f / 40.0f, n);
            if (hz >= 1000.0f) std::snprintf(buf, sizeof(buf), "%.2f kHz", hz * 0.001f);
            else std::snprintf(buf, sizeof(buf), "%.0f Hz", hz);
        } else if (ap == 9) {
            const float p = n * 2.0f - 1.0f;
            if (std::abs(p) < 0.02f) std::snprintf(buf, sizeof(buf), "C");
            else if (p < 0.0f) std::snprintf(buf, sizeof(buf), "L %.0f", -p * 100.0f);
            else std::snprintf(buf, sizeof(buf), "R %.0f", p * 100.0f);
        } else if (ap == 10 || ap == 12) {
            const float ms = 15.0f * std::pow(5000.0f / 15.0f, n);
            if (ms >= 1000.0f) std::snprintf(buf, sizeof(buf), "%.2f s", ms * 0.001f);
            else std::snprintf(buf, sizeof(buf), "%.0f ms", ms);
        } else if (ap == 11 || ap == 13 || ap == 15) {
            std::snprintf(buf, sizeof(buf), "%+.2f", n * 2.0f - 1.0f);
        } else if (ap == 14) {
            const float hz = 0.05f * std::pow(25.0f / 0.05f, n);
            std::snprintf(buf, sizeof(buf), "%.2f Hz", hz);
        } else if (ap == 16) {
            std::snprintf(buf, sizeof(buf), "%.0f ms", n * 400.0f);
        } else {
            std::snprintf(buf, sizeof(buf), "%.0f%%", n * 100.0f);
        }
        return std::string(buf);
    }

    void enable_auto_lane_seeded(int ch_idx, int pat_idx, int ap) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return;
        auto& lane = channels[ch_idx].ode_lpg->auto_lane(pat_idx, ap);
        if (!lane.enabled.load(std::memory_order_relaxed)) {
            lane.mseg.load_flat(current_auto_param_norm(ch_idx, ap));
            lane.enabled.store(true, std::memory_order_release);
        }
    }

    void jump_to_param_automation(int ch_idx, int ap) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        selected_ch = ch_idx;
        tracker_ch = ch_idx;
        selected_auto_param = std::clamp(ap, 0, kNumAutoParams - 1);
        enable_auto_lane_seeded(ch_idx, active_pattern, selected_auto_param);
        if (view != Perspective::Modulation) last_seq_view = view;
        view = Perspective::Modulation;
        mod_tab_submode = 1; // AUTOMATION
        status_banner = "Automating [" + auto_param_display_name(ch_idx, selected_auto_param) +
                        "] in Pattern P" + std::to_string(active_pattern + 1) +
                        " (CH" + std::to_string(ch_idx + 1) + ")";
    }

    static std::filesystem::path user_home_dir() {
        if (const char* home = std::getenv("HOME"); home && *home) {
            return std::filesystem::path(home);
        }
        if (const char* up = std::getenv("USERPROFILE"); up && *up) {
            return std::filesystem::path(up);
        }
        const char* hd = std::getenv("HOMEDRIVE");
        const char* hp = std::getenv("HOMEPATH");
        if (hd && hp && *hd && *hp) {
            return std::filesystem::path(std::string(hd) + std::string(hp));
        }
        std::error_code ec;
        auto cwd = std::filesystem::current_path(ec);
        return ec ? std::filesystem::path(".") : cwd;
    }

    // ------------------------------------------------------------------------
    // Sovereign & Airwindows WASM3 FX & Synth Plugin Catalog (Fast Zero-Lag Scan)
    // ------------------------------------------------------------------------
    static bool has_wasm_magic(const std::filesystem::path& p) noexcept {
        std::ifstream in(p, std::ios::binary);
        if (!in.is_open()) return false;
        char hdr[4]{};
        in.read(hdr, 4);
        return in.gcount() == 4 && hdr[0] == '\0' && hdr[1] == 'a' && hdr[2] == 's' && hdr[3] == 'm';
    }

    const WasmPluginEntry* find_wasm_fx_entry(const std::string& path_str) const noexcept {
        if (path_str.empty()) return nullptr;
        for (const auto& e : wasm_fx_entries) {
            if (e.path.string() == path_str) return &e;
        }
        const std::string stem = std::filesystem::path(path_str).stem().string();
        for (const auto& e : wasm_fx_entries) {
            if (e.name == stem) return &e;
        }
        return nullptr;
    }

    void refresh_wasm_catalog() {
        wasm_catalog.clear();
        wasm_fx_entries.clear();
        wasm_synth_catalog.clear();

        auto lower_ext = [](const std::filesystem::path& p) {
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            return ext;
        };

        // 1. Core Sovereign WASM3 FX (./plugins/wasm/*.wasm)
        {
            std::error_code ec;
            std::filesystem::path sov_dir("plugins/wasm");
            if (std::filesystem::is_directory(sov_dir, ec)) {
                for (const auto& entry : std::filesystem::directory_iterator(sov_dir, ec)) {
                    if (ec) break;
                    if (!entry.is_regular_file(ec) || lower_ext(entry.path()) != ".wasm") continue;
                    if (!has_wasm_magic(entry.path())) continue;
                    wasm_catalog.push_back(entry.path());
                    wasm_fx_entries.push_back(WasmPluginEntry{
                        entry.path(),
                        entry.path().stem().string(),
                        "Sovereign",
                        "Aethel Sovereign zero-dependency WASM3 FX.",
                        false,
                        true,
                        -1
                    });
                }
            }
        }

        // 2. Airwindows MIT WASM3 Suite (./plugins/wasm/airwindows/*.wasm + catalog.tsv)
        {
            std::error_code ec;
            std::filesystem::path aw_dir("plugins/wasm/airwindows");
            if (std::filesystem::is_directory(aw_dir, ec)) {
                std::unordered_map<std::string, WasmPluginEntry> meta_by_file;
                std::ifstream tsv(aw_dir / "catalog.tsv");
                std::string line;
                if (tsv.is_open()) {
                    std::getline(tsv, line); // header
                    while (std::getline(tsv, line)) {
                        if (line.empty()) continue;
                        std::vector<std::string> cols;
                        size_t start = 0;
                        while (start <= line.size()) {
                            size_t tab = line.find('\t', start);
                            if (tab == std::string::npos) {
                                cols.push_back(line.substr(start));
                                break;
                            }
                            cols.push_back(line.substr(start, tab - start));
                            start = tab + 1;
                        }
                        if (cols.size() >= 7) {
                            WasmPluginEntry e{};
                            e.path = aw_dir / cols[0];
                            e.name = cols[1];
                            e.category = cols[2];
                            e.recommended = (cols[3] == "1");
                            e.num_params = std::atoi(cols[4].c_str());
                            e.description = cols[6];
                            e.is_airwindows = true;
                            meta_by_file[cols[0]] = std::move(e);
                        }
                    }
                }
                for (const auto& entry : std::filesystem::directory_iterator(aw_dir, ec)) {
                    if (ec) break;
                    if (!entry.is_regular_file(ec) || lower_ext(entry.path()) != ".wasm") continue;
                    const std::string fn = entry.path().filename().string();
                    wasm_catalog.push_back(entry.path());
                    auto it = meta_by_file.find(fn);
                    if (it != meta_by_file.end()) {
                        it->second.path = entry.path();
                        wasm_fx_entries.push_back(std::move(it->second));
                    } else if (has_wasm_magic(entry.path())) {
                        wasm_fx_entries.push_back(WasmPluginEntry{
                            entry.path(), entry.path().stem().string(), "Utility",
                            "Airwindows MIT WASM3 plugin.", true, false, -1
                        });
                    }
                }
            }
        }

        // 3. Sovereign WASM3 Synths (./plugins/wasm_synths/*.wasm)
        {
            std::error_code ec;
            std::filesystem::path syn_dir("plugins/wasm_synths");
            if (std::filesystem::is_directory(syn_dir, ec)) {
                for (const auto& entry : std::filesystem::directory_iterator(syn_dir, ec)) {
                    if (ec) break;
                    if (!entry.is_regular_file(ec) || lower_ext(entry.path()) != ".wasm") continue;
                    if (has_wasm_magic(entry.path())) wasm_synth_catalog.push_back(entry.path());
                }
            }
        }

        // 4. User custom plugins (~/.config/aethel_groove/plugins/, recursive)
        {
            std::filesystem::path user_dir = std::filesystem::path(config_dir_path()) / "plugins";
            std::error_code ec;
            std::filesystem::create_directories(user_dir, ec);
            if (std::filesystem::is_directory(user_dir, ec)) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(
                         user_dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                    if (ec) break;
                    if (!entry.is_regular_file(ec) || lower_ext(entry.path()) != ".wasm") continue;
                    audio_core::WasmDspPlugin probe;
                    if (probe.load_from_file(entry.path().string())) {
                        if (probe.is_instrument()) {
                            wasm_synth_catalog.push_back(entry.path());
                        } else {
                            wasm_catalog.push_back(entry.path());
                            wasm_fx_entries.push_back(WasmPluginEntry{
                                entry.path(), entry.path().stem().string(), "User",
                                "User custom WASM3 plugin.", false, true,
                                static_cast<int>(probe.get_num_parameters())
                            });
                        }
                    }
                }
            }
        }

        std::sort(wasm_catalog.begin(), wasm_catalog.end());
        std::sort(wasm_synth_catalog.begin(), wasm_synth_catalog.end());
        std::sort(wasm_fx_entries.begin(), wasm_fx_entries.end(), [](const WasmPluginEntry& a, const WasmPluginEntry& b) {
            if (a.is_airwindows != b.is_airwindows) return !a.is_airwindows; // Sovereign & User first, then Airwindows A-Z
            return a.name < b.name;
        });
    }

    bool load_wasm_auto(int ch_idx, const std::string& path) {
        audio_core::WasmDspPlugin probe;
        if (!probe.load_from_file(path)) {
            status_banner = "Invalid WASM plugin: " + path;
            return false;
        }
        if (probe.is_instrument()) return load_wasm_synth(ch_idx, path);
        return load_wasm_fx(ch_idx, path);
    }

    bool load_wasm_synth(int ch_idx, const std::string& path) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return false;
        auto& ch = channels[ch_idx];
        if (!ch.synth) return false;
        bool ok = false;
        with_audio_paused([&]() {
            ok = ch.synth->load_wasm_synth(path, kSampleRate);
            if (ok) {
                ch.kind = ChannelKind::SynthVoice;
                ch.wav_path.clear();
                ch.wav_filename.clear();
                ch.seq->set_live_synth(true, ch.synth_waveform);
            }
        });
        if (!ok) {
            status_banner = "Failed to load WASM Synth (missing sov_note_on?): " + path;
            return false;
        }
        status_banner = "Loaded WASM Synth [" + ch.synth->wasm_name() + ".wasm] -> CH" + std::to_string(ch_idx + 1);
        return true;
    }

    void unload_wasm_synth(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return;
        auto& ch = channels[ch_idx];
        if (!ch.synth) return;
        with_audio_paused([&]() {
            ch.synth->unload_wasm_synth();
        });
        status_banner = "Switched CH" + std::to_string(ch_idx + 1) + " -> Native Multi-Osc Synth";
    }

    bool load_wasm_fx(int ch_idx, const std::string& path) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return false;
        auto bridge = std::make_shared<WasmFxBridge>();
        if (!bridge->load_plugin(path, kSampleRate)) {
            status_banner = "Failed to load WASM FX: " + path;
            return false;
        }
        auto& ch = channels[ch_idx];
        bridge->bind_mod_source(ch.ode_lpg.get());
        ch.wasm_fx = bridge;
        ch.wasm_fx_path = path;
        ch.track->slot(1).set_processor(bridge);
        status_banner = "Loaded WASM FX [" + bridge->plugin_name() + ".wasm] -> CH" + std::to_string(ch_idx + 1);
        return true;
    }

    void unload_wasm_fx(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return;
        auto& ch = channels[ch_idx];
        ch.track->slot(1).set_processor(nullptr);
        ch.wasm_fx.reset();
        ch.wasm_fx_path.clear();
        status_banner = "Unloaded WASM FX on CH" + std::to_string(ch_idx + 1);
    }

    bool add_wasm_fx_rack_stage(int ch_idx, const std::string& path,
                                const std::vector<float>& params = {}, bool bypassed = false) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return false;
        auto& ch = channels[ch_idx];
        if (!ch.wasm_fx_rack || ch.wasm_fx_rack->count() >= WasmFxRackInsert::kMaxStages) return false;
        auto bridge = std::make_shared<WasmFxBridge>();
        if (!bridge->load_plugin(path, kSampleRate)) return false;
        bridge->set_bypassed(bypassed);
        const int np = std::min<int>(bridge->num_params(), static_cast<int>(params.size()));
        for (int p = 0; p < np; ++p) {
            bridge->set_parameter(static_cast<uint32_t>(p), params[static_cast<size_t>(p)]);
        }
        bool ok = false;
        with_audio_paused([&]() {
            ok = ch.wasm_fx_rack->push_stage(bridge);
        });
        if (ok) {
            status_banner = "Chained WASM FX [" + bridge->plugin_name() + "] -> CH" + std::to_string(ch_idx + 1) +
                            " Rack (#" + std::to_string(ch.wasm_fx_rack->count() + (ch.wasm_fx ? 1 : 0)) + ")";
        }
        return ok;
    }

    void remove_wasm_fx_rack_stage(int ch_idx, size_t stage_idx) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels || !channels[ch_idx].wasm_fx_rack) return;
        with_audio_paused([&]() {
            channels[ch_idx].wasm_fx_rack->remove_stage(stage_idx);
        });
    }

    void clear_wasm_fx_rack(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels || !channels[ch_idx].wasm_fx_rack) return;
        with_audio_paused([&]() {
            channels[ch_idx].wasm_fx_rack->clear_stages();
        });
    }

    // ------------------------------------------------------------------------
    // Native Renoise (.xrns Song & .xrni Instrument) Importer + Airwindows Matcher
    // ------------------------------------------------------------------------
    [[nodiscard]] std::string resolve_renoise_plugin_to_wasm(const RenoisePluginRef& ref) const {
        auto norm = [](std::string s) {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s) {
                if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
            }
            return out;
        };

        auto find_by_name = [&](const std::string& candidate) -> std::string {
            const std::string target = norm(candidate);
            if (target.empty()) return {};
            for (const auto& e : wasm_fx_entries) {
                if (norm(e.name) == target) return e.path.string();
            }
            return {};
        };

        if (ref.tag == "AudioPluginDevice") {
            if (auto hit = find_by_name(ref.identifier); !hit.empty()) return hit;
            // Strip "VST: airwindows: Name" -> "Name"
            const size_t colon = ref.display_name.rfind(':');
            if (colon != std::string::npos && colon + 1 < ref.display_name.size()) {
                if (auto hit = find_by_name(ref.display_name.substr(colon + 1)); !hit.empty()) return hit;
            }
            if (auto hit = find_by_name(ref.display_name); !hit.empty()) return hit;
            return {};
        }

        // Map native Renoise DSP devices to Sovereign WASM3 FX equivalents
        const std::string& t = ref.tag;
        if (t == "DelayDevice" || t == "MultitapDelayDevice") return find_by_name("dub_delay");
        if (t == "ReverbDevice" || t == "mpReverbDevice" || t == "ConvolverDevice") return find_by_name("plate_reverb");
        if (t == "ChorusDevice" || t == "FlangerDevice") return find_by_name("stereo_chorus");
        if (t == "PhaserDevice") return find_by_name("analog_phaser");
        if (t == "CompressorDevice" || t == "BusCompressorDevice" || t == "MaximizerDevice") return find_by_name("ott_glue_comp");
        if (t == "DistortionDevice" || t == "ScreamFilterDevice") return find_by_name("wavefolder");
        if (t == "LofiMatDevice") return find_by_name("lofi_sp1200");
        if (t == "StereoExpanderDevice") return find_by_name("stereo_imager");
        if (t == "Eq5Device" || t == "Eq10Device") return find_by_name("pultec_tilt_eq");
        return {};
    }

    bool apply_renoise_instrument_to_channel(int ch_idx, const RenoiseInstrumentDef& idef,
                                             int& fx_loaded_out, int& phrases_loaded_out) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels || idef.generated_sfz_path.empty()) return false;
        if (!load_sfz_into_channel(ch_idx, idef.generated_sfz_path, false)) return false;

        auto& ch = channels[ch_idx];
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
        if (ch.synth) {
            ch.synth->voice_mode.store(static_cast<int>(SynthVoiceMode::Poly), std::memory_order_relaxed);
            // Map Renoise Instrument SampleDeviceChains -> 4 internal SFZ FX Chains (output=1..4)
            const int n_chains = std::min<int>(static_cast<int>(idef.fx_chains.size()), kNumSfzFxChains);
            for (int ci = 0; ci < n_chains; ++ci) {
                const auto& fc = idef.fx_chains[static_cast<size_t>(ci)];
                auto& dst = ch.synth->sfz_chain(ci);
                std::snprintf(dst.name, sizeof(dst.name), "%s", fc.name.empty() ? ("FX " + std::to_string(ci + 1)).c_str() : fc.name.c_str());
                dst.muted.store(fc.muted, std::memory_order_relaxed);
                dst.gain.store(std::clamp(fc.volume, 0.0f, 2.0f), std::memory_order_relaxed);
                dst.pan.store(std::clamp((fc.pan - 0.5f) * 2.0f, -1.0f, 1.0f), std::memory_order_relaxed);
                for (const auto& pref : fc.plugins) {
                    const std::string wp = resolve_renoise_plugin_to_wasm(pref);
                    if (!wp.empty() && load_sfz_chain_wasm(ch_idx, ci, wp)) {
                        if (dst.wasm_fx) {
                            dst.wasm_fx->set_bypassed(!pref.active);
                            const int np = std::min<int>(dst.wasm_fx->num_params(), static_cast<int>(pref.params.size()));
                            for (int p = 0; p < np; ++p) {
                                dst.wasm_fx->set_parameter(static_cast<uint32_t>(p), pref.params[static_cast<size_t>(p)]);
                            }
                        }
                        ++fx_loaded_out;
                        break;
                    }
                }
            }
        }

        // Import Renoise Instrument Phrases -> Z01..Z08
        const size_t n_ph = std::min<size_t>(idef.phrases.size(), audio_core::sequencer::StepSequencer::kMaxPhrases);
        for (size_t pi = 0; pi < n_ph; ++pi) {
            ch.seq->phrase(pi) = idef.phrases[pi];
            ++phrases_loaded_out;
        }
        return true;
    }

    bool import_renoise_xrni(int ch_idx, const std::string& path) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return false;
        RenoiseInstrumentDef idef{};
        std::string err;
        const std::string cache_root = renoise_cache_dir_path();
        if (!parse_renoise_xrni(path, cache_root, idef, err)) {
            status_banner = "XRNI Import failed: " + err;
            return false;
        }
        push_undo("Import XRNI: " + idef.name);
        int fx_cnt = 0, ph_cnt = 0;
        if (!apply_renoise_instrument_to_channel(ch_idx, idef, fx_cnt, ph_cnt)) {
            status_banner = "XRNI Import failed to load extracted SFZ";
            return false;
        }
        channels[ch_idx].custom_name = idef.name;
        status_banner = "Imported XRNI [" + idef.name + "] -> CH" + std::to_string(ch_idx + 1) +
                        " (" + std::to_string(idef.samples.size()) + " smp, " +
                        std::to_string(fx_cnt) + " FX, " + std::to_string(ph_cnt) + " phrases)";
        return true;
    }

    bool import_renoise_xrns(const std::string& path) {
        RenoiseSongDef song{};
        std::string err;
        const std::string cache_root = renoise_cache_dir_path();
        if (!parse_renoise_xrns(path, cache_root, song, err)) {
            status_banner = "XRNS Import failed: " + err;
            return false;
        }
        active_project_path.clear();
        active_project_name = sanitize_vault_name(song.name);
        std::snprintf(project_save_name, sizeof(project_save_name), "%s", active_project_name.c_str());

        push_undo("Import Renoise: " + song.name);
        set_playing(false);
        panic_stop_all_voices(true);

        bpm = std::clamp(song.bpm, 40.0f, 240.0f);
        mixer.clock().set_bpm(bpm);
        swing = 0.0f;
        steps_per_beat = std::clamp(song.lpb, 1, 8);

        auto lpb_to_subdiv = [](int lpb) noexcept {
            if (lpb <= 1) return audio_core::sequencer::StepSubdivision::Quarter;
            if (lpb == 2) return audio_core::sequencer::StepSubdivision::Eighth;
            if (lpb == 3) return audio_core::sequencer::StepSubdivision::EighthTriplet;
            if (lpb == 6) return audio_core::sequencer::StepSubdivision::SixteenthTriplet;
            if (lpb >= 8) return audio_core::sequencer::StepSubdivision::ThirtySecond;
            return audio_core::sequencer::StepSubdivision::Sixteenth;
        };
        const auto subdiv = lpb_to_subdiv(song.lpb);

        const int n_tracks = std::clamp<int>(static_cast<int>(song.tracks.size()), 1, kMaxChannels);
        num_channels = n_tracks;

        // 1. Find dominant Renoise instrument index for each track across all patterns
        std::vector<int> track_inst(static_cast<size_t>(n_tracks), -1);
        std::vector<bool> inst_claimed(song.instruments.size(), false);
        for (int ti = 0; ti < n_tracks; ++ti) {
            std::unordered_map<int, int> counts;
            for (const auto& pd : song.patterns) {
                if (static_cast<size_t>(ti) >= pd.track_events.size()) continue;
                for (const auto& ev : pd.track_events[static_cast<size_t>(ti)]) {
                    if (ev.instrument >= 0 && static_cast<size_t>(ev.instrument) < song.instruments.size()) {
                        counts[ev.instrument]++;
                    }
                }
            }
            int best_i = -1, best_c = 0;
            for (const auto& [ii, cnt] : counts) {
                if (cnt > best_c) { best_c = cnt; best_i = ii; }
            }
            if (best_i >= 0) {
                track_inst[static_cast<size_t>(ti)] = best_i;
                inst_claimed[static_cast<size_t>(best_i)] = true;
            }
        }
        // Fallback: assign remaining playable instruments to tracks without notes yet
        for (int ti = 0; ti < n_tracks; ++ti) {
            if (track_inst[static_cast<size_t>(ti)] < 0 &&
                static_cast<size_t>(ti) < song.instruments.size() &&
                !song.instruments[static_cast<size_t>(ti)].generated_sfz_path.empty()) {
                track_inst[static_cast<size_t>(ti)] = ti;
            }
        }

        // 2. Reset all channels cleanly and configure imported tracks, instruments & Airwindows FX chains
        int fx_loaded = 0;
        int fx_skipped = 0;
        int inst_loaded = 0;
        int phrases_loaded = 0;
        if (master_wasm_rack) {
            with_audio_paused([&]() { master_wasm_rack->clear_stages(); });
        }

        for (int c = 0; c < kMaxChannels; ++c) {
            auto& ch = channels[c];
            ch.custom_name.clear();
            ch.track->set_active(c < n_tracks);
            ch.track->set_mute(false);
            ch.track->set_solo(false);
            ch.track->set_gain(0.85f);
            ch.track->set_pan(0.0f);
            unload_wasm_fx(c);
            clear_wasm_fx_rack(c);
            ch.seq->set_active_phrase_id(0);
            ch.seq->set_note_cols(1);
            ch.ode_lpg->clear_all_automation();
            for (size_t r = 0; r < kMaxModRoutes; ++r) {
                ch.ode_lpg->route(r).active.store(false, std::memory_order_relaxed);
            }
            for (int p = 0; p < kMaxPatterns; ++p) {
                ch.seq->pattern(p).clear();
                ch.seq->pattern(p).subdivision = subdiv;
                ch.seq->pattern(p).swing = 0.0f;
            }
            if (c >= n_tracks) continue;

            const auto& td = song.tracks[static_cast<size_t>(c)];
            // Transparent ODE LPG so imported Renoise mix & Airwindows FX sound authentic
            ch.ode_lpg->set_mode(0);
            ch.ode_lpg->set_cutoff_hz(18000.0f);
            ch.ode_lpg->set_drive(0.0f);
            ch.ode_lpg->set_purest_drive(0.0f);

            ch.track->set_gain(std::clamp(td.volume * 0.85f, 0.0f, 1.5f));
            ch.track->set_pan(std::clamp((td.pan - 0.5f) * 2.0f, -1.0f, 1.0f));
            ch.track->set_mute(td.muted);

            const int ii = track_inst[static_cast<size_t>(c)];
            if (ii >= 0 && static_cast<size_t>(ii) < song.instruments.size()) {
                const auto& idef = song.instruments[static_cast<size_t>(ii)];
                if (apply_renoise_instrument_to_channel(c, idef, fx_loaded, phrases_loaded)) {
                    ++inst_loaded;
                }
                const bool generic_trk = (td.name.empty() || td.name.compare(0, 6, "Track ") == 0);
                ch.custom_name = generic_trk ? idef.name : td.name;
            } else if (!td.name.empty()) {
                ch.custom_name = td.name;
            }

            // Load Track Airwindows / Renoise DSP chain: #1 -> Primary Slot 1, #2..#9 -> Serial Rack Slot 3!
            bool primary_filled = false;
            for (const auto& pref : td.plugins) {
                const std::string wp = resolve_renoise_plugin_to_wasm(pref);
                if (wp.empty()) {
                    ++fx_skipped;
                    continue;
                }
                if (!primary_filled) {
                    if (load_wasm_fx(c, wp) && ch.wasm_fx) {
                        ch.wasm_fx->set_bypassed(!pref.active);
                        const int np = std::min<int>(ch.wasm_fx->num_params(), static_cast<int>(pref.params.size()));
                        for (int p = 0; p < np; ++p) {
                            ch.wasm_fx->set_parameter(static_cast<uint32_t>(p), pref.params[static_cast<size_t>(p)]);
                        }
                        primary_filled = true;
                        ++fx_loaded;
                    }
                } else {
                    if (add_wasm_fx_rack_stage(c, wp, pref.params, !pref.active)) {
                        ++fx_loaded;
                    }
                }
            }
        }

        // Load Master Track Airwindows FX chain into Master Bus Slot 1
        if (master_wasm_rack) {
            for (const auto& pref : song.master_plugins) {
                const std::string wp = resolve_renoise_plugin_to_wasm(pref);
                if (wp.empty()) { ++fx_skipped; continue; }
                auto bridge = std::make_shared<WasmFxBridge>();
                if (bridge->load_plugin(wp, kSampleRate)) {
                    bridge->set_bypassed(!pref.active);
                    const int np = std::min<int>(bridge->num_params(), static_cast<int>(pref.params.size()));
                    for (int p = 0; p < np; ++p) {
                        bridge->set_parameter(static_cast<uint32_t>(p), pref.params[static_cast<size_t>(p)]);
                    }
                    with_audio_paused([&]() { master_wasm_rack->push_stage(bridge); });
                    ++fx_loaded;
                }
            }
        }

        // 3. Import Patterns (auto-splitting >64-line patterns cleanly into consecutive 64-step chunks!)
        // Map each unique Renoise pattern index -> list of Aethel Groove pattern indices
        std::unordered_map<int, std::vector<int>> rns_to_ag_pats;
        int next_ag_pat = 0;
        std::vector<int> max_cols_per_ch(static_cast<size_t>(n_tracks), 1);

        for (int rns_p : song.sequence) {
            if (rns_to_ag_pats.count(rns_p)) continue;
            if (rns_p < 0 || static_cast<size_t>(rns_p) >= song.patterns.size()) continue;
            const auto& pd = song.patterns[static_cast<size_t>(rns_p)];
            const int total_lines = std::max(1, pd.num_lines);
            const int chunks = (total_lines + 63) / 64;
            std::vector<int> ag_list;

            for (int chnk = 0; chnk < chunks && next_ag_pat < kMaxPatterns; ++chnk) {
                const int ag_p = next_ag_pat++;
                const int line_start = chnk * 64;
                const int chunk_len = std::clamp(total_lines - line_start, 1, 64);
                ag_list.push_back(ag_p);

                pattern_meta[static_cast<size_t>(ag_p)] = PatternMeta{};
                if (chunks > 1) {
                    char pn[32];
                    std::snprintf(pn, sizeof(pn), "P%02d%c", rns_p + 1, static_cast<char>('a' + chnk));
                    pattern_meta[static_cast<size_t>(ag_p)].name = pn;
                } else {
                    char pn[32];
                    std::snprintf(pn, sizeof(pn), "P%02d", rns_p + 1);
                    pattern_meta[static_cast<size_t>(ag_p)].name = pn;
                }

                for (int ti = 0; ti < n_tracks; ++ti) {
                    auto& dst_pat = channels[ti].seq->pattern(static_cast<size_t>(ag_p));
                    dst_pat.clear();
                    dst_pat.num_steps = static_cast<uint32_t>(chunk_len);
                    dst_pat.subdivision = subdiv;
                    dst_pat.swing = 0.0f;
                    dst_pat.gate = 0.96f;

                    if (static_cast<size_t>(ti) >= pd.track_events.size()) continue;
                    for (const auto& ev : pd.track_events[static_cast<size_t>(ti)]) {
                        if (ev.line < line_start || ev.line >= line_start + chunk_len) continue;
                        const uint32_t st = static_cast<uint32_t>(ev.line - line_start);
                        const size_t col = static_cast<size_t>(std::clamp(ev.col, 0, 3));
                        max_cols_per_ch[static_cast<size_t>(ti)] = std::max(max_cols_per_ch[static_cast<size_t>(ti)], static_cast<int>(col + 1));
                        if (ev.note == -2) {
                            dst_pat.set_note_off_col(st, col);
                        } else if (ev.note >= 0) {
                            const float pr = midi_to_pitch_ratio(ev.note);
                            if (col == 0) {
                                dst_pat.set_step(st, 0u, ev.velocity, pr, 100, false, 0.0f, ev.delay, 0.0f, 0,
                                                 20000.0f, 0.707f, audio_core::dsp::FilterType::Lowpass,
                                                 0.0f, 0.0f, 0.0f, 0.0f, 1, 0.96f);
                            } else {
                                dst_pat.set_note_col(st, col, 0u, ev.velocity, pr, ev.delay);
                            }
                        }
                    }
                }
            }
            if (!ag_list.empty()) rns_to_ag_pats[rns_p] = std::move(ag_list);
        }

        num_patterns = std::clamp(next_ag_pat, 1, kMaxPatterns);
        for (int ti = 0; ti < n_tracks; ++ti) {
            const int cols = std::max(max_cols_per_ch[static_cast<size_t>(ti)],
                                      song.tracks[static_cast<size_t>(ti)].visible_cols);
            set_track_note_cols(ti, std::clamp(cols, 1, 4));
        }

        // 4. Rebuild Song Sequence Chain in exact Renoise order
        song_chain.clear();
        for (int rns_p : song.sequence) {
            auto it = rns_to_ag_pats.find(rns_p);
            if (it == rns_to_ag_pats.end()) continue;
            for (int ag_p : it->second) {
                song_chain.push_back(ag_p);
            }
        }
        if (song_chain.empty()) song_chain.push_back(0);
        song_mode = (song_chain.size() > 1);
        song_play_idx = 0;
        active_pattern = song_chain[0];
        num_steps = static_cast<int>(channels[0].seq->pattern(static_cast<size_t>(active_pattern)).num_steps);
        for (int c = 0; c < num_channels; ++c) {
            channels[c].seq->switch_pattern_immediate(static_cast<uint32_t>(active_pattern));
        }
        selected_ch = 0;
        tracker_ch = 0;
        tracker_row = 0;

        char msg[256];
        std::snprintf(msg, sizeof(msg), "Imported Renoise [%s]: %d trk, %d inst, %d pat (%zu seq), %d Airwindows/WASM FX%s, %.0f BPM",
                      song.name.c_str(), n_tracks, inst_loaded, num_patterns, song_chain.size(), fx_loaded,
                      (fx_skipped > 0 ? (" (+" + std::to_string(fx_skipped) + " ext)").c_str() : ""),
                      bpm);
        status_banner = msg;
        return true;
    }

    // ------------------------------------------------------------------------
    // Offline 16-bit 48kHz Stereo WAV Song / Pattern Bounce (100% Race-Free!)
    // ------------------------------------------------------------------------
    bool export_song_wav() {
        const bool was_playing = is_playing;
        set_playing(false);
        if (set_audio_render_paused) set_audio_render_paused(true);

        const int saved_pat = active_pattern;
        const std::vector<int> render_seq = (song_mode && !song_chain.empty())
            ? song_chain
            : std::vector<int>{active_pattern, active_pattern};

        const double beats_per_pat = static_cast<double>(num_steps) / 4.0;
        const uint64_t samples_per_pat = static_cast<uint64_t>(std::llround(
            beats_per_pat * (60.0 / std::max(20.0, static_cast<double>(bpm))) * static_cast<double>(kSampleRate)));
        const uint64_t total_music_samples = samples_per_pat * render_seq.size();
        const uint64_t tail_samples = static_cast<uint64_t>(kSampleRate) * 2; // 2.0 s reverb/delay tail
        const uint64_t total_samples = total_music_samples + tail_samples;

        // Reset clock & voices cleanly for exact downbeat render
        mixer.clock().set_sample_rate(kSampleRate);
        mixer.clock().set_bpm(bpm);
        mixer.clock().set_sample_position(0);
        mixer.clock().set_playing(true);
        for (int c = 0; c < num_channels; ++c) {
            channels[c].seq->stop();
            channels[c].seq->switch_pattern_immediate(static_cast<uint32_t>(render_seq[0]));
        }

        std::vector<int16_t> pcm;
        pcm.reserve(static_cast<size_t>(total_samples * 2));
        audio_core::AudioBuffer bounce_buf(2, kBlockFrames);

        uint64_t rendered = 0;
        size_t cur_seq_idx = 0;
        while (rendered < total_samples) {
            const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(kBlockFrames, total_samples - rendered));
            if (rendered < total_music_samples) {
                const size_t desired_idx = std::min(render_seq.size() - 1,
                                                    static_cast<size_t>(rendered / std::max<uint64_t>(1, samples_per_pat)));
                if (desired_idx != cur_seq_idx) {
                    cur_seq_idx = desired_idx;
                    for (int c = 0; c < num_channels; ++c) {
                        channels[c].seq->switch_pattern_immediate(static_cast<uint32_t>(render_seq[cur_seq_idx]));
                    }
                }
            } else if (mixer.clock().is_playing()) {
                mixer.clock().set_playing(false);
                for (int c = 0; c < num_channels; ++c) {
                    channels[c].seq->trigger_note_off();
                }
            }

            auto view = bounce_buf.view_frames(chunk);
            mixer.render(view);
            const float* out_l = view.channel(0);
            const float* out_r = view.channel(1);
            // Textbook 16-bit TPDF triangular dither — applied ONLY at final 16-bit WAV export!
            static thread_local audio_core::dsp::TpdfDither16 dither16;
            for (uint32_t i = 0; i < chunk; ++i) {
                pcm.push_back(dither16.quantize_l(out_l[i]));
                pcm.push_back(dither16.quantize_r(out_r[i]));
            }
            rendered += chunk;
        }

        // Restore live state
        mixer.clock().set_playing(false);
        mixer.clock().set_sample_position(0);
        for (int c = 0; c < num_channels; ++c) {
            channels[c].seq->stop();
            channels[c].seq->switch_pattern_immediate(static_cast<uint32_t>(saved_pat));
        }
        active_pattern = saved_pat;
        if (set_audio_render_paused) set_audio_render_paused(false);
        if (was_playing) set_playing(true);

        // Pick writable output directory: ~/Music/AethelExports -> fallback config/exports
        const std::filesystem::path home = user_home_dir();
        std::filesystem::path exp_dir = home / "Music" / "AethelExports";
        std::error_code ec;
        std::filesystem::create_directories(exp_dir, ec);

        auto now = std::chrono::system_clock::now();
        std::time_t tt = std::chrono::system_clock::to_time_t(now);
        char ts[32];
        std::strftime(ts, sizeof(ts), "%Y%m%d_%H%M%S", std::localtime(&tt));
        std::filesystem::path out_path = exp_dir / (std::string("aethel_groove_") + ts + ".wav");

        std::ofstream f(out_path, std::ios::binary);
        if (!f.is_open()) {
            exp_dir = std::filesystem::path(config_dir_path()) / "exports";
            std::filesystem::create_directories(exp_dir, ec);
            out_path = exp_dir / (std::string("aethel_groove_") + ts + ".wav");
            f.open(out_path, std::ios::binary);
        }
        if (!f.is_open()) {
            status_banner = "WAV Export failed: could not open output file.";
            return false;
        }

        const uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
        const uint32_t riff_size = 36u + data_bytes;
        const uint16_t audio_fmt = 1u; // PCM
        const uint16_t num_ch = 2u;
        const uint32_t sr = kSampleRate;
        const uint32_t byte_rate = sr * num_ch * 2u;
        const uint16_t block_align = num_ch * 2u;
        const uint16_t bits_per_sample = 16u;

        f.write("RIFF", 4); f.write(reinterpret_cast<const char*>(&riff_size), 4);
        f.write("WAVE", 4);
        f.write("fmt ", 4);
        const uint32_t fmt_size = 16u;
        f.write(reinterpret_cast<const char*>(&fmt_size), 4);
        f.write(reinterpret_cast<const char*>(&audio_fmt), 2);
        f.write(reinterpret_cast<const char*>(&num_ch), 2);
        f.write(reinterpret_cast<const char*>(&sr), 4);
        f.write(reinterpret_cast<const char*>(&byte_rate), 4);
        f.write(reinterpret_cast<const char*>(&block_align), 2);
        f.write(reinterpret_cast<const char*>(&bits_per_sample), 2);
        f.write("data", 4); f.write(reinterpret_cast<const char*>(&data_bytes), 4);
        f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data_bytes));
        f.close();

        status_banner = "Exported WAV (" + std::to_string(render_seq.size()) + " pats) -> " + out_path.string();
        return true;
    }

    // ------------------------------------------------------------------------
    // Pattern Matrix & Song Chain Helpers
    // ------------------------------------------------------------------------
    bool pattern_has_any_notes(int pat_idx) const noexcept {
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        for (int c = 0; c < num_channels; ++c) {
            const auto& pat = channels[c].seq->effective_pattern(static_cast<size_t>(p));
            for (int s = 0; s < num_steps; ++s) {
                if (pat.steps[s].has_any_content()) return true;
            }
        }
        return false;
    }

    void clone_pattern(int src_pat, int dst_pat) {
        const int sp = std::clamp(src_pat, 0, std::max(0, num_patterns - 1));
        const int dp = std::clamp(dst_pat, 0, std::max(0, num_patterns - 1));
        if (sp == dp) return;
        push_undo("Clone P" + std::to_string(sp + 1) + " -> P" + std::to_string(dp + 1));
        for (int c = 0; c < num_channels; ++c) {
            const int eff_sp = static_cast<int>(channels[c].seq->resolve_pattern_index(static_cast<size_t>(sp)));
            channels[c].seq->pattern(dp) = channels[c].seq->pattern(eff_sp);
            channels[c].seq->pattern(dp).alias_source = -1;
            channels[c].ode_lpg->clone_auto_pattern(eff_sp, dp);
        }
        pattern_meta[dp].color_idx = pattern_meta[sp].color_idx;
        if (!pattern_meta[sp].name.empty()) {
            pattern_meta[dp].name = sanitize_single_line(pattern_meta[sp].name);
        }
        status_banner = "Cloned P" + std::to_string(sp + 1) + " -> P" + std::to_string(dp + 1);
    }

    int ensure_pattern_exists(int pat_idx) {
        const int target = std::clamp(pat_idx, 0, kMaxPatterns - 1);
        while (num_patterns <= target && num_patterns < kMaxPatterns) {
            const int ni = num_patterns++;
            pattern_meta[ni] = PatternMeta{};
            for (int c = 0; c < kMaxChannels; ++c) {
                channels[c].seq->pattern(ni).clear();
                channels[c].seq->pattern(ni).num_steps = static_cast<uint32_t>(num_steps);
                channels[c].seq->pattern(ni).swing = swing;
                channels[c].ode_lpg->clear_auto_pattern(ni);
            }
        }
        return std::min(target, num_patterns - 1);
    }

    // Renoise Pattern Aliases (per-track live linked pattern slots!)
    void set_channel_pattern_alias(int ch_idx, int dst_pat, int src_pat) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int dp = ensure_pattern_exists(dst_pat);
        const int sp = std::clamp(src_pat, 0, num_patterns - 1);
        const int master = static_cast<int>(channels[c].seq->resolve_pattern_index(static_cast<size_t>(sp)));
        if (master == dp) return;
        push_undo("Alias CH" + std::to_string(c + 1) + " P" + std::to_string(dp + 1) + " = P" + std::to_string(master + 1));
        channels[c].seq->set_pattern_alias(static_cast<size_t>(dp), master);
        status_banner = "Aliased P" + std::to_string(dp + 1) + ":CH" + std::to_string(c + 1) + " = P" + std::to_string(master + 1);
    }

    void make_channel_pattern_unique(int ch_idx, int pat_idx) {
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int p = std::clamp(pat_idx, 0, num_patterns - 1);
        if (!channels[c].seq->is_pattern_aliased(static_cast<size_t>(p))) return;
        const int master = channels[c].seq->pattern_alias_source(static_cast<size_t>(p));
        push_undo("Make Unique CH" + std::to_string(c + 1) + " P" + std::to_string(p + 1));
        channels[c].seq->make_pattern_unique(static_cast<size_t>(p));
        if (master >= 0 && master < kNumAutoPatterns && p < kNumAutoPatterns) {
            channels[c].ode_lpg->clone_auto_pattern(master, p);
        }
        status_banner = "Made P" + std::to_string(p + 1) + ":CH" + std::to_string(c + 1) + " unique";
    }

    MatrixCellClip capture_matrix_cell(int pat_idx, int ch_idx) const {
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        const int eff_p = static_cast<int>(channels[c].seq->resolve_pattern_index(static_cast<size_t>(p)));
        const auto& pat = channels[c].seq->pattern(static_cast<size_t>(eff_p));
        MatrixCellClip cell{};
        cell.steps = pat.steps;
        cell.num_steps = pat.num_steps;
        cell.subdivision = pat.subdivision;
        cell.direction = pat.direction;
        cell.swing = pat.swing;
        cell.gate = pat.gate;
        cell.src_pat = p;
        cell.src_ch = c;
        cell.resolved_src_pat = eff_p;
        if (channels[c].ode_lpg && eff_p >= 0 && eff_p < kNumAutoPatterns) {
            for (int ap = 0; ap < kNumAutoParams; ++ap) {
                const auto& lane = channels[c].ode_lpg->auto_lane(eff_p, ap);
                if (lane.enabled.load(std::memory_order_relaxed)) {
                    cell.auto_lanes.push_back(AutoLaneUndo{eff_p, ap, MsegUndo::capture(lane.mseg)});
                }
            }
        }
        return cell;
    }

    void apply_matrix_cell_copy(int dst_pat, int dst_ch, const MatrixCellClip& cell) {
        const int dp = ensure_pattern_exists(dst_pat);
        const int dc = std::clamp(dst_ch, 0, num_channels - 1);
        auto& pat = channels[dc].seq->pattern(static_cast<size_t>(dp));
        pat.alias_source = -1;
        pat.steps = cell.steps;
        pat.num_steps = std::clamp<uint32_t>(cell.num_steps ? cell.num_steps : static_cast<uint32_t>(num_steps),
                                             1u, static_cast<uint32_t>(audio_core::sequencer::Pattern::kMaxSteps));
        pat.subdivision = cell.subdivision;
        pat.direction = cell.direction;
        pat.swing = cell.swing;
        pat.gate = (cell.gate > 0.01f) ? cell.gate : 1.0f;
        if (channels[dc].ode_lpg && dp < kNumAutoPatterns) {
            channels[dc].ode_lpg->clear_auto_pattern(dp);
            for (const auto& al : cell.auto_lanes) {
                if (al.param_idx >= 0 && al.param_idx < kNumAutoParams) {
                    auto& lane = channels[dc].ode_lpg->auto_lane(dp, al.param_idx);
                    al.mseg.restore(lane.mseg);
                    lane.enabled.store(true, std::memory_order_release);
                }
            }
        }
    }

    void copy_matrix_range(int p0, int p1, int c0, int c1) {
        const int ps = std::clamp(std::min(p0, p1), 0, num_patterns - 1);
        const int pe = std::clamp(std::max(p0, p1), 0, num_patterns - 1);
        const int cs = std::clamp(std::min(c0, c1), 0, num_channels - 1);
        const int ce = std::clamp(std::max(c0, c1), 0, num_channels - 1);
        const int h = pe - ps + 1;
        const int w = ce - cs + 1;
        matrix_clip.height_pats = h;
        matrix_clip.width_ch = w;
        matrix_clip.cells.resize(static_cast<size_t>(h * w));
        for (int r = 0; r < h; ++r) {
            for (int col = 0; col < w; ++col) {
                matrix_clip.cells[static_cast<size_t>(r * w + col)] = capture_matrix_cell(ps + r, cs + col);
            }
        }
        // Keep legacy 1-cell clipboard synced for single-cell menu compatibility
        matrix_block_clip = matrix_clip.cells[0].steps;
        matrix_block_has_data = true;
        status_banner = "Matrix Copied " + std::to_string(w) + "x" + std::to_string(h) +
                        " (P" + std::to_string(ps + 1) + (h > 1 ? ("-P" + std::to_string(pe + 1)) : "") + ")";
    }

    void copy_matrix_selection() {
        if (matrix_sel.active) {
            copy_matrix_range(matrix_sel.pat_start, matrix_sel.pat_end, matrix_sel.ch_start, matrix_sel.ch_end);
        } else {
            copy_matrix_range(active_pattern, active_pattern, selected_ch, selected_ch);
        }
    }

    void clear_matrix_range(int p0, int p1, int c0, int c1) {
        const int ps = std::clamp(std::min(p0, p1), 0, num_patterns - 1);
        const int pe = std::clamp(std::max(p0, p1), 0, num_patterns - 1);
        const int cs = std::clamp(std::min(c0, c1), 0, num_channels - 1);
        const int ce = std::clamp(std::max(c0, c1), 0, num_channels - 1);
        push_undo("Clear Matrix Block");
        for (int p = ps; p <= pe; ++p) {
            for (int c = cs; c <= ce; ++c) {
                channels[c].seq->pattern(p).clear();
                channels[c].seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
                channels[c].seq->pattern(p).swing = swing;
                channels[c].ode_lpg->clear_auto_pattern(p);
            }
        }
        status_banner = "Cleared Matrix block";
    }

    void cut_matrix_selection() {
        copy_matrix_selection();
        if (matrix_sel.active) {
            clear_matrix_range(matrix_sel.pat_start, matrix_sel.pat_end, matrix_sel.ch_start, matrix_sel.ch_end);
        } else {
            clear_matrix_range(active_pattern, active_pattern, selected_ch, selected_ch);
        }
    }

    void paste_matrix_at(int dst_pat, int dst_ch, bool as_alias = false) {
        if (matrix_clip.empty()) return;
        push_undo(as_alias ? "Paste Matrix Alias" : "Paste Matrix Block");
        const int base_p = std::clamp(dst_pat, 0, kMaxPatterns - 1);
        const int base_c = std::clamp(dst_ch, 0, num_channels - 1);
        int pasted = 0;
        for (int r = 0; r < matrix_clip.height_pats; ++r) {
            const int dp = base_p + r;
            if (dp >= kMaxPatterns) break;
            ensure_pattern_exists(dp);
            for (int col = 0; col < matrix_clip.width_ch; ++col) {
                const int dc = base_c + col;
                if (dc >= num_channels) continue;
                const auto& cell = matrix_clip.cells[static_cast<size_t>(r * matrix_clip.width_ch + col)];
                if (as_alias && dc == cell.src_ch && cell.resolved_src_pat != dp && cell.resolved_src_pat < num_patterns) {
                    channels[dc].seq->set_pattern_alias(static_cast<size_t>(dp), cell.resolved_src_pat);
                } else {
                    apply_matrix_cell_copy(dp, dc, cell);
                }
                ++pasted;
            }
        }
        matrix_sel.set_from_anchor(
            base_p, base_c,
            std::min(num_patterns - 1, base_p + matrix_clip.height_pats - 1),
            std::min(num_channels - 1, base_c + matrix_clip.width_ch - 1));
        status_banner = std::string(as_alias ? "Matrix Aliased " : "Matrix Pasted ") + std::to_string(pasted) + " slot(s)";
    }

    // Drag-Down (or Drag-Up!) Matrix Fill Copy / Alias (supports single-row OR repeating multi-row blocks!)
    void fill_matrix_block_vertical(int src_p0, int src_p1, int c0, int c1, int dst_p_edge, bool as_alias) {
        const int ps = std::clamp(std::min(src_p0, src_p1), 0, num_patterns - 1);
        const int pe = std::clamp(std::max(src_p0, src_p1), 0, num_patterns - 1);
        const int cs = std::clamp(std::min(c0, c1), 0, num_channels - 1);
        const int ce = std::clamp(std::max(c0, c1), 0, num_channels - 1);
        const int target_edge = std::clamp(dst_p_edge, 0, kMaxPatterns - 1);
        if (target_edge >= ps && target_edge <= pe) return;

        const int src_h = pe - ps + 1;
        const int src_w = ce - cs + 1;
        std::vector<MatrixCellClip> src_cells(static_cast<size_t>(src_h * src_w));
        for (int r = 0; r < src_h; ++r) {
            for (int col = 0; col < src_w; ++col) {
                src_cells[static_cast<size_t>(r * src_w + col)] = capture_matrix_cell(ps + r, cs + col);
            }
        }

        push_undo(as_alias ? "Matrix Drag-Alias" : "Matrix Drag-Copy");
        if (target_edge > pe) {
            ensure_pattern_exists(target_edge);
            for (int dp = pe + 1; dp <= target_edge; ++dp) {
                const int src_r = (dp - (pe + 1)) % src_h;
                for (int col = 0; col < src_w; ++col) {
                    const int dc = cs + col;
                    const auto& cell = src_cells[static_cast<size_t>(src_r * src_w + col)];
                    if (as_alias && cell.resolved_src_pat != dp) {
                        channels[dc].seq->set_pattern_alias(static_cast<size_t>(dp), cell.resolved_src_pat);
                    } else {
                        apply_matrix_cell_copy(dp, dc, cell);
                    }
                }
            }
            matrix_sel.set_from_anchor(ps, cs, target_edge, ce);
            status_banner = std::string(as_alias ? "Drag-Aliased " : "Drag-Copied ") +
                            "P" + std::to_string(ps + 1) + "..P" + std::to_string(target_edge + 1);
        } else if (target_edge < ps) {
            for (int dp = ps - 1; dp >= target_edge; --dp) {
                const int dist = (ps - 1) - dp;
                const int src_r = (src_h - 1) - (dist % src_h);
                for (int col = 0; col < src_w; ++col) {
                    const int dc = cs + col;
                    const auto& cell = src_cells[static_cast<size_t>(src_r * src_w + col)];
                    if (as_alias && cell.resolved_src_pat != dp) {
                        channels[dc].seq->set_pattern_alias(static_cast<size_t>(dp), cell.resolved_src_pat);
                    } else {
                        apply_matrix_cell_copy(dp, dc, cell);
                    }
                }
            }
            matrix_sel.set_from_anchor(target_edge, cs, pe, ce);
            status_banner = std::string(as_alias ? "Drag-Aliased " : "Drag-Copied ") +
                            "P" + std::to_string(target_edge + 1) + "..P" + std::to_string(pe + 1);
        }
    }

    int clone_pattern_to_next_empty(int src_pat) {
        for (int p = 0; p < num_patterns; ++p) {
            if (p != src_pat && !pattern_has_any_notes(p)) {
                clone_pattern(src_pat, p);
                return p;
            }
        }
        if (num_patterns < kMaxPatterns) {
            const int dst = num_patterns++;
            pattern_meta[dst] = PatternMeta{};
            for (int c = 0; c < kMaxChannels; ++c) {
                channels[c].seq->pattern(dst).clear();
                channels[c].seq->pattern(dst).num_steps = static_cast<uint32_t>(num_steps);
                channels[c].seq->pattern(dst).swing = swing;
                channels[c].ode_lpg->clear_auto_pattern(dst);
            }
            clone_pattern(src_pat, dst);
            return dst;
        }
        const int dst = (src_pat + 1) % std::max(1, num_patterns);
        clone_pattern(src_pat, dst);
        return dst;
    }

    void clear_pattern_all(int pat_idx) {
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        push_undo("Clear Pattern P" + std::to_string(p + 1));
        for (int c = 0; c < num_channels; ++c) {
            channels[c].seq->pattern(p).clear();
            channels[c].seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
            channels[c].seq->pattern(p).swing = swing;
            channels[c].ode_lpg->clear_auto_pattern(p);
        }
        status_banner = "Cleared P" + std::to_string(p + 1);
    }

    void copy_channel_block(int pat_idx, int ch_idx) {
        copy_matrix_range(pat_idx, pat_idx, ch_idx, ch_idx);
    }

    void paste_channel_block(int pat_idx, int ch_idx, bool as_alias = false) {
        if (!matrix_clip.empty()) {
            paste_matrix_at(pat_idx, ch_idx, as_alias);
            return;
        }
        if (!matrix_block_has_data) return;
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        const int c = std::clamp(ch_idx, 0, num_channels - 1);
        push_undo("Paste Block CH" + std::to_string(c + 1));
        channels[c].seq->pattern(p).alias_source = -1;
        channels[c].seq->pattern(p).steps = matrix_block_clip;
        status_banner = "Pasted block -> P" + std::to_string(p + 1) + ":CH" + std::to_string(c + 1);
    }

    void clear_channel_block(int pat_idx, int ch_idx) {
        clear_matrix_range(pat_idx, pat_idx, ch_idx, ch_idx);
    }

    // Master & Per-Channel transport step helpers (honors per-track Rate, Direction & Polyrhythmic Length!)
    [[nodiscard]] uint32_t live_step_index_for_channel(int ch_idx) const noexcept {
        if (!is_playing) return 0u;
        const int c = std::clamp(ch_idx, 0, std::max(0, num_channels - 1));
        const auto& pat = channels[c].seq->pattern(active_pattern);
        const uint32_t n = std::max<uint32_t>(1u, pat.num_steps);
        const double spb = std::max(1.0, mixer.clock().samples_per_beat());
        const double step_dur = std::max(1.0, audio_core::sequencer::StepSequencer::calculate_step_duration(pat.subdivision, spb));
        const uint64_t pos = mixer.clock().sample_position();
        const int64_t step_num = static_cast<int64_t>(std::floor(static_cast<double>(pos) / step_dur));
        return audio_core::sequencer::StepSequencer::resolve_step_index(step_num, n, pat.direction);
    }

    [[nodiscard]] uint32_t live_step_index() const noexcept {
        return live_step_index_for_channel(selected_ch);
    }

    [[nodiscard]] int first_audible_channel() const noexcept {
        bool any_solo = false;
        for (int c = 0; c < num_channels; ++c) {
            if (channels[c].track && channels[c].track->is_solo()) { any_solo = true; break; }
        }
        for (int c = 0; c < num_channels; ++c) {
            auto* t = channels[c].track;
            if (!t || !t->is_active() || t->is_muted()) continue;
            if (any_solo && !t->is_solo()) continue;
            return c;
        }
        return 0;
    }

    [[nodiscard]] int live_pattern_index() const noexcept {
        const int c = first_audible_channel();
        return static_cast<int>(channels[c].seq->current_pattern_index());
    }

    [[nodiscard]] bool has_queued_pattern_any() const noexcept {
        return channels[first_audible_channel()].seq->has_queued_pattern();
    }

    [[nodiscard]] uint32_t queued_pattern_any() const noexcept {
        return channels[first_audible_channel()].seq->queued_pattern_index();
    }

    void tick_song_sequencer() {
        const int ref_ch = first_audible_channel();
        const int cur_pat = static_cast<int>(channels[ref_ch].seq->current_pattern_index());
        // Keep muted / non-soloed channels aligned to the live audible pattern so un-soloing is seamless!
        for (int c = 0; c < num_channels; ++c) {
            if (c != ref_ch && static_cast<int>(channels[c].seq->current_pattern_index()) != cur_pat &&
                !channels[ref_ch].seq->has_queued_pattern()) {
                channels[c].seq->switch_pattern_immediate(static_cast<uint32_t>(cur_pat));
            }
        }
        if (!song_mode || !is_playing || song_chain.size() <= 1) {
            song_last_seen_pat = cur_pat;
            return;
        }
        if (cur_pat != song_last_seen_pat) {
            song_last_seen_pat = cur_pat;
            const int next_idx = (song_play_idx + 1) % static_cast<int>(song_chain.size());
            if (song_chain[next_idx] == cur_pat) {
                song_play_idx = next_idx;
            }
            active_pattern = cur_pat;
        }
        if (!channels[ref_ch].seq->has_queued_pattern()) {
            const int next_idx = (song_play_idx + 1) % static_cast<int>(song_chain.size());
            const int next_pat = std::clamp(song_chain[next_idx], 0, std::max(0, num_patterns - 1));
            if (next_pat != cur_pat) {
                for (auto& ch : channels) {
                    ch.seq->queue_pattern_switch(static_cast<uint32_t>(next_pat),
                                                 audio_core::sequencer::PatternSwitchMode::BarQuantized);
                }
            }
        }
    }

    // ------------------------------------------------------------------------
    // Range Selection Operations (Shared across Tracker & FL Channel Rack!)
    // ------------------------------------------------------------------------
    void copy_selection() {
        if (!selection.active) return;
        const int w = selection.width_ch();
        const int h = selection.height_rows();
        clipboard.width_ch = w;
        clipboard.height_rows = h;
        clipboard.steps.resize(static_cast<size_t>(w * h));
        for (int r = 0; r < h; ++r) {
            const int row = selection.row_start + r;
            for (int c = 0; c < w; ++c) {
                const int ch = selection.ch_start + c;
                if (row < num_steps && ch < num_channels) {
                    clipboard.steps[static_cast<size_t>(r * w + c)] =
                        effective_pattern_for_view(ch, active_pattern).steps[row];
                }
            }
        }
        status_banner = "Copied " + std::to_string(w) + "x" + std::to_string(h) + " block";
    }

    void clear_selection() {
        if (!selection.active) return;
        push_undo("Clear Selection");
        for (int c = selection.ch_start; c <= selection.ch_end && c < num_channels; ++c) {
            auto& pat = effective_pattern_for_edit(c, active_pattern);
            for (int r = selection.row_start; r <= selection.row_end && r < num_steps; ++r) {
                pat.clear_step(static_cast<size_t>(r));
            }
        }
        status_banner = "Cleared selection";
    }

    void cut_selection() {
        if (!selection.active) return;
        copy_selection();
        clear_selection();
    }

    void paste_selection_at(int start_ch, int start_row) {
        if (clipboard.empty()) return;
        push_undo("Paste Block");
        for (int r = 0; r < clipboard.height_rows; ++r) {
            const int dst_r = start_row + r;
            if (dst_r < 0 || dst_r >= num_steps) continue;
            for (int c = 0; c < clipboard.width_ch; ++c) {
                const int dst_c = start_ch + c;
                if (dst_c < 0 || dst_c >= num_channels) continue;
                effective_pattern_for_edit(dst_c, active_pattern).steps[dst_r] =
                    clipboard.steps[static_cast<size_t>(r * clipboard.width_ch + c)];
            }
        }
        selection.set_from_anchor(start_ch, start_row,
            std::min(num_channels - 1, start_ch + clipboard.width_ch - 1),
            std::min(num_steps - 1, start_row + clipboard.height_rows - 1));
        status_banner = "Pasted " + std::to_string(clipboard.width_ch) + "x" +
                        std::to_string(clipboard.height_rows) + " block";
    }

    void duplicate_selection() {
        if (!selection.active) return;
        copy_selection();
        const int dst_row = selection.row_end + 1;
        if (dst_row < num_steps) {
            paste_selection_at(selection.ch_start, dst_row);
            status_banner = "Duplicated block -> row " + std::to_string(dst_row + 1);
        }
    }

    void transpose_selection(int delta_degrees, bool by_octave = false) {
        if (!selection.active) return;
        push_undo("Transpose Selection");
        for (int c = selection.ch_start; c <= selection.ch_end && c < num_channels; ++c) {
            auto& pat = effective_pattern_for_edit(c, active_pattern);
            for (int r = selection.row_start; r <= selection.row_end && r < num_steps; ++r) {
                auto& st = pat.steps[r];
                if (st.active) {
                    const int cur_m = pitch_ratio_to_midi(st.pitch_ratio);
                    const int next_m = by_octave
                        ? std::clamp(cur_m + delta_degrees * 12, 12, 96)
                        : step_midi_in_scale(cur_m, delta_degrees, scale_root, scale_type);
                    st.pitch_ratio = midi_to_pitch_ratio(next_m);
                }
                for (auto& pn : st.poly_notes) {
                    if (!pn.active) continue;
                    const int cur_m = pitch_ratio_to_midi(pn.pitch_ratio);
                    const int next_m = by_octave
                        ? std::clamp(cur_m + delta_degrees * 12, 12, 96)
                        : step_midi_in_scale(cur_m, delta_degrees, scale_root, scale_type);
                    pn.pitch_ratio = midi_to_pitch_ratio(next_m);
                }
            }
        }
    }

    // Renoise-style scoped transpose (Selection, Track, or Entire Pattern — including Poly chords!)
    void transpose_scope(int ch_idx, int delta, bool by_octave, bool entire_pattern = false, bool force_track = false) {
        const bool use_sel = (!entire_pattern && !force_track && selection.active);
        const int c0 = entire_pattern ? 0 : (use_sel ? selection.ch_start : std::clamp(ch_idx, 0, num_channels - 1));
        const int c1 = entire_pattern ? (num_channels - 1) : (use_sel ? std::min(num_channels - 1, selection.ch_end) : c0);
        const int r0 = use_sel ? selection.row_start : 0;
        const int r1 = use_sel ? std::min(num_steps - 1, selection.row_end) : (num_steps - 1);

        const std::string scope_lbl = entire_pattern ? "Pattern" : (use_sel ? "Selection" : ("CH" + std::to_string(c0 + 1)));
        const std::string amt_lbl = by_octave
            ? ((delta > 0 ? "+" : "") + std::to_string(delta) + " Oct")
            : ((delta > 0 ? "+" : "") + std::to_string(delta) + (scale_type > 0 ? " deg" : " st"));
        push_undo("Transpose " + scope_lbl + " " + amt_lbl);

        int touched = 0;
        for (int c = c0; c <= c1; ++c) {
            auto& pat = effective_pattern_for_edit(c, active_pattern);
            for (int r = r0; r <= r1 && r < num_steps; ++r) {
                auto& st = pat.steps[r];
                if (st.active) {
                    const int cur_m = pitch_ratio_to_midi(st.pitch_ratio);
                    const int next_m = by_octave
                        ? std::clamp(cur_m + delta * 12, 12, 96)
                        : step_midi_in_scale(cur_m, delta, scale_root, scale_type);
                    st.pitch_ratio = midi_to_pitch_ratio(next_m);
                    ++touched;
                }
                for (auto& pn : st.poly_notes) {
                    if (!pn.active) continue;
                    const int cur_m = pitch_ratio_to_midi(pn.pitch_ratio);
                    const int next_m = by_octave
                        ? std::clamp(cur_m + delta * 12, 12, 96)
                        : step_midi_in_scale(cur_m, delta, scale_root, scale_type);
                    pn.pitch_ratio = midi_to_pitch_ratio(next_m);
                    ++touched;
                }
            }
        }
        status_banner = "Transposed " + scope_lbl + " (" + std::to_string(touched) + " notes) " + amt_lbl;
    }

    // Cyclic Step Shifter / Rotator (rotates Selection, Active Track, or Entire Pattern!)
    void rotate_steps(int delta_steps, bool entire_pattern = false, bool force_track = false, int target_ch = -1) {
        if (delta_steps == 0) return;
        const int ch_ref = (target_ch >= 0 && target_ch < num_channels) ? target_ch : selected_ch;
        const bool use_sel = (!entire_pattern && !force_track && selection.active);
        const int c0 = entire_pattern ? 0 : (use_sel ? selection.ch_start : std::clamp(ch_ref, 0, num_channels - 1));
        const int c1 = entire_pattern ? (num_channels - 1) : (use_sel ? std::min(num_channels - 1, selection.ch_end) : c0);
        const int r0 = use_sel ? std::clamp(selection.row_start, 0, num_steps - 1) : 0;
        const int r1 = use_sel ? std::clamp(selection.row_end, r0, num_steps - 1) : (num_steps - 1);
        const int span = r1 - r0 + 1;
        if (span <= 1) return;

        int shift = delta_steps % span;
        if (shift < 0) shift += span;
        if (shift == 0) return;

        const std::string scope = entire_pattern ? ("Pattern P" + std::to_string(active_pattern + 1))
                                : (use_sel ? "Selection" : ("CH" + std::to_string(c0 + 1)));
        push_undo("Shift " + scope + " " + (delta_steps > 0 ? "+" : "") + std::to_string(delta_steps));

        std::array<audio_core::sequencer::StepTrigger, audio_core::sequencer::Pattern::kMaxSteps> tmp{};
        for (int c = c0; c <= c1; ++c) {
            auto& pat = effective_pattern_for_edit(c, active_pattern);
            for (int i = 0; i < span; ++i) {
                tmp[static_cast<size_t>((i + shift) % span)] = pat.steps[static_cast<size_t>(r0 + i)];
            }
            for (int i = 0; i < span; ++i) {
                pat.steps[static_cast<size_t>(r0 + i)] = tmp[static_cast<size_t>(i)];
            }
        }
        status_banner = "Shifted " + scope + " by " + (delta_steps > 0 ? "+" : "") +
                        std::to_string(delta_steps) + " steps (Ctrl+Z to undo)";
    }

    void audition_step(int ch_idx, int pat_idx, int step_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        const int p = std::clamp(pat_idx, 0, std::max(0, num_patterns - 1));
        const int r = std::clamp(step_idx, 0, std::max(0, num_steps - 1));
        const auto& st = effective_pattern_for_view(ch_idx, p).steps[r];
        if (st.note_off && !st.active && !st.has_poly_notes()) {
            release_channel(ch_idx);
            return;
        }
        if (ch.kind == ChannelKind::SampleSlot && ch.seq->clip()) {
            const uint32_t max_sl = ch.seq->clip()->slices().empty() ? 0u : static_cast<uint32_t>(ch.seq->clip()->slices().size() - 1u);
            ch.seq->trigger_note_off();
            bool any_fired = false;
            for (size_t col = 0; col < audio_core::sequencer::StepTrigger::kMaxNoteCols; ++col) {
                if (!st.col_active(col)) continue;
                const uint32_t sid = std::min(st.col_slice_id(col), max_sl);
                ch.seq->trigger_slice(sid, st.col_velocity(col), st.col_pitch_ratio(col), st.reverse);
                any_fired = true;
            }
            if (!any_fired) {
                const uint32_t sid = static_cast<uint32_t>(std::clamp(sample_sel_slice, 0, static_cast<int>(max_sl)));
                ch.seq->trigger_slice(sid, 0.92f, 1.0f, false);
            }
            return;
        }
        bool any_fired = false;
        for (size_t col = 0; col < audio_core::sequencer::StepTrigger::kMaxNoteCols; ++col) {
            if (!st.col_active(col)) continue;
            audition_channel(ch_idx, pitch_ratio_to_midi(st.col_pitch_ratio(col)), st.col_velocity(col));
            any_fired = true;
        }
        if (!any_fired) audition_channel(ch_idx, kRootMidiNote, 0.90f);
    }

    void quantize_selection_to_scale() {
        if (scale_type <= 0) return;
        push_undo("Fit Scale");
        const int c0 = selection.active ? selection.ch_start : selected_ch;
        const int c1 = std::min(num_channels - 1, selection.active ? selection.ch_end : selected_ch);
        const int r0 = selection.active ? selection.row_start : 0;
        const int r1 = selection.active ? selection.row_end   : (num_steps - 1);
        for (int c = c0; c <= c1; ++c) {
            auto& pat = effective_pattern_for_edit(c, active_pattern);
            for (int r = r0; r <= r1 && r < num_steps; ++r) {
                auto& st = pat.steps[r];
                if (st.active) {
                    const int qm = quantize_midi_to_scale(pitch_ratio_to_midi(st.pitch_ratio), scale_root, scale_type);
                    st.pitch_ratio = midi_to_pitch_ratio(qm);
                }
                for (auto& pn : st.poly_notes) {
                    if (!pn.active) continue;
                    const int qm = quantize_midi_to_scale(pitch_ratio_to_midi(pn.pitch_ratio), scale_root, scale_type);
                    pn.pitch_ratio = midi_to_pitch_ratio(qm);
                }
            }
        }
        status_banner = std::string("Quantized notes -> ") + kRootNames[scale_root] + " " + kScaleNames[scale_type];
    }

    void swap_clip_safely(GrooveChannel& ch, std::shared_ptr<audio_core::sampling::AudioClip> new_clip) {
        ch.track->enable_sequencer(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ch.seq->stop();
        ch.seq->set_clip(std::move(new_clip));
        ch.track->enable_sequencer(true);
    }

    bool load_sfz_into_channel(int ch_idx, const std::string& path, bool audition_preview = true) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return false;
        auto& ch = channels[ch_idx];
        if (!ch.synth) return false;

        // Parse & load all deduplicated audio files BEFORE pausing audio!
        auto inst = std::make_shared<audio_core::sampling::SfzInstrument>();
        if (!inst->load_from_file(path, true)) {
            status_banner = "Failed to load SFZ (no valid regions/samples): " + std::filesystem::path(path).filename().string();
            return false;
        }
        // Build waveform overview for region 0 immediately so F2 SAMPLE opens instantaneously
        if (!inst->regions.empty() && inst->regions[0].clip) {
            inst->regions[0].clip->rebuild_overview();
        }

        with_audio_paused([&]() {
            ch.kind = ChannelKind::SynthVoice;
            ch.wav_path.clear();
            ch.wav_filename.clear();
            ch.seq->set_live_synth(true, ch.synth_waveform);
            ch.seq->set_amp_env_enabled(false); // SFZ owns its own per-region AHDSR & One-Shot envelopes!
            ch.synth->install_sfz_instrument(inst, kSampleRate);
        });

        if (ch_idx == selected_ch) {
            sfz_sel_region = 0;
            sfz_last_followed_region = -1;
            sample_zoom = 1.0f;
            sample_scroll = 0.0f;
            sample_has_sel = false;
        }

        if (audition_preview) {
            int preview_midi = kRootMidiNote;
            if (inst->is_drum_kit && !inst->drum_keys.empty()) {
                preview_midi = inst->drum_keys[0];
            } else if (!inst->regions.empty()) {
                // Pick a region near C3 (48) or C4 (60) if available
                preview_midi = inst->regions[inst->regions.size() / 2].pitch_keycenter;
                for (const auto& r : inst->regions) {
                    if (48 >= r.lokey && 48 <= r.hikey) { preview_midi = 48; break; }
                }
            }
            audition_channel(ch_idx, preview_midi, 0.88f, false);
        }

        char msg[220];
        std::snprintf(msg, sizeof(msg), "Loaded SFZ [%s] -> CH%d (%zu reg, %zu files%s%s)",
                      inst->name.c_str(), ch_idx + 1, inst->regions.size(),
                      inst->unique_samples_loaded,
                      inst->is_drum_kit ? ", DRUM KIT" : ", SYNTH",
                      inst->missing_samples > 0 ? ", partial" : "");
        status_banner = msg;
        return true;
    }

    bool load_sfz_chain_wasm(int ch_idx, int chain_idx, const std::string& path) {
        if (ch_idx < 0 || ch_idx >= num_channels || !channels[ch_idx].synth) return false;
        if (chain_idx < 0 || chain_idx >= kNumSfzFxChains) return false;
        auto& ch = channels[ch_idx];
        bool ok = false;
        with_audio_paused([&]() {
            ok = ch.synth->load_sfz_chain_wasm(chain_idx, path);
        });
        if (ok) {
            auto& chn = ch.synth->sfz_chain(chain_idx);
            status_banner = "CH" + std::to_string(ch_idx + 1) + " SFZ " + std::string(chn.name) +
                            " WASM FX -> " + (chn.wasm_fx ? chn.wasm_fx->plugin_name() : "loaded");
        } else {
            status_banner = "Failed to load SFZ FX WASM: " + std::filesystem::path(path).filename().string();
        }
        return ok;
    }

    void unload_sfz_chain_wasm(int ch_idx, int chain_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels || !channels[ch_idx].synth) return;
        if (chain_idx < 0 || chain_idx >= kNumSfzFxChains) return;
        auto& ch = channels[ch_idx];
        with_audio_paused([&]() {
            ch.synth->unload_sfz_chain_wasm(chain_idx);
        });
        status_banner = "Cleared WASM FX on CH" + std::to_string(ch_idx + 1) + " SFZ FX " + std::to_string(chain_idx + 1);
    }

    int set_sfz_region_output(int ch_idx, int region_idx, int out_bus, bool all_on_key) {
        if (!is_sfz_channel(ch_idx)) return 0;
        auto inst = channels[ch_idx].synth->sfz().instrument();
        if (!inst || region_idx < 0 || static_cast<size_t>(region_idx) >= inst->regions.size()) return 0;
        const int bus = std::clamp(out_bus, 0, 4);
        const int lo = inst->regions[static_cast<size_t>(region_idx)].lokey;
        const int hi = inst->regions[static_cast<size_t>(region_idx)].hikey;
        int count = 0;
        if (all_on_key) {
            for (auto& r : inst->regions) {
                if (r.lokey == lo && r.hikey == hi) {
                    r.output = bus;
                    ++count;
                }
            }
        } else {
            inst->regions[static_cast<size_t>(region_idx)].output = bus;
            count = 1;
        }
        const std::string bus_lbl = (bus == 0) ? "Main (Dry)"
            : std::string(channels[ch_idx].synth->sfz_chain(bus - 1).name);
        status_banner = "Routed " + std::to_string(count) + (count == 1 ? " region" : " layers") +
                        " -> " + bus_lbl + " (CH" + std::to_string(ch_idx + 1) + ")";
        return count;
    }

    int set_sfz_key_output(int ch_idx, int midi_key, int out_bus) {
        if (!is_sfz_channel(ch_idx)) return 0;
        auto inst = channels[ch_idx].synth->sfz().instrument();
        if (!inst) return 0;
        const int bus = std::clamp(out_bus, 0, 4);
        int count = 0;
        for (auto& r : inst->regions) {
            if (midi_key >= r.lokey && midi_key <= r.hikey) {
                r.output = bus;
                ++count;
            }
        }
        const std::string bus_lbl = (bus == 0) ? "Main (Dry)"
            : std::string(channels[ch_idx].synth->sfz_chain(bus - 1).name);
        status_banner = "Routed key " + midi_to_note_name(midi_key) + " (" + std::to_string(count) +
                        " layers) -> " + bus_lbl;
        return count;
    }

    // Extract a single SFZ region (exact [offset..end] trimmed & reversed if set) into a brand-new Sample Slot track!
    bool sfz_extract_region_to_new_track(int ch_idx, int region_idx) {
        if (!is_sfz_channel(ch_idx) || num_channels >= kMaxChannels) {
            status_banner = (num_channels >= kMaxChannels) ? "Cannot extract: max 16 tracks reached" : "No SFZ loaded";
            return false;
        }
        auto inst = channels[ch_idx].synth->sfz().instrument();
        if (!inst || region_idx < 0 || static_cast<size_t>(region_idx) >= inst->regions.size()) return false;
        const auto& r = inst->regions[static_cast<size_t>(region_idx)];
        if (!r.clip || r.clip->num_frames() == 0) return false;

        const uint32_t nf = r.clip->num_frames();
        const uint32_t s0 = std::min(r.offset, nf > 16u ? nf - 16u : 0u);
        const uint32_t s1 = (r.end > s0 + 16u && r.end <= nf) ? r.end : nf;
        const uint32_t len = s1 - s0;
        const uint32_t nch = std::max<uint32_t>(1u, r.clip->num_channels());
        const uint32_t sr = r.clip->sample_rate();

        const std::string stem = std::filesystem::path(r.sample_rel_path).stem().string();
        auto new_clip = std::make_shared<audio_core::sampling::AudioClip>(stem, sr, nch, len);
        for (uint32_t ci = 0; ci < nch; ++ci) {
            const float* src = r.clip->channel(ci);
            float* dst = new_clip->channel(ci);
            if (r.reverse) {
                for (uint32_t k = 0; k < len; ++k) dst[k] = src[s1 - 1u - k];
            } else {
                std::memcpy(dst, src + s0, len * sizeof(float));
            }
        }
        new_clip->slices().clear();
        new_clip->slices().push_back({0, 0, len, 1.0f, 0});
        new_clip->rebuild_overview();

        const int new_ch = add_track(ChannelKind::SampleSlot);
        if (new_ch < 0) return false;
        auto& dst_ch = channels[new_ch];
        dst_ch.wav_path = r.sample_abs_path;
        dst_ch.wav_filename = std::filesystem::path(r.sample_rel_path).filename().string();
        dst_ch.custom_name = sanitize_single_line(stem.empty() ? "SFZ Hit" : stem, 18);
        dst_ch.seq->set_live_synth(false);
        dst_ch.seq->set_loop_mode(r.loop_mode == audio_core::sampling::SfzLoopMode::LoopContinuous
                                  ? audio_core::sequencer::LoopMode::Forward
                                  : audio_core::sequencer::LoopMode::Off);
        dst_ch.seq->set_sample_region(0, len);
        if (r.loop_end > r.loop_start + 16u && r.loop_start >= s0 && r.loop_end <= s1) {
            dst_ch.seq->set_loop_region(r.loop_start - s0, r.loop_end - s0);
        } else {
            dst_ch.seq->set_loop_region(0, len);
        }
        dst_ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
        swap_clip_safely(dst_ch, new_clip);

        selected_ch = new_ch;
        tracker_ch = new_ch;
        sample_sel_slice = 0;
        sample_has_sel = false;
        sample_zoom = 1.0f;
        sample_scroll = 0.0f;
        dst_ch.seq->trigger_slice(0, 0.9f);
        status_banner = "Extracted SFZ region [" + dst_ch.custom_name + "] -> new Sample Track S" + std::to_string(new_ch + 1);
        return true;
    }

    // Copy-on-Write Sample DSP operations directly onto an SFZ region's AudioClip!
    // op: 0=Normalize, 1=DC Remove, 2=Fade In (60ms), 3=Fade Out (80ms), 4=3ms De-Click, 5=Crop to [offset..end]
    bool sfz_process_region_clip(int ch_idx, int region_idx, int op) {
        if (!is_sfz_channel(ch_idx)) return false;
        auto inst = channels[ch_idx].synth->sfz().instrument();
        if (!inst || region_idx < 0 || static_cast<size_t>(region_idx) >= inst->regions.size()) return false;
        auto& r = inst->regions[static_cast<size_t>(region_idx)];
        if (!r.clip || r.clip->num_frames() == 0) return false;

        const uint32_t nf = r.clip->num_frames();
        const uint32_t sr = std::max(1u, r.clip->sample_rate());
        const uint32_t nch = r.clip->num_channels();
        const uint32_t s0 = std::min(r.offset, nf > 16u ? nf - 16u : 0u);
        const uint32_t s1 = (r.end > s0 + 16u && r.end <= nf) ? r.end : nf;

        std::shared_ptr<audio_core::sampling::AudioClip> edited;
        uint32_t new_off = r.offset, new_end = r.end, new_ls = r.loop_start, new_le = r.loop_end;

        if (op == 5) { // Crop to [offset..end]
            const uint32_t len = s1 - s0;
            if (len < 32u) return false;
            edited = std::make_shared<audio_core::sampling::AudioClip>(r.clip->name(), sr, nch, len);
            for (uint32_t ci = 0; ci < nch; ++ci) {
                std::memcpy(edited->channel(ci), r.clip->channel(ci) + s0, len * sizeof(float));
            }
            new_off = 0;
            new_end = len;
            new_ls = (r.loop_start > s0) ? std::min(r.loop_start - s0, len - 1u) : 0u;
            new_le = (r.loop_end > s0) ? std::clamp(r.loop_end - s0, new_ls, len) : len;
        } else {
            edited = std::make_shared<audio_core::sampling::AudioClip>(*r.clip);
            if (op == 0) { // Normalize to -0.5 dBFS
                float peak = 0.0f;
                for (uint32_t ci = 0; ci < nch; ++ci) {
                    const float* d = edited->channel(ci);
                    for (uint32_t i = s0; i < s1; ++i) peak = std::max(peak, std::abs(d[i]));
                }
                if (peak > 1e-6f) {
                    const float g = 0.944f / peak;
                    for (uint32_t ci = 0; ci < nch; ++ci) {
                        float* d = edited->channel(ci);
                        for (uint32_t i = s0; i < s1; ++i) d[i] = std::clamp(d[i] * g, -1.0f, 1.0f);
                    }
                }
            } else if (op == 1) { // DC Remove
                for (uint32_t ci = 0; ci < nch; ++ci) {
                    float* d = edited->channel(ci);
                    double sum = 0.0;
                    for (uint32_t i = s0; i < s1; ++i) sum += d[i];
                    const float dc = static_cast<float>(sum / static_cast<double>(std::max(1u, s1 - s0)));
                    for (uint32_t i = s0; i < s1; ++i) d[i] -= dc;
                }
            } else if (op == 2) { // Fade In (60ms)
                const uint32_t flen = std::min(s1 - s0, (sr * 60u) / 1000u);
                for (uint32_t ci = 0; ci < nch; ++ci) {
                    float* d = edited->channel(ci);
                    for (uint32_t k = 0; k < flen; ++k) {
                        d[s0 + k] *= static_cast<float>(k) / static_cast<float>(std::max(1u, flen));
                    }
                }
            } else if (op == 3) { // Fade Out (80ms)
                const uint32_t flen = std::min(s1 - s0, (sr * 80u) / 1000u);
                const uint32_t fs = s1 - flen;
                for (uint32_t ci = 0; ci < nch; ++ci) {
                    float* d = edited->channel(ci);
                    for (uint32_t k = 0; k < flen; ++k) {
                        d[fs + k] *= 1.0f - (static_cast<float>(k) / static_cast<float>(std::max(1u, flen)));
                    }
                }
            } else if (op == 4) { // 3ms De-Click edges
                const uint32_t flen = std::min((s1 - s0) / 4u, std::max(16u, (sr * 3u) / 1000u));
                for (uint32_t ci = 0; ci < nch; ++ci) {
                    float* d = edited->channel(ci);
                    for (uint32_t k = 0; k < flen; ++k) {
                        const float g = static_cast<float>(k) / static_cast<float>(std::max(1u, flen));
                        d[s0 + k] *= g;
                        d[s1 - 1u - k] *= g;
                    }
                }
            }
        }
        edited->rebuild_overview();

        with_audio_paused([&]() {
            channels[ch_idx].synth->sfz().panic();
            r.clip = edited;
            r.offset = new_off;
            r.end = new_end;
            r.loop_start = new_ls;
            r.loop_end = new_le;
        });
        static constexpr const char* kOpNames[6] = {"Normalized", "DC-Removed", "Faded In", "Faded Out", "De-Clicked", "Cropped"};
        status_banner = std::string("SFZ Region ") + kOpNames[std::clamp(op, 0, 5)] + " (in-memory copy; original WAV untouched)";
        return true;
    }

    bool sfz_save_edited(int ch_idx) {
        if (!is_sfz_channel(ch_idx)) return false;
        auto inst = channels[ch_idx].synth->sfz().instrument();
        if (!inst) return false;
        std::filesystem::path dir = std::filesystem::path(config_dir_path()) / "edited_sfz";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string safe_nm = inst->name;
        for (char& c : safe_nm) {
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
        }
        std::filesystem::path out_p = dir / (safe_nm + "_edited.sfz");
        std::array<float, 128> live_cc{};
        for (int i = 0; i < 128; ++i) live_cc[i] = channels[ch_idx].synth->sfz_cc_base(i);
        if (!inst->save_to_file(out_p.string(), &live_cc)) {
            status_banner = "Failed to save edited SFZ -> " + out_p.string();
            return false;
        }
        status_banner = "Saved edited SFZ -> " + out_p.string();
        return true;
    }

    bool load_sample_into_channel(int ch_idx, const std::string& path) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return false;
        std::string ext = std::filesystem::path(path).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (audio_core::sampling::is_sfz_extension(ext)) {
            return load_sfz_into_channel(ch_idx, path, true);
        }
        auto clip = load_wav_clip(path);
        if (!clip) {
            status_banner = "Failed to load Audio (" + ext + "): " + path;
            return false;
        }
        auto& ch = channels[ch_idx];
        ch.kind = ChannelKind::SampleSlot;
        ch.wav_path = path;
        ch.wav_filename = std::filesystem::path(path).filename().string();
        ch.seq->set_live_synth(false);
        ch.seq->set_loop_mode(audio_core::sequencer::LoopMode::Off);
        ch.seq->set_sample_region(0, clip->num_frames());
        ch.seq->set_loop_region(0, clip->num_frames());
        ch.sample_tune_semitones = 0;
        ch.sample_tune_cents = 0;
        ch.seq->set_sample_tune_ratio(1.0f);
        ch.sample_bpm_sync = false;
        ch.sample_keys_as_slices = true;
        ch.seq->set_bpm_sync_enabled(false);
        ch.seq->set_beat_sync_bars(0.0f);
        ch.seq->set_warp_mode(audio_core::sequencer::WarpMode::Repitch);
        ch.seq->set_loop_crossfade_ms(6.0f);
        ch.undo_clip.reset();
        ch.seq->set_amp_env_enabled(false); // Pure One-Shot by default; user can toggle ENV ON anytime
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
        swap_clip_safely(ch, clip);

        const auto loop_info = audio_core::sampling::analyze_sample_loop(*clip, path, bpm);
        sample_set_base_bpm(ch_idx, loop_info.detected_bpm);

        const bool auto_matched = auto_beatmatch_loops && loop_info.looks_like_loop;
        if (auto_matched) {
            apply_loop_beatmatch_settings(ch_idx, loop_info, true);
        }

        if (ch_idx == selected_ch) {
            sample_has_sel = false;
            sample_sel_slice = 0;
            sample_pad_bank = 0;
            sample_zoom = 1.0f;
            sample_scroll = 0.0f;
        }

        if (auto_matched) {
            // If transport is already running, let Step 1 catch the loop cleanly on the next Bar 1 Downbeat!
            if (!is_playing) {
                ch.seq->trigger_slice(0, 0.9f);
            }
            char bmsg[200];
            if (loop_info.snapped_bars > 0.0f) {
                std::snprintf(bmsg, sizeof(bmsg), "Beatmatched Loop [%s] -> %.1f BPM (%.1gB, WSOLA, %s)%s",
                              ch.wav_filename.c_str(), loop_info.detected_bpm, loop_info.snapped_bars,
                              loop_info.source_tag.c_str(), is_playing ? " — locks on Bar 1!" : "");
            } else {
                std::snprintf(bmsg, sizeof(bmsg), "Beatmatched Loop [%s] -> %.1f BPM (WSOLA, %s)%s",
                              ch.wav_filename.c_str(), loop_info.detected_bpm, loop_info.source_tag.c_str(),
                              is_playing ? " — locks on Bar 1!" : "");
            }
            status_banner = bmsg;
        } else {
            ch.seq->trigger_slice(0, 0.9f);
            status_banner = "Loaded [" + ch.wav_filename + "] into CH" + std::to_string(ch_idx + 1) + " (Shift+ESC to stop)";
        }
        return true;
    }

    void apply_loop_beatmatch_settings(int ch_idx, const audio_core::sampling::LoopAnalysisResult& info,
                                       bool place_step1_if_empty = true) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        sample_set_base_bpm(ch_idx, info.detected_bpm);
        ch.seq->set_warp_mode(audio_core::sequencer::WarpMode::WsolaStretch);
        ch.seq->set_loop_mode(audio_core::sequencer::LoopMode::Forward);
        ch.seq->set_loop_crossfade_ms(6.0f);
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Monophonic);
        if (info.snapped_bars > 0.0f) {
            ch.sample_bpm_sync = false;
            ch.seq->set_bpm_sync_enabled(false);
            ch.seq->set_beat_sync_bars(info.snapped_bars);
        } else {
            sample_set_bpm_sync(ch_idx, true);
        }
        if (place_step1_if_empty) {
            auto& pat = ch.seq->pattern(active_pattern);
            bool any_active = false;
            for (uint32_t s = 0; s < pat.num_steps && s < audio_core::sequencer::Pattern::kMaxSteps; ++s) {
                if (pat.steps[s].active) { any_active = true; break; }
            }
            if (!any_active) {
                pat.set_step(0, 0, 0.92f, 1.0f);
            }
        }
    }

    void sample_snap_loop_auto(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 1024u) return;
        auto info = audio_core::sampling::analyze_sample_loop(*clip, ch.wav_path, bpm);
        if (info.snapped_bars <= 0.0f) {
            // Force-snap duration to closest musical bar multiple when user clicks Snap Loop explicitly!
            const double dur = static_cast<double>(clip->num_frames()) / static_cast<double>(std::max(1u, clip->sample_rate()));
            const double raw_b = (dur * static_cast<double>(info.detected_bpm)) / 240.0;
            static constexpr float kBars[] = {0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
            float best = 1.0f;
            double best_err = 1e9;
            for (float b : kBars) {
                const double e = std::abs(raw_b - static_cast<double>(b)) / static_cast<double>(b);
                if (e < best_err) { best_err = e; best = b; }
            }
            info.snapped_bars = best;
            info.detected_bpm = std::clamp(static_cast<float>((static_cast<double>(best) * 240.0) / std::max(0.05, dur)), 40.0f, 260.0f);
        }
        apply_loop_beatmatch_settings(ch_idx, info, true);
        char bmsg[160];
        std::snprintf(bmsg, sizeof(bmsg), "Auto-Beatmatched -> %.1f BPM (%.1gB, WSOLA, %s)",
                      info.detected_bpm, info.snapped_bars, info.source_tag.c_str());
        status_banner = bmsg;
    }

    void set_synth_waveform(int ch_idx, audio_core::dsp::Waveform wf) {
        if (ch_idx < 0 || ch_idx >= kMaxChannels) return;
        auto& ch = channels[ch_idx];
        const bool was_synth = (ch.kind == ChannelKind::SynthVoice && ch.seq->is_live_synth_enabled());
        ch.kind = ChannelKind::SynthVoice;
        ch.synth_waveform = wf;
        ch.wav_path.clear();
        ch.wav_filename.clear();
        ch.seq->set_loop_clip(true);
        ch.seq->set_amp_env_enabled(true);
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Monophonic);
        ch.seq->set_live_synth(true, wf);
        if (ch.synth) {
            ch.synth->osc1_wave.store(static_cast<int>(wf), std::memory_order_relaxed);
            ch.synth->set_engine_mode(SynthEngineMode::NativeMultiOsc);
        }
        if (!was_synth) {
            auto clip = make_polyblep_voice_clip(wf, kSampleRate);
            swap_clip_safely(ch, clip);
        }
    }

    void audition_channel(int ch_idx, int midi_note = kRootMidiNote, float vel = 0.9f, bool sustained = false) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        if (!ch.seq->clip() && !ch.seq->is_live_synth_enabled()) return;
        if (ch.kind == ChannelKind::SynthVoice && ch.synth) {
            ch.synth->drone_midi.store(std::clamp(midi_note, 12, 96), std::memory_order_relaxed);
        }
        const bool is_drone = (ch.kind == ChannelKind::SynthVoice && ch.synth && ch.synth->drone_hold.load(std::memory_order_relaxed));
        const bool is_drum_sfz = is_sfz_drum_kit(ch_idx);
        const float auto_decay = (!sustained && !is_drone && !is_drum_sfz && ch.kind == ChannelKind::SynthVoice)
            ? (is_sfz_channel(ch_idx) ? 380.0f : 220.0f) : 0.0f;
        ch.seq->trigger_slice(0, vel, midi_to_pitch_ratio(midi_note), false, 0.0f, 0,
                              20000.0f, 0.707f, audio_core::dsp::FilterType::Lowpass,
                              auto_decay, 0.0f);
    }

    void toggle_synth_drone(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        if (ch.kind != ChannelKind::SynthVoice || !ch.synth) return;
        const bool was_on = ch.synth->drone_hold.load(std::memory_order_relaxed);
        if (was_on) {
            ch.synth->drone_hold.store(false, std::memory_order_relaxed);
            ch.seq->trigger_note_off();
            status_banner = "DRONE HOLD OFF [ESC] on CH" + std::to_string(ch_idx + 1);
        } else {
            const int note = std::clamp(ch.synth->drone_midi.load(std::memory_order_relaxed), 12, 96);
            ch.synth->drone_hold.store(true, std::memory_order_relaxed);
            audition_channel(ch_idx, note, 0.85f, true);
            status_banner = "DRONE HOLD ON [ESC] (" + midi_to_note_name(note) + ") — Play any key to shift base note; switch tabs freely!";
        }
    }

    void release_channel(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        channels[ch_idx].seq->trigger_note_off();
    }

    void release_channel_note(int ch_idx, int midi_note) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        channels[ch_idx].seq->trigger_note_off_pitch(midi_to_pitch_ratio(midi_note));
    }

    // Click-free RT-safe stop for one channel or ALL channels (Shift+ESC Audio Panic!)
    void stop_channel_voices(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        if (channels[ch_idx].synth) channels[ch_idx].synth->drone_hold.store(false, std::memory_order_relaxed);
        channels[ch_idx].seq->trigger_panic();
    }

    void panic_stop_all_voices(bool also_stop_transport = false) {
        for (int c = 0; c < num_channels; ++c) {
            if (channels[c].synth) channels[c].synth->drone_hold.store(false, std::memory_order_relaxed);
            channels[c].seq->trigger_panic();
        }
        if (also_stop_transport && is_playing) {
            set_playing(false);
        }
        status_banner = also_stop_transport ? "PANIC: Stopped transport & all voices" : "Stopped ringing voices [ESC]";
    }

    void auto_chop_channel(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        if (ch.kind != ChannelKind::SampleSlot || !ch.seq->clip()) return;
        push_undo("Auto-Chop CH" + std::to_string(ch_idx + 1));
        bool ok = false;
        with_audio_paused([&]() {
            ok = ch.seq->auto_chop_and_groove(sample_detect_sens, static_cast<size_t>(active_pattern));
        });
        ch.slice_bands.assign(ch.seq->clip()->slices().size(), 0);
        if (ok) {
            status_banner = "Auto-Chopped [" + ch.wav_filename + "] into " +
                            std::to_string(ch.seq->clip()->slices().size()) + " slices";
        }
    }

    // ------------------------------------------------------------------------
    // Race-Free Sample & Slice Editor Operations
    // ------------------------------------------------------------------------
    template <typename Fn>
    void with_audio_paused(Fn&& fn) {
        if (set_audio_render_paused) {
            set_audio_render_paused(true);
            fn();
            set_audio_render_paused(false);
        } else {
            for (int c = 0; c < num_channels; ++c) channels[c].track->enable_sequencer(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            fn();
            for (int c = 0; c < num_channels; ++c) channels[c].track->enable_sequencer(true);
        }
    }

    void audition_slice(int ch_idx, int slice_idx, float vel = 0.92f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->slices().empty()) return;
        const uint32_t sid = static_cast<uint32_t>(std::clamp(slice_idx, 0, static_cast<int>(clip->slices().size()) - 1));
        // Choke any previous audition voice on this channel (1.33ms click-free fade) so long samples never pile up!
        ch.seq->trigger_note_off();
        ch.seq->trigger_slice(sid, vel, 1.0f);
    }

    void sample_set_base_bpm(int ch_idx, float base_bpm_val) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        ch.sample_base_bpm = std::clamp(base_bpm_val, 30.0f, 300.0f);
        ch.seq->set_sample_base_bpm(ch.sample_base_bpm);
    }

    void sample_set_bpm_sync(int ch_idx, bool enabled) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        ch.sample_bpm_sync = enabled;
        ch.seq->set_bpm_sync_enabled(enabled);
        if (enabled) {
            ch.seq->set_beat_sync_bars(0.0f); // Clear bar-fit so Base BPM Sync owns speed cleanly
        }
    }

    float sample_detect_base_bpm(int ch_idx, bool silent = false) {
        if (ch_idx < 0 || ch_idx >= num_channels) return 120.0f;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 1024u) return ch.sample_base_bpm;

        const uint32_t nf = clip->num_frames();
        uint32_t a = 0u, b = nf;
        if (!silent && ch_idx == selected_ch && sample_has_sel && sample_sel_end > sample_sel_start + 1024u) {
            a = std::min(sample_sel_start, nf - 1u);
            b = std::clamp(sample_sel_end, a + 1u, nf);
        } else {
            const uint32_t rs = std::min(ch.seq->sample_start_frame(), nf - 1u);
            const uint32_t re_raw = ch.seq->sample_end_frame();
            const uint32_t re = (re_raw > rs + 1024u && re_raw <= nf) ? re_raw : nf;
            a = rs; b = re;
        }
        const uint32_t span = (b > a) ? (b - a) : nf;
        float detected = ch.sample_base_bpm;
        std::string src = "Transient";
        if (a == 0u && b == nf && !ch.wav_path.empty()) {
            const auto info = audio_core::sampling::analyze_sample_loop(*clip, ch.wav_path, bpm);
            detected = info.detected_bpm;
            src = info.source_tag;
        } else {
            const float* c0 = clip->channel(0) + a;
            const float* c1 = ((clip->num_channels() > 1) ? clip->channel(1) : clip->channel(0)) + a;
            audio_core::analysis::TransientDetector det(clip->sample_rate());
            detected = det.estimate_bpm(c0, c1, span);
        }
        sample_set_base_bpm(ch_idx, detected);
        if (!silent) {
            char bmsg[120];
            std::snprintf(bmsg, sizeof(bmsg), "Detected Base BPM: %.1f BPM (%s) on [%s]",
                          detected, src.c_str(), ch.wav_filename.c_str());
            status_banner = bmsg;
        }
        return detected;
    }

    void sample_detect_slices(int ch_idx, float sensitivity, float min_gap_ms) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 128u) return;

        const uint32_t nf = clip->num_frames();
        const bool use_sel = (ch_idx == selected_ch && sample_has_sel && sample_sel_end > sample_sel_start + 128u);
        uint32_t scan_a = 0u, scan_b = nf;
        if (use_sel) {
            scan_a = std::min(sample_sel_start, nf - 128u);
            scan_b = std::clamp(sample_sel_end, scan_a + 128u, nf);
        } else {
            const uint32_t rs = std::min(ch.seq->sample_start_frame(), nf - 128u);
            const uint32_t re_raw = ch.seq->sample_end_frame();
            const uint32_t re = (re_raw > rs + 128u && re_raw <= nf) ? re_raw : nf;
            scan_a = rs; scan_b = re;
        }
        const uint32_t scan_len = scan_b - scan_a;

        audio_core::analysis::TransientDetector det(clip->sample_rate());
        const float* c0 = clip->channel(0) + scan_a;
        const float* c1 = ((clip->num_channels() > 1) ? clip->channel(1) : clip->channel(0)) + scan_a;
        const uint32_t max_sl = static_cast<uint32_t>(std::clamp(sample_max_slices, 2, 64));
        auto res = det.detect_musical_slices(c0, c1, scan_len,
                                             std::clamp(sensitivity, 0.05f, 0.98f),
                                             std::clamp(min_gap_ms, 25.0f, 500.0f),
                                             max_sl);

        std::vector<audio_core::sampling::AudioSlice> built;
        std::vector<uint8_t> bands;
        if (res.onsets.empty()) {
            built.push_back({0u, scan_a, scan_b, 1.0f, 0});
            bands.push_back(0);
        } else {
            std::vector<uint32_t> pts;
            std::vector<uint8_t> pbands;
            pts.reserve(res.onsets.size() + 1);
            pbands.reserve(res.onsets.size() + 1);
            if (res.onsets.front().sample_offset > 96u) {
                pts.push_back(scan_a);
                pbands.push_back(0);
            }
            for (const auto& m : res.onsets) {
                const uint32_t abs_pos = std::clamp(scan_a + m.sample_offset, scan_a, scan_b - 64u);
                if (pts.empty() || abs_pos > pts.back() + 64u) {
                    pts.push_back(abs_pos);
                    pbands.push_back(static_cast<uint8_t>(m.band));
                }
            }
            for (size_t i = 0; i < pts.size() && built.size() < 64u; ++i) {
                const uint32_t sf = pts[i];
                const uint32_t ef = (i + 1 < pts.size()) ? pts[i + 1] : scan_b;
                if (ef > sf + 32u) {
                    built.push_back({static_cast<uint32_t>(built.size()), sf, ef, 1.0f, 0});
                    bands.push_back(pbands[i]);
                }
            }
        }

        with_audio_paused([&]() {
            ch.seq->stop();
            clip->slices() = std::move(built);
        });
        ch.slice_bands = std::move(bands);
        sample_sel_slice = 0;
        sample_pad_bank = 0;
        status_banner = "Detected " + std::to_string(clip->slices().size()) + " drum-safe slices" +
                        (use_sel ? " (in Selection)" : "") + " [cap " + std::to_string(max_sl) + "] in [" + ch.wav_filename + "]";
    }

    bool sample_extract_slice_to_new_track(int ch_idx, int slice_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels || num_channels >= kMaxChannels) {
            status_banner = (num_channels >= kMaxChannels) ? "Cannot extract: max 16 tracks reached" : "Invalid channel";
            return false;
        }
        auto src_clip = channels[ch_idx].seq->clip();
        if (!src_clip || src_clip->slices().empty()) return false;
        const int si = std::clamp(slice_idx, 0, static_cast<int>(src_clip->slices().size()) - 1);
        const auto& sl = src_clip->slices()[si];
        if (sl.end_frame <= sl.start_frame + 16u) return false;

        const uint32_t len = sl.end_frame - sl.start_frame;
        const uint32_t nch = std::max<uint32_t>(1u, src_clip->num_channels());
        const uint32_t sr = src_clip->sample_rate();
        char sname[48];
        std::snprintf(sname, sizeof(sname), "Slice S%02d", si + 1);
        auto new_clip = std::make_shared<audio_core::sampling::AudioClip>(sname, sr, nch, len);
        for (uint32_t ch_i = 0; ch_i < nch; ++ch_i) {
            const float* src = src_clip->channel(ch_i);
            float* dst = new_clip->channel(ch_i);
            std::memcpy(dst, src + sl.start_frame, len * sizeof(float));
            // 1.5 ms click-free micro-fade at both ends
            const uint32_t fade = std::min(len / 4u, std::max<uint32_t>(16u, (sr * 15u) / 10000u));
            for (uint32_t k = 0; k < fade; ++k) {
                const float g = static_cast<float>(k) / static_cast<float>(fade);
                dst[k] *= g;
                dst[len - 1u - k] *= g;
            }
        }
        new_clip->rebuild_overview();

        const std::string src_base = channels[ch_idx].custom_name.empty()
            ? std::filesystem::path(channels[ch_idx].wav_filename).stem().string()
            : channels[ch_idx].custom_name;
        const int new_ch = add_track(ChannelKind::SampleSlot);
        if (new_ch < 0) return false;
        auto& dst_ch = channels[new_ch];
        dst_ch.wav_path.clear();
        dst_ch.wav_filename = std::string(sname) + ".wav";
        dst_ch.custom_name = sanitize_single_line((src_base.empty() ? "Hit" : src_base.substr(0, 10)) + " S" + std::to_string(si + 1));
        dst_ch.seq->set_loop_mode(audio_core::sequencer::LoopMode::Off);
        dst_ch.seq->set_sample_region(0, len);
        dst_ch.seq->set_loop_region(0, len);
        dst_ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
        swap_clip_safely(dst_ch, new_clip);
        show_browser = false;
        show_matrix = true;
        sample_sel_slice = 0;
        sample_pad_bank = 0;
        sample_has_sel = false;
        sample_zoom = 1.0f;
        sample_scroll = 0.0f;
        dst_ch.seq->trigger_slice(0, 0.92f);
        status_banner = "Extracted S" + std::to_string(si + 1) + " -> new track CH" + std::to_string(new_ch + 1) + " [" + dst_ch.custom_name + "]";
        return true;
    }

    void sample_slice_grid(int ch_idx, uint32_t num_slices) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        with_audio_paused([&]() {
            ch.seq->stop();
            clip->slice_grid(std::clamp(num_slices, 1u, 64u));
        });
        ch.slice_bands.assign(clip->slices().size(), 0);
        sample_sel_slice = 0;
        status_banner = "Grid-chopped [" + ch.wav_filename + "] into " + std::to_string(clip->slices().size()) + " slices";
    }

    void sample_clear_slices(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        with_audio_paused([&]() {
            ch.seq->stop();
            clip->slices().clear();
            clip->slices().push_back({0, 0, clip->num_frames(), 1.0f, 0});
        });
        ch.slice_bands.assign(1, 0);
        sample_sel_slice = 0;
    }

    int sample_insert_marker(int ch_idx, uint32_t raw_frame, bool snap_zc = true) {
        if (ch_idx < 0 || ch_idx >= num_channels) return -1;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 128) return -1;
        uint32_t fr = std::clamp(raw_frame, 64u, clip->num_frames() - 64u);
        if (snap_zc) {
            fr = audio_core::analysis::TransientDetector::find_nearest_zero_crossing(
                clip->channel(0), fr, 48, clip->num_frames());
            fr = std::clamp(fr, 64u, clip->num_frames() - 64u);
        }
        int inserted_idx = -1;
        with_audio_paused([&]() {
            auto& sl = clip->slices();
            if (sl.size() >= 64) return;
            for (size_t i = 0; i < sl.size(); ++i) {
                if (fr > sl[i].start_frame + 64u && fr + 64u < sl[i].end_frame) {
                    audio_core::sampling::AudioSlice right = sl[i];
                    right.start_frame = fr;
                    sl[i].end_frame = fr;
                    sl.insert(sl.begin() + static_cast<ptrdiff_t>(i + 1), right);
                    for (size_t k = 0; k < sl.size(); ++k) sl[k].slice_id = static_cast<uint32_t>(k);
                    inserted_idx = static_cast<int>(i + 1);
                    break;
                }
            }
        });
        if (inserted_idx >= 0) {
            ch.slice_bands.resize(clip->slices().size(), 0);
            status_banner = "Inserted slice marker S" + std::to_string(inserted_idx + 1);
        }
        return inserted_idx;
    }

    bool sample_delete_boundary(int ch_idx, int right_slice_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return false;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->slices().size() <= 1) return false;
        bool ok = false;
        with_audio_paused([&]() {
            auto& sl = clip->slices();
            if (right_slice_idx >= 1 && right_slice_idx < static_cast<int>(sl.size())) {
                sl[right_slice_idx - 1].end_frame = sl[right_slice_idx].end_frame;
                sl.erase(sl.begin() + right_slice_idx);
                for (size_t k = 0; k < sl.size(); ++k) sl[k].slice_id = static_cast<uint32_t>(k);
                ok = true;
            }
        });
        if (ok) {
            ch.slice_bands.resize(clip->slices().size(), 0);
            status_banner = "Merged slice boundary (" + std::to_string(clip->slices().size()) + " slices)";
        }
        return ok;
    }

    void sample_map_slices_linear(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->slices().empty()) return;
        push_undo("Map Slices Linear");
        auto& pat = ch.seq->pattern(active_pattern);
        pat.clear();
        const int n_sl = static_cast<int>(clip->slices().size());
        const int stride = std::max(1, num_steps / std::max(1, std::min(n_sl, num_steps)));
        int sl_i = 0;
        for (int s = 0; s < num_steps && sl_i < n_sl; s += stride, ++sl_i) {
            pat.set_step(static_cast<size_t>(s), static_cast<uint32_t>(sl_i), 0.92f, 1.0f);
        }
        ch.seq->set_slice_play_through(false);
        status_banner = "Mapped " + std::to_string(sl_i) + " slices linearly -> P" + std::to_string(active_pattern + 1);
    }

    void sample_shuffle_slices(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->slices().size() <= 1) return;
        push_undo("Shuffle Slices");
        auto& pat = ch.seq->pattern(active_pattern);
        const uint32_t n_sl = static_cast<uint32_t>(clip->slices().size());
        bool any_active = false;
        for (int s = 0; s < num_steps; ++s) {
            if (pat.steps[s].active) { any_active = true; break; }
        }
        if (!any_active) {
            const int stride = std::max(1, num_steps / std::min<int>(static_cast<int>(n_sl), num_steps));
            for (int s = 0; s < num_steps; s += stride) {
                pat.set_step(static_cast<size_t>(s), 0, 0.92f, 1.0f);
            }
        }
        for (int s = 0; s < num_steps; ++s) {
            if (!pat.steps[s].active) continue;
            sample_rng ^= sample_rng << 13; sample_rng ^= sample_rng >> 17; sample_rng ^= sample_rng << 5;
            pat.steps[s].slice_id = sample_rng % n_sl;
            pat.steps[s].reverse = ((sample_rng >> 16) % 10 == 0);
        }
        status_banner = "Shuffled slices in P" + std::to_string(active_pattern + 1) + " (Ctrl+Z to undo)";
    }

    void sample_jump_start_from_slice(int ch_idx, int slice_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->slices().empty()) return;
        push_undo("Loop From Slice");
        const uint32_t sid = static_cast<uint32_t>(std::clamp(slice_idx, 0, static_cast<int>(clip->slices().size()) - 1));
        ch.seq->set_slice_play_through(true);
        ch.seq->set_loop_clip(true);
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Monophonic);
        if (ch.seq->beat_sync_bars() <= 0.01f) {
            const float dur_s = static_cast<float>(clip->num_frames()) / static_cast<float>(std::max(1u, clip->sample_rate()));
            const float bar_s = 240.0f / std::max(20.0f, bpm);
            float best_bars = 1.0f;
            if (dur_s > bar_s * 3.0f) best_bars = 4.0f;
            else if (dur_s > bar_s * 1.45f) best_bars = 2.0f;
            else if (dur_s < bar_s * 0.65f) best_bars = 0.5f;
            ch.seq->set_beat_sync_bars(best_bars);
        }
        auto& pat = ch.seq->pattern(active_pattern);
        pat.clear();
        pat.set_step(0, sid, 0.95f, 1.0f);
        audition_slice(ch_idx, static_cast<int>(sid));
        status_banner = "Beat-Synced Loop starts from S" + std::to_string(sid + 1) + " on Step 1!";
    }

    void sample_push_audio_undo(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        ch.undo_clip = std::make_shared<audio_core::sampling::AudioClip>(*clip);
        ch.undo_start_frame = ch.seq->sample_start_frame();
        ch.undo_end_frame = ch.seq->sample_end_frame();
        ch.undo_loop_start = ch.seq->loop_start_frame();
        ch.undo_loop_end = ch.seq->loop_end_frame();
    }

    bool sample_undo_audio(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return false;
        auto& ch = channels[ch_idx];
        if (!ch.undo_clip) return false;
        auto restored = ch.undo_clip;
        ch.undo_clip.reset();
        with_audio_paused([&]() {
            ch.seq->stop();
            ch.seq->set_clip(restored);
            ch.seq->set_sample_region(ch.undo_start_frame, ch.undo_end_frame);
            ch.seq->set_loop_region(ch.undo_loop_start, ch.undo_loop_end);
        });
        ch.slice_bands.assign(restored->slices().size(), 0);
        sample_has_sel = false;
        sample_sel_slice = 0;
        status_banner = "Undid audio edit on [" + ch.wav_filename + "]";
        return true;
    }

    void sample_set_tune(int ch_idx, int semitones, int cents) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        ch.sample_tune_semitones = std::clamp(semitones, -24, 24);
        ch.sample_tune_cents = std::clamp(cents, -100, 100);
        const float total_st = static_cast<float>(ch.sample_tune_semitones) + static_cast<float>(ch.sample_tune_cents) * 0.01f;
        ch.seq->set_sample_tune_ratio(std::pow(2.0f, total_st / 12.0f));
    }

    void sample_set_region(int ch_idx, uint32_t start_f, uint32_t end_f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 64) return;
        const uint32_t nf = clip->num_frames();
        start_f = std::min(start_f, nf - 64u);
        end_f = std::clamp(end_f, start_f + 64u, nf);
        ch.seq->set_sample_region(start_f, end_f);
        if (clip->slices().size() == 1) {
            clip->slices()[0].start_frame = start_f;
            clip->slices()[0].end_frame = end_f;
        }
        // Keep loop points clamped inside active play region
        uint32_t ls = ch.seq->loop_start_frame();
        uint32_t le = ch.seq->loop_end_frame();
        if (le == 0 || le > end_f) le = end_f;
        if (ls < start_f) ls = start_f;
        if (le <= ls + 32u) { ls = start_f; le = end_f; }
        ch.seq->set_loop_region(ls, le);
    }

    void sample_set_loop_region(int ch_idx, uint32_t ls, uint32_t le) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 64) return;
        const uint32_t nf = clip->num_frames();
        const uint32_t rs = std::min(ch.seq->sample_start_frame(), nf - 64u);
        const uint32_t re_raw = ch.seq->sample_end_frame();
        const uint32_t re = (re_raw > rs + 32u && re_raw <= nf) ? re_raw : nf;
        ls = std::clamp(ls, rs, re - 32u);
        le = std::clamp(le, ls + 32u, re);
        ch.seq->set_loop_region(ls, le);
    }

    void sample_audition_selection_or_slice(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        if (sample_has_sel && sample_sel_end > sample_sel_start + 32u) {
            ch.seq->trigger_note_off();
            ch.seq->trigger_range(sample_sel_start, std::min(sample_sel_end, clip->num_frames()), 0.92f, 1.0f);
        } else {
            audition_slice(ch_idx, sample_sel_slice, 0.92f);
        }
    }

    void sample_crop(int ch_idx, uint32_t start_f, uint32_t end_f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 128) return;
        const uint32_t nf = clip->num_frames();
        start_f = std::min(start_f, nf - 64u);
        end_f = std::clamp(end_f, start_f + 64u, nf);
        if (start_f == 0 && end_f == nf) return;
        sample_push_audio_undo(ch_idx);

        const uint32_t new_nf = end_f - start_f;
        const uint32_t nch = clip->num_channels();
        auto cropped = std::make_shared<audio_core::sampling::AudioClip>(clip->name(), clip->sample_rate(), nch, new_nf);
        for (uint32_t c = 0; c < nch; ++c) {
            const float* src = clip->channel(c);
            float* dst = cropped->channel(c);
            std::copy(src + start_f, src + end_f, dst);
        }
        // Remap slices falling inside [start_f .. end_f]
        std::vector<audio_core::sampling::AudioSlice> remapped;
        for (const auto& s : clip->slices()) {
            const uint32_t a = std::max(s.start_frame, start_f);
            const uint32_t b = std::min(s.end_frame, end_f);
            if (b > a + 32u) {
                remapped.push_back({static_cast<uint32_t>(remapped.size()), a - start_f, b - start_f, s.gain, s.choke_group});
            }
        }
        if (remapped.empty()) {
            remapped.push_back({0, 0, new_nf, 1.0f, 0});
        } else {
            remapped.front().start_frame = 0;
            remapped.back().end_frame = new_nf;
        }
        cropped->slices() = std::move(remapped);
        cropped->rebuild_overview();

        // Remap loop region if inside crop
        uint32_t old_ls = ch.seq->loop_start_frame();
        uint32_t old_le = ch.seq->loop_end_frame();
        uint32_t new_ls = (old_ls > start_f && old_ls < end_f) ? (old_ls - start_f) : 0u;
        uint32_t new_le = (old_le > start_f && old_le <= end_f) ? (old_le - start_f) : new_nf;
        if (new_le <= new_ls + 32u) { new_ls = 0u; new_le = new_nf; }

        with_audio_paused([&]() {
            ch.seq->stop();
            ch.seq->set_clip(cropped);
            ch.seq->set_sample_region(0, new_nf);
            ch.seq->set_loop_region(new_ls, new_le);
        });
        ch.slice_bands.assign(cropped->slices().size(), 0);
        sample_has_sel = false;
        sample_sel_slice = 0;
        sample_zoom = 1.0f;
        sample_scroll = 0.0f;
        const float new_sec = static_cast<float>(new_nf) / static_cast<float>(std::max(1u, cropped->sample_rate()));
        char msg[96];
        std::snprintf(msg, sizeof(msg), "Cropped [%s] -> %.2fs (%u frames)", ch.wav_filename.c_str(), new_sec, new_nf);
        status_banner = msg;
    }

    void sample_trim_silence(int ch_idx, float thresh_db = -48.0f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 128) return;
        const float thresh = std::pow(10.0f, thresh_db / 20.0f);
        const uint32_t nf = clip->num_frames();
        const uint32_t nch = clip->num_channels();
        uint32_t first = 0;
        while (first + 64u < nf) {
            float pk = 0.0f;
            for (uint32_t c = 0; c < nch; ++c) pk = std::max(pk, std::abs(clip->channel(c)[first]));
            if (pk >= thresh) break;
            ++first;
        }
        uint32_t last = nf;
        while (last > first + 64u) {
            float pk = 0.0f;
            for (uint32_t c = 0; c < nch; ++c) pk = std::max(pk, std::abs(clip->channel(c)[last - 1]));
            if (pk >= thresh) break;
            --last;
        }
        // Leave tiny 2ms safety margin so attack transient is never clipped
        const uint32_t pad = std::min<uint32_t>(first, (clip->sample_rate() * 2u) / 1000u);
        first -= pad;
        last = std::min(nf, last + (clip->sample_rate() * 4u) / 1000u);
        if (first == 0 && last == nf) {
            status_banner = "Trim Silence: no leading/trailing silence found.";
            return;
        }
        sample_crop(ch_idx, first, last);
    }

    void sample_silence_range(int ch_idx, uint32_t start_f, uint32_t end_f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        const uint32_t nf = clip->num_frames();
        start_f = std::min(start_f, nf);
        end_f = std::clamp(end_f, start_f, nf);
        if (end_f <= start_f + 4u) return;
        sample_push_audio_undo(ch_idx);
        const uint32_t edge = std::min<uint32_t>((end_f - start_f) / 4u, (clip->sample_rate() * 2u) / 1000u);
        with_audio_paused([&]() {
            for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                float* d = clip->channel(c);
                for (uint32_t i = 0; i < edge; ++i) {
                    const float g = 0.5f * (1.0f + std::cos(std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(std::max(1u, edge))));
                    d[start_f + i] *= g;
                    d[end_f - 1 - i] *= g;
                }
                for (uint32_t i = start_f + edge; i < end_f - edge; ++i) d[i] = 0.0f;
            }
            clip->rebuild_overview();
        });
        status_banner = "Silenced selected range on [" + ch.wav_filename + "]";
    }

    void sample_fade_range(int ch_idx, uint32_t start_f, uint32_t end_f, bool fade_in) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 16) return;
        const uint32_t nf = clip->num_frames();
        start_f = std::min(start_f, nf);
        end_f = std::clamp(end_f, start_f, nf);
        const uint32_t len = end_f - start_f;
        if (len < 8u) return;
        sample_push_audio_undo(ch_idx);
        with_audio_paused([&]() {
            for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                float* d = clip->channel(c);
                for (uint32_t i = 0; i < len; ++i) {
                    const float t = static_cast<float>(i) / static_cast<float>(len - 1u);
                    const float g = fade_in
                        ? 0.5f * (1.0f - std::cos(std::numbers::pi_v<float> * t))
                        : 0.5f * (1.0f + std::cos(std::numbers::pi_v<float> * t));
                    d[start_f + i] *= g;
                }
            }
            clip->rebuild_overview();
        });
        status_banner = std::string(fade_in ? "Applied Fade-In on [" : "Applied Fade-Out on [") + ch.wav_filename + "]";
    }

    void sample_reverse_range(int ch_idx, uint32_t start_f, uint32_t end_f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() < 8) return;
        const uint32_t nf = clip->num_frames();
        start_f = std::min(start_f, nf);
        end_f = std::clamp(end_f, start_f, nf);
        if (end_f <= start_f + 4u) return;
        if (start_f == 0 && end_f == nf) {
            sample_process_clip(ch_idx, 2);
            return;
        }
        sample_push_audio_undo(ch_idx);
        with_audio_paused([&]() {
            for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                float* d = clip->channel(c);
                std::reverse(d + start_f, d + end_f);
            }
            clip->rebuild_overview();
        });
        status_banner = "Reversed selection on [" + ch.wav_filename + "]";
    }

    void sample_normalize_range(int ch_idx, uint32_t start_f, uint32_t end_f) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        const uint32_t nf = clip->num_frames();
        start_f = std::min(start_f, nf);
        end_f = std::clamp(end_f, start_f, nf);
        if (end_f <= start_f + 4u) return;
        if (start_f == 0 && end_f == nf) {
            sample_process_clip(ch_idx, 0);
            return;
        }
        sample_push_audio_undo(ch_idx);
        with_audio_paused([&]() {
            float pk = 0.0f;
            for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                const float* d = clip->channel(c);
                for (uint32_t i = start_f; i < end_f; ++i) pk = std::max(pk, std::abs(d[i]));
            }
            if (pk > 1e-6f) {
                const float gain = 0.9885f / pk;
                for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                    float* d = clip->channel(c);
                    for (uint32_t i = start_f; i < end_f; ++i) d[i] = std::clamp(d[i] * gain, -1.0f, 1.0f);
                }
                clip->rebuild_overview();
            }
        });
        status_banner = "Normalized selection (-0.1 dBFS) on [" + ch.wav_filename + "]";
    }

    void sample_process_clip(int ch_idx, int op) {
        if (ch_idx < 0 || ch_idx >= num_channels) return;
        auto& ch = channels[ch_idx];
        auto clip = ch.seq->clip();
        if (!clip || clip->num_frames() == 0) return;
        sample_push_audio_undo(ch_idx);
        with_audio_paused([&]() {
            if (op == 0) {
                clip->normalize_peak(0.9885f);
            } else if (op == 1) {
                clip->remove_dc_offset();
            } else if (op == 2) {
                const uint32_t nf = clip->num_frames();
                for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                    float* d = clip->channel(c);
                    std::reverse(d, d + nf);
                }
                auto& sl = clip->slices();
                for (auto& s : sl) {
                    const uint32_t ns = (nf >= s.end_frame) ? (nf - s.end_frame) : 0;
                    const uint32_t ne = (nf >= s.start_frame) ? (nf - s.start_frame) : nf;
                    s.start_frame = ns;
                    s.end_frame = ne;
                }
                std::reverse(sl.begin(), sl.end());
                for (size_t k = 0; k < sl.size(); ++k) sl[k].slice_id = static_cast<uint32_t>(k);
                clip->rebuild_overview();
            } else if (op == 3) {
                const uint32_t fade_f = std::min<uint32_t>(clip->num_frames() / 4, (clip->sample_rate() * 3) / 1000);
                for (uint32_t c = 0; c < clip->num_channels(); ++c) {
                    float* d = clip->channel(c);
                    const uint32_t nf = clip->num_frames();
                    for (uint32_t i = 0; i < fade_f; ++i) {
                        const float g = 0.5f * (1.0f - std::cos(std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(std::max(1u, fade_f))));
                        d[i] *= g;
                        d[nf - 1 - i] *= g;
                    }
                }
                clip->rebuild_overview();
            }
        });
        const char* op_names[4] = {"Normalized (-0.1 dBFS)", "Removed DC offset", "Reversed clip", "Applied 3ms de-click fades"};
        status_banner = std::string(op_names[std::clamp(op, 0, 3)]) + " on [" + ch.wav_filename + "]";
    }

    void init_browser_directory() {
        std::filesystem::path base = user_home_dir();
        std::error_code ec;
        if (std::filesystem::is_directory(base / "Music" / "Samples", ec)) {
            browser_dir = (base / "Music" / "Samples").string();
        } else if (std::filesystem::is_directory(base / "Music" / "sounds", ec)) {
            browser_dir = (base / "Music" / "sounds").string();
        } else if (std::filesystem::is_directory(base / "Music", ec)) {
            browser_dir = (base / "Music").string();
        } else {
            browser_dir = base.string();
        }
        refresh_browser();
    }

    void refresh_browser() {
        browser_dirs.clear();
        browser_wavs.clear();
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(browser_dir, ec)) {
            if (ec) break;
            const auto& p = entry.path();
            if (entry.is_directory(ec)) {
                if (!p.filename().string().empty() && p.filename().string()[0] != '.') {
                    browser_dirs.push_back(p);
                }
            } else if (entry.is_regular_file(ec)) {
                std::string ext = p.extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (audio_core::sampling::is_supported_audio_extension(ext) ||
                    audio_core::sampling::is_sfz_extension(ext) ||
                    ext == ".xrns" || ext == ".xrni") {
                    browser_wavs.push_back(p);
                }
            }
        }
        std::sort(browser_dirs.begin(), browser_dirs.end());
        std::sort(browser_wavs.begin(), browser_wavs.end());
        browser_last_search_dir.clear();
    }

    void run_browser_search() {
        std::string q(browser_search);
        std::transform(q.begin(), q.end(), q.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (q == browser_last_query && browser_dir == browser_last_search_dir) return;
        browser_last_query = q;
        browser_last_search_dir = browser_dir;
        browser_search_results.clear();
        if (q.size() < 2) return;

        std::vector<std::string> terms;
        {
            std::istringstream iss(q);
            std::string tok;
            while (iss >> tok) terms.push_back(tok);
        }
        if (terms.empty()) return;

        std::vector<std::filesystem::path> sfz_hits;
        std::vector<std::filesystem::path> audio_hits;
        std::unordered_set<std::string> visited_dirs;
        std::error_code ec;

        auto walk = [&](auto&& self, const std::filesystem::path& dir, int depth) -> void {
            if (depth > 5 || sfz_hits.size() + audio_hits.size() >= 300) return;
            const auto canon = std::filesystem::canonical(dir, ec);
            const std::string key = (!ec && !canon.empty()) ? canon.string() : dir.string();
            if (!visited_dirs.insert(key).second) return;

            for (const auto& entry : std::filesystem::directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec) break;
                if (sfz_hits.size() + audio_hits.size() >= 300) break;
                const auto& p = entry.path();
                const std::string fn = p.filename().string();
                if (fn.empty() || fn[0] == '.') continue;
                if (entry.is_directory(ec)) {
                    self(self, p, depth + 1);
                } else if (entry.is_regular_file(ec)) {
                    std::string ext = p.extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    const bool is_sfz = audio_core::sampling::is_sfz_extension(ext);
                    const bool is_rns = (ext == ".xrns" || ext == ".xrni");
                    if (!is_sfz && !is_rns && !audio_core::sampling::is_supported_audio_extension(ext)) continue;

                    std::string hay = p.parent_path().filename().string() + " " + fn;
                    std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    bool all_ok = true;
                    for (const auto& t : terms) {
                        if (hay.find(t) == std::string::npos) { all_ok = false; break; }
                    }
                    if (all_ok) {
                        if (is_sfz) sfz_hits.push_back(p);
                        else audio_hits.push_back(p);
                    }
                }
            }
        };

        walk(walk, std::filesystem::path(browser_dir), 0);
        std::sort(sfz_hits.begin(), sfz_hits.end());
        std::sort(audio_hits.begin(), audio_hits.end());
        browser_search_results.reserve(sfz_hits.size() + audio_hits.size());
        browser_search_results.insert(browser_search_results.end(), sfz_hits.begin(), sfz_hits.end());
        browser_search_results.insert(browser_search_results.end(), audio_hits.begin(), audio_hits.end());
    }

    static std::string config_dir_path() {
        std::filesystem::path dir;
#if defined(_WIN32)
        if (const char* appdata = std::getenv("APPDATA"); appdata && *appdata) {
            dir = std::filesystem::path(appdata) / "AethelGroove";
        } else {
            dir = user_home_dir() / ".config" / "aethel_groove";
        }
#else
        dir = user_home_dir() / ".config" / "aethel_groove";
#endif
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir.string();
    }

    static std::string default_kit_path() {
        return (std::filesystem::path(config_dir_path()) / "default_kit.txt").string();
    }

    static std::string autosave_path() {
        return (std::filesystem::path(config_dir_path()) / "autosave_session.txt").string();
    }

    static std::string projects_dir_path() {
        std::error_code ec;
        std::filesystem::path dir = user_home_dir() / "Music" / "AethelProjects";
        std::filesystem::create_directories(dir, ec);
        if (ec || !std::filesystem::is_directory(dir, ec)) {
            ec.clear();
            dir = std::filesystem::path(config_dir_path()) / "projects";
            std::filesystem::create_directories(dir, ec);
        }
        return dir.string();
    }

    static std::string renoise_cache_dir_path() {
        std::error_code ec;
        std::filesystem::path dir = std::filesystem::path(projects_dir_path()) / "_cache" / "renoise";
        std::filesystem::create_directories(dir, ec);
        if (ec || !std::filesystem::is_directory(dir, ec)) {
            ec.clear();
            dir = std::filesystem::path(config_dir_path()) / "renoise_cache";
            std::filesystem::create_directories(dir, ec);
        }
        return dir.string();
    }

    // Cross-Device Portable Path Encoding:
    // Normalizes /home/<user>/... -> ~/... and bundled WASM paths -> plugins/wasm/...
    static std::string to_portable_path(const std::string& raw) {
        if (raw.empty()) return {};
        std::string p = raw;
        std::replace(p.begin(), p.end(), '\\', '/');
        if (const auto pos = p.find("/plugins/wasm_synths/"); pos != std::string::npos) {
            return p.substr(pos + 1);
        }
        if (const auto pos = p.find("/plugins/wasm/"); pos != std::string::npos) {
            return p.substr(pos + 1);
        }
        if (p.rfind("plugins/wasm/", 0) == 0 || p.rfind("plugins/wasm_synths/", 0) == 0) {
            return p;
        }
        std::string home = user_home_dir().generic_string();
        while (home.size() > 1 && home.back() == '/') home.pop_back();
        if (!home.empty() && p.size() > home.size() && p.compare(0, home.size(), home) == 0 && p[home.size()] == '/') {
            return std::string("~/") + p.substr(home.size() + 1);
        }
        return p;
    }

    // Cross-Device Portable Path Resolution:
    // Expands ~/..., remaps /Music/ across machines (/home/nikahrlyn <-> /var/home/nhrlyn),
    // remaps legacy Travel external drive paths, Renoise cache paths, and bundled WASM plugins!
    [[nodiscard]] std::string resolve_portable_path(const std::string& raw, bool is_wasm = false) const {
        if (raw.empty()) return {};
        std::error_code ec;
        std::string p = raw;
        if (p.size() >= 2 && p[0] == '~' && (p[1] == '/' || p[1] == '\\')) {
            p = (user_home_dir() / p.substr(2)).string();
        }
        if (std::filesystem::exists(p, ec)) return p;

        if (is_wasm) {
            const std::filesystem::path rel_p(raw);
            const std::string fname = rel_p.filename().string();
            const std::array<std::filesystem::path, 4> cands = {
                std::filesystem::path(raw),
                user_home_dir() / ".local" / "share" / "aethel-groove" / raw,
                std::filesystem::path(config_dir_path()) / "plugins" / fname,
                user_home_dir() / ".local" / "share" / "aethel-groove" / "plugins" / "wasm" / fname,
            };
            for (const auto& c : cands) {
                ec.clear();
                if (std::filesystem::exists(c, ec)) return c.string();
            }
            for (const auto& e : wasm_fx_entries) {
                if (e.path.filename().string() == fname) {
                    ec.clear();
                    if (std::filesystem::exists(e.path, ec)) return e.path.string();
                }
            }
            for (const auto& s : wasm_synth_catalog) {
                if (s.filename().string() == fname) {
                    ec.clear();
                    if (std::filesystem::exists(s, ec)) return s.string();
                }
            }
            return {};
        }

        // Cross-device /Music/ remap (e.g. /var/home/nhrlyn/Music/... <-> /home/nikahrlyn/Music/...)
        std::string norm = raw;
        std::replace(norm.begin(), norm.end(), '\\', '/');
        if (const auto pos = norm.find("/Music/"); pos != std::string::npos) {
            const std::filesystem::path cand = user_home_dir() / "Music" / norm.substr(pos + 7);
            ec.clear();
            if (std::filesystem::exists(cand, ec)) return cand.string();
        }
        // Remap old external drive paths (/Input/Samples/... -> ~/Music/Samples/...)
        if (const auto pos = norm.find("/Input/Samples/"); pos != std::string::npos) {
            const std::filesystem::path cand = user_home_dir() / "Music" / "Samples" / norm.substr(pos + 15);
            ec.clear();
            if (std::filesystem::exists(cand, ec)) return cand.string();
        }
        // Remap Renoise cache between ~/.config/aethel_groove/renoise_cache and synced ~/Music/AethelProjects/_cache/renoise
        if (const auto pos = norm.find("renoise_cache/"); pos != std::string::npos) {
            const std::string sub = norm.substr(pos + 14);
            const std::filesystem::path c1 = std::filesystem::path(renoise_cache_dir_path()) / sub;
            ec.clear();
            if (std::filesystem::exists(c1, ec)) return c1.string();
            const std::filesystem::path c2 = std::filesystem::path(config_dir_path()) / "renoise_cache" / sub;
            ec.clear();
            if (std::filesystem::exists(c2, ec)) return c2.string();
        }
        if (const auto pos = norm.find("_cache/renoise/"); pos != std::string::npos) {
            const std::string sub = norm.substr(pos + 15);
            const std::filesystem::path c1 = std::filesystem::path(renoise_cache_dir_path()) / sub;
            ec.clear();
            if (std::filesystem::exists(c1, ec)) return c1.string();
            const std::filesystem::path c2 = std::filesystem::path(config_dir_path()) / "renoise_cache" / sub;
            ec.clear();
            if (std::filesystem::exists(c2, ec)) return c2.string();
        }
        return {};
    }

    void refresh_project_list() {
        project_entries.clear();
        const std::string dir = projects_dir_path();
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".aethel" && ext != ".txt") continue;
            ProjectEntry pe{};
            pe.name = entry.path().stem().string();
            pe.path = entry.path().string();
            pe.mtime = entry.last_write_time(ec);
            pe.bytes = entry.file_size(ec);
            // Convert file_time to readable local timestamp
            auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                pe.mtime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
            const std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
            char tbuf[24]{};
            if (const std::tm* lt = std::localtime(&tt)) {
                std::strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M", lt);
                pe.mtime_str = tbuf;
            }
            project_entries.push_back(std::move(pe));
        }
        std::sort(project_entries.begin(), project_entries.end(), [](const ProjectEntry& a, const ProjectEntry& b) {
            return a.mtime > b.mtime;
        });
    }

    bool save_named_project(const std::string& raw_name) {
        const std::string clean = sanitize_vault_name(raw_name);
        if (clean.empty()) return false;
        const std::filesystem::path dst = std::filesystem::path(projects_dir_path()) / (clean + ".aethel");
        active_project_name = clean;
        active_project_path = dst.string();
        std::snprintf(project_save_name, sizeof(project_save_name), "%s", clean.c_str());
        if (!save_kit(active_project_path)) {
            status_banner = "Failed to save project -> " + active_project_path;
            return false;
        }
        save_kit(default_kit_path());
        save_autosave(true);
        refresh_project_list();
        status_banner = "Saved project [" + clean + "] -> " + to_portable_path(active_project_path);
        return true;
    }

    bool save_current_project() {
        if (!active_project_path.empty()) {
            if (!save_kit(active_project_path)) {
                status_banner = "Failed to save project -> " + active_project_path;
                return false;
            }
            save_kit(default_kit_path());
            save_autosave(true);
            refresh_project_list();
            status_banner = "Saved [" + active_project_name + "] -> " + to_portable_path(active_project_path);
            return true;
        }
        if (save_kit(default_kit_path())) {
            save_autosave(true);
            status_banner = "Saved quick kit -> " + to_portable_path(default_kit_path());
            return true;
        }
        return false;
    }

    bool open_named_project(const std::string& path) {
        std::error_code ec;
        if (path.empty() || !std::filesystem::exists(path, ec)) {
            status_banner = "Project file not found: " + path;
            return false;
        }
        push_undo("Open Project");
        set_playing(false);
        panic_stop_all_voices(true);
        if (!load_kit(path, true)) {
            status_banner = "Failed to load project: " + path;
            return false;
        }
        active_project_path = path;
        active_project_name = std::filesystem::path(path).stem().string();
        std::snprintf(project_save_name, sizeof(project_save_name), "%s", active_project_name.c_str());
        save_kit(default_kit_path());
        save_autosave(true);
        status_banner = "Opened project [" + active_project_name + "]";
        return true;
    }

    bool delete_named_project(const std::string& path) {
        std::error_code ec;
        if (path.empty() || !std::filesystem::exists(path, ec)) return false;
        const std::string removed_nm = std::filesystem::path(path).stem().string();
        if (!std::filesystem::remove(path, ec)) return false;
        if (active_project_path == path) {
            active_project_path.clear();
            active_project_name.clear();
        }
        refresh_project_list();
        status_banner = "Deleted project [" + removed_nm + "]";
        return true;
    }

    void new_clean_project() {
        push_undo("New Clean Project");
        set_playing(false);
        panic_stop_all_voices(true);

        bpm = 124.0f;
        mixer.clock().set_bpm(bpm);
        swing = 0.0f;
        num_steps = 16;
        time_sig_num = 4;
        time_sig_den = 4;
        steps_per_beat = 4;
        num_channels = kInitialChannels;
        num_patterns = kInitialPatterns;
        active_pattern = 0;
        selected_ch = 0;
        tracker_ch = 0;
        scale_root = 9;
        scale_type = 0;
        song_mode = false;
        song_chain = {0, 1, 2, 3};
        if (master_wasm_rack) {
            with_audio_paused([&]() { master_wasm_rack->clear_stages(); });
        }
        reset_two_bus_neutral();
        for (int p = 0; p < kMaxPatterns; ++p) pattern_meta[p] = PatternMeta{};

        for (int c = 0; c < kMaxChannels; ++c) {
            auto& ch = channels[c];
            ch.custom_name.clear();
            ch.wav_path.clear();
            ch.wav_filename.clear();
            default_channel_rgb(c, ch.accent_rgb);
            ch.kind = (c < 4) ? ChannelKind::SampleSlot : ChannelKind::SynthVoice;
            ch.synth_waveform = (c < 4) ? audio_core::dsp::Waveform::Sine : audio_core::dsp::Waveform::Saw;
            ch.track->set_active(c < num_channels);
            ch.track->set_gain(0.85f);
            ch.track->set_pan(0.0f);
            ch.track->set_mute(false);
            ch.track->set_solo(false);
            unload_wasm_fx(c);
            clear_wasm_fx_rack(c);
            ch.seq->set_clip(nullptr);
            ch.seq->set_live_synth(ch.kind == ChannelKind::SynthVoice, ch.synth_waveform);
            ch.seq->set_active_phrase_id(0);
            ch.seq->set_phrase_density(1.0f);
            ch.seq->set_loop_deck_enabled(false);
            ch.seq->set_note_cols(1);
            for (size_t pi = 0; pi < audio_core::sequencer::StepSequencer::kMaxPhrases; ++pi) ch.seq->phrase(pi).clear();
            for (int p = 0; p < kMaxPatterns; ++p) ch.seq->pattern(p).clear();
            ch.ode_lpg->clear_all_automation();
            for (size_t r = 0; r < kMaxModRoutes; ++r) ch.ode_lpg->route(r).active.store(false, std::memory_order_relaxed);
            ch.ode_lpg->set_mode(c == 4 ? 1 : (c == 5 ? 4 : 0));
            ch.ode_lpg->set_cutoff_hz(c == 4 ? 720.0f : (c == 5 ? 1100.0f : 14000.0f));
            ch.ode_lpg->set_drive(c == 4 ? 0.45f : (c == 5 ? 0.55f : 0.15f));
            ch.ode_lpg->set_memory_depth(c == 5 ? 0.75f : 0.40f);
            ch.ode_lpg->set_purest_drive(c >= 4 ? 0.28f : 0.08f);
            ch.mixer_pins = {0, 3};
            if (ch.synth) {
                with_audio_paused([&]() {
                    ch.synth->unload_wasm_synth();
                    ch.synth->unload_sfz_instrument();
                    ch.synth->set_basic_waveform(ch.synth_waveform);
                    ch.synth->set_engine_mode(SynthEngineMode::NativeMultiOsc);
                });
            }
        }
        seed_starter_synth_pattern();
        sync_pattern_meta();
        active_project_name.clear();
        active_project_path.clear();
        project_save_name[0] = '\0';
        save_autosave(true);
        status_banner = "Started new clean project (use Save As to name it)";
    }

    static bool write_text_atomic(const std::string& path, const std::string& data) {
        const std::string tmp_path = path + ".tmp";
        {
            std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) return false;
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
            out.flush();
            if (!out.good()) return false;
        }
        std::error_code ec;
        std::filesystem::rename(tmp_path, path, ec);
        if (ec) {
            // Fallback if cross-device rename ever occurs
            std::filesystem::remove(path, ec);
            ec.clear();
            std::filesystem::rename(tmp_path, path, ec);
            if (ec) return false;
        }
        return true;
    }

    std::string serialize_kit_to_string() const {
        std::ostringstream out;
        out << "AETHEL_GROOVE_KIT_V2\n";
        if (!active_project_name.empty()) {
            out << "PROJECT_NAME " << sanitize_single_line(active_project_name) << "\n";
        }
        if (!active_project_path.empty()) {
            out << "PROJECT_PATH " << to_portable_path(active_project_path) << "\n";
        }
        out << "BPM " << bpm << "\n";
        out << "SWING " << swing << "\n";
        out << "STEPS " << num_steps << "\n";
        out << "TIMESIG " << time_sig_num << " " << time_sig_den << " " << steps_per_beat << "\n";
        out << "NUM_CH " << num_channels << "\n";
        out << "NUM_PAT " << num_patterns << "\n";
        out << "COMP " << master_chain->comp_amount() << "\n";
        out << "LIMITER " << (master_chain->limiter_enabled() ? 1 : 0) << "\n";
        out << "TWOBUS2 " << console_to_order(console_type) << " "
            << console_depth << " "
            << (master_chain->infrasonic_enabled() ? 1 : 0) << " "
            << (master_chain->ultrasonic_enabled() ? 1 : 0) << " "
            << (master_chain->chain_bypass() ? 1 : 0) << " "
            << master_chain->sidepass() << " "
            << master_chain->stereo_width() << " "
            << master_chain->bax_bass_db() << " "
            << master_chain->bax_treble_db() << " "
            << static_cast<int>(master_chain->comp_mode()) << " "
            << master_chain->comp_sc_hpf() << " "
            << master_chain->comp_amount() << " "
            << master_chain->comp_speed() << " "
            << master_chain->comp_mix() << " "
            << master_chain->tube_drive() << " "
            << master_chain->interstage_blend() << " "
            << master_chain->sinew_amount() << " "
            << master_chain->pre_clip_db() << " "
            << (master_chain->limiter_enabled() ? 1 : 0) << " "
            << master_chain->clip_softness() << " "
            << master_chain->output_trim_db() << " "
            << two_bus_morph << "\n";
        for (int s = 0; s < kNumTwoBusSnapshots; ++s) {
            const auto& sn = two_bus_snaps[s];
            out << "TWOBUS_SNAP2 " << s << " " << console_to_order(sn.console_type) << " "
                << sn.console_depth << " "
                << (sn.infrasonic ? 1 : 0) << " " << (sn.ultrasonic ? 1 : 0) << " "
                << sn.sidepass << " " << sn.width << " "
                << sn.bax_bass << " " << sn.bax_treble << " "
                << static_cast<int>(sn.comp_mode) << " " << sn.comp_sc_hpf << " "
                << sn.comp_amt << " " << sn.comp_speed << " " << sn.comp_mix << " "
                << sn.tube << " " << sn.interstage << " " << sn.sinew << " "
                << sn.pre_clip_db << " " << (sn.clip_enabled ? 1 : 0) << " "
                << sn.clip_softness << " " << sn.output_trim_db << " "
                << sanitize_single_line(sn.name) << "\n";
        }
        out << "SCALE " << scale_root << " " << scale_type << "\n";
        if (master_wasm_rack) {
            const size_t mn = master_wasm_rack->count();
            for (size_t mi = 0; mi < mn; ++mi) {
                auto stg = master_wasm_rack->stage(mi);
                if (!stg || stg->filepath().empty()) continue;
                const int np = stg->num_params();
                out << "MASTER_WASM_RACK " << (stg->is_bypassed() ? 1 : 0) << " " << np;
                for (int p = 0; p < np; ++p) out << " " << stg->get_parameter(static_cast<uint32_t>(p));
                out << " " << to_portable_path(stg->filepath()) << "\n";
            }
        }
        out << "SONG " << (song_mode ? 1 : 0) << " " << song_chain.size();
        for (int sp : song_chain) out << " " << sp;
        out << "\n";
        for (int p = 0; p < num_patterns; ++p) {
            const auto& pm = pattern_meta[p];
            if (pm.color_idx >= 0 && pm.color_idx < kNumCadColors) {
                out << "PAT_COLOR " << p << " " << pm.color_idx << "\n";
            }
            if (!pm.name.empty()) {
                out << "PAT_NAME " << p << " " << sanitize_single_line(pm.name) << "\n";
            }
            if (!pm.section.empty()) {
                out << "PAT_SEC " << p << " " << sanitize_single_line(pm.section) << "\n";
            }
        }

        auto save_mseg = [&](const char* tag, int c, const MsegData& m) {
            const int n = std::clamp(m.num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
            out << tag << " " << c << " " << m.length_ms.load(std::memory_order_relaxed) << " "
                << (m.sync.load(std::memory_order_relaxed) ? 1 : 0) << " "
                << m.sync_div_idx.load(std::memory_order_relaxed) << " "
                << m.curve.load(std::memory_order_relaxed) << " "
                << (m.loop.load(std::memory_order_relaxed) ? 1 : 0) << " "
                << (m.bipolar.load(std::memory_order_relaxed) ? 1 : 0) << " " << n;
            for (int i = 0; i < n; ++i) {
                out << " " << m.px[i].load(std::memory_order_relaxed)
                    << " " << m.py[i].load(std::memory_order_relaxed)
                    << " " << m.in_dx[i].load(std::memory_order_relaxed)
                    << " " << m.in_dy[i].load(std::memory_order_relaxed)
                    << " " << m.out_dx[i].load(std::memory_order_relaxed)
                    << " " << m.out_dy[i].load(std::memory_order_relaxed)
                    << " " << m.node_type[i].load(std::memory_order_relaxed);
            }
            out << "\n";
        };
        for (int c = 0; c < num_channels; ++c) {
            const auto& ch = channels[c];
            out << "CH " << c << " " << static_cast<int>(ch.kind) << " "
                << static_cast<int>(ch.synth_waveform) << " "
                << ch.track->gain() << " "
                << ch.ode_lpg->mode() << " "
                << ch.ode_lpg->cutoff_hz() << " "
                << ch.ode_lpg->drive() << " "
                << ch.ode_lpg->memory_depth() << " "
                << ch.ode_lpg->purest_drive() << "\n";
            out << "CH_COLOR " << c << " " << ch.accent_rgb[0] << " " << ch.accent_rgb[1] << " " << ch.accent_rgb[2] << "\n";
            if (!ch.custom_name.empty()) {
                out << "CH_NAME " << c << " " << sanitize_single_line(ch.custom_name) << "\n";
            }
            out << "PAN " << c << " " << ch.track->pan() << "\n";
            if (ch.track->is_muted()) out << "MUTE " << c << " 1\n";
            if (ch.track->is_solo()) out << "SOLO " << c << " 1\n";
            if (ch.seq->note_cols() > 1) out << "CH_COLS " << c << " " << static_cast<int>(ch.seq->note_cols()) << "\n";
            out << "ENV1 " << c << " " << (ch.seq->is_amp_env_enabled() ? 1 : 0) << " "
                << ch.seq->env_attack_ms() << " " << ch.seq->env_decay_ms() << " "
                << ch.seq->env_sustain() << " " << ch.seq->env_release_ms() << "\n";
            save_mseg("MSEGA2", c, ch.ode_lpg->env_a());
            save_mseg("MSEGB2", c, ch.ode_lpg->env_b());
            out << "MIXPIN " << c << " " << ch.mixer_pins[0] << " " << ch.mixer_pins[1] << "\n";
            for (int pat_i = 0; pat_i < kNumAutoPatterns; ++pat_i) {
                for (int ap = 0; ap < kNumAutoParams; ++ap) {
                    const auto& lane = ch.ode_lpg->auto_lane(pat_i, ap);
                    if (!lane.enabled.load(std::memory_order_relaxed)) continue;
                    const auto& m = lane.mseg;
                    const int n = std::clamp(m.num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
                    out << "AUTOLANE " << c << " " << pat_i << " " << ap << " " << n;
                    for (int i = 0; i < n; ++i) {
                        out << " " << m.px[i].load(std::memory_order_relaxed)
                            << " " << m.py[i].load(std::memory_order_relaxed)
                            << " " << m.in_dx[i].load(std::memory_order_relaxed)
                            << " " << m.in_dy[i].load(std::memory_order_relaxed)
                            << " " << m.out_dx[i].load(std::memory_order_relaxed)
                            << " " << m.out_dy[i].load(std::memory_order_relaxed)
                            << " " << m.node_type[i].load(std::memory_order_relaxed);
                    }
                    out << "\n";
                }
            }
            out << "LFO1V2 " << c << " " << ch.ode_lpg->lfo_wave() << " "
                << ch.ode_lpg->lfo_rate_hz() << " " << (ch.ode_lpg->lfo_sync() ? 1 : 0) << " "
                << ch.ode_lpg->lfo_div_idx() << " " << ch.ode_lpg->lfo_morph() << " "
                << (ch.ode_lpg->lfo_bipolar() ? 1 : 0) << " " << (ch.ode_lpg->lfo_key_reset() ? 1 : 0) << "\n";
            out << "CHAOS " << c << " " << ch.ode_lpg->chaos_div_idx() << " "
                << ch.ode_lpg->chaos_lock() << " " << ch.ode_lpg->chaos_slew_ms() << " "
                << (ch.ode_lpg->chaos_bipolar() ? 1 : 0) << "\n";
            for (size_t r = 0; r < kMaxModRoutes; ++r) {
                const auto& rt = ch.ode_lpg->route(r);
                if (rt.active.load(std::memory_order_relaxed)) {
                    out << "MOD " << c << " " << r << " "
                        << rt.source.load(std::memory_order_relaxed) << " "
                        << rt.dest.load(std::memory_order_relaxed) << " "
                        << rt.depth.load(std::memory_order_relaxed) << " "
                        << rt.op.load(std::memory_order_relaxed) << "\n";
                }
            }
            if (ch.wasm_fx && !ch.wasm_fx_path.empty()) {
                const int np = ch.wasm_fx->num_params();
                out << "WASMFX " << c << " " << (ch.wasm_fx->is_bypassed() ? 1 : 0) << " " << np;
                for (int p = 0; p < np; ++p) out << " " << ch.wasm_fx->get_parameter(static_cast<uint32_t>(p));
                out << " " << to_portable_path(ch.wasm_fx_path) << "\n";
            }
            if (ch.wasm_fx_rack) {
                const size_t rn = ch.wasm_fx_rack->count();
                for (size_t ri = 0; ri < rn; ++ri) {
                    auto stg = ch.wasm_fx_rack->stage(ri);
                    if (!stg || stg->filepath().empty()) continue;
                    const int np = stg->num_params();
                    out << "WASMFX_RACK " << c << " " << (stg->is_bypassed() ? 1 : 0) << " " << np;
                    for (int p = 0; p < np; ++p) out << " " << stg->get_parameter(static_cast<uint32_t>(p));
                    out << " " << to_portable_path(stg->filepath()) << "\n";
                }
            }
            if (ch.synth) {
                const auto& sy = *ch.synth;
                out << "SYNTH " << c << " " << static_cast<int>(sy.engine_mode()) << " "
                    << sy.osc1_wave.load(std::memory_order_relaxed) << " "
                    << sy.osc1_oct.load(std::memory_order_relaxed) << " "
                    << sy.osc1_shape.load(std::memory_order_relaxed) << " "
                    << sy.osc2_wave.load(std::memory_order_relaxed) << " "
                    << sy.osc2_semi.load(std::memory_order_relaxed) << " "
                    << sy.osc2_fine.load(std::memory_order_relaxed) << " "
                    << sy.osc2_mix.load(std::memory_order_relaxed) << " "
                    << sy.fm_amount.load(std::memory_order_relaxed) << " "
                    << (sy.hard_sync.load(std::memory_order_relaxed) ? 1 : 0) << " "
                    << sy.sub_level.load(std::memory_order_relaxed) << " "
                    << sy.sub_oct.load(std::memory_order_relaxed) << " "
                    << (sy.sub_square.load(std::memory_order_relaxed) ? 1 : 0) << " "
                    << sy.noise_level.load(std::memory_order_relaxed) << " "
                    << sy.voice_mode.load(std::memory_order_relaxed) << " "
                    << sy.glide_ms.load(std::memory_order_relaxed) << " "
                    << sy.unison_voices.load(std::memory_order_relaxed) << " "
                    << sy.unison_detune.load(std::memory_order_relaxed) << " "
                    << sy.stereo_width.load(std::memory_order_relaxed) << " "
                    << sy.mod_env_decay_ms.load(std::memory_order_relaxed) << " "
                    << sy.pitch_env_semi.load(std::memory_order_relaxed) << " "
                    << sy.fm_env_amt.load(std::memory_order_relaxed) << "\n";
                if (sy.has_wasm_synth() && !sy.wasm_path().empty()) {
                    const int np = sy.wasm_num_params();
                    out << "WASMSYNTH " << c << " " << (sy.engine_mode() == SynthEngineMode::WasmSynth ? 1 : 0) << " " << np;
                    for (int p = 0; p < np; ++p) out << " " << sy.wasm_param(p);
                    out << " " << to_portable_path(sy.wasm_path()) << "\n";
                }
                if (sy.has_sfz() && !sy.sfz_path().empty()) {
                    auto inst = sy.sfz().instrument();
                    const int nm = inst ? static_cast<int>(std::min<size_t>(inst->cc_macros.size(), 16)) : 0;
                    out << "SFZ " << c << " " << (sy.engine_mode() == SynthEngineMode::SfzInstrument ? 1 : 0) << " " << nm;
                    for (int m = 0; m < nm; ++m) {
                        const int ccn = inst->cc_macros[static_cast<size_t>(m)].cc_num;
                        out << " " << ccn << " " << sy.sfz_cc_base(ccn);
                    }
                    out << " " << to_portable_path(sy.sfz_path()) << "\n";
                    if (inst) {
                        for (size_t ri = 0; ri < inst->regions.size(); ++ri) {
                            if (inst->regions[ri].output > 0) {
                                out << "SFZ_OUT " << c << " " << ri << " " << inst->regions[ri].output << "\n";
                            }
                        }
                    }
                    for (int ci = 0; ci < kNumSfzFxChains; ++ci) {
                        const auto& chn = sy.sfz_chain(ci);
                        std::string cn = sanitize_single_line(chn.name[0] ? std::string(chn.name) : ("FX " + std::to_string(ci + 1)), 22);
                        for (char& x : cn) if (x == ' ') x = '_';
                        out << "SFZ_FX " << c << " " << ci << " "
                            << (chn.bypass.load(std::memory_order_relaxed) ? 1 : 0) << " "
                            << (chn.muted.load(std::memory_order_relaxed) ? 1 : 0) << " "
                            << chn.filter_mode.load(std::memory_order_relaxed) << " "
                            << chn.cutoff_hz.load(std::memory_order_relaxed) << " "
                            << chn.res.load(std::memory_order_relaxed) << " "
                            << chn.drive.load(std::memory_order_relaxed) << " "
                            << chn.gain.load(std::memory_order_relaxed) << " "
                            << chn.pan.load(std::memory_order_relaxed) << " "
                            << cn << "\n";
                        if (chn.wasm_fx && !chn.wasm_path.empty()) {
                            const int np = chn.wasm_fx->num_params();
                            out << "SFZ_FX_WASM " << c << " " << ci << " "
                                << (chn.wasm_fx->is_bypassed() ? 1 : 0) << " " << np;
                            for (int p = 0; p < np; ++p) out << " " << chn.wasm_fx->get_parameter(static_cast<uint32_t>(p));
                            out << " " << to_portable_path(chn.wasm_path) << "\n";
                        }
                    }
                }
                if (ch.ode_lpg && (ch.ode_lpg->env_a_trig_bus() >= 0 || ch.ode_lpg->env_b_trig_bus() >= 0)) {
                    out << "ENV_TRIG " << c << " " << ch.ode_lpg->env_a_trig_bus() << " " << ch.ode_lpg->env_b_trig_bus() << "\n";
                }
            }
            if (!ch.wav_path.empty()) {
                out << "WAV " << c << " " << to_portable_path(ch.wav_path) << "\n";
                out << "SLICE_CFG " << c << " " << ch.seq->beat_sync_bars() << " "
                    << (ch.seq->is_slice_play_through() ? 1 : 0) << " "
                    << (ch.seq->is_loop_clip() ? 1 : 0) << " "
                    << static_cast<int>(ch.seq->voice_mode()) << "\n";
                out << "SAMPLE_REGION " << c << " "
                    << ch.seq->sample_start_frame() << " " << ch.seq->sample_end_frame() << " "
                    << static_cast<int>(ch.seq->loop_mode()) << " "
                    << ch.seq->loop_start_frame() << " " << ch.seq->loop_end_frame() << " "
                    << ch.sample_tune_semitones << " " << ch.sample_tune_cents << "\n";
                out << "SAMPLE_BPM " << c << " " << ch.sample_base_bpm << " "
                    << (ch.sample_bpm_sync ? 1 : 0) << " " << (ch.sample_keys_as_slices ? 1 : 0) << " "
                    << static_cast<int>(ch.seq->warp_mode()) << " " << ch.seq->loop_crossfade_ms() << "\n";
                if (auto clip = ch.seq->clip(); clip && !clip->slices().empty()) {
                    const auto& sl = clip->slices();
                    out << "SLICES " << c << " " << sl.size();
                    for (const auto& s : sl) {
                        out << " " << s.start_frame << " " << s.end_frame << " " << s.gain << " " << static_cast<int>(s.choke_group);
                    }
                    out << "\n";
                }
            }
            // Persist RT-Safe Renoise Phrases (Z01..Z08) & Dedicated Loop Deck Config
            if (ch.seq->active_phrase_id() > 0) {
                out << "PHRASE_ACT " << c << " " << static_cast<int>(ch.seq->active_phrase_id()) << "\n";
            }
            for (size_t pi = 0; pi < audio_core::sequencer::StepSequencer::kMaxPhrases; ++pi) {
                const auto& ph = ch.seq->phrase(pi);
                if (!ph.has_any_active()) continue;
                out << "PHRASE " << c << " " << pi << " " << ph.num_lines << " "
                    << static_cast<int>(ph.lpb) << " " << static_cast<int>(ph.num_cols) << " "
                    << (ph.loop ? 1 : 0) << " " << ph.swing << " " << ph.gate << " "
                    << static_cast<int>(ph.mode) << " " << sanitize_single_line(ph.name) << "\n";
                const uint32_t nl = std::min(ph.num_lines, audio_core::sequencer::RtPhrase::kMaxLines);
                for (uint32_t li = 0; li < nl; ++li) {
                    for (size_t ci = 0; ci < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++ci) {
                        const auto& cn = ph.lines[li].cols[ci];
                        if (!cn.active && !cn.note_off) continue;
                        out << "PHRASE_NOTE " << c << " " << pi << " " << li << " " << ci << " "
                            << (cn.note_off && !cn.active ? 1 : 0) << " " << (cn.is_slice ? 1 : 0) << " "
                            << (cn.is_slice ? static_cast<int>(cn.slice_id) : static_cast<int>(cn.note_offset)) << " "
                            << cn.velocity << " " << static_cast<int>(cn.probability) << " "
                            << static_cast<int>(cn.ratchet) << " " << (cn.reverse ? 1 : 0) << " "
                            << cn.delay << " " << cn.cutoff << "\n";
                    }
                }
            }
            {
                const auto& ld = ch.seq->loop_deck();
                if (ld.enabled || std::abs(ld.slip_beats) > 1e-4f || ld.use_clip_transients) {
                    out << "LOOPDECK " << c << " " << (ld.enabled ? 1 : 0) << " " << ld.loop_bars << " "
                        << static_cast<int>(ld.num_slices) << " " << (ld.use_clip_transients ? 1 : 0) << " "
                        << ld.slip_beats << "\n";
                    const uint8_t ns = std::clamp<uint8_t>(ld.num_slices, 1, audio_core::sequencer::LoopDeckConfig::kMaxSlots);
                    for (uint8_t si = 0; si < ns; ++si) {
                        const auto& sl = ld.slots[si];
                        out << "LD_SLOT " << c << " " << static_cast<int>(si) << " "
                            << static_cast<int>(sl.source_slice) << " " << (sl.muted ? 1 : 0) << " "
                            << (sl.reverse ? 1 : 0) << " " << static_cast<int>(sl.pitch_semi) << " "
                            << sl.gain << " " << static_cast<int>(sl.stutter) << " " << sl.filter_cutoff << "\n";
                    }
                }
            }
            for (int p = 0; p < num_patterns; ++p) {
                const auto& pat = ch.seq->pattern(p);
                if (pat.alias_source >= 0 && pat.alias_source < num_patterns && pat.alias_source != p) {
                    out << "PAT_ALIAS " << c << " " << p << " " << static_cast<int>(pat.alias_source) << "\n";
                    continue;
                }
                for (uint32_t s = 0; s < audio_core::sequencer::Pattern::kMaxSteps; ++s) {
                    const auto& st = pat.steps[s];
                    if (st.note_off && !st.active) {
                        out << "OFF " << c << " " << p << " " << s << "\n";
                    } else if (st.active) {
                        out << "STEP " << c << " " << p << " " << s << " "
                            << st.slice_id << " " << st.velocity << " " << st.pitch_ratio << " "
                            << static_cast<int>(st.probability) << " " << (st.reverse ? 1 : 0) << " "
                            << st.filter_cutoff << " " << st.decay_ms << " "
                            << static_cast<int>(st.ratchet_count) << " " << st.ratchet_decay << " "
                            << st.micro_timing << " " << static_cast<int>(st.phrase_id) << "\n";
                    }
                    for (size_t col = 1; col < audio_core::sequencer::StepTrigger::kMaxNoteCols; ++col) {
                        const auto& pn = st.poly_notes[col - 1];
                        if (pn.note_off && !pn.active) {
                            out << "POLYOFF " << c << " " << p << " " << s << " " << col << "\n";
                        } else if (pn.active) {
                            out << "POLYSTEP " << c << " " << p << " " << s << " " << col << " "
                                << pn.slice_id << " " << pn.velocity << " " << pn.pitch_ratio << " " << pn.micro_timing << "\n";
                        }
                    }
                }
            }
        }
        return out.str();
    }

    bool save_kit(const std::string& path) const {
        return write_text_atomic(path, serialize_kit_to_string());
    }

    bool save_autosave(bool force = false) {
        const std::string payload = serialize_kit_to_string();
        const size_t h = std::hash<std::string>{}(payload);
        if (!force && h == last_autosave_hash) {
            last_autosave_tp = std::chrono::steady_clock::now();
            return false;
        }
        if (write_text_atomic(autosave_path(), payload)) {
            last_autosave_hash = h;
            last_autosave_tp = std::chrono::steady_clock::now();
            const auto now = std::chrono::system_clock::now();
            const std::time_t tt = std::chrono::system_clock::to_time_t(now);
            char tbuf[24];
            std::strftime(tbuf, sizeof(tbuf), "Autosave %H:%M:%S", std::localtime(&tt));
            autosave_badge = tbuf;
            return true;
        }
        return false;
    }

    void tick_autosave() {
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last_autosave_tp).count() >= 20) {
            save_autosave(false);
        }
    }

    bool load_kit(const std::string& path, bool is_named_project = false) {
        std::ifstream in(path);
        if (!in.is_open()) return false;
        std::string header;
        if (!std::getline(in, header) ||
            (header != "AETHEL_GROOVE_KIT_V1" && header != "AETHEL_GROOVE_KIT_V2")) {
            return false;
        }

        if (master_wasm_rack) {
            with_audio_paused([&]() { master_wasm_rack->clear_stages(); });
        }
        num_channels = kInitialChannels;
        num_patterns = kInitialPatterns;
        for (int p = 0; p < kMaxPatterns; ++p) {
            pattern_meta[p] = PatternMeta{};
        }
        for (int c = 0; c < kMaxChannels; ++c) {
            auto& ch = channels[c];
            ch.custom_name.clear();
            ch.wav_path.clear();
            ch.wav_filename.clear();
            default_channel_rgb(c, ch.accent_rgb);
            ch.track->set_active(c < num_channels);
            unload_wasm_fx(c);
            clear_wasm_fx_rack(c);
            ch.seq->set_clip(nullptr);
            ch.seq->set_active_phrase_id(0);
            ch.seq->set_phrase_density(1.0f);
            ch.seq->set_loop_deck_enabled(false);
            for (size_t pi = 0; pi < audio_core::sequencer::StepSequencer::kMaxPhrases; ++pi) {
                ch.seq->phrase(pi).clear();
            }
            if (ch.synth) {
                with_audio_paused([&]() {
                    ch.synth->unload_wasm_synth();
                    ch.synth->unload_sfz_instrument();
                    ch.synth->set_basic_waveform(ch.synth_waveform);
                    ch.synth->set_engine_mode(SynthEngineMode::NativeMultiOsc);
                });
            }
            ch.mixer_pins = {0, 3};
            ch.track->set_mute(false);
            ch.track->set_solo(false);
            ch.seq->set_note_cols(1);
            ch.ode_lpg->clear_all_automation();
            for (int p = 0; p < kMaxPatterns; ++p) {
                ch.seq->pattern(p).clear();
            }
            for (size_t r = 0; r < kMaxModRoutes; ++r) {
                ch.ode_lpg->route(r).active.store(false, std::memory_order_relaxed);
            }
        }

        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            std::istringstream iss(line);
            std::string tag;
            iss >> tag;
            if (tag == "PROJECT_NAME") {
                std::string pn;
                std::getline(iss >> std::ws, pn);
                if (!is_named_project && !pn.empty()) {
                    active_project_name = pn;
                    std::snprintf(project_save_name, sizeof(project_save_name), "%s", pn.c_str());
                }
            } else if (tag == "PROJECT_PATH") {
                std::string pp;
                std::getline(iss >> std::ws, pp);
                if (!is_named_project && !pp.empty()) {
                    const std::string res = resolve_portable_path(pp, false);
                    if (!res.empty()) active_project_path = res;
                }
            } else if (tag == "MASTER_WASM_RACK") {
                int byp = 0, np = 0;
                if (iss >> byp >> np && master_wasm_rack) {
                    std::vector<float> pvals;
                    for (int p = 0; p < std::clamp(np, 0, WasmFxBridge::kMaxParams); ++p) {
                        float pv = 0.0f;
                        if (iss >> pv) pvals.push_back(pv);
                    }
                    std::string wp_raw;
                    std::getline(iss >> std::ws, wp_raw);
                    const std::string wp = resolve_portable_path(wp_raw, true);
                    if (!wp.empty()) {
                        auto bridge = std::make_shared<WasmFxBridge>();
                        if (bridge->load_plugin(wp, kSampleRate)) {
                            bridge->set_bypassed(byp != 0);
                            const int nset = std::min<int>(bridge->num_params(), static_cast<int>(pvals.size()));
                            for (int p = 0; p < nset; ++p) bridge->set_parameter(static_cast<uint32_t>(p), pvals[static_cast<size_t>(p)]);
                            with_audio_paused([&]() { master_wasm_rack->push_stage(bridge); });
                        }
                    }
                }
            } else if (tag == "BPM") {
                iss >> bpm;
                mixer.clock().set_bpm(bpm);
            } else if (tag == "SWING") {
                iss >> swing;
            } else if (tag == "STEPS") {
                iss >> num_steps;
                num_steps = std::clamp(num_steps, 4, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
            } else if (tag == "TIMESIG") {
                int tn = 4, td = 4, grp = 4;
                if (iss >> tn >> td >> grp) {
                    time_sig_num = std::clamp(tn, 2, 16);
                    time_sig_den = (td == 8 || td == 16) ? td : 4;
                    steps_per_beat = std::clamp(grp, 2, 8);
                }
            } else if (tag == "NUM_CH") {
                int nc = kInitialChannels;
                if (iss >> nc) {
                    num_channels = std::clamp(nc, 1, kMaxChannels);
                    for (int c = 0; c < kMaxChannels; ++c) {
                        channels[c].track->set_active(c < num_channels);
                    }
                }
            } else if (tag == "NUM_PAT") {
                int np = kInitialPatterns;
                if (iss >> np) {
                    num_patterns = std::clamp(np, 1, kMaxPatterns);
                }
            } else if (tag == "COMP") {
                float v = 0.0f;
                iss >> v;
                master_chain->set_comp_amount(v);
            } else if (tag == "LIMITER") {
                int en = 1;
                iss >> en;
                master_chain->set_limiter_enabled(en != 0);
            } else if (tag == "TWOBUS2") {
                int c_ord = 1, inf = 1, ult = 1, byp = 0, cm = 0, cl_en = 1;
                float c_dep = 0.0f, sp = 0.0f, w = 1.0f, bb = 0.0f, bt = 0.0f;
                float csc = 0.0f, ca = 0.0f, cs = 0.5f, cmix = 1.0f;
                float tb = 0.0f, ist = 0.0f, snw = 0.0f, pcd = 0.0f, csoft = 0.0f, trim = 0.0f, morph = 0.0f;
                if (iss >> c_ord >> c_dep >> inf >> ult >> byp >> sp >> w >> bb >> bt
                        >> cm >> csc >> ca >> cs >> cmix >> tb >> ist >> snw >> pcd >> cl_en >> csoft >> trim >> morph) {
                    const auto ct = console_from_order(c_ord);
                    console_type = (ct == audio_core::dsp::ConsoleType::Bypass) ? audio_core::dsp::ConsoleType::Purest : ct;
                    console_depth = std::clamp(c_dep, 0.0f, 1.0f);
                    master_chain->set_infrasonic_enabled(inf != 0);
                    master_chain->set_ultrasonic_enabled(ult != 0);
                    master_chain->set_chain_bypass(byp != 0);
                    master_chain->set_sidepass(sp);
                    master_chain->set_stereo_width(w);
                    master_chain->set_bax_bass_db(bb);
                    master_chain->set_bax_treble_db(bt);
                    master_chain->set_comp_mode(cm == 1 ? TwoBusCompMode::Pressure5 : TwoBusCompMode::ButterComp2);
                    master_chain->set_comp_sc_hpf(csc);
                    master_chain->set_comp_amount(ca);
                    master_chain->set_comp_speed(cs);
                    master_chain->set_comp_mix(cmix);
                    master_chain->set_tube_drive(tb);
                    master_chain->set_interstage_blend(ist);
                    master_chain->set_sinew_amount(snw);
                    master_chain->set_pre_clip_db(pcd);
                    master_chain->set_limiter_enabled(cl_en != 0);
                    master_chain->set_clip_softness(csoft);
                    master_chain->set_output_trim_db(trim);
                    two_bus_morph = std::clamp(morph, 0.0f, 1.0f);
                    two_bus_last_morph_zone = std::clamp(static_cast<int>(std::lround(two_bus_morph * 3.0f)), 0, 3);
                    apply_console_routing();
                }
            } else if (tag == "TWOBUS_SNAP2") {
                int s = -1, c_ord = 1, inf = 1, ult = 1, cm = 0, cl_en = 1;
                TwoBusSnapshot sn{};
                if (iss >> s >> c_ord >> sn.console_depth >> inf >> ult >> sn.sidepass >> sn.width
                        >> sn.bax_bass >> sn.bax_treble >> cm >> sn.comp_sc_hpf
                        >> sn.comp_amt >> sn.comp_speed >> sn.comp_mix
                        >> sn.tube >> sn.interstage >> sn.sinew >> sn.pre_clip_db >> cl_en >> sn.clip_softness >> sn.output_trim_db) {
                    if (s >= 0 && s < kNumTwoBusSnapshots) {
                        const auto ct = console_from_order(c_ord);
                        sn.console_type = (ct == audio_core::dsp::ConsoleType::Bypass) ? audio_core::dsp::ConsoleType::Purest : ct;
                        sn.infrasonic = (inf != 0);
                        sn.ultrasonic = (ult != 0);
                        sn.comp_mode = (cm == 1) ? TwoBusCompMode::Pressure5 : TwoBusCompMode::ButterComp2;
                        sn.clip_enabled = (cl_en != 0);
                        std::string nm;
                        std::getline(iss, nm);
                        if (!nm.empty() && nm[0] == ' ') nm.erase(0, 1);
                        if (!nm.empty()) sn.name = nm;
                        two_bus_snaps[s] = sn;
                    }
                }
            } else if (tag == "TWOBUS") {
                int c_ord = 0, inf = 1, ult = 1, byp = 0, cm = 0, clm = 1;
                float sp = 0.0f, w = 1.0f, bb = 0.0f, bt = 0.0f;
                float ca = 0.0f, cs = 0.5f, cmix = 1.0f;
                float tb = 0.0f, ist = 0.0f, snw = 0.0f, pcd = 0.0f, morph = 0.0f;
                if (iss >> c_ord >> inf >> ult >> byp >> sp >> w >> bb >> bt
                        >> cm >> ca >> cs >> cmix >> tb >> ist >> snw >> pcd >> clm >> morph) {
                    const auto ct = console_from_order(c_ord);
                    console_type = (ct == audio_core::dsp::ConsoleType::Bypass) ? audio_core::dsp::ConsoleType::Purest : ct;
                    console_depth = (ct == audio_core::dsp::ConsoleType::Bypass) ? 0.0f : 0.74f;
                    master_chain->set_infrasonic_enabled(inf != 0);
                    master_chain->set_ultrasonic_enabled(ult != 0);
                    master_chain->set_chain_bypass(byp != 0);
                    master_chain->set_sidepass(sp);
                    master_chain->set_stereo_width(w);
                    master_chain->set_bax_bass_db(bb);
                    master_chain->set_bax_treble_db(bt);
                    master_chain->set_comp_mode(cm == 1 ? TwoBusCompMode::Pressure5 : TwoBusCompMode::ButterComp2);
                    master_chain->set_comp_amount(ca);
                    master_chain->set_comp_speed(cs);
                    master_chain->set_comp_mix(cmix);
                    master_chain->set_tube_drive(tb);
                    master_chain->set_interstage_blend(ist);
                    master_chain->set_sinew_amount(snw);
                    master_chain->set_pre_clip_db(pcd);
                    master_chain->set_clip_mode(static_cast<TwoBusClipMode>(std::clamp(clm, 0, 2)));
                    two_bus_morph = std::clamp(morph, 0.0f, 1.0f);
                    two_bus_last_morph_zone = std::clamp(static_cast<int>(std::lround(two_bus_morph * 3.0f)), 0, 3);
                    apply_console_routing();
                }
            } else if (tag == "TWOBUS_SNAP") {
                int s = -1, c_ord = 0, inf = 1, ult = 1, cm = 0, clm = 1;
                TwoBusSnapshot sn{};
                if (iss >> s >> c_ord >> inf >> ult >> sn.sidepass >> sn.width
                        >> sn.bax_bass >> sn.bax_treble >> cm
                        >> sn.comp_amt >> sn.comp_speed >> sn.comp_mix
                        >> sn.tube >> sn.interstage >> sn.sinew >> sn.pre_clip_db >> clm) {
                    if (s >= 0 && s < kNumTwoBusSnapshots) {
                        const auto ct = console_from_order(c_ord);
                        sn.console_type = (ct == audio_core::dsp::ConsoleType::Bypass) ? audio_core::dsp::ConsoleType::Purest : ct;
                        sn.console_depth = (ct == audio_core::dsp::ConsoleType::Bypass) ? 0.0f : 0.74f;
                        sn.infrasonic = (inf != 0);
                        sn.ultrasonic = (ult != 0);
                        sn.comp_mode = (cm == 1) ? TwoBusCompMode::Pressure5 : TwoBusCompMode::ButterComp2;
                        sn.clip_enabled = (clm != 0);
                        sn.clip_softness = (clm == 2) ? 1.0f : 0.0f;
                        std::string nm;
                        std::getline(iss, nm);
                        if (!nm.empty() && nm[0] == ' ') nm.erase(0, 1);
                        if (!nm.empty()) sn.name = nm;
                        two_bus_snaps[s] = sn;
                    }
                }
            } else if (tag == "SCALE") {
                int r = 9, t = 0;
                if (iss >> r >> t) {
                    scale_root = std::clamp(r, 0, 11);
                    scale_type = std::clamp(t, 0, kNumScaleTypes - 1);
                }
            } else if (tag == "SONG") {
                int sm = 0;
                size_t cnt = 0;
                if (iss >> sm >> cnt) {
                    song_mode = (sm != 0);
                    song_chain.clear();
                    for (size_t i = 0; i < cnt && i < 64; ++i) {
                        int sp = 0;
                        if (iss >> sp) {
                            sp = std::clamp(sp, 0, kMaxPatterns - 1);
                            if (sp >= num_patterns) num_patterns = sp + 1;
                            song_chain.push_back(sp);
                        }
                    }
                    if (song_chain.empty()) song_chain.push_back(0);
                }
            } else if (tag == "CH") {
                int c = 0, kind = 0, wf = 0, ode_m = 0;
                float gain = 0.85f, fc = 2400.0f, drv = 0.25f, mem = 0.45f, pdrv = 0.15f;
                if (iss >> c >> kind >> wf >> gain >> ode_m >> fc >> drv >> mem >> pdrv) {
                    if (c >= 0 && c < kMaxChannels) {
                        if (c >= num_channels) {
                            num_channels = c + 1;
                            channels[c].track->set_active(true);
                        }
                        auto& ch = channels[c];
                        ch.track->set_gain(gain);
                        ch.ode_lpg->set_mode(ode_m);
                        ch.ode_lpg->set_cutoff_hz(fc);
                        ch.ode_lpg->set_drive(drv);
                        ch.ode_lpg->set_memory_depth(mem);
                        ch.ode_lpg->set_purest_drive(pdrv);
                        if (kind == static_cast<int>(ChannelKind::SynthVoice)) {
                            set_synth_waveform(c, static_cast<audio_core::dsp::Waveform>(std::clamp(wf, 0, 3)));
                        } else {
                            ch.kind = ChannelKind::SampleSlot;
                        }
                    }
                }
            } else if (tag == "PAT_COLOR") {
                int p = 0, ci = -1;
                if (iss >> p >> ci && p >= 0 && p < kMaxPatterns) {
                    if (p >= num_patterns) num_patterns = p + 1;
                    pattern_meta[p].color_idx = (ci >= 0 && ci < kNumCadColors) ? ci : -1;
                }
            } else if (tag == "PAT_NAME") {
                int p = 0;
                if (iss >> p && p >= 0 && p < kMaxPatterns) {
                    if (p >= num_patterns) num_patterns = p + 1;
                    std::string nm;
                    std::getline(iss >> std::ws, nm);
                    pattern_meta[p].name = sanitize_single_line(nm);
                }
            } else if (tag == "PAT_SEC") {
                int p = 0;
                if (iss >> p && p >= 0 && p < kMaxPatterns) {
                    if (p >= num_patterns) num_patterns = p + 1;
                    std::string sec;
                    std::getline(iss >> std::ws, sec);
                    pattern_meta[p].section = sanitize_single_line(sec);
                }
            } else if (tag == "CH_COLOR") {
                int c = 0;
                float r = 0.12f, g = 0.38f, b = 0.85f;
                if (iss >> c >> r >> g >> b && c >= 0 && c < kMaxChannels) {
                    channels[c].accent_rgb[0] = std::clamp(r, 0.0f, 1.0f);
                    channels[c].accent_rgb[1] = std::clamp(g, 0.0f, 1.0f);
                    channels[c].accent_rgb[2] = std::clamp(b, 0.0f, 1.0f);
                }
            } else if (tag == "CH_NAME") {
                int c = 0;
                if (iss >> c && c >= 0 && c < kMaxChannels) {
                    std::string nm;
                    std::getline(iss >> std::ws, nm);
                    channels[c].custom_name = sanitize_single_line(nm);
                }
            } else if (tag == "PAN") {
                int c = 0;
                float p = 0.0f;
                if (iss >> c >> p && c >= 0 && c < kMaxChannels) {
                    channels[c].track->set_pan(p);
                }
            } else if (tag == "MUTE") {
                int c = 0, m = 0;
                if (iss >> c >> m && c >= 0 && c < kMaxChannels) {
                    channels[c].track->set_mute(m != 0);
                }
            } else if (tag == "SOLO") {
                int c = 0, sl = 0;
                if (iss >> c >> sl && c >= 0 && c < kMaxChannels) {
                    channels[c].track->set_solo(sl != 0);
                }
            } else if (tag == "CH_COLS") {
                int c = 0, cols = 1;
                if (iss >> c >> cols && c >= 0 && c < kMaxChannels) {
                    channels[c].seq->set_note_cols(static_cast<uint8_t>(std::clamp(cols, 1, static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols))));
                }
            } else if (tag == "PAT_ALIAS") {
                int c = 0, p = 0, src = -1;
                if (iss >> c >> p >> src && c >= 0 && c < kMaxChannels && p >= 0 && p < kMaxPatterns && src >= 0 && src < kMaxPatterns) {
                    channels[c].seq->set_pattern_alias(static_cast<size_t>(p), src);
                }
            } else if (tag == "POLYOFF") {
                int c = 0, p = 0, s = 0, col = 1;
                if (iss >> c >> p >> s >> col && c >= 0 && c < kMaxChannels && p >= 0 && p < kMaxPatterns && s >= 0 && s < 64 && col >= 1 && col < static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols)) {
                    channels[c].seq->pattern(p).set_note_off_col(static_cast<size_t>(s), static_cast<size_t>(col));
                }
            } else if (tag == "POLYSTEP") {
                int c = 0, p = 0, s = 0, col = 1;
                uint32_t sl = 0;
                float vel = 0.9f, pr = 1.0f, mt = 0.0f;
                if (iss >> c >> p >> s >> col >> sl >> vel >> pr >> mt && c >= 0 && c < kMaxChannels && p >= 0 && p < kMaxPatterns && s >= 0 && s < 64 && col >= 1 && col < static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols)) {
                    channels[c].seq->pattern(p).set_note_col(static_cast<size_t>(s), static_cast<size_t>(col), sl, vel, pr, mt);
                }
            } else if (tag == "ENV1") {
                int c = 0, en = 0;
                float a = 2.0f, d = 180.0f, s = 0.55f, r = 140.0f;
                if (iss >> c >> en >> a >> d >> s >> r && c >= 0 && c < kMaxChannels) {
                    channels[c].seq->set_amp_env_enabled(en != 0);
                    channels[c].seq->set_amp_adsr(a, d, s, r);
                }
            } else if (tag == "MSEGA" || tag == "MSEGB" || tag == "MSEGA2" || tag == "MSEGB2") {
                const bool is_v2 = (tag == "MSEGA2" || tag == "MSEGB2");
                const bool is_a  = (tag == "MSEGA"  || tag == "MSEGA2");
                int c = 0, sync = 0, div = 3, loop = 0, bip = 0, n = 0;
                float len = 240.0f, crv = 0.0f;
                if (iss >> c >> len >> sync >> div >> crv >> loop >> bip >> n && c >= 0 && c < kMaxChannels) {
                    MsegData& m = is_a ? channels[c].ode_lpg->env_a() : channels[c].ode_lpg->env_b();
                    m.length_ms.store(len, std::memory_order_relaxed);
                    m.sync.store(sync != 0, std::memory_order_relaxed);
                    m.sync_div_idx.store(std::clamp(div, 0, kNumSyncDivs - 1), std::memory_order_relaxed);
                    m.curve.store(crv, std::memory_order_relaxed);
                    m.loop.store(loop != 0, std::memory_order_relaxed);
                    m.bipolar.store(bip != 0, std::memory_order_relaxed);
                    m.clear_all_handles();
                    const int cn = std::clamp(n, 2, kMaxMsegPoints);
                    for (int i = 0; i < cn; ++i) {
                        float x = 0.0f, y = 0.0f;
                        if (is_v2) {
                            float idx = 0.0f, idy = 0.0f, odx = 0.0f, ody = 0.0f;
                            int nt = 0;
                            if (iss >> x >> y >> idx >> idy >> odx >> ody >> nt) {
                                m.px[i].store(std::clamp(x, 0.0f, 1.0f), std::memory_order_relaxed);
                                m.py[i].store(std::clamp(y, 0.0f, 1.0f), std::memory_order_relaxed);
                                m.in_dx[i].store(std::min(0.0f, idx), std::memory_order_relaxed);
                                m.in_dy[i].store(idy, std::memory_order_relaxed);
                                m.out_dx[i].store(std::max(0.0f, odx), std::memory_order_relaxed);
                                m.out_dy[i].store(ody, std::memory_order_relaxed);
                                m.node_type[i].store(std::clamp(nt, 0, 2), std::memory_order_relaxed);
                            }
                        } else if (iss >> x >> y) {
                            m.px[i].store(std::clamp(x, 0.0f, 1.0f), std::memory_order_relaxed);
                            m.py[i].store(std::clamp(y, 0.0f, 1.0f), std::memory_order_relaxed);
                        }
                    }
                    m.num_pts.store(cn, std::memory_order_release);
                }
            } else if (tag == "MSEG_AUTO") {
                // Legacy tag from earlier prototype: ignored cleanly
            } else if (tag == "AUTOLANE") {
                int c = 0, pat_i = 0, ap = 0, n = 0;
                if (iss >> c >> pat_i >> ap >> n && c >= 0 && c < kMaxChannels &&
                    pat_i >= 0 && pat_i < kNumAutoPatterns && ap >= 0 && ap < kNumAutoParams) {
                    auto& lane = channels[c].ode_lpg->auto_lane(pat_i, ap);
                    auto& m = lane.mseg;
                    m.clear_all_handles();
                    const int cn = std::clamp(n, 2, kMaxMsegPoints);
                    for (int i = 0; i < cn; ++i) {
                        float x = 0.0f, y = 0.5f, idx = 0.0f, idy = 0.0f, odx = 0.0f, ody = 0.0f;
                        int nt = 0;
                        if (iss >> x >> y >> idx >> idy >> odx >> ody >> nt) {
                            m.px[i].store(std::clamp(x, 0.0f, 1.0f), std::memory_order_relaxed);
                            m.py[i].store(std::clamp(y, 0.0f, 1.0f), std::memory_order_relaxed);
                            m.in_dx[i].store(std::min(0.0f, idx), std::memory_order_relaxed);
                            m.in_dy[i].store(idy, std::memory_order_relaxed);
                            m.out_dx[i].store(std::max(0.0f, odx), std::memory_order_relaxed);
                            m.out_dy[i].store(ody, std::memory_order_relaxed);
                            m.node_type[i].store(std::clamp(nt, 0, 2), std::memory_order_relaxed);
                        }
                    }
                    m.num_pts.store(cn, std::memory_order_release);
                    lane.enabled.store(true, std::memory_order_release);
                }
            } else if (tag == "MIXPIN") {
                int c = 0, p0 = 0, p1 = 3;
                if (iss >> c >> p0 >> p1 && c >= 0 && c < kMaxChannels) {
                    channels[c].mixer_pins[0] = (p0 == -1 || is_pinnable_dst(p0)) ? p0 : 0;
                    channels[c].mixer_pins[1] = (p1 == -1 || is_pinnable_dst(p1)) ? p1 : 3;
                }
            } else if (tag == "LFO1V2") {
                int c = 0, wf = 0, sync = 1, div = 6, bip = 1, rst = 0;
                float hz = 1.5f, mrph = 0.0f;
                if (iss >> c >> wf >> hz >> sync >> div >> mrph >> bip >> rst && c >= 0 && c < kMaxChannels) {
                    channels[c].ode_lpg->set_lfo1(wf, hz, sync != 0, div, mrph, bip != 0, rst != 0);
                }
            } else if (tag == "CHAOS") {
                int c = 0, div = 2, bip = 1;
                float lk = 0.75f, sl = 35.0f;
                if (iss >> c >> div >> lk >> sl >> bip && c >= 0 && c < kMaxChannels) {
                    channels[c].ode_lpg->set_chaos(div, lk, sl, bip != 0);
                }
            } else if (tag == "MOD") {
                int c = 0, r = 0, src = 0, dst = 0, op = 0;
                float dep = 0.0f;
                if (iss >> c >> r >> src >> dst >> dep && c >= 0 && c < kMaxChannels && r >= 0 && r < kMaxModRoutes) {
                    iss >> op;
                    channels[c].ode_lpg->set_route(static_cast<size_t>(r), true, src, dst, dep, op);
                }
            } else if (tag == "WASMFX") {
                int c = 0, byp = 0, np = 0;
                if (iss >> c >> byp >> np && c >= 0 && c < kMaxChannels) {
                    std::vector<float> pvals;
                    for (int p = 0; p < std::clamp(np, 0, WasmFxBridge::kMaxParams); ++p) {
                        float pv = 0.0f;
                        if (iss >> pv) pvals.push_back(pv);
                    }
                    std::string wp_raw;
                    std::getline(iss >> std::ws, wp_raw);
                    const std::string wp = resolve_portable_path(wp_raw, true);
                    if (!wp.empty() && load_wasm_fx(c, wp) && channels[c].wasm_fx) {
                        channels[c].wasm_fx->set_bypassed(byp != 0);
                        for (size_t p = 0; p < pvals.size(); ++p) {
                            channels[c].wasm_fx->set_parameter(static_cast<uint32_t>(p), pvals[p]);
                        }
                    }
                }
            } else if (tag == "WASMFX_RACK") {
                int c = 0, byp = 0, np = 0;
                if (iss >> c >> byp >> np && c >= 0 && c < kMaxChannels) {
                    std::vector<float> pvals;
                    for (int p = 0; p < std::clamp(np, 0, WasmFxBridge::kMaxParams); ++p) {
                        float pv = 0.0f;
                        if (iss >> pv) pvals.push_back(pv);
                    }
                    std::string wp_raw;
                    std::getline(iss >> std::ws, wp_raw);
                    const std::string wp = resolve_portable_path(wp_raw, true);
                    if (!wp.empty()) {
                        add_wasm_fx_rack_stage(c, wp, pvals, byp != 0);
                    }
                }
            } else if (tag == "SYNTH") {
                int c = 0, em = 0, w1 = 1, o1 = 0, w2 = 0, s2 = 0, hs = 0, so = 1, ssq = 0, vm = 0, uv = 1;
                float sh1 = 0.5f, f2 = 0.0f, m2 = 0.0f, fm = 0.0f, sl = 0.0f, nl = 0.0f, gl = 0.0f, ud = 0.25f, sw = 0.65f, md = 120.0f, pe = 0.0f, fe = 0.0f;
                if (iss >> c >> em >> w1 >> o1 >> sh1 >> w2 >> s2 >> f2 >> m2 >> fm >> hs
                        >> sl >> so >> ssq >> nl >> vm >> gl >> uv >> ud >> sw >> md >> pe >> fe &&
                    c >= 0 && c < kMaxChannels && channels[c].synth) {
                    auto& sy = *channels[c].synth;
                    sy.osc1_wave.store(std::clamp(w1, 0, kNumOsc1Waves - 1), std::memory_order_relaxed);
                    sy.osc1_oct.store(std::clamp(o1, -2, 2), std::memory_order_relaxed);
                    sy.osc1_shape.store(std::clamp(sh1, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.osc2_wave.store(std::clamp(w2, 0, kNumOsc2Waves - 1), std::memory_order_relaxed);
                    sy.osc2_semi.store(std::clamp(s2, -24, 24), std::memory_order_relaxed);
                    sy.osc2_fine.store(std::clamp(f2, -50.0f, 50.0f), std::memory_order_relaxed);
                    sy.osc2_mix.store(std::clamp(m2, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.fm_amount.store(std::clamp(fm, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.hard_sync.store(hs != 0, std::memory_order_relaxed);
                    sy.sub_level.store(std::clamp(sl, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.sub_oct.store(std::clamp(so, 1, 2), std::memory_order_relaxed);
                    sy.sub_square.store(ssq != 0, std::memory_order_relaxed);
                    sy.noise_level.store(std::clamp(nl, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.voice_mode.store(std::clamp(vm, 0, 2), std::memory_order_relaxed);
                    sy.glide_ms.store(std::clamp(gl, 0.0f, 500.0f), std::memory_order_relaxed);
                    sy.unison_voices.store(std::clamp(uv, 1, ChannelSynthEngine::kMaxUnison), std::memory_order_relaxed);
                    sy.unison_detune.store(std::clamp(ud, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.stereo_width.store(std::clamp(sw, 0.0f, 1.0f), std::memory_order_relaxed);
                    sy.mod_env_decay_ms.store(std::clamp(md, 8.0f, 1500.0f), std::memory_order_relaxed);
                    sy.pitch_env_semi.store(std::clamp(pe, -24.0f, 24.0f), std::memory_order_relaxed);
                    sy.fm_env_amt.store(std::clamp(fe, 0.0f, 1.0f), std::memory_order_relaxed);
                    if (w1 >= 0 && w1 <= 3) channels[c].synth_waveform = static_cast<audio_core::dsp::Waveform>(w1);
                    sy.set_engine_mode(em == 2 ? SynthEngineMode::SfzInstrument
                                     : (em == 1 ? SynthEngineMode::WasmSynth : SynthEngineMode::NativeMultiOsc));
                }
            } else if (tag == "SFZ") {
                int c = 0, active_sfz = 1, nm = 0;
                if (iss >> c >> active_sfz >> nm && c >= 0 && c < kMaxChannels && channels[c].synth) {
                    std::vector<std::pair<int, float>> ccs;
                    for (int m = 0; m < std::clamp(nm, 0, 16); ++m) {
                        int ccn = 0; float ccv = 0.0f;
                        if (iss >> ccn >> ccv) ccs.emplace_back(ccn, ccv);
                    }
                    std::string sp_raw;
                    std::getline(iss >> std::ws, sp_raw);
                    const std::string sp = resolve_portable_path(sp_raw, false);
                    if (!sp.empty() && load_sfz_into_channel(c, sp, false)) {
                        for (const auto& [ccn, ccv] : ccs) {
                            channels[c].synth->set_sfz_cc_base(ccn, ccv);
                        }
                        if (!active_sfz) {
                            channels[c].synth->set_engine_mode(SynthEngineMode::NativeMultiOsc);
                        }
                    }
                }
            } else if (tag == "SFZ_OUT") {
                int c = 0, ri = 0, ob = 0;
                if (iss >> c >> ri >> ob && c >= 0 && c < kMaxChannels && channels[c].synth) {
                    if (auto inst = channels[c].synth->sfz().instrument(); inst && ri >= 0 && static_cast<size_t>(ri) < inst->regions.size()) {
                        inst->regions[static_cast<size_t>(ri)].output = std::clamp(ob, 0, 4);
                    }
                }
            } else if (tag == "SFZ_FX") {
                int c = 0, ci = 0, byp = 0, mut = 0, fm = 0;
                float cut = 4500.0f, r = 0.75f, drv = 0.0f, gn = 1.0f, pn = 0.0f;
                std::string cn;
                if (iss >> c >> ci >> byp >> mut >> fm >> cut >> r >> drv >> gn >> pn &&
                    c >= 0 && c < kMaxChannels && channels[c].synth && ci >= 0 && ci < kNumSfzFxChains) {
                    std::getline(iss >> std::ws, cn);
                    auto& chn = channels[c].synth->sfz_chain(ci);
                    chn.bypass.store(byp != 0, std::memory_order_relaxed);
                    chn.muted.store(mut != 0, std::memory_order_relaxed);
                    chn.filter_mode.store(std::clamp(fm, 0, 3), std::memory_order_relaxed);
                    chn.cutoff_hz.store(std::clamp(cut, 40.0f, 18000.0f), std::memory_order_relaxed);
                    chn.res.store(std::clamp(r, 0.5f, 6.0f), std::memory_order_relaxed);
                    chn.drive.store(std::clamp(drv, 0.0f, 1.0f), std::memory_order_relaxed);
                    chn.gain.store(std::clamp(gn, 0.0f, 1.5f), std::memory_order_relaxed);
                    chn.pan.store(std::clamp(pn, -1.0f, 1.0f), std::memory_order_relaxed);
                    if (!cn.empty()) {
                        for (char& x : cn) if (x == '_') x = ' ';
                        chn.set_name(cn.c_str());
                    }
                }
            } else if (tag == "SFZ_FX_WASM") {
                int c = 0, ci = 0, byp = 0, np = 0;
                if (iss >> c >> ci >> byp >> np && c >= 0 && c < kMaxChannels && channels[c].synth &&
                    ci >= 0 && ci < kNumSfzFxChains) {
                    std::vector<float> pvals;
                    for (int p = 0; p < std::clamp(np, 0, WasmFxBridge::kMaxParams); ++p) {
                        float pv = 0.0f;
                        if (iss >> pv) pvals.push_back(pv);
                    }
                    std::string wp_raw;
                    std::getline(iss >> std::ws, wp_raw);
                    const std::string wp = resolve_portable_path(wp_raw, true);
                    if (!wp.empty() && load_sfz_chain_wasm(c, ci, wp)) {
                        auto& chn = channels[c].synth->sfz_chain(ci);
                        if (chn.wasm_fx) {
                            chn.wasm_fx->set_bypassed(byp != 0);
                            for (size_t p = 0; p < pvals.size(); ++p) {
                                chn.wasm_fx->set_parameter(static_cast<uint32_t>(p), pvals[p]);
                            }
                        }
                    }
                }
            } else if (tag == "ENV_TRIG") {
                int c = 0, ba = -1, bb = -1;
                if (iss >> c >> ba >> bb && c >= 0 && c < kMaxChannels && channels[c].ode_lpg) {
                    channels[c].ode_lpg->set_env_a_trig_bus(ba);
                    channels[c].ode_lpg->set_env_b_trig_bus(bb);
                }
            } else if (tag == "WASMSYNTH") {
                int c = 0, active_wasm = 1, np = 0;
                if (iss >> c >> active_wasm >> np && c >= 0 && c < kMaxChannels && channels[c].synth) {
                    std::vector<float> pvals;
                    for (int p = 0; p < std::clamp(np, 0, ChannelSynthEngine::kMaxWasmParams); ++p) {
                        float pv = 0.0f;
                        if (iss >> pv) pvals.push_back(pv);
                    }
                    std::string wp_raw;
                    std::getline(iss >> std::ws, wp_raw);
                    const std::string wp = resolve_portable_path(wp_raw, true);
                    if (!wp.empty() && load_wasm_synth(c, wp)) {
                        for (size_t p = 0; p < pvals.size(); ++p) {
                            channels[c].synth->set_wasm_param(static_cast<int>(p), pvals[p]);
                        }
                        if (!active_wasm) {
                            channels[c].synth->set_engine_mode(SynthEngineMode::NativeMultiOsc);
                        }
                    }
                }
            } else if (tag == "WAV") {
                int c = 0;
                iss >> c;
                std::string wav_raw;
                std::getline(iss >> std::ws, wav_raw);
                const std::string wav_p = resolve_portable_path(wav_raw, false);
                if (c >= 0 && c < kMaxChannels && !wav_p.empty()) {
                    load_sample_into_channel(c, wav_p);
                }
            } else if (tag == "SLICE_CFG") {
                int c = 0, pt = 0, lp = 0, vm = 1;
                float bsb = 0.0f;
                if (iss >> c >> bsb >> pt >> lp >> vm && c >= 0 && c < kMaxChannels) {
                    channels[c].seq->set_beat_sync_bars(bsb);
                    channels[c].seq->set_slice_play_through(pt != 0);
                    channels[c].seq->set_loop_clip(lp != 0);
                    channels[c].seq->set_voice_mode(vm == 0 ? audio_core::sequencer::VoiceMode::Monophonic
                                                            : audio_core::sequencer::VoiceMode::Polyphonic);
                }
            } else if (tag == "SAMPLE_REGION") {
                int c = 0, lm = 0, st = 0, ct = 0;
                uint32_t sf = 0, ef = 0, ls = 0, le = 0;
                if (iss >> c >> sf >> ef >> lm >> ls >> le >> st >> ct && c >= 0 && c < kMaxChannels) {
                    sample_set_region(c, sf, ef);
                    channels[c].seq->set_loop_mode(static_cast<audio_core::sequencer::LoopMode>(std::clamp(lm, 0, 2)));
                    sample_set_loop_region(c, ls, le);
                    sample_set_tune(c, st, ct);
                }
            } else if (tag == "SAMPLE_BPM") {
                int c = 0, sync_on = 0, ks = 1, wm = 0;
                float sbpm = 120.0f, lxf = 6.0f;
                if (iss >> c >> sbpm >> sync_on >> ks && c >= 0 && c < kMaxChannels) {
                    sample_set_base_bpm(c, sbpm);
                    sample_set_bpm_sync(c, sync_on != 0);
                    channels[c].sample_keys_as_slices = (ks != 0);
                    if (iss >> wm) {
                        channels[c].seq->set_warp_mode(wm == 1
                            ? audio_core::sequencer::WarpMode::WsolaStretch
                            : audio_core::sequencer::WarpMode::Repitch);
                    }
                    if (iss >> lxf) {
                        channels[c].seq->set_loop_crossfade_ms(lxf);
                    }
                }
            } else if (tag == "SLICES") {
                int c = 0;
                size_t cnt = 0;
                if (iss >> c >> cnt && c >= 0 && c < kMaxChannels && channels[c].seq->clip()) {
                    auto clip = channels[c].seq->clip();
                    std::vector<audio_core::sampling::AudioSlice> loaded;
                    for (size_t k = 0; k < cnt && k < 64; ++k) {
                        uint32_t sf = 0, ef = 0;
                        float g = 1.0f;
                        int chk = 0;
                        if (iss >> sf >> ef >> g >> chk) {
                            sf = std::min(sf, clip->num_frames());
                            ef = std::clamp(ef, sf, clip->num_frames());
                            loaded.push_back({static_cast<uint32_t>(k), sf, ef, std::clamp(g, 0.0f, 2.0f),
                                              static_cast<uint8_t>(std::clamp(chk, 0, 15))});
                        }
                    }
                    if (!loaded.empty()) {
                        clip->slices() = std::move(loaded);
                        channels[c].slice_bands.assign(clip->slices().size(), 0);
                    }
                }
            } else if (tag == "PHRASE_ACT") {
                int c = 0, pid = 0;
                if (iss >> c >> pid && c >= 0 && c < kMaxChannels) {
                    channels[c].seq->set_active_phrase_id(static_cast<uint8_t>(std::clamp(pid, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases))));
                }
            } else if (tag == "PHRASE") {
                int c = 0, pi = 0, nl = 16, lpb = 4, ncols = 1, lp = 1, md = 0;
                float sw = 0.0f, gt = 0.85f;
                if (iss >> c >> pi >> nl >> lpb >> ncols >> lp >> sw >> gt >> md &&
                    c >= 0 && c < kMaxChannels && pi >= 0 && pi < static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases)) {
                    auto& ph = channels[c].seq->phrase(static_cast<size_t>(pi));
                    ph.clear();
                    ph.num_lines = static_cast<uint32_t>(std::clamp(nl, 1, static_cast<int>(audio_core::sequencer::RtPhrase::kMaxLines)));
                    ph.lpb = static_cast<uint8_t>(std::clamp(lpb, 1, 16));
                    ph.num_cols = static_cast<uint8_t>(std::clamp(ncols, 1, 4));
                    ph.loop = (lp != 0);
                    ph.swing = std::clamp(sw, 0.0f, 1.0f);
                    ph.gate = std::clamp(gt, 0.05f, 1.0f);
                    ph.mode = static_cast<audio_core::sequencer::PhraseMode>(std::clamp(md, 0, 6));
                    std::string nm;
                    std::getline(iss >> std::ws, nm);
                    if (!nm.empty()) ph.set_name(sanitize_single_line(nm).c_str());
                }
            } else if (tag == "PHRASE_NOTE") {
                int c = 0, pi = 0, li = 0, ci = 0, is_off = 0, is_sl = 0, val = 0, prb = 100, rat = 1, rev = 0;
                float vel = 0.9f, dly = 0.0f, cut = 20000.0f;
                if (iss >> c >> pi >> li >> ci >> is_off >> is_sl >> val >> vel >> prb >> rat >> rev >> dly >> cut &&
                    c >= 0 && c < kMaxChannels && pi >= 0 && pi < static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases)) {
                    auto& ph = channels[c].seq->phrase(static_cast<size_t>(pi));
                    if (is_off) ph.set_off(static_cast<uint32_t>(li), static_cast<size_t>(ci));
                    else if (is_sl) ph.set_slice(static_cast<uint32_t>(li), static_cast<size_t>(ci), static_cast<uint16_t>(std::max(0, val)),
                                                 vel, static_cast<uint8_t>(std::clamp(prb, 0, 100)), static_cast<uint8_t>(std::clamp(rat, 1, 8)), rev != 0, dly, cut);
                    else ph.set_note(static_cast<uint32_t>(li), static_cast<size_t>(ci), static_cast<int8_t>(std::clamp(val, -36, 36)),
                                     vel, static_cast<uint8_t>(std::clamp(prb, 0, 100)), static_cast<uint8_t>(std::clamp(rat, 1, 8)), rev != 0, dly, cut);
                }
            } else if (tag == "LOOPDECK") {
                int c = 0, en = 0, ns = 8, tr = 0;
                float bars = 4.0f, slip = 0.0f;
                if (iss >> c >> en >> bars >> ns >> tr >> slip && c >= 0 && c < kMaxChannels) {
                    auto& ld = channels[c].seq->loop_deck();
                    ld.reset_linear(static_cast<uint8_t>(std::clamp(ns, 1, static_cast<int>(audio_core::sequencer::LoopDeckConfig::kMaxSlots))));
                    ld.loop_bars = std::clamp(bars, 0.25f, 64.0f);
                    ld.use_clip_transients = (tr != 0);
                    ld.slip_beats = std::clamp(slip, -32.0f, 32.0f);
                    channels[c].seq->set_loop_deck_enabled(en != 0);
                }
            } else if (tag == "LD_SLOT") {
                int c = 0, si = 0, src = 0, mut = 0, rev = 0, pit = 0, stut = 1;
                float gn = 1.0f, cut = 20000.0f;
                if (iss >> c >> si >> src >> mut >> rev >> pit >> gn >> stut >> cut &&
                    c >= 0 && c < kMaxChannels && si >= 0 && si < static_cast<int>(audio_core::sequencer::LoopDeckConfig::kMaxSlots)) {
                    auto& sl = channels[c].seq->loop_deck().slots[static_cast<size_t>(si)];
                    sl.source_slice = static_cast<uint8_t>(std::clamp(src, 0, static_cast<int>(audio_core::sequencer::LoopDeckConfig::kMaxSlots) - 1));
                    sl.muted = (mut != 0);
                    sl.reverse = (rev != 0);
                    sl.pitch_semi = static_cast<int8_t>(std::clamp(pit, -12, 12));
                    sl.gain = std::clamp(gn, 0.0f, 1.5f);
                    sl.stutter = static_cast<uint8_t>(std::clamp(stut, 1, 4));
                    sl.filter_cutoff = std::clamp(cut, 120.0f, 20000.0f);
                }
            } else if (tag == "OFF") {
                int c = 0, p = 0, s = 0;
                if (iss >> c >> p >> s && c >= 0 && c < kMaxChannels && p >= 0 && p < kMaxPatterns && s >= 0 && s < 64) {
                    if (p >= num_patterns) num_patterns = p + 1;
                    channels[c].seq->pattern(p).set_note_off(static_cast<size_t>(s));
                }
            } else if (tag == "STEP") {
                int c = 0, p = 0, s = 0, prob = 100, rev = 0, rat = 1, pid = 0;
                uint32_t slice = 0;
                float vel = 1.0f, pitch = 1.0f, fc = 20000.0f, dec = 0.0f, rdec = 1.0f, mt = 0.0f;
                if (iss >> c >> p >> s >> slice >> vel >> pitch >> prob >> rev >> fc >> dec >> rat >> rdec >> mt) {
                    if (!(iss >> pid)) pid = 0;
                    if (c >= 0 && c < kMaxChannels && p >= 0 && p < kMaxPatterns && s >= 0 && s < 64) {
                        if (p >= num_patterns) num_patterns = p + 1;
                        channels[c].seq->pattern(p).set_step(
                            static_cast<size_t>(s), slice, vel, pitch,
                            static_cast<uint8_t>(std::clamp(prob, 0, 100)), rev != 0,
                            0.0f, mt, 0.0f, 0, fc, 0.707f, audio_core::dsp::FilterType::Lowpass,
                            dec, 0.0f, 0.0f, 0.0f,
                            static_cast<uint8_t>(std::clamp(rat, 1, 8)), rdec);
                        if (pid == 255 || (pid >= 0 && pid <= static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases))) {
                            channels[c].seq->pattern(p).steps[static_cast<size_t>(s)].phrase_id = static_cast<uint8_t>(pid);
                        }
                    }
                }
            }
        }
        selected_ch = std::clamp(selected_ch, 0, num_channels - 1);
        tracker_ch = std::clamp(tracker_ch, 0, num_channels - 1);
        sync_pattern_meta();
        return true;
    }
};

} // namespace aethel_groove

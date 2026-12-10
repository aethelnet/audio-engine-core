#pragma once

#include "audio_core/sampling/audio_clip.hpp"
#include "audio_core/sampling/wsola_streamer.hpp"
#include "audio_core/clock/timeline_clock.hpp"
#include "audio_core/types.hpp"
#include "audio_core/ring_buffer.hpp"
#include "audio_core/analysis/transient_detector.hpp"
#include "audio_core/dsp/biquad_filter.hpp"
#include "audio_core/dsp/oscillator.hpp"

#include <array>
#include <vector>
#include <atomic>
#include <memory>
#include <cmath>
#include <algorithm>
#include <cstdint>

namespace audio_core::sequencer {

enum class StepSubdivision : uint8_t {
    Eighth = 0,        // 2 steps per beat
    Sixteenth,         // 4 steps per beat (default)
    ThirtySecond,      // 8 steps per beat
    EighthTriplet,     // 3 steps per beat
    SixteenthTriplet,  // 6 steps per beat
    Quarter            // 1 step per beat (1/4)
};

enum class PlayDirection : uint8_t {
    Forward = 0,       // 0 -> N-1
    Reverse = 1,       // N-1 -> 0
    Alternating = 2,   // Ping-pong 0 -> N-1 -> 1 -> 0 ...
    Random = 3         // Deterministic pseudo-random step per tick
};

enum class PatternSwitchMode : uint8_t {
    Immediate = 0,     // Switch pattern instantly mid-bar / mid-beat
    BeatQuantized,     // Switch at next beat boundary
    BarQuantized       // Switch at next bar downbeat (default)
};

enum class VoiceMode : uint8_t {
    Monophonic = 0,    // Classic monophonic choke: every trigger chokes previous voice
    Polyphonic         // Polyphonic mode: voices ring out up to 16 voices, honoring choke groups (1..15)
};

enum class LoopMode : uint8_t {
    Off = 0,           // One-shot playback from start to end
    Forward = 1,       // Play attack from start, then wrap cleanly inside [loop_start .. loop_end]
    PingPong = 2       // Play attack from start, then bounce smoothly back & forth inside [loop_start .. loop_end]
};

enum class WarpMode : uint8_t {
    Repitch = 0,       // Classic tape / vinyl vari-speed (faster = higher pitch)
    WsolaStretch = 1   // Real-time pitch-preserving WSOLA time-stretching (decoupled pitch & tempo!)
};

struct StepTrigger {
    bool active{false};
    bool note_off{false};      // Explicit Renoise OFF / FL Sustain-End release trigger
    uint32_t slice_id{0};
    float velocity{1.0f};      // [0.0f, 1.0f]
    float pitch_ratio{1.0f};   // 1.0 = normal, 0.5 = octave down, 2.0 = octave up
    uint8_t probability{100};  // [0..100%]
    bool reverse{false};
    float pan{0.0f};           // [-1.0f (hard L) .. +1.0f (hard R)], 0.0f = Center
    float micro_timing{0.0f};  // [-0.5f .. +0.5f] sub-step offset fraction (negative = early/rush, positive = late/drag)
    float quantize_pct{0.0f};  // [0.0f .. 1.0f] (0.0 = full human groove / keep micro_timing, 1.0 = hard grid snap)

    // Polyphonic Choke Groups (Exclusion Groups)
    uint8_t choke_group{0};    // 0 = polyphonic / no choke, 1..15 = exclusive choke group

    // Per-Step Parameter Locks & Modulation (Elektron / Bitwig style)
    float filter_cutoff{20000.0f}; // [20.0f .. 20000.0f] Hz (20000 = wide open / bypass)
    float filter_res{0.707f};      // Q factor [0.1f .. 10.0f]
    dsp::FilterType filter_type{dsp::FilterType::Lowpass};
    float decay_ms{0.0f};          // 0.0 = full slice duration, >0 = envelope decay length in ms
    float drive{0.0f};             // [0.0 .. 1.0] soft saturation drive
    float send_a{0.0f};            // [0.0 .. 1.0] Aux Send A (Reverb)
    float send_b{0.0f};            // [0.0 .. 1.0] Aux Send B (Delay)

    // Sub-Step Ratcheting (Trap Rolls, Glitch Bursts, Trills)
    uint8_t ratchet_count{1};      // [1..8] 1 = single trigger, 2..8 = subdivide step into N rapid burst sub-triggers
    float ratchet_decay{1.0f};     // [0.1f .. 2.0f] velocity multiplier per ratchet sub-burst (1.0 = flat, <1.0 = decay, >1.0 = ramp)
};

struct Pattern {
    static constexpr size_t kMaxSteps = 64;
    uint32_t num_steps{16};
    StepSubdivision subdivision{StepSubdivision::Sixteenth};
    PlayDirection direction{PlayDirection::Forward};
    float swing{0.0f};         // [0.0f .. 1.0f] (0.0 = straight, 0.5 = 66.7% triplet, 1.0 = 75% dotted shuffle)
    float gate{1.0f};          // [0.05f .. 1.0f] (>= 0.985f = full/legato default, < 0.985f = auto note-off at gate*step_dur)
    std::string name{"Pattern"};
    std::array<StepTrigger, kMaxSteps> steps{};

    void clear() noexcept {
        for (auto& s : steps) {
            s = StepTrigger{};
        }
    }

    void set_step(size_t idx, uint32_t slice_id, float velocity = 1.0f,
                  float pitch_ratio = 1.0f, uint8_t prob = 100, bool reverse = false,
                  float pan = 0.0f, float micro_timing = 0.0f, float quantize_pct = 0.0f,
                  uint8_t choke_group = 0, float cutoff = 20000.0f, float res = 0.707f,
                  dsp::FilterType ftype = dsp::FilterType::Lowpass,
                  float decay_ms = 0.0f, float drive = 0.0f,
                  float send_a = 0.0f, float send_b = 0.0f,
                  uint8_t ratchet_count = 1, float ratchet_decay = 1.0f) noexcept {
        if (idx < kMaxSteps) {
            steps[idx] = StepTrigger{
                .active = true,
                .note_off = false,
                .slice_id = slice_id,
                .velocity = std::clamp(velocity, 0.0f, 1.0f),
                .pitch_ratio = std::clamp(pitch_ratio, 0.0625f, 16.0f),
                .probability = std::min<uint8_t>(prob, 100),
                .reverse = reverse,
                .pan = std::clamp(pan, -1.0f, 1.0f),
                .micro_timing = std::clamp(micro_timing, -0.5f, 0.5f),
                .quantize_pct = std::clamp(quantize_pct, 0.0f, 1.0f),
                .choke_group = choke_group,
                .filter_cutoff = std::clamp(cutoff, 20.0f, 20000.0f),
                .filter_res = std::clamp(res, 0.1f, 10.0f),
                .filter_type = ftype,
                .decay_ms = std::max(0.0f, decay_ms),
                .drive = std::clamp(drive, 0.0f, 1.0f),
                .send_a = std::clamp(send_a, 0.0f, 1.0f),
                .send_b = std::clamp(send_b, 0.0f, 1.0f),
                .ratchet_count = std::clamp<uint8_t>(ratchet_count, 1, 8),
                .ratchet_decay = std::clamp(ratchet_decay, 0.1f, 2.0f)
            };
        }
    }

    // Automatically fill steps linearly with slices [0 .. num_slices-1]
    void fill_linear_slices(uint32_t num_slices, float velocity = 1.0f) noexcept {
        clear();
        uint32_t count = std::min<uint32_t>(num_slices, num_steps);
        for (uint32_t i = 0; i < count; ++i) {
            set_step(i, i, velocity);
        }
    }

    // Automatically fill steps chromatically with 12-TET pitch ratio
    void fill_chromatic_slices(uint32_t num_slices, uint8_t root_note = 60, float velocity = 1.0f) noexcept {
        clear();
        uint32_t count = std::min<uint32_t>(num_slices, num_steps);
        for (uint32_t i = 0; i < count; ++i) {
            float semitones = static_cast<float>(i);
            float pitch = std::pow(2.0f, semitones / 12.0f);
            set_step(i, 0, velocity, pitch);
        }
    }

    // Remap slice IDs across all steps when slices are inserted/deleted
    void remap_slice_ids(const std::vector<int32_t>& old_to_new_map) noexcept {
        for (auto& s : steps) {
            if (s.active && s.slice_id < old_to_new_map.size()) {
                int32_t new_id = old_to_new_map[s.slice_id];
                if (new_id >= 0) {
                    s.slice_id = static_cast<uint32_t>(new_id);
                } else {
                    s.active = false; // Slice was deleted
                }
            }
        }
    }

    void quantize_all(float target_pct = 1.0f) noexcept {
        float q = std::clamp(target_pct, 0.0f, 1.0f);
        for (uint32_t i = 0; i < num_steps; ++i) {
            if (steps[i].active) {
                steps[i].quantize_pct = q;
            }
        }
    }

    void nudge_micro_timing(size_t idx, float delta) noexcept {
        if (idx < kMaxSteps && steps[idx].active) {
            steps[idx].micro_timing = std::clamp(steps[idx].micro_timing + delta, -0.5f, 0.5f);
        }
    }

    [[nodiscard]] bool is_step_active(size_t idx) const noexcept {
        return (idx < kMaxSteps) ? steps[idx].active : false;
    }

    void toggle_step(size_t idx, uint32_t slice_id = 0, float velocity = 1.0f) noexcept {
        if (idx < kMaxSteps) {
            steps[idx].active = !steps[idx].active;
            steps[idx].note_off = false;
            if (steps[idx].active) {
                steps[idx].slice_id = slice_id;
                steps[idx].velocity = std::clamp(velocity, 0.0f, 1.0f);
                if (steps[idx].pitch_ratio <= 0.0f) steps[idx].pitch_ratio = 1.0f;
                if (steps[idx].probability == 0) steps[idx].probability = 100;
            }
        }
    }

    void set_note_off(size_t idx) noexcept {
        if (idx < kMaxSteps) {
            steps[idx].active = false;
            steps[idx].note_off = true;
        }
    }

    void clear_step(size_t idx) noexcept {
        if (idx < kMaxSteps) {
            steps[idx].active = false;
            steps[idx].note_off = false;
        }
    }
};

// ============================================================================
// TimelinePatternClip: Container for Arranger Track Pattern Clips
// Binds musical bars on the timeline to pattern steps and slices.
// ============================================================================
struct TimelinePatternClip {
    uint32_t pattern_index{0};
    float start_bar{0.0f};
    float len_bars{4.0f};
    float offset_bars{0.0f};
    float gain{1.0f};
};

// ============================================================================
// ISynthEngine: Lock-Free Real-Time Synthesizer Source Interface for StepSequencer
// Enables rich multi-oscillator native synths & Sovereign WASM3 synth plugins
// to receive sample-accurate step triggers, ratchets, micro-timing, Note-Off & Panic.
// ============================================================================
class ISynthEngine {
public:
    virtual ~ISynthEngine() = default;
    virtual void init(uint32_t sample_rate) noexcept = 0;
    virtual void note_on(float freq_hz, float velocity, float pan,
                         float filter_cutoff, float filter_res,
                         dsp::FilterType filter_type, float decay_ms,
                         float drive, uint32_t sample_rate) noexcept = 0;
    virtual void note_off() noexcept = 0;
    virtual void panic() noexcept = 0;
    virtual void render_stereo(Sample* out_l, Sample* out_r, uint32_t frames) noexcept = 0;
    [[nodiscard]] virtual float amp_env_level() const noexcept = 0;
    [[nodiscard]] virtual bool is_active() const noexcept = 0;
};

// ============================================================================
// StepSequencer: Clock-Synchronized Slice Step-Sequencer & Pad Trigger Engine
// - 16/32/64-step grid synced to TimelineClock
// - Immediate & Quantized (Beat/Bar) pattern switching
// - Anti-click micro-fade (64 frames = ~1.33ms) choke voice crossfade
// - Lock-free manual MPC-style pad triggers
// ============================================================================
class StepSequencer {
public:
    static constexpr size_t kMaxPatterns = 32;
    static constexpr uint32_t kMicroFadeFrames = 64; // ~1.33 ms @ 48kHz for zero clicks

    struct ManualTrigger {
        uint32_t slice_id{0};
        float velocity{1.0f};
        float pitch_ratio{1.0f};
        float pan{0.0f};
        uint8_t choke_group{0};
        float cutoff{20000.0f};
        float res{0.707f};
        dsp::FilterType filter_type{dsp::FilterType::Lowpass};
        float decay_ms{0.0f};
        float drive{0.0f};
        float send_a{0.0f};
        float send_b{0.0f};
        bool reverse{false};
        bool is_note_off{false};
        bool is_panic{false};
        uint32_t sample_offset{0};
        uint32_t custom_start{0};
        uint32_t custom_end{0};
    };

    explicit StepSequencer(std::shared_ptr<sampling::AudioClip> clip = nullptr)
        : m_clip(std::move(clip)), m_manual_queue(64) {
        for (auto& pat : m_patterns) {
            pat.clear();
        }
    }

    void set_clip(std::shared_ptr<sampling::AudioClip> clip) noexcept {
        m_clip = std::move(clip);
        m_wsola_voice.active = false;
        m_wsola.set_clip(m_clip);
    }

    [[nodiscard]] const std::shared_ptr<sampling::AudioClip>& clip() const noexcept {
        return m_clip;
    }

    [[nodiscard]] Pattern& pattern(size_t index) noexcept {
        return m_patterns[index % kMaxPatterns];
    }

    [[nodiscard]] const Pattern& pattern(size_t index) const noexcept {
        return m_patterns[index % kMaxPatterns];
    }

    [[nodiscard]] uint32_t current_pattern_index() const noexcept {
        return m_current_pattern.load(std::memory_order_relaxed);
    }

    [[nodiscard]] uint32_t queued_pattern_index() const noexcept {
        return m_queued_pattern.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool has_queued_pattern() const noexcept {
        return m_has_queued_pattern.load(std::memory_order_relaxed);
    }

    [[nodiscard]] uint32_t current_step_index() const noexcept {
        return m_current_step.load(std::memory_order_relaxed);
    }

    [[nodiscard]] PatternSwitchMode switch_mode() const noexcept {
        return m_switch_mode.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool is_pattern_queued(uint32_t pat_idx) const noexcept {
        return m_has_queued_pattern.load(std::memory_order_relaxed) &&
               m_queued_pattern.load(std::memory_order_relaxed) == (pat_idx % kMaxPatterns);
    }

    // Voice Mode: Monophonic (all-choke MPC classic) vs Polyphonic (16 voices with exclusive Choke Groups)
    [[nodiscard]] VoiceMode voice_mode() const noexcept {
        return m_voice_mode.load(std::memory_order_relaxed);
    }
    void set_voice_mode(VoiceMode mode) noexcept {
        m_voice_mode.store(mode, std::memory_order_relaxed);
    }

    [[nodiscard]] uint32_t active_voice_count() const noexcept {
        uint32_t count = m_wsola_voice.active ? 1u : 0u;
        for (const auto& v : m_voices) {
            if (v.active) ++count;
        }
        return count;
    }

    [[nodiscard]] AudioBuffer& send_a_buffer() noexcept { return m_send_a_buffer; }
    [[nodiscard]] const AudioBuffer& send_a_buffer() const noexcept { return m_send_a_buffer; }
    [[nodiscard]] AudioBuffer& send_b_buffer() noexcept { return m_send_b_buffer; }
    [[nodiscard]] const AudioBuffer& send_b_buffer() const noexcept { return m_send_b_buffer; }

    // Direct / Immediate pattern switch (switches right now without waiting)
    void switch_pattern_immediate(uint32_t pattern_idx) noexcept {
        m_current_pattern.store(pattern_idx % kMaxPatterns, std::memory_order_relaxed);
        m_has_queued_pattern.store(false, std::memory_order_relaxed);
    }

    // Scheduled pattern switch (queued for next beat or bar boundary)
    void queue_pattern_switch(uint32_t pattern_idx,
                              PatternSwitchMode mode = PatternSwitchMode::BarQuantized) noexcept {
        if (mode == PatternSwitchMode::Immediate) {
            switch_pattern_immediate(pattern_idx);
            return;
        }
        m_queued_pattern.store(pattern_idx % kMaxPatterns, std::memory_order_relaxed);
        m_switch_mode.store(mode, std::memory_order_relaxed);
        m_has_queued_pattern.store(true, std::memory_order_relaxed);
    }

    // Manual Pad / MIDI trigger (lock-free dispatch)
    bool trigger_slice(uint32_t slice_id, float velocity = 1.0f,
                       float pitch_ratio = 1.0f, bool reverse = false,
                       float pan = 0.0f, uint8_t choke_group = 0,
                       float cutoff = 20000.0f, float res = 0.707f,
                       dsp::FilterType filter_type = dsp::FilterType::Lowpass,
                       float decay_ms = 0.0f, float drive = 0.0f,
                       float send_a = 0.0f, float send_b = 0.0f,
                       uint32_t sample_offset = 0) noexcept {
        ManualTrigger ev{
            .slice_id = slice_id,
            .velocity = std::clamp(velocity, 0.0f, 1.0f),
            .pitch_ratio = std::clamp(pitch_ratio, 0.125f, 8.0f),
            .pan = std::clamp(pan, -1.0f, 1.0f),
            .choke_group = choke_group,
            .cutoff = std::clamp(cutoff, 20.0f, 20000.0f),
            .res = std::clamp(res, 0.1f, 10.0f),
            .filter_type = filter_type,
            .decay_ms = std::max(0.0f, decay_ms),
            .drive = std::clamp(drive, 0.0f, 1.0f),
            .send_a = std::clamp(send_a, 0.0f, 1.0f),
            .send_b = std::clamp(send_b, 0.0f, 1.0f),
            .reverse = reverse,
            .is_note_off = false,
            .sample_offset = sample_offset
        };
        return m_manual_queue.try_push(ev);
    }

    // Lock-free manual audition of an arbitrary waveform range [start_frame .. end_frame]
    bool trigger_range(uint32_t start_frame, uint32_t end_frame, float velocity = 0.92f,
                       float pitch_ratio = 1.0f) noexcept {
        if (end_frame <= start_frame) return false;
        ManualTrigger ev{};
        ev.velocity = std::clamp(velocity, 0.0f, 1.0f);
        ev.pitch_ratio = std::clamp(pitch_ratio, 0.125f, 8.0f);
        ev.custom_start = start_frame;
        ev.custom_end = end_frame;
        return m_manual_queue.try_push(ev);
    }

    // Lock-free manual Note-Off (Key-Up release for typing keyboard / MIDI)
    bool trigger_note_off() noexcept {
        ManualTrigger ev{};
        ev.is_note_off = true;
        return m_manual_queue.try_push(ev);
    }

    // Lock-free click-free Audio Panic (immediate fast fade-out of all voices)
    bool trigger_panic() noexcept {
        ManualTrigger ev{};
        ev.is_note_off = true;
        ev.is_panic = true;
        return m_manual_queue.try_push(ev);
    }

    // Attach pluggable multi-osc / WASM3 synth engine (non-RT setup)
    void set_synth_engine(std::shared_ptr<ISynthEngine> engine) noexcept {
        m_synth_engine = std::move(engine);
    }
    [[nodiscard]] const std::shared_ptr<ISynthEngine>& synth_engine() const noexcept {
        return m_synth_engine;
    }

    // Per-Channel ADSR Amp Envelope (disabled by default = pure One-Shot for full backward compatibility)
    void set_amp_env_enabled(bool enabled) noexcept { m_amp_env_enabled.store(enabled, std::memory_order_relaxed); }
    [[nodiscard]] bool is_amp_env_enabled() const noexcept { return m_amp_env_enabled.load(std::memory_order_relaxed); }

    void set_amp_adsr(float attack_ms, float decay_ms, float sustain, float release_ms) noexcept {
        m_env_attack_ms.store(std::clamp(attack_ms, 0.0f, 4000.0f), std::memory_order_relaxed);
        m_env_decay_ms.store(std::clamp(decay_ms, 1.0f, 5000.0f), std::memory_order_relaxed);
        m_env_sustain.store(std::clamp(sustain, 0.0f, 1.0f), std::memory_order_relaxed);
        m_env_release_ms.store(std::clamp(release_ms, 2.0f, 5000.0f), std::memory_order_relaxed);
    }
    [[nodiscard]] float env_attack_ms() const noexcept { return m_env_attack_ms.load(std::memory_order_relaxed); }
    [[nodiscard]] float env_decay_ms() const noexcept { return m_env_decay_ms.load(std::memory_order_relaxed); }
    [[nodiscard]] float env_sustain() const noexcept { return m_env_sustain.load(std::memory_order_relaxed); }
    [[nodiscard]] float env_release_ms() const noexcept { return m_env_release_ms.load(std::memory_order_relaxed); }

    void set_loop_mode(LoopMode mode) noexcept {
        m_loop_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
        m_loop_clip.store(mode != LoopMode::Off, std::memory_order_relaxed);
    }
    [[nodiscard]] LoopMode loop_mode() const noexcept {
        return static_cast<LoopMode>(std::clamp<uint8_t>(m_loop_mode.load(std::memory_order_relaxed), 0, 2));
    }
    void set_loop_clip(bool loop) noexcept {
        m_loop_clip.store(loop, std::memory_order_relaxed);
        if (!loop) {
            m_loop_mode.store(static_cast<uint8_t>(LoopMode::Off), std::memory_order_relaxed);
        } else if (loop_mode() == LoopMode::Off) {
            m_loop_mode.store(static_cast<uint8_t>(LoopMode::Forward), std::memory_order_relaxed);
        }
    }
    [[nodiscard]] bool is_loop_clip() const noexcept { return loop_mode() != LoopMode::Off; }

    // Non-destructive Sample Play Region [start_frame .. end_frame] (end_frame == 0 -> full clip)
    void set_sample_region(uint32_t start_frame, uint32_t end_frame) noexcept {
        m_sample_start_frame.store(start_frame, std::memory_order_relaxed);
        m_sample_end_frame.store(end_frame, std::memory_order_relaxed);
    }
    [[nodiscard]] uint32_t sample_start_frame() const noexcept { return m_sample_start_frame.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32_t sample_end_frame() const noexcept { return m_sample_end_frame.load(std::memory_order_relaxed); }

    // Non-destructive Sustain Loop Region [loop_start .. loop_end] (loop_end == 0 -> sample_end)
    void set_loop_region(uint32_t start_frame, uint32_t end_frame) noexcept {
        m_loop_start_frame.store(start_frame, std::memory_order_relaxed);
        m_loop_end_frame.store(end_frame, std::memory_order_relaxed);
    }
    [[nodiscard]] uint32_t loop_start_frame() const noexcept { return m_loop_start_frame.load(std::memory_order_relaxed); }
    [[nodiscard]] uint32_t loop_end_frame() const noexcept { return m_loop_end_frame.load(std::memory_order_relaxed); }

    // Per-Channel Sample Tuning multiplier (semitones + fine cents)
    void set_sample_tune_ratio(float ratio) noexcept {
        m_sample_tune_ratio.store(std::clamp(ratio, 0.25f, 4.0f), std::memory_order_relaxed);
    }
    [[nodiscard]] float sample_tune_ratio() const noexcept { return m_sample_tune_ratio.load(std::memory_order_relaxed); }

    // Loop-From-Slice (Play-Through) mode: triggering Slice K starts at slice.start_frame
    // and continues cleanly through the entire clip (wrapping at clip end if loop_clip is ON!)
    void set_slice_play_through(bool enabled) noexcept { m_slice_play_through.store(enabled, std::memory_order_relaxed); }
    [[nodiscard]] bool is_slice_play_through() const noexcept { return m_slice_play_through.load(std::memory_order_relaxed); }

    // Musical Beat-Sync (0.0 = Off / native speed; >0 = stretch/fit full clip length to N bars at current BPM)
    void set_beat_sync_bars(float bars) noexcept { m_beat_sync_bars.store(std::clamp(bars, 0.0f, 32.0f), std::memory_order_relaxed); }
    [[nodiscard]] float beat_sync_bars() const noexcept { return m_beat_sync_bars.load(std::memory_order_relaxed); }

    // Sample Base-BPM Sync (works for ANY sample length without trimming to exact bars!)
    void set_sample_base_bpm(float bpm) noexcept { m_sample_base_bpm.store(std::clamp(bpm, 30.0f, 300.0f), std::memory_order_relaxed); }
    [[nodiscard]] float sample_base_bpm() const noexcept { return m_sample_base_bpm.load(std::memory_order_relaxed); }
    void set_bpm_sync_enabled(bool enabled) noexcept { m_bpm_sync_enabled.store(enabled, std::memory_order_relaxed); }
    [[nodiscard]] bool is_bpm_sync_enabled() const noexcept { return m_bpm_sync_enabled.load(std::memory_order_relaxed); }

    // Time-Stretch Warp Mode (Repitch vs Pitch-Preserving WSOLA) & Seamless Loop Crossfade (ms)
    void set_warp_mode(WarpMode mode) noexcept { m_warp_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed); }
    [[nodiscard]] WarpMode warp_mode() const noexcept {
        return static_cast<WarpMode>(std::min<uint8_t>(m_warp_mode.load(std::memory_order_relaxed), 1));
    }
    void set_loop_crossfade_ms(float ms) noexcept { m_loop_crossfade_ms.store(std::clamp(ms, 0.0f, 80.0f), std::memory_order_relaxed); }
    [[nodiscard]] float loop_crossfade_ms() const noexcept { return m_loop_crossfade_ms.load(std::memory_order_relaxed); }

    // Live UI waveform playhead telemetry [0..1] (-1.0 = no active sample voice)
    [[nodiscard]] float live_playhead_norm() const noexcept { return m_live_playhead_norm.load(std::memory_order_relaxed); }
    [[nodiscard]] int live_slice_id() const noexcept { return m_live_slice_id.load(std::memory_order_relaxed); }

    // Optional Live PolyBLEP Oscillator Mode (zero aliasing, zero loop-seam clicks, infinite sustain)
    void set_live_synth(bool enabled, dsp::Waveform wf = dsp::Waveform::Saw, float root_hz = 130.81278265f) noexcept {
        m_live_synth_waveform.store(static_cast<uint8_t>(wf), std::memory_order_relaxed);
        m_live_synth_root_hz.store(std::clamp(root_hz, 20.0f, 2000.0f), std::memory_order_relaxed);
        m_live_synth_enabled.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] bool is_live_synth_enabled() const noexcept {
        return m_live_synth_enabled.load(std::memory_order_relaxed);
    }

    // Lock-free modulation sync telemetry (for universal channel modulators)
    [[nodiscard]] uint64_t trigger_counter() const noexcept { return m_trigger_counter.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t note_off_counter() const noexcept { return m_note_off_counter.load(std::memory_order_relaxed); }
    [[nodiscard]] float last_velocity() const noexcept { return m_last_velocity.load(std::memory_order_relaxed); }
    [[nodiscard]] float amp_env_level() const noexcept { return m_amp_env_level.load(std::memory_order_relaxed); }

    // Auto-Chop & Slice-to-MIDI Groove Engine:
    // 1. Analyzes audio clip using dual-envelope HF-flux onset detection.
    // 2. Snaps slice boundaries to nearest zero-crossings for zero clicks.
    // 3. Chops audio clip into slices.
    // 4. Quantizes slices to 16-step grid while capturing authentic sub-step micro-timing (mu in [-0.5, 0.5]).
    // 5. Populates target pattern with captured groove (quantize_pct = 0% to preserve raw human pocket).
    bool auto_chop_and_groove(float sensitivity = 0.5f, size_t target_pattern = 0) {
        if (!m_clip || m_clip->num_frames() == 0) return false;

        // 1. Run transient detection on clip
        analysis::TransientDetector detector(m_clip->sample_rate());
        const float* ch0 = m_clip->channel(0);
        const float* ch1 = (m_clip->num_channels() > 1) ? m_clip->channel(1) : ch0;
        auto analysis = detector.analyze(ch0, ch1, m_clip->num_frames(), sensitivity);

        if (analysis.onsets.empty()) {
            // Fallback: 16-slice even grid
            m_clip->slice_grid(16);
            m_patterns[target_pattern % kMaxPatterns].fill_linear_slices(16, 0.9f);
            return true;
        }

        // 2. Snap onsets to nearest zero-crossings within 64 samples to eliminate clicks
        std::vector<uint32_t> snapped_markers;
        snapped_markers.reserve(analysis.onsets.size());
        for (const auto& onset : analysis.onsets) {
            uint32_t zc = analysis::TransientDetector::find_nearest_zero_crossing(
                ch0, onset.sample_offset, 64, m_clip->num_frames());
            snapped_markers.push_back(zc);
        }

        // 3. Slice clip at zero-crossing markers
        m_clip->slice_at_markers(snapped_markers, 128);

        // 4. Map slices to 16-step pattern with micro-timing
        auto& pat = m_patterns[target_pattern % kMaxPatterns];
        pat.clear();
        pat.num_steps = 16;
        pat.subdivision = StepSubdivision::Sixteenth;

        const auto& slices = m_clip->slices();
        if (slices.empty()) return true;

        // Nominal step duration within the clip
        const double clip_step_dur = static_cast<double>(m_clip->num_frames()) / 16.0;

        for (size_t s = 0; s < slices.size(); ++s) {
            const auto& sl = slices[s];
            double step_pos = static_cast<double>(sl.start_frame) / std::max(1.0, clip_step_dur);
            int nominal_step = static_cast<int>(std::round(step_pos));
            nominal_step = std::clamp(nominal_step, 0, 15);

            // Sub-step micro timing in [-0.5, 0.5]
            double center_sample = static_cast<double>(nominal_step) * clip_step_dur;
            double diff_samples = static_cast<double>(sl.start_frame) - center_sample;
            float micro = static_cast<float>(diff_samples / clip_step_dur);
            micro = std::clamp(micro, -0.5f, 0.5f);

            // Find velocity from onset strength if available
            float vel = 0.9f;
            for (const auto& on : analysis.onsets) {
                if (std::abs(static_cast<int64_t>(on.sample_offset) - static_cast<int64_t>(sl.start_frame)) < 128) {
                    vel = std::clamp(on.strength, 0.4f, 1.0f);
                    break;
                }
            }

            // If step already occupied, attempt adjacent step or take strongest
            if (!pat.steps[nominal_step].active) {
                pat.set_step(nominal_step, static_cast<uint32_t>(s), vel, 1.0f, 100, false, 0.0f, micro, 0.0f);
            } else if (nominal_step + 1 < 16 && !pat.steps[nominal_step + 1].active) {
                double next_center = static_cast<double>(nominal_step + 1) * clip_step_dur;
                float next_micro = static_cast<float>((static_cast<double>(sl.start_frame) - next_center) / clip_step_dur);
                pat.set_step(nominal_step + 1, static_cast<uint32_t>(s), vel, 1.0f, 100, false, 0.0f, next_micro, 0.0f);
            }
        }

        return true;
    }

    // 1-Click Linear mapping: maps slices 0..N-1 directly to steps 0..N-1
    bool map_slices_linear(size_t target_pattern = 0, float velocity = 0.9f) noexcept {
        if (!m_clip || m_clip->slices().empty()) return false;
        m_patterns[target_pattern % kMaxPatterns].fill_linear_slices(
            static_cast<uint32_t>(m_clip->slices().size()), velocity);
        return true;
    }

    // 1-Click Chromatic mapping: maps root slice across chromatic semitones
    bool map_slices_chromatic(size_t target_pattern = 0, uint8_t root_note = 60, float velocity = 0.9f) noexcept {
        if (!m_clip || m_clip->slices().empty()) return false;
        m_patterns[target_pattern % kMaxPatterns].fill_chromatic_slices(
            std::min<uint32_t>(16, static_cast<uint32_t>(m_clip->slices().size())), root_note, velocity);
        return true;
    }

    // Bidirectional query: find which step triggers a given slice_id in a pattern
    [[nodiscard]] int32_t get_step_for_slice(uint32_t slice_id, size_t pattern_idx = 0) const noexcept {
        const auto& pat = m_patterns[pattern_idx % kMaxPatterns];
        for (uint32_t i = 0; i < pat.num_steps; ++i) {
            if (pat.steps[i].active && pat.steps[i].slice_id == slice_id) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    // Direct slice assignment to a specific step
    bool assign_slice_to_step(size_t step_idx, uint32_t slice_id, size_t pattern_idx = 0, float velocity = 0.9f) noexcept {
        if (step_idx >= Pattern::kMaxSteps) return false;
        m_patterns[pattern_idx % kMaxPatterns].set_step(step_idx, slice_id, velocity);
        return true;
    }

    // Remap slice indices across all patterns when slices are added/removed in the editor
    void remap_slice_indices(const std::vector<int32_t>& old_to_new_map) noexcept {
        for (auto& pat : m_patterns) {
            pat.remap_slice_ids(old_to_new_map);
        }
    }

    void stop() noexcept {
        for (auto& v : m_voices) {
            v.active = false;
            v.is_fading_out = false;
        }
        m_wsola_voice.active = false;
        m_wsola_voice.is_fading_out = false;
        m_wsola.reset();
        if (m_synth_engine) {
            m_synth_engine->panic();
        }
        m_current_step.store(0, std::memory_order_relaxed);
    }

    [[nodiscard]] bool is_voice_active() const noexcept {
        if (m_live_synth_enabled.load(std::memory_order_relaxed) && m_synth_engine) {
            return m_synth_engine->is_active();
        }
        if (m_wsola_voice.active) return true;
        for (const auto& v : m_voices) {
            if (v.active) return true;
        }
        return false;
    }

    // Real-Time Render Pipeline: Lock-free, zero allocation, sample-accurate polyphonic micro-timing dispatch
    void render(Sample* out_l, Sample* out_r, uint32_t frames,
                const clock::TimelineClock& clock,
                const clock::BlockBoundaryEvents& boundary_events = {},
                Sample* ext_send_a_l = nullptr, Sample* ext_send_a_r = nullptr,
                Sample* ext_send_b_l = nullptr, Sample* ext_send_b_r = nullptr) noexcept {
        if (!out_l || !out_r || frames == 0) return;

        // Clear output block
        for (uint32_t i = 0; i < frames; ++i) {
            out_l[i] = 0.0f;
            out_r[i] = 0.0f;
        }

        // Real-Time Safety (Pillar II): internal send buffers are pre-allocated (8192 frames).
        // Zero allocations in the DSP path.
        const uint32_t render_frames = std::min(frames, static_cast<uint32_t>(m_send_a_buffer.num_frames()));

        Sample* s_a_l_ptr = m_send_a_buffer.channel(0);
        Sample* s_a_r_ptr = m_send_a_buffer.channel(1);
        Sample* s_b_l_ptr = m_send_b_buffer.channel(0);
        Sample* s_b_r_ptr = m_send_b_buffer.channel(1);

        for (uint32_t i = 0; i < render_frames; ++i) {
            s_a_l_ptr[i] = 0.0f;
            s_a_r_ptr[i] = 0.0f;
            s_b_l_ptr[i] = 0.0f;
            s_b_r_ptr[i] = 0.0f;
        }
        if (ext_send_a_l) {
            for (uint32_t i = 0; i < frames; ++i) {
                ext_send_a_l[i] = 0.0f;
                if (ext_send_a_r) ext_send_a_r[i] = 0.0f;
            }
        }
        if (ext_send_b_l) {
            for (uint32_t i = 0; i < frames; ++i) {
                ext_send_b_l[i] = 0.0f;
                if (ext_send_b_r) ext_send_b_r[i] = 0.0f;
            }
        }

        // 1. Evaluate Scheduled Pattern Switches (ALWAYS even if clip is empty -> stays pattern-synced!)
        if (m_has_queued_pattern.load(std::memory_order_relaxed)) {
            const auto mode = m_switch_mode.load(std::memory_order_relaxed);
            if (mode == PatternSwitchMode::BarQuantized && boundary_events.has_bar_boundary) {
                m_current_pattern.store(m_queued_pattern.load(std::memory_order_relaxed), std::memory_order_relaxed);
                m_has_queued_pattern.store(false, std::memory_order_relaxed);
            } else if (mode == PatternSwitchMode::BeatQuantized && boundary_events.has_beat_boundary) {
                m_current_pattern.store(m_queued_pattern.load(std::memory_order_relaxed), std::memory_order_relaxed);
                m_has_queued_pattern.store(false, std::memory_order_relaxed);
            }
        }

        const uint32_t pat_idx = m_current_pattern.load(std::memory_order_relaxed);
        const auto& active_pattern = m_patterns[pat_idx];

        // 2. Compute Step Transitions & Clock Parameters within this block
        const double spb = clock.samples_per_beat();
        const double step_dur = calculate_step_duration(active_pattern.subdivision, spb);

        const uint64_t end_pos = clock.sample_position();
        const uint64_t start_pos = (end_pos >= frames) ? (end_pos - frames) : 0;
        const bool clock_playing = clock.is_playing();
        if (clock_playing && step_dur > 1.0 && active_pattern.num_steps > 0) {
            const int64_t nominal_step = static_cast<int64_t>(std::floor(static_cast<double>(start_pos) / step_dur));
            m_current_step.store(resolve_step_index(nominal_step, active_pattern.num_steps, active_pattern.direction),
                                 std::memory_order_relaxed);
        }

        if (!m_clip && !m_live_synth_enabled.load(std::memory_order_relaxed)) return;

        const uint32_t engine_sr = clock.sample_rate();
        const uint32_t clip_sr = m_clip ? m_clip->sample_rate() : engine_sr;
        const double base_rate_ratio = (engine_sr > 0) ? (static_cast<double>(clip_sr) / static_cast<double>(engine_sr)) : 1.0;
        double sync_mult = 1.0;
        const bool bpm_sync_on = m_bpm_sync_enabled.load(std::memory_order_relaxed);
        const float base_bpm = m_sample_base_bpm.load(std::memory_order_relaxed);
        const float sync_bars = m_beat_sync_bars.load(std::memory_order_relaxed);
        if (!m_live_synth_enabled.load(std::memory_order_relaxed) && m_clip && m_clip->num_frames() > 0) {
            if (bpm_sync_on && base_bpm > 10.0f && spb > 1.0) {
                const double song_bpm = (60.0 * static_cast<double>(engine_sr)) / spb;
                sync_mult = std::clamp(song_bpm / static_cast<double>(base_bpm), 0.25, 4.0);
            } else if (sync_bars > 0.001f) {
                const uint32_t nf = m_clip->num_frames();
                const uint32_t rs = std::min(m_sample_start_frame.load(std::memory_order_relaxed), nf);
                const uint32_t re_raw = m_sample_end_frame.load(std::memory_order_relaxed);
                const uint32_t re = (re_raw > rs && re_raw <= nf) ? re_raw : nf;
                const uint32_t active_frames = (re > rs) ? (re - rs) : nf;
                const double target_engine_samples = static_cast<double>(sync_bars) * 4.0 * std::max(1.0, spb);
                const double clip_engine_samples = static_cast<double>(active_frames) / std::max(1e-6, base_rate_ratio);
                sync_mult = std::clamp(clip_engine_samples / target_engine_samples, 0.125, 8.0);
            }
        }
        const double rate_ratio = base_rate_ratio * sync_mult;

        // 3. Precompute Sample-Accurate Micro-Timing Triggers in this block window
        struct PendingTrigger {
            uint32_t frame_offset{0};
            uint32_t slice_id{0};
            float velocity{1.0f};
            float pitch_ratio{1.0f};
            float pan{0.0f};
            uint8_t choke_group{0};
            float filter_cutoff{20000.0f};
            float filter_res{0.707f};
            dsp::FilterType filter_type{dsp::FilterType::Lowpass};
            float decay_ms{0.0f};
            float drive{0.0f};
            float send_a{0.0f};
            float send_b{0.0f};
            bool reverse{false};
            bool is_note_off{false};
        };

        static constexpr size_t kMaxPendingTriggers = 32;
        PendingTrigger pending[kMaxPendingTriggers];
        size_t num_pending = 0;

        if (clock_playing && step_dur > 1.0 && active_pattern.num_steps > 0) {
            const uint32_t N = active_pattern.num_steps;
            const float pat_swing = std::clamp(active_pattern.swing, 0.0f, 1.0f);

            // Update current step playhead for GUI LED
            const int64_t nominal_step = static_cast<int64_t>(std::floor(static_cast<double>(start_pos) / step_dur));
            m_current_step.store(resolve_step_index(nominal_step, N, active_pattern.direction), std::memory_order_relaxed);

            // Candidate range of global step indices that could trigger inside [start_pos, start_pos + frames)
            const double min_s_flt = (static_cast<double>(start_pos) / step_dur) - 1.0;
            const double max_s_flt = (static_cast<double>(start_pos + frames) / step_dur) + 0.5;

            const int64_t s_min = std::max<int64_t>(0, static_cast<int64_t>(std::floor(min_s_flt)));
            const int64_t s_max = static_cast<int64_t>(std::ceil(max_s_flt));

            for (int64_t S = s_min; S <= s_max && num_pending < kMaxPendingTriggers; ++S) {
                const uint32_t step_idx = resolve_step_index(S, N, active_pattern.direction);
                const auto& step = active_pattern.steps[step_idx];
                if (!step.active && !step.note_off) continue;

                // Micro-timing with per-note quantization
                const float effective_micro = step.micro_timing * (1.0f - step.quantize_pct);

                // Pattern swing (applied to odd rhythmic slots)
                const float swing_offset = ((S & 1) == 1) ? (pat_swing * 0.5f) : 0.0f;

                const double total_offset = static_cast<double>(effective_micro + swing_offset);
                double trig_sample_flt = (static_cast<double>(S) + total_offset) * step_dur;

                int64_t trig_sample = static_cast<int64_t>(std::round(trig_sample_flt));
                if (S == 0 && trig_sample < 0) {
                    trig_sample = 0; // Downbeat start guard
                }

                // Explicit Note-Off step (Renoise OFF / FL Sustain End)
                if (step.note_off && !step.active) {
                    if (trig_sample >= static_cast<int64_t>(start_pos) &&
                        trig_sample < static_cast<int64_t>(start_pos + frames)) {
                        PendingTrigger off_trig{};
                        off_trig.frame_offset = static_cast<uint32_t>(trig_sample - start_pos);
                        off_trig.is_note_off = true;
                        pending[num_pending++] = off_trig;
                    }
                    continue;
                }

                // Step probability check (deterministic hash per step instance)
                bool fire = true;
                if (step.probability < 100) {
                    uint32_t hash = static_cast<uint32_t>(S * 2654435761u);
                    fire = (hash % 100) < step.probability;
                }

                if (fire) {
                    const uint8_t r_count = std::clamp<uint8_t>(step.ratchet_count, 1, 8);
                    const double sub_dur = (r_count > 1) ? (step_dur / static_cast<double>(r_count)) : 0.0;
                    float cur_vel = step.velocity;

                    for (uint8_t r = 0; r < r_count && num_pending < kMaxPendingTriggers; ++r) {
                        int64_t r_trig_sample = trig_sample + static_cast<int64_t>(std::round(static_cast<double>(r) * sub_dur));
                        if (r_trig_sample >= static_cast<int64_t>(start_pos) &&
                            r_trig_sample < static_cast<int64_t>(start_pos + frames)) {
                            const uint32_t f_idx = static_cast<uint32_t>(r_trig_sample - start_pos);
                            pending[num_pending++] = PendingTrigger{
                                .frame_offset = f_idx,
                                .slice_id = step.slice_id,
                                .velocity = std::clamp(cur_vel, 0.01f, 1.0f),
                                .pitch_ratio = step.pitch_ratio,
                                .pan = step.pan,
                                .choke_group = step.choke_group,
                                .filter_cutoff = step.filter_cutoff,
                                .filter_res = step.filter_res,
                                .filter_type = step.filter_type,
                                .decay_ms = (r_count > 1 && step.decay_ms <= 0.0f)
                                            ? static_cast<float>((sub_dur / static_cast<double>(engine_sr)) * 1000.0)
                                            : step.decay_ms,
                                .drive = step.drive,
                                .send_a = step.send_a,
                                .send_b = step.send_b,
                                .reverse = step.reverse
                            };
                        }
                        cur_vel = std::clamp(cur_vel * step.ratchet_decay, 0.01f, 1.0f);
                    }

                    // Pattern Gate auto note-off when gate < 98.5% (1.0 = full/legato default)
                    if (r_count == 1 && step.decay_ms <= 0.0f &&
                        active_pattern.gate < 0.985f && num_pending < kMaxPendingTriggers) {
                        const float g = std::clamp(active_pattern.gate, 0.05f, 0.985f);
                        const int64_t gate_off_sample = trig_sample +
                            std::max<int64_t>(1, static_cast<int64_t>(std::round(static_cast<double>(g) * step_dur)));
                        if (gate_off_sample >= static_cast<int64_t>(start_pos) &&
                            gate_off_sample < static_cast<int64_t>(start_pos + frames)) {
                            PendingTrigger off_trig{};
                            off_trig.frame_offset = static_cast<uint32_t>(gate_off_sample - start_pos);
                            off_trig.is_note_off = true;
                            pending[num_pending++] = off_trig;
                        }
                    }
                }
            }
        }

        // 3b. Sample-accurate block-split render path for Pluggable Native / WASM3 Synth Engine!
        if (m_live_synth_enabled.load(std::memory_order_relaxed) && m_synth_engine) {
            const float root_hz = m_live_synth_root_hz.load(std::memory_order_relaxed);
            ManualTrigger manual_ev;
            while (m_manual_queue.try_pop(manual_ev)) {
                if (manual_ev.is_panic) {
                    m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
                    m_synth_engine->panic();
                } else if (manual_ev.is_note_off) {
                    m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
                    m_synth_engine->note_off();
                } else {
                    m_last_velocity.store(manual_ev.velocity, std::memory_order_relaxed);
                    m_trigger_counter.fetch_add(1, std::memory_order_relaxed);
                    m_synth_engine->note_on(root_hz * std::clamp(manual_ev.pitch_ratio, 0.0625f, 16.0f),
                                            manual_ev.velocity, manual_ev.pan,
                                            manual_ev.cutoff, manual_ev.res, manual_ev.filter_type,
                                            manual_ev.decay_ms, manual_ev.drive, engine_sr);
                }
            }

            // Sort pending triggers monotonically by frame_offset (insertion sort, N <= 32, zero alloc)
            for (size_t a = 1; a < num_pending; ++a) {
                PendingTrigger key = pending[a];
                size_t b = a;
                while (b > 0 && pending[b - 1].frame_offset > key.frame_offset) {
                    pending[b] = pending[b - 1];
                    --b;
                }
                pending[b] = key;
            }

            uint32_t cur = 0;
            for (size_t p = 0; p < num_pending; ++p) {
                const uint32_t off = std::min(pending[p].frame_offset, frames);
                if (off > cur) {
                    m_synth_engine->render_stereo(out_l + cur, out_r + cur, off - cur);
                    cur = off;
                }
                if (pending[p].is_note_off) {
                    m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
                    m_synth_engine->note_off();
                } else {
                    m_last_velocity.store(pending[p].velocity, std::memory_order_relaxed);
                    m_trigger_counter.fetch_add(1, std::memory_order_relaxed);
                    m_synth_engine->note_on(root_hz * std::clamp(pending[p].pitch_ratio, 0.0625f, 16.0f),
                                            pending[p].velocity, pending[p].pan,
                                            pending[p].filter_cutoff, pending[p].filter_res,
                                            pending[p].filter_type, pending[p].decay_ms,
                                            pending[p].drive, engine_sr);
                }
            }
            if (cur < frames) {
                m_synth_engine->render_stereo(out_l + cur, out_r + cur, frames - cur);
            }

            m_amp_env_level.store(m_synth_engine->amp_env_level(), std::memory_order_relaxed);
            m_live_playhead_norm.store(-1.0f, std::memory_order_relaxed);
            m_live_slice_id.store(-1, std::memory_order_relaxed);
            return;
        }

        // 3c. Sample-accurate block-split render path for Pitch-Preserving WSOLA Time-Stretch Warp!
        if (!m_live_synth_enabled.load(std::memory_order_relaxed) && m_clip &&
            m_warp_mode.load(std::memory_order_relaxed) == static_cast<uint8_t>(WarpMode::WsolaStretch)) {
            ManualTrigger manual_ev;
            while (m_manual_queue.try_pop(manual_ev)) {
                if (manual_ev.is_panic) {
                    m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
                    if (m_wsola_voice.active) {
                        m_wsola_voice.is_fading_out = true;
                        m_wsola_voice.fade_out_remaining = kMicroFadeFrames;
                        m_wsola_voice.fade_out_total = kMicroFadeFrames;
                    }
                } else if (manual_ev.is_note_off) {
                    release_wsola_voice();
                } else {
                    start_wsola_voice(manual_ev.slice_id, manual_ev.velocity, manual_ev.pitch_ratio,
                                      manual_ev.pan, manual_ev.cutoff, manual_ev.res,
                                      manual_ev.filter_type, manual_ev.decay_ms, manual_ev.drive,
                                      manual_ev.send_a, manual_ev.send_b, engine_sr, sync_mult,
                                      manual_ev.custom_start, manual_ev.custom_end);
                }
            }

            // Sort pending triggers by frame_offset
            for (size_t a = 1; a < num_pending; ++a) {
                PendingTrigger key = pending[a];
                size_t b = a;
                while (b > 0 && pending[b - 1].frame_offset > key.frame_offset) {
                    pending[b] = pending[b - 1];
                    --b;
                }
                pending[b] = key;
            }

            uint32_t cur = 0;
            for (size_t p = 0; p < num_pending; ++p) {
                const uint32_t off = std::min(pending[p].frame_offset, frames);
                if (off > cur) {
                    render_wsola_block(out_l + cur, out_r + cur,
                                       s_a_l_ptr + cur, s_a_r_ptr + cur,
                                       s_b_l_ptr + cur, s_b_r_ptr + cur,
                                       ext_send_a_l ? ext_send_a_l + cur : nullptr,
                                       ext_send_a_r ? ext_send_a_r + cur : nullptr,
                                       ext_send_b_l ? ext_send_b_l + cur : nullptr,
                                       ext_send_b_r ? ext_send_b_r + cur : nullptr,
                                       off - cur, engine_sr, sync_mult);
                    cur = off;
                }
                if (pending[p].is_note_off) {
                    release_wsola_voice();
                } else {
                    start_wsola_voice(pending[p].slice_id, pending[p].velocity, pending[p].pitch_ratio,
                                      pending[p].pan, pending[p].filter_cutoff, pending[p].filter_res,
                                      pending[p].filter_type, pending[p].decay_ms, pending[p].drive,
                                      pending[p].send_a, pending[p].send_b, engine_sr, sync_mult);
                }
            }
            if (cur < frames) {
                render_wsola_block(out_l + cur, out_r + cur,
                                   s_a_l_ptr + cur, s_a_r_ptr + cur,
                                   s_b_l_ptr + cur, s_b_r_ptr + cur,
                                   ext_send_a_l ? ext_send_a_l + cur : nullptr,
                                   ext_send_a_r ? ext_send_a_r + cur : nullptr,
                                   ext_send_b_l ? ext_send_b_l + cur : nullptr,
                                   ext_send_b_r ? ext_send_b_r + cur : nullptr,
                                   frames - cur, engine_sr, sync_mult);
            }
            return;
        }

        // 4. Process frame-by-frame with sample-accurate step and pad triggers
        for (uint32_t i = 0; i < frames; ++i) {
            // Process any queued manual pad triggers
            if (i == 0) {
                ManualTrigger manual_ev;
                while (m_manual_queue.try_pop(manual_ev)) {
                    if (manual_ev.is_panic) {
                        m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
                        for (auto& v : m_voices) {
                            if (!v.active) continue;
                            v.is_fading_out = true;
                            v.fade_out_remaining = kMicroFadeFrames;
                            v.fade_out_total = kMicroFadeFrames;
                        }
                    } else if (manual_ev.is_note_off) {
                        release_active_voices();
                    } else {
                        start_slice_voice(manual_ev.slice_id, manual_ev.velocity,
                                          manual_ev.pitch_ratio, manual_ev.reverse,
                                          manual_ev.pan, manual_ev.choke_group,
                                          manual_ev.cutoff, manual_ev.res,
                                          manual_ev.filter_type, manual_ev.decay_ms,
                                          manual_ev.drive, manual_ev.send_a, manual_ev.send_b,
                                          engine_sr, manual_ev.custom_start, manual_ev.custom_end);
                    }
                }
            }

            // Dispatch sample-accurate step triggers
            for (size_t p = 0; p < num_pending; ++p) {
                if (pending[p].frame_offset == i) {
                    if (pending[p].is_note_off) {
                        release_active_voices();
                    } else {
                        start_slice_voice(pending[p].slice_id, pending[p].velocity,
                                          pending[p].pitch_ratio, pending[p].reverse,
                                          pending[p].pan, pending[p].choke_group,
                                          pending[p].filter_cutoff, pending[p].filter_res,
                                          pending[p].filter_type, pending[p].decay_ms,
                                          pending[p].drive, pending[p].send_a, pending[p].send_b,
                                          engine_sr);
                    }
                }
            }

            // Render active voices with micro-fade crossfade, stereo panning, filter, saturation & aux sends
            float sa_l = 0.0f, sa_r = 0.0f, sb_l = 0.0f, sb_r = 0.0f;
            render_sample(out_l[i], out_r[i], sa_l, sa_r, sb_l, sb_r, rate_ratio);

            s_a_l_ptr[i] = sa_l;
            s_a_r_ptr[i] = sa_r;
            s_b_l_ptr[i] = sb_l;
            s_b_r_ptr[i] = sb_r;

            if (ext_send_a_l) ext_send_a_l[i] = sa_l;
            if (ext_send_a_r) ext_send_a_r[i] = sa_r;
            if (ext_send_b_l) ext_send_b_l[i] = sb_l;
            if (ext_send_b_r) ext_send_b_r[i] = sb_r;
        }
    }

    // Real-Time Timeline Pattern Clip Renderer:
    // Sample-accurate polyphonic pattern step dispatch for Arranger Track Pattern clips.
    // Seamlessly handles pattern looping, swing, micro-timing, parameter locks and voice decay tails.
    void render_timeline_clips(Sample* out_l, Sample* out_r, uint32_t frames,
                               uint32_t session_sr, double session_bpm, bool is_playing,
                               double transport_total_beats,
                               const TimelinePatternClip* clips, size_t num_clips) noexcept {
        if (!out_l || !out_r || frames == 0) return;
        if (!m_clip) return;

        const uint32_t engine_sr = (session_sr > 0) ? session_sr : 48000;
        const uint32_t clip_sr = (m_clip->sample_rate() > 0) ? m_clip->sample_rate() : engine_sr;
        const double rate_ratio = static_cast<double>(clip_sr) / static_cast<double>(engine_sr);

        if (!is_playing) {
            return;
        }

        const double beats_per_sec = (session_bpm > 1.0) ? (session_bpm / 60.0) : 2.0;
        const double beats_per_sample = beats_per_sec / static_cast<double>(engine_sr);
        const double bars_per_sample = beats_per_sample * 0.25;
        const double spb = static_cast<double>(engine_sr) / beats_per_sec;
        const double samples_per_bar = spb * 4.0;

        const double block_start_bar = transport_total_beats * 0.25;
        const double block_end_bar = block_start_bar + bars_per_sample * static_cast<double>(frames);

        struct PendingTrigger {
            uint32_t frame_offset{0};
            uint32_t slice_id{0};
            float velocity{1.0f};
            float pitch_ratio{1.0f};
            float pan{0.0f};
            uint8_t choke_group{0};
            float filter_cutoff{20000.0f};
            float filter_res{0.707f};
            dsp::FilterType filter_type{dsp::FilterType::Lowpass};
            float decay_ms{0.0f};
            float drive{0.0f};
            float send_a{0.0f};
            float send_b{0.0f};
            bool reverse{false};
            bool is_note_off{false};
        };

        static constexpr size_t kMaxPending = 32;
        PendingTrigger pending[kMaxPending];
        size_t num_pending = 0;

        if (clips && num_clips > 0) {
            for (size_t c_idx = 0; c_idx < num_clips && num_pending < kMaxPending; ++c_idx) {
                const auto& clip = clips[c_idx];
                float clip_end_b = clip.start_bar + clip.len_bars;
                if (clip_end_b <= static_cast<float>(block_start_bar) || clip.start_bar >= static_cast<float>(block_end_bar)) {
                    continue;
                }

                const auto& pat = m_patterns[clip.pattern_index % kMaxPatterns];
                if (pat.num_steps == 0) continue;

                const double step_dur = calculate_step_duration(pat.subdivision, spb);
                if (step_dur <= 1.0) continue;

                const uint32_t N = pat.num_steps;
                const float pat_swing = std::clamp(pat.swing, 0.0f, 1.0f);

                double rel_start_smp = (block_start_bar - static_cast<double>(clip.start_bar) + static_cast<double>(clip.offset_bars)) * samples_per_bar;
                double rel_end_smp = (block_end_bar - static_cast<double>(clip.start_bar) + static_cast<double>(clip.offset_bars)) * samples_per_bar;
                double clip_total_smp = static_cast<double>(clip.len_bars + clip.offset_bars) * samples_per_bar;

                const double min_s_flt = (rel_start_smp / step_dur) - 1.0;
                const double max_s_flt = (rel_end_smp / step_dur) + 0.5;

                const int64_t s_min = std::max<int64_t>(0, static_cast<int64_t>(std::floor(min_s_flt)));
                const int64_t s_max = static_cast<int64_t>(std::ceil(max_s_flt));

                for (int64_t S = s_min; S <= s_max && num_pending < kMaxPending; ++S) {
                    const uint32_t step_idx = resolve_step_index(S, N, pat.direction);
                    const auto& step = pat.steps[step_idx];
                    if (!step.active) continue;

                    const float effective_micro = step.micro_timing * (1.0f - step.quantize_pct);
                    const float swing_offset = ((S & 1) == 1) ? (pat_swing * 0.5f) : 0.0f;
                    const double total_offset = static_cast<double>(effective_micro + swing_offset);

                    double trig_rel_smp = (static_cast<double>(S) + total_offset) * step_dur;
                    if (trig_rel_smp >= 0.0 && trig_rel_smp < clip_total_smp &&
                        trig_rel_smp >= rel_start_smp && trig_rel_smp < rel_end_smp) {

                        bool fire = true;
                        if (step.probability < 100) {
                            uint32_t hash = static_cast<uint32_t>(S * 2654435761u + clip.pattern_index * 1013904223u);
                            fire = (hash % 100) < step.probability;
                        }

                        if (fire) {
                            uint32_t f_idx = static_cast<uint32_t>(std::clamp(std::round(trig_rel_smp - rel_start_smp), 0.0, static_cast<double>(frames - 1)));
                            pending[num_pending++] = PendingTrigger{
                                .frame_offset = f_idx,
                                .slice_id = step.slice_id,
                                .velocity = step.velocity * clip.gain,
                                .pitch_ratio = step.pitch_ratio,
                                .pan = step.pan,
                                .choke_group = step.choke_group,
                                .filter_cutoff = step.filter_cutoff,
                                .filter_res = step.filter_res,
                                .filter_type = step.filter_type,
                                .decay_ms = step.decay_ms,
                                .drive = step.drive,
                                .send_a = step.send_a,
                                .send_b = step.send_b,
                                .reverse = step.reverse
                            };
                            m_current_step.store(step_idx, std::memory_order_relaxed);
                        }
                    }
                }
            }
        }

        if (num_pending == 0 && !is_voice_active()) {
            return;
        }

        for (uint32_t i = 0; i < frames; ++i) {
            for (size_t p = 0; p < num_pending; ++p) {
                if (pending[p].frame_offset == i) {
                    start_slice_voice(pending[p].slice_id, pending[p].velocity,
                                      pending[p].pitch_ratio, pending[p].reverse,
                                      pending[p].pan, pending[p].choke_group,
                                      pending[p].filter_cutoff, pending[p].filter_res,
                                      pending[p].filter_type, pending[p].decay_ms,
                                      pending[p].drive, pending[p].send_a, pending[p].send_b,
                                      engine_sr);
                }
            }

            float sl = 0.0f, sr = 0.0f, sa_l = 0.0f, sa_r = 0.0f, sb_l = 0.0f, sb_r = 0.0f;
            render_sample(sl, sr, sa_l, sa_r, sb_l, sb_r, rate_ratio);
            out_l[i] += sl;
            out_r[i] += sr;
        }
    }

private:
    struct SliceVoice {
        bool active{false};
        uint32_t slice_id{0};
        uint32_t start_frame{0};
        uint32_t end_frame{0};
        double playhead{0.0};
        float velocity{1.0f};
        float slice_gain{1.0f};
        float pitch_ratio{1.0f};
        float pan{0.0f};
        bool reverse{false};
        uint8_t choke_group{0};
        uint64_t age{0};

        // Per-Voice Filter Modulation
        dsp::BiquadFilter filter_l;
        dsp::BiquadFilter filter_r;
        bool filter_enabled{false};

        // Per-Voice Envelope Decay
        uint32_t decay_frames{0};
        uint32_t elapsed_frames{0};

        // Per-Voice Drive & Sends
        float drive{0.0f};
        float send_a{0.0f};
        float send_b{0.0f};

        // Micro-fade parameters
        uint32_t fade_in_remaining{0};
        uint32_t fade_in_total{0};

        bool is_fading_out{false};
        uint32_t fade_out_remaining{0};
        uint32_t fade_out_total{0};

        // Optional Per-Voice ADSR Amp Envelope + Seamless Loop + Live PolyBLEP Osc
        enum class EnvStage : uint8_t { Off = 0, Attack, Decay, Sustain, Release };
        EnvStage env_stage{EnvStage::Off};
        float env_level{1.0f};
        float env_attack_inc{0.0f};
        float env_decay_coeff{0.999f};
        float env_sustain_lvl{1.0f};
        float env_release_coeff{0.999f};
        bool loop_clip{false};
        LoopMode loop_mode{LoopMode::Off};
        uint32_t loop_start{0};
        uint32_t loop_end{0};
        bool ping_pong_rev{false};
        bool play_through{false};
        bool is_live_synth{false};
        dsp::Oscillator osc;
    };

    void release_active_voices() noexcept {
        m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
        for (auto& v : m_voices) {
            if (!v.active) continue;
            if (v.env_stage != SliceVoice::EnvStage::Off) {
                if (v.env_stage != SliceVoice::EnvStage::Release) {
                    v.env_stage = SliceVoice::EnvStage::Release;
                }
            } else if (!v.is_fading_out) {
                v.is_fading_out = true;
                v.fade_out_remaining = kMicroFadeFrames;
                v.fade_out_total = kMicroFadeFrames;
            }
        }
    }

public:
    static constexpr double calculate_step_duration(StepSubdivision sub, double samples_per_beat) noexcept {
        switch (sub) {
            case StepSubdivision::Quarter:          return samples_per_beat;
            case StepSubdivision::Eighth:           return samples_per_beat / 2.0;
            case StepSubdivision::Sixteenth:        return samples_per_beat / 4.0;
            case StepSubdivision::ThirtySecond:     return samples_per_beat / 8.0;
            case StepSubdivision::EighthTriplet:    return samples_per_beat / 3.0;
            case StepSubdivision::SixteenthTriplet: return samples_per_beat / 6.0;
        }
        return samples_per_beat / 4.0;
    }

    static constexpr uint32_t resolve_step_index(int64_t global_step, uint32_t num_steps, PlayDirection dir) noexcept {
        if (num_steps <= 1) return 0u;
        const uint64_t s = (global_step >= 0) ? static_cast<uint64_t>(global_step) : 0u;
        const uint64_t n = static_cast<uint64_t>(num_steps);
        switch (dir) {
            case PlayDirection::Forward:
                return static_cast<uint32_t>(s % n);
            case PlayDirection::Reverse:
                return static_cast<uint32_t>((n - 1u) - (s % n));
            case PlayDirection::Alternating: {
                const uint64_t period = 2u * (n - 1u);
                const uint64_t p = s % period;
                return static_cast<uint32_t>((p < n) ? p : (period - p));
            }
            case PlayDirection::Random: {
                uint64_t x = (s + 1u) * 0x9E3779B97F4A7C15ull;
                x ^= (x >> 30);
                x *= 0xBF58476D1CE4E5B9ull;
                x ^= (x >> 27);
                return static_cast<uint32_t>(x % n);
            }
        }
        return static_cast<uint32_t>(s % n);
    }

private:

    void start_slice_voice(uint32_t slice_id, float velocity, float pitch_ratio, bool reverse,
                           float pan = 0.0f, uint8_t choke_group = 0,
                           float cutoff = 20000.0f, float res = 0.707f,
                           dsp::FilterType ftype = dsp::FilterType::Lowpass,
                           float decay_ms = 0.0f, float drive = 0.0f,
                           float send_a = 0.0f, float send_b = 0.0f,
                           uint32_t sample_rate = 48000,
                           uint32_t custom_start = 0, uint32_t custom_end = 0) noexcept {
        const bool use_live_synth = m_live_synth_enabled.load(std::memory_order_relaxed);
        const bool is_custom_range = (!use_live_synth && custom_end > custom_start);
        uint32_t sl_start = 0;
        uint32_t sl_end = 1;
        uint32_t slice_len = 1;
        float sl_gain = 1.0f;
        uint8_t sl_choke = 0;

        if (!use_live_synth) {
            if (!m_clip || m_clip->num_frames() == 0) return;
            const uint32_t nf = m_clip->num_frames();
            if (is_custom_range) {
                sl_start = std::min(custom_start, nf - 1u);
                sl_end = std::clamp(custom_end, sl_start + 1u, nf);
                slice_len = sl_end - sl_start;
            } else {
                const auto& slices = m_clip->slices();
                if (slice_id >= slices.size()) return;
                const auto& slice = slices[slice_id];
                const bool pt = m_slice_play_through.load(std::memory_order_relaxed);
                const uint32_t rs = std::min(m_sample_start_frame.load(std::memory_order_relaxed), nf - 1u);
                const uint32_t re_raw = m_sample_end_frame.load(std::memory_order_relaxed);
                const uint32_t re = (re_raw > rs && re_raw <= nf) ? re_raw : nf;
                if (pt || slices.size() <= 1) {
                    sl_start = rs;
                    sl_end = re;
                } else {
                    sl_start = std::min(slice.start_frame, nf);
                    sl_end = std::min(slice.end_frame, nf);
                }
                slice_len = (sl_end > sl_start) ? (sl_end - sl_start) : 0;
                if (slice_len == 0) return;
                sl_gain = slice.gain;
                sl_choke = slice.choke_group;
            }
        }

        uint8_t eff_choke = (choke_group > 0) ? choke_group : sl_choke;
        const auto v_mode = m_voice_mode.load(std::memory_order_relaxed);

        // 1. Choke Evaluation:
        for (auto& v : m_voices) {
            if (!v.active || v.is_fading_out) continue;

            bool should_choke = false;
            if (v_mode == VoiceMode::Monophonic) {
                // In Monophonic mode: every trigger chokes all previous voices
                should_choke = true;
            } else {
                // In Polyphonic mode:
                // Case A: Exclusive Choke Group (e.g. Open Hat vs Closed Hat in Group 1)
                if (eff_choke > 0 && v.choke_group == eff_choke) {
                    should_choke = true;
                }
                // Case B: Same Slice Retrigger Choke (prevents acoustic comb filtering / flamming)
                else if (v.slice_id == slice_id) {
                    should_choke = true;
                }
            }

            if (should_choke) {
                v.is_fading_out = true;
                const uint32_t choke_fade = use_live_synth ? 192u : kMicroFadeFrames; // 4 ms silky synth crossfade
                v.fade_out_remaining = choke_fade;
                v.fade_out_total = choke_fade;
            }
        }

        // 2. Allocate an idle voice, or recycle the oldest/fading voice:
        SliceVoice* target = nullptr;
        for (auto& v : m_voices) {
            if (!v.active) {
                target = &v;
                break;
            }
        }

        if (!target) {
            uint64_t oldest_age = UINT64_MAX;
            for (auto& v : m_voices) {
                if (v.is_fading_out) {
                    target = &v;
                    break;
                }
                if (v.age < oldest_age) {
                    oldest_age = v.age;
                    target = &v;
                }
            }
        }

        if (!target) return;

        // 3. Initialize target voice:
        const bool pt_mode = !use_live_synth && !is_custom_range && m_slice_play_through.load(std::memory_order_relaxed);
        double init_playhead = reverse ? static_cast<double>(slice_len - 1) : 0.0;
        if (pt_mode && m_clip && slice_id < m_clip->slices().size()) {
            const auto& raw_sl = m_clip->slices()[slice_id];
            const uint32_t clamped_s = std::clamp(raw_sl.start_frame, sl_start, sl_end - 1u) - sl_start;
            const uint32_t clamped_e = std::clamp(raw_sl.end_frame > 0 ? raw_sl.end_frame - 1u : sl_start, sl_start, sl_end - 1u) - sl_start;
            init_playhead = reverse ? static_cast<double>(clamped_e) : static_cast<double>(clamped_s);
        }
        target->active = true;
        target->slice_id = slice_id;
        target->start_frame = sl_start;
        target->end_frame = sl_end;
        target->playhead = init_playhead;
        target->play_through = pt_mode;
        target->velocity = velocity;
        target->slice_gain = sl_gain;
        target->pitch_ratio = std::clamp(pitch_ratio, 0.125f, 8.0f);
        target->pan = std::clamp(pan, -1.0f, 1.0f);
        target->reverse = reverse;
        target->choke_group = eff_choke;
        target->age = ++m_voice_age_counter;
        target->is_live_synth = use_live_synth;

        if (use_live_synth) {
            const uint32_t safe_sr = (sample_rate > 0) ? sample_rate : 48000;
            const auto wf = static_cast<dsp::Waveform>(std::clamp<uint8_t>(
                m_live_synth_waveform.load(std::memory_order_relaxed), 0, 3));
            const float freq = m_live_synth_root_hz.load(std::memory_order_relaxed) * target->pitch_ratio;
            target->osc.init(safe_sr);
            target->osc.set_waveform(wf);
            target->osc.set_frequency(freq);
            target->osc.reset_phase();
        }

        // Envelope decay
        if (decay_ms > 0.0f && sample_rate > 0) {
            target->decay_frames = static_cast<uint32_t>((decay_ms * static_cast<float>(sample_rate)) / 1000.0f);
        } else {
            target->decay_frames = 0;
        }
        target->elapsed_frames = 0;

        // Drive & Sends
        target->drive = std::clamp(drive, 0.0f, 1.0f);
        target->send_a = std::clamp(send_a, 0.0f, 1.0f);
        target->send_b = std::clamp(send_b, 0.0f, 1.0f);

        // Filter initialization
        if (cutoff < 19500.0f || ftype != dsp::FilterType::Lowpass || res > 0.8f) {
            target->filter_enabled = true;
            target->filter_l.init(sample_rate);
            target->filter_l.set_type(ftype);
            target->filter_l.set_cutoff(cutoff);
            target->filter_l.set_q(res);

            target->filter_r.init(sample_rate);
            target->filter_r.set_type(ftype);
            target->filter_r.set_cutoff(cutoff);
            target->filter_r.set_q(res);
        } else {
            target->filter_enabled = false;
        }

        // Fresh one-shot voice trigger preserves attack transient 1:1 (zero initial fade-in).
        // Micro-fade out (anti-click) is applied exclusively to choked playing voices.
        target->fade_in_remaining = 0;
        target->fade_in_total = 0;
        target->is_fading_out = false;
        const LoopMode eff_lm = is_custom_range ? LoopMode::Off : loop_mode();
        target->loop_mode = eff_lm;
        target->loop_clip = (eff_lm != LoopMode::Off);
        target->ping_pong_rev = reverse;
        // Resolve loop region [loop_start .. loop_end] relative to sl_start
        uint32_t rel_ls = 0u;
        uint32_t rel_le = slice_len;
        if (!use_live_synth && eff_lm != LoopMode::Off && slice_len > 16u) {
            const uint32_t raw_ls = m_loop_start_frame.load(std::memory_order_relaxed);
            const uint32_t raw_le = m_loop_end_frame.load(std::memory_order_relaxed);
            if (raw_le > raw_ls + 16u && raw_ls >= sl_start && raw_le <= sl_end) {
                rel_ls = raw_ls - sl_start;
                rel_le = raw_le - sl_start;
            }
        }
        target->loop_start = rel_ls;
        target->loop_end = (rel_le > rel_ls) ? rel_le : slice_len;

        // Per-Channel ADSR Amp Envelope initialization (smooth exponential Decay/Release + anti-click attack)
        const float sr_f = static_cast<float>(std::max<uint32_t>(1000u, sample_rate));
        if (m_amp_env_enabled.load(std::memory_order_relaxed)) {
            const float a_ms = std::max(1.5f, m_env_attack_ms.load(std::memory_order_relaxed));
            const float d_ms = std::max(4.0f, m_env_decay_ms.load(std::memory_order_relaxed));
            const float s_lvl = m_env_sustain.load(std::memory_order_relaxed);
            const float r_ms = std::max(4.0f, m_env_release_ms.load(std::memory_order_relaxed));

            target->env_sustain_lvl = s_lvl;
            target->env_stage = SliceVoice::EnvStage::Attack;
            target->env_level = 0.0f;
            target->env_attack_inc = 1.0f / std::max(1.0f, (a_ms * 0.001f) * sr_f);
            // Smooth analog exponential decay/release (~60 dB fall over d_ms / r_ms)
            target->env_decay_coeff   = std::exp(-4.6f / std::max(1.0f, (d_ms * 0.001f) * sr_f));
            target->env_release_coeff = std::exp(-6.2f / std::max(1.0f, (r_ms * 0.001f) * sr_f));
        } else {
            target->env_stage = SliceVoice::EnvStage::Off;
            target->env_level = 1.0f;
        }

        m_last_velocity.store(velocity, std::memory_order_relaxed);
        m_trigger_counter.fetch_add(1, std::memory_order_relaxed);
    }

    inline void render_voice_frame(SliceVoice& v, float fade_gain,
                                   float& out_l, float& out_r,
                                   float& s_a_l, float& s_a_r,
                                   float& s_b_l, float& s_b_r,
                                   double rate_ratio = 1.0) noexcept {
        uint32_t slice_len = 0;
        if (!v.is_live_synth) {
            if (!m_clip) { v.active = false; return; }
            slice_len = (v.end_frame > v.start_frame) ? (v.end_frame - v.start_frame) : 0;
            if (slice_len == 0 || v.playhead < 0.0 || v.playhead >= static_cast<double>(slice_len)) {
                v.active = false;
                return;
            }
        }

        // Trigger release or micro-fade out if fixed step decay reached
        if (v.decay_frames > 0 && v.elapsed_frames >= v.decay_frames) {
            if (v.env_stage != SliceVoice::EnvStage::Off) {
                if (v.env_stage != SliceVoice::EnvStage::Release) {
                    v.env_stage = SliceVoice::EnvStage::Release;
                }
            } else if (!v.is_fading_out) {
                v.is_fading_out = true;
                v.fade_out_remaining = kMicroFadeFrames;
                v.fade_out_total = kMicroFadeFrames;
            }
        }
        v.elapsed_frames++;

        // Step ADSR Amp Envelope if active (analog exponential Decay/Release -> zero click elbows)
        float env_gain = 1.0f;
        if (v.env_stage != SliceVoice::EnvStage::Off) {
            switch (v.env_stage) {
                case SliceVoice::EnvStage::Attack:
                    v.env_level += v.env_attack_inc;
                    if (v.env_level >= 1.0f) {
                        v.env_level = 1.0f;
                        v.env_stage = SliceVoice::EnvStage::Decay;
                    }
                    break;
                case SliceVoice::EnvStage::Decay:
                    v.env_level = v.env_sustain_lvl + (v.env_level - v.env_sustain_lvl) * v.env_decay_coeff;
                    if (v.env_level <= v.env_sustain_lvl + 0.0008f) {
                        v.env_level = v.env_sustain_lvl;
                        v.env_stage = SliceVoice::EnvStage::Sustain;
                        if (v.env_sustain_lvl <= 0.0005f) {
                            v.active = false;
                            return;
                        }
                    }
                    break;
                case SliceVoice::EnvStage::Sustain:
                    v.env_level = v.env_sustain_lvl;
                    break;
                case SliceVoice::EnvStage::Release:
                    v.env_level *= v.env_release_coeff;
                    if (v.env_level <= 0.0003f) {
                        v.env_level = 0.0f;
                        v.active = false;
                        return;
                    }
                    break;
                case SliceVoice::EnvStage::Off:
                    break;
            }
            env_gain = v.env_level;
        }

        float sample_l = 0.0f;
        float sample_r = 0.0f;
        if (v.is_live_synth) {
            const auto wf = static_cast<dsp::Waveform>(std::clamp<uint8_t>(
                m_live_synth_waveform.load(std::memory_order_relaxed), 0, 3));
            v.osc.set_waveform(wf);
            const float osc_s = v.osc.process_sample() * 0.42f;
            sample_l = osc_s;
            sample_r = osc_s;
        } else {
            double global_pos = static_cast<double>(v.start_frame) + v.playhead;
            const float* src_l = m_clip->channel(0);
            const float* src_r = (m_clip->num_channels() > 1) ? m_clip->channel(1) : src_l;
            const uint32_t total_nf = m_clip->num_frames();
            if (v.loop_clip) {
                sample_l = dsp::sample_hermite_wrapped(src_l, global_pos, total_nf);
                sample_r = dsp::sample_hermite_wrapped(src_r, global_pos, total_nf);
            } else {
                sample_l = dsp::sample_hermite(src_l, global_pos, total_nf);
                sample_r = dsp::sample_hermite(src_r, global_pos, total_nf);
            }

            // Click-Free Equal-Power Loop Crossfade at Forward Loop Seam!
            if (v.loop_mode == LoopMode::Forward && !v.reverse) {
                const double ls = static_cast<double>(v.loop_start);
                const double le = static_cast<double>((v.loop_end > v.loop_start) ? v.loop_end : slice_len);
                const double loop_span = le - ls;
                const float xf_ms = m_loop_crossfade_ms.load(std::memory_order_relaxed);
                if (xf_ms > 0.05f && loop_span >= 32.0) {
                    const double xf_frames = std::min(
                        static_cast<double>(xf_ms) * 0.001 * static_cast<double>(std::max(1u, m_clip->sample_rate())),
                        loop_span * 0.45);
                    if (xf_frames >= 4.0 && v.playhead >= (le - xf_frames) && v.playhead < le) {
                        const double t = std::clamp((v.playhead - (le - xf_frames)) / xf_frames, 0.0, 1.0);
                        const float ang = static_cast<float>(t * 1.5707963267948966);
                        const float g_out = std::cos(ang);
                        const float g_in  = std::sin(ang);
                        double pre_gpos = static_cast<double>(v.start_frame) + ls - xf_frames + (v.playhead - (le - xf_frames));
                        if (pre_gpos < 0.0) {
                            pre_gpos = static_cast<double>(v.start_frame) + ls + (v.playhead - (le - xf_frames));
                        }
                        const float pl = dsp::sample_hermite(src_l, pre_gpos, total_nf);
                        const float pr = dsp::sample_hermite(src_r, pre_gpos, total_nf);
                        sample_l = sample_l * g_out + pl * g_in;
                        sample_r = sample_r * g_out + pr * g_in;
                    }
                }
            }
        }

        // 1. Per-Voice Filter Processing (Parameter Locks)
        if (v.filter_enabled) {
            sample_l = v.filter_l.process_sample(sample_l);
            sample_r = v.filter_r.process_sample(sample_r);
        }

        // 2. Per-Voice Soft Saturation Drive
        if (v.drive > 0.001f) {
            float drive_gain = 1.0f + v.drive * 4.0f;
            sample_l = std::tanh(sample_l * drive_gain);
            sample_r = std::tanh(sample_r * drive_gain);
        }

        // 3. Constant power stereo panning (0 dB center, +3 dB hard pan)
        const float total_gain = v.velocity * v.slice_gain * fade_gain * env_gain;
        const float norm_pan = std::clamp(v.pan, -1.0f, 1.0f);
        const float theta = (norm_pan + 1.0f) * 0.25f * 3.14159265358979323846f;
        const float pan_l = std::cos(theta) * 1.41421356f;
        const float pan_r = std::sin(theta) * 1.41421356f;

        out_l += sample_l * total_gain * pan_l;
        out_r += sample_r * total_gain * pan_r;

        // 4. Per-Step / Per-Voice Aux Sends
        if (v.send_a > 0.0001f) {
            const float gain_a = total_gain * v.send_a;
            s_a_l += sample_l * gain_a * pan_l;
            s_a_r += sample_r * gain_a * pan_r;
        }
        if (v.send_b > 0.0001f) {
            const float gain_b = total_gain * v.send_b;
            s_b_l += sample_l * gain_b * pan_l;
            s_b_r += sample_r * gain_b * pan_r;
        }

        if (!v.is_live_synth) {
            const double tune_mult = static_cast<double>(m_sample_tune_ratio.load(std::memory_order_relaxed));
            const double step_advance = rate_ratio * static_cast<double>(v.pitch_ratio) * tune_mult;
            const double ls = static_cast<double>(v.loop_start);
            const double le = static_cast<double>((v.loop_end > v.loop_start) ? v.loop_end : slice_len);
            const double loop_span = std::max(1.0, le - ls);

            if (v.loop_mode == LoopMode::PingPong && loop_span >= 4.0) {
                if (v.ping_pong_rev) {
                    v.playhead -= step_advance;
                    if (v.playhead <= ls) {
                        v.playhead = std::min(le - 1e-4, ls + (ls - v.playhead));
                        v.ping_pong_rev = false;
                    }
                } else {
                    v.playhead += step_advance;
                    if (v.playhead >= le) {
                        v.playhead = std::max(ls, le - (v.playhead - le) - 1e-4);
                        v.ping_pong_rev = true;
                    }
                }
            } else if (v.reverse) {
                v.playhead -= step_advance;
                if (v.loop_mode == LoopMode::Forward) {
                    if (v.playhead < ls) {
                        v.playhead = le - std::fmod(ls - v.playhead, loop_span);
                        if (v.playhead >= le) v.playhead = le - 1e-4;
                    }
                } else if (v.playhead < 0.0) {
                    v.active = false;
                }
            } else {
                v.playhead += step_advance;
                if (v.loop_mode == LoopMode::Forward) {
                    if (v.playhead >= le) {
                        v.playhead = ls + std::fmod(v.playhead - ls, loop_span);
                    }
                } else if (v.playhead >= static_cast<double>(slice_len)) {
                    v.active = false;
                }
            }
        }
    }

    inline void render_sample(float& out_l, float& out_r,
                              float& s_a_l, float& s_a_r,
                              float& s_b_l, float& s_b_r,
                              double rate_ratio = 1.0) noexcept {
        for (auto& v : m_voices) {
            if (!v.active) continue;

            float cur_gain = 1.0f;
            if (v.fade_in_remaining > 0) {
                cur_gain = 1.0f - (static_cast<float>(v.fade_in_remaining) / static_cast<float>(v.fade_in_total));
                v.fade_in_remaining--;
            }

            if (v.is_fading_out) {
                if (v.fade_out_remaining > 0) {
                    float out_g = static_cast<float>(v.fade_out_remaining) / static_cast<float>(v.fade_out_total);
                    v.fade_out_remaining--;
                    cur_gain *= out_g;
                    if (v.fade_out_remaining == 0) {
                        v.active = false;
                        v.is_fading_out = false;
                        continue;
                    }
                } else {
                    v.active = false;
                    v.is_fading_out = false;
                    continue;
                }
            }

            render_voice_frame(v, cur_gain, out_l, out_r, s_a_l, s_a_r, s_b_l, s_b_r, rate_ratio);
        }

        float max_env = 0.0f;
        uint64_t newest_age = 0;
        float newest_ph = -1.0f;
        int newest_sl = -1;
        const uint32_t clip_frames = m_clip ? m_clip->num_frames() : 0u;
        for (const auto& v : m_voices) {
            if (v.active) {
                const float lvl = (v.env_stage != SliceVoice::EnvStage::Off) ? v.env_level : 1.0f;
                if (lvl > max_env) max_env = lvl;
                if (!v.is_live_synth && clip_frames > 0 && v.age >= newest_age) {
                    newest_age = v.age;
                    const double gpos = static_cast<double>(v.start_frame) + v.playhead;
                    newest_ph = static_cast<float>(std::clamp(gpos / static_cast<double>(clip_frames), 0.0, 1.0));
                    newest_sl = static_cast<int>(v.slice_id);
                }
            }
        }
        m_amp_env_level.store(max_env, std::memory_order_relaxed);
        m_live_playhead_norm.store(newest_ph, std::memory_order_relaxed);
        m_live_slice_id.store(newest_sl, std::memory_order_relaxed);
    }

    inline void render_sample(float& out_l, float& out_r, double rate_ratio = 1.0) noexcept {
        float dummy_sa_l = 0.0f, dummy_sa_r = 0.0f, dummy_sb_l = 0.0f, dummy_sb_r = 0.0f;
        render_sample(out_l, out_r, dummy_sa_l, dummy_sa_r, dummy_sb_l, dummy_sb_r, rate_ratio);
    }

    // ------------------------------------------------------------------------
    // Pitch-Preserving Real-Time WSOLA Time-Stretch Voice Helpers (Zero Alloc)
    // ------------------------------------------------------------------------
    void release_wsola_voice() noexcept {
        m_note_off_counter.fetch_add(1, std::memory_order_relaxed);
        if (!m_wsola_voice.active) return;
        if (m_wsola_voice.env_stage != SliceVoice::EnvStage::Off) {
            if (m_wsola_voice.env_stage != SliceVoice::EnvStage::Release) {
                m_wsola_voice.env_stage = SliceVoice::EnvStage::Release;
            }
        } else if (!m_wsola_voice.is_fading_out) {
            m_wsola_voice.is_fading_out = true;
            m_wsola_voice.fade_out_remaining = kMicroFadeFrames;
            m_wsola_voice.fade_out_total = kMicroFadeFrames;
        }
    }

    void start_wsola_voice(uint32_t slice_id, float velocity, float pitch_ratio,
                           float pan, float filter_cutoff, float filter_res,
                           dsp::FilterType filter_type, float decay_ms,
                           float drive, float send_a, float send_b,
                           uint32_t engine_sr, double sync_mult,
                           uint32_t custom_start = 0, uint32_t custom_end = 0) noexcept {
        if (!m_clip || m_clip->num_frames() == 0) return;
        const uint32_t total_nf = m_clip->num_frames();

        uint32_t start_f = 0;
        uint32_t end_f = total_nf;
        float slice_gain = 1.0f;
        if (custom_end > custom_start && custom_end <= total_nf) {
            start_f = custom_start;
            end_f = custom_end;
        } else {
            const uint32_t rs = std::min(m_sample_start_frame.load(std::memory_order_relaxed), total_nf > 1u ? total_nf - 1u : 0u);
            const uint32_t re_raw = m_sample_end_frame.load(std::memory_order_relaxed);
            const uint32_t re = (re_raw > rs && re_raw <= total_nf) ? re_raw : total_nf;
            const auto& slices = m_clip->slices();
            if (!slices.empty() && slice_id < slices.size()) {
                const auto& sl = slices[slice_id];
                start_f = std::clamp(sl.start_frame, rs, re > 1u ? re - 1u : rs);
                end_f = m_slice_play_through.load(std::memory_order_relaxed)
                    ? re
                    : std::clamp(sl.end_frame, start_f + 1u, re);
                slice_gain = sl.gain;
            } else {
                start_f = rs;
                end_f = re;
            }
        }
        if (end_f <= start_f) { start_f = 0; end_f = total_nf; }

        const auto lm = static_cast<LoopMode>(std::min<uint8_t>(m_loop_mode.load(std::memory_order_relaxed), 2));
        const bool loop_on = (lm != LoopMode::Off) || m_loop_clip.load(std::memory_order_relaxed);
        uint32_t lp_s = std::clamp(m_loop_start_frame.load(std::memory_order_relaxed), start_f, end_f > 1u ? end_f - 1u : start_f);
        uint32_t lp_e_raw = m_loop_end_frame.load(std::memory_order_relaxed);
        uint32_t lp_e = (lp_e_raw > lp_s + 16u && lp_e_raw <= end_f) ? lp_e_raw : end_f;

        if (m_wsola.clip().get() != m_clip.get()) {
            m_wsola.set_clip(m_clip);
        }
        m_wsola.set_beat_sync(false);
        m_wsola.set_loop(loop_on);
        m_wsola.set_loop_range(loop_on ? lp_s : start_f, loop_on ? lp_e : end_f);
        m_wsola.set_playhead(static_cast<double>(start_f));
        const float eff_stretch = static_cast<float>(std::clamp(1.0 / std::max(0.0625, sync_mult), 0.0625, 16.0));
        m_wsola.set_stretch_factor(eff_stretch);
        const float tune_ratio = m_sample_tune_ratio.load(std::memory_order_relaxed);
        const float total_pr = std::clamp(pitch_ratio * tune_ratio, 0.125f, 8.0f);
        m_wsola.set_pitch_semitones(12.0f * std::log2(total_pr));

        auto& v = m_wsola_voice;
        v = SliceVoice{};
        v.active = true;
        v.slice_id = slice_id;
        v.start_frame = start_f;
        v.end_frame = end_f;
        v.velocity = std::clamp(velocity, 0.0f, 1.0f);
        v.slice_gain = slice_gain;
        v.pitch_ratio = std::clamp(pitch_ratio, 0.125f, 8.0f);
        v.pan = std::clamp(pan, -1.0f, 1.0f);
        v.drive = std::clamp(drive, 0.0f, 1.0f);
        v.send_a = std::clamp(send_a, 0.0f, 1.0f);
        v.send_b = std::clamp(send_b, 0.0f, 1.0f);
        v.fade_in_total = kMicroFadeFrames;
        v.fade_in_remaining = kMicroFadeFrames;
        v.decay_frames = (decay_ms > 0.0f) ? static_cast<uint32_t>((decay_ms * 0.001f) * static_cast<float>(engine_sr)) : 0u;

        if (filter_cutoff < 19500.0f || filter_type != dsp::FilterType::Lowpass || filter_res > 0.8f) {
            v.filter_enabled = true;
            v.filter_l.init(engine_sr); v.filter_l.set_type(filter_type); v.filter_l.set_cutoff(filter_cutoff); v.filter_l.set_q(filter_res);
            v.filter_r.init(engine_sr); v.filter_r.set_type(filter_type); v.filter_r.set_cutoff(filter_cutoff); v.filter_r.set_q(filter_res);
        }

        if (m_amp_env_enabled.load(std::memory_order_relaxed)) {
            const float sr_f = static_cast<float>(std::max(1u, engine_sr));
            const float a_ms = std::max(1.5f, m_env_attack_ms.load(std::memory_order_relaxed));
            const float d_ms = std::max(4.0f, m_env_decay_ms.load(std::memory_order_relaxed));
            const float s_lvl = std::clamp(m_env_sustain.load(std::memory_order_relaxed), 0.0f, 1.0f);
            const float r_ms = std::max(4.0f, m_env_release_ms.load(std::memory_order_relaxed));
            v.env_stage = SliceVoice::EnvStage::Attack;
            v.env_level = 0.0f;
            v.env_attack_inc = 1.0f / std::max(1.0f, a_ms * 0.001f * sr_f);
            v.env_decay_coeff = std::exp(-4.6f / std::max(1.0f, d_ms * 0.001f * sr_f));
            v.env_sustain_lvl = s_lvl;
            v.env_release_coeff = std::exp(-6.2f / std::max(1.0f, r_ms * 0.001f * sr_f));
        }

        m_last_velocity.store(v.velocity, std::memory_order_relaxed);
        m_trigger_counter.fetch_add(1, std::memory_order_relaxed);
    }

    void render_wsola_block(Sample* out_l, Sample* out_r,
                            Sample* s_a_l_ptr, Sample* s_a_r_ptr,
                            Sample* s_b_l_ptr, Sample* s_b_r_ptr,
                            Sample* ext_send_a_l, Sample* ext_send_a_r,
                            Sample* ext_send_b_l, Sample* ext_send_b_r,
                            uint32_t frames, uint32_t engine_sr, double sync_mult) noexcept {
        auto& v = m_wsola_voice;
        if (!v.active || !m_clip || frames == 0) {
            m_amp_env_level.store(0.0f, std::memory_order_relaxed);
            m_live_playhead_norm.store(-1.0f, std::memory_order_relaxed);
            m_live_slice_id.store(-1, std::memory_order_relaxed);
            return;
        }

        // Live real-time tempo & tune tracking while playing!
        const float eff_stretch = static_cast<float>(std::clamp(1.0 / std::max(0.0625, sync_mult), 0.0625, 16.0));
        m_wsola.set_stretch_factor(eff_stretch);
        const float tune_ratio = m_sample_tune_ratio.load(std::memory_order_relaxed);
        const float total_pr = std::clamp(v.pitch_ratio * tune_ratio, 0.125f, 8.0f);
        m_wsola.set_pitch_semitones(12.0f * std::log2(total_pr));

        const auto lm = static_cast<LoopMode>(std::min<uint8_t>(m_loop_mode.load(std::memory_order_relaxed), 2));
        const bool loop_on = (lm != LoopMode::Off) || m_loop_clip.load(std::memory_order_relaxed);
        m_wsola.set_loop(loop_on);

        const float norm_pan = std::clamp(v.pan, -1.0f, 1.0f);
        const float theta = (norm_pan + 1.0f) * 0.25f * 3.14159265358979323846f;
        const float pan_l = std::cos(theta) * 1.41421356f;
        const float pan_r = std::sin(theta) * 1.41421356f;

        float tmp_l[256];
        float tmp_r[256];
        uint32_t pos = 0;
        while (pos < frames && v.active) {
            const uint32_t blk = std::min<uint32_t>(256u, frames - pos);
            m_wsola.render(tmp_l, tmp_r, blk, engine_sr, 120.0, true);

            for (uint32_t i = 0; i < blk; ++i) {
                if (!v.active) break;
                float cur_gain = 1.0f;
                if (v.fade_in_remaining > 0) {
                    cur_gain = 1.0f - (static_cast<float>(v.fade_in_remaining) / static_cast<float>(std::max(1u, v.fade_in_total)));
                    --v.fade_in_remaining;
                }
                if (v.is_fading_out) {
                    if (v.fade_out_remaining > 0) {
                        cur_gain *= static_cast<float>(v.fade_out_remaining) / static_cast<float>(std::max(1u, v.fade_out_total));
                        --v.fade_out_remaining;
                        if (v.fade_out_remaining == 0) { v.active = false; break; }
                    } else {
                        v.active = false;
                        break;
                    }
                }
                if (v.decay_frames > 0) {
                    if (v.elapsed_frames >= v.decay_frames) { v.active = false; break; }
                    const float p = static_cast<float>(v.elapsed_frames) / static_cast<float>(v.decay_frames);
                    cur_gain *= (1.0f - p) * (1.0f - p);
                    ++v.elapsed_frames;
                }
                float env_gain = 1.0f;
                if (v.env_stage != SliceVoice::EnvStage::Off) {
                    switch (v.env_stage) {
                        case SliceVoice::EnvStage::Attack:
                            v.env_level += v.env_attack_inc;
                            if (v.env_level >= 1.0f) { v.env_level = 1.0f; v.env_stage = SliceVoice::EnvStage::Decay; }
                            break;
                        case SliceVoice::EnvStage::Decay:
                            v.env_level = v.env_sustain_lvl + (v.env_level - v.env_sustain_lvl) * v.env_decay_coeff;
                            if (std::abs(v.env_level - v.env_sustain_lvl) < 0.0005f) {
                                v.env_level = v.env_sustain_lvl;
                                v.env_stage = SliceVoice::EnvStage::Sustain;
                                if (v.env_sustain_lvl <= 0.0005f) { v.active = false; continue; }
                            }
                            break;
                        case SliceVoice::EnvStage::Sustain:
                            v.env_level = v.env_sustain_lvl;
                            break;
                        case SliceVoice::EnvStage::Release:
                            v.env_level *= v.env_release_coeff;
                            if (v.env_level <= 0.0003f) { v.env_level = 0.0f; v.active = false; continue; }
                            break;
                        case SliceVoice::EnvStage::Off: break;
                    }
                    env_gain = v.env_level;
                }

                float sl = tmp_l[i];
                float sr = tmp_r[i];
                if (v.filter_enabled) {
                    sl = v.filter_l.process_sample(sl);
                    sr = v.filter_r.process_sample(sr);
                }
                if (v.drive > 0.001f) {
                    const float dg = 1.0f + v.drive * 4.0f;
                    sl = std::tanh(sl * dg);
                    sr = std::tanh(sr * dg);
                }
                const float g = v.velocity * v.slice_gain * cur_gain * env_gain;
                const uint32_t out_i = pos + i;
                out_l[out_i] += sl * g * pan_l;
                out_r[out_i] += sr * g * pan_r;

                const float sa_l = (v.send_a > 0.0001f) ? (sl * g * v.send_a * pan_l) : 0.0f;
                const float sa_r = (v.send_a > 0.0001f) ? (sr * g * v.send_a * pan_r) : 0.0f;
                const float sb_l = (v.send_b > 0.0001f) ? (sl * g * v.send_b * pan_l) : 0.0f;
                const float sb_r = (v.send_b > 0.0001f) ? (sr * g * v.send_b * pan_r) : 0.0f;
                s_a_l_ptr[out_i] = sa_l; s_a_r_ptr[out_i] = sa_r;
                s_b_l_ptr[out_i] = sb_l; s_b_r_ptr[out_i] = sb_r;
                if (ext_send_a_l) ext_send_a_l[out_i] = sa_l;
                if (ext_send_a_r) ext_send_a_r[out_i] = sa_r;
                if (ext_send_b_l) ext_send_b_l[out_i] = sb_l;
                if (ext_send_b_r) ext_send_b_r[out_i] = sb_r;
            }
            if (!loop_on && m_wsola.is_finished()) {
                v.active = false;
            }
            pos += blk;
        }

        if (v.active && m_clip->num_frames() > 0) {
            const float lvl = (v.env_stage != SliceVoice::EnvStage::Off) ? v.env_level : 1.0f;
            m_amp_env_level.store(lvl, std::memory_order_relaxed);
            m_live_playhead_norm.store(
                static_cast<float>(std::clamp(m_wsola.playhead() / static_cast<double>(m_clip->num_frames()), 0.0, 1.0)),
                std::memory_order_relaxed);
            m_live_slice_id.store(static_cast<int>(v.slice_id), std::memory_order_relaxed);
        } else {
            m_amp_env_level.store(0.0f, std::memory_order_relaxed);
            m_live_playhead_norm.store(-1.0f, std::memory_order_relaxed);
            m_live_slice_id.store(-1, std::memory_order_relaxed);
        }
    }

    std::shared_ptr<sampling::AudioClip> m_clip;
    std::shared_ptr<ISynthEngine> m_synth_engine;
    std::array<Pattern, kMaxPatterns> m_patterns{};

    std::atomic<uint32_t> m_current_pattern{0};
    std::atomic<uint32_t> m_queued_pattern{0};
    std::atomic<bool> m_has_queued_pattern{false};
    std::atomic<PatternSwitchMode> m_switch_mode{PatternSwitchMode::BarQuantized};
    std::atomic<VoiceMode> m_voice_mode{VoiceMode::Monophonic};
    std::atomic<uint32_t> m_current_step{0};

    static constexpr size_t kMaxVoices = 16;
    std::array<SliceVoice, kMaxVoices> m_voices{};
    uint64_t m_voice_age_counter{0};

    RingBuffer<ManualTrigger> m_manual_queue;

    AudioBuffer m_send_a_buffer{2, 8192};
    AudioBuffer m_send_b_buffer{2, 8192};

    // Per-Channel ADSR Amp Envelope & Modulation Sync State
    std::atomic<bool> m_amp_env_enabled{false};
    std::atomic<float> m_env_attack_ms{2.0f};
    std::atomic<float> m_env_decay_ms{180.0f};
    std::atomic<float> m_env_sustain{0.55f};
    std::atomic<float> m_env_release_ms{160.0f};
    std::atomic<bool> m_loop_clip{false};
    std::atomic<uint8_t> m_loop_mode{static_cast<uint8_t>(LoopMode::Off)};
    std::atomic<uint32_t> m_sample_start_frame{0};
    std::atomic<uint32_t> m_sample_end_frame{0};
    std::atomic<uint32_t> m_loop_start_frame{0};
    std::atomic<uint32_t> m_loop_end_frame{0};
    std::atomic<float> m_sample_tune_ratio{1.0f};
    std::atomic<bool> m_slice_play_through{false};
    std::atomic<float> m_beat_sync_bars{0.0f};
    std::atomic<float> m_sample_base_bpm{120.0f};
    std::atomic<bool> m_bpm_sync_enabled{false};
    std::atomic<uint8_t> m_warp_mode{static_cast<uint8_t>(WarpMode::Repitch)};
    std::atomic<float> m_loop_crossfade_ms{6.0f};
    sampling::WsolaStreamer m_wsola{};
    SliceVoice m_wsola_voice{};
    std::atomic<float> m_live_playhead_norm{-1.0f};
    std::atomic<int> m_live_slice_id{-1};
    std::atomic<bool> m_live_synth_enabled{false};
    std::atomic<uint8_t> m_live_synth_waveform{static_cast<uint8_t>(dsp::Waveform::Saw)};
    std::atomic<float> m_live_synth_root_hz{130.81278265f};

    std::atomic<uint64_t> m_trigger_counter{0};
    std::atomic<uint64_t> m_note_off_counter{0};
    std::atomic<float> m_last_velocity{1.0f};
    std::atomic<float> m_amp_env_level{0.0f};
};

} // namespace audio_core::sequencer

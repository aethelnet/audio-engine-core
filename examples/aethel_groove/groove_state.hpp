#pragma once

#include "groove_dsp.hpp"

#include "audio_core/mixer_graph.hpp"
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
#include <utility>
#include <vector>

namespace aethel_groove {

enum class Perspective : int {
    FlRack = 0,
    RenoiseTracker = 1,
    Modulation = 2,
    Mixer = 3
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

inline constexpr int kNumChannels = 6;
inline constexpr int kNumPatterns = 8;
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

inline const char* waveform_label(audio_core::dsp::Waveform wf) noexcept {
    switch (wf) {
        case audio_core::dsp::Waveform::Saw: return "SAW";
        case audio_core::dsp::Waveform::Square: return "SQR";
        case audio_core::dsp::Waveform::Triangle: return "TRI";
        case audio_core::dsp::Waveform::Sine: return "SIN";
    }
    return "SAW";
}

struct GrooveChannel {
    int index{0};
    ChannelKind kind{ChannelKind::SampleSlot};
    std::string label;
    std::string wav_path;
    std::string wav_filename;
    audio_core::dsp::Waveform synth_waveform{audio_core::dsp::Waveform::Saw};
    float accent_rgb[3]{0.12f, 0.38f, 0.85f};

    audio_core::Track* track{nullptr};
    std::shared_ptr<audio_core::sequencer::StepSequencer> seq;
    std::shared_ptr<LiquidOdeLpgInsert> ode_lpg;
};

struct GrooveApp {
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kBlockFrames = 512;

    // Single-threaded inline RT execution for 6 tracks -> zero futex wakeups / zero RT priority inversion!
    audio_core::MixerGraph mixer{kBlockFrames, false};
    std::array<GrooveChannel, kNumChannels> channels{};
    std::shared_ptr<MasterChainInsert> master_chain;

    Perspective view{Perspective::FlRack};
    Perspective last_seq_view{Perspective::FlRack};
    bool is_playing{false};
    bool rec_armed{false};
    float bpm{124.0f};
    float swing{0.08f};
    int num_steps{16};
    int active_pattern{0};

    int selected_ch{4};
    int selected_step{0};
    int selected_mod_src{1}; // Start focused on ENV A (Multi-Point Custom Envelope!)
    int inspected_mod_dst{0}; // Target shown in Combined Result Waveform strip

    // FL Graph Editor state
    bool show_graph_editor{true};
    GraphLane graph_lane{GraphLane::Cutoff};

    // Renoise Tracker cursor & editing state
    int tracker_row{0};
    int tracker_ch{4};
    int tracker_octave{3};
    int tracker_edit_step{1};
    bool tracker_auto_scroll{true};

    // Global Computer MIDI Keyboard state
    int held_key_index{-1};
    int held_key_midi{-1};
    int rec_note_on_step{-1};

    // Sample browser & Right Inspector state
    bool show_browser{false};
    bool show_inspector{true};
    std::string browser_dir;
    std::vector<std::filesystem::path> browser_dirs;
    std::vector<std::filesystem::path> browser_wavs;
    std::string status_banner{"SPACE: Play | TAB: FL <-> Tracker | Z..M/Q..U: Play Notes | Shift+Click: OFF | Drag: Pitch/Graph"};

    std::string audio_driver_label{"Initializing..."};
    std::function<std::vector<std::pair<std::string, std::string>>()> list_output_sinks;
    std::function<std::string()> get_active_sink_display;
    std::function<bool(const std::string&)> set_output_sink;

    void init() {
        mixer.clock().set_sample_rate(kSampleRate);
        mixer.clock().set_bpm(bpm);
        mixer.clock().set_playing(false);

        master_chain = std::make_shared<MasterChainInsert>();
        master_chain->init(kSampleRate);
        master_chain->set_comp_amount(0.25f);
        master_chain->set_limiter_enabled(true);
        mixer.master_bus().slot(0).set_processor(master_chain);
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

        const std::array<InitSpec, kNumChannels> specs = {{
            {"S1 · SAMPLE 1",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.84f, 0.30f, 0.20f},
            {"S2 · SAMPLE 2",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.85f, 0.50f, 0.10f},
            {"S3 · SAMPLE 3",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.12f, 0.58f, 0.52f},
            {"S4 · SAMPLE 4",   ChannelKind::SampleSlot, audio_core::dsp::Waveform::Sine,     0, 14000.0f, 0.15f, 0.40f, 0.08f, 1.0f, 180.0f, 0.70f, 120.0f, 0.48f, 0.36f, 0.78f},
            {"CH5 · ACID SAW",  ChannelKind::SynthVoice, audio_core::dsp::Waveform::Saw,      1,   720.0f, 0.45f, 0.40f, 0.32f, 2.0f, 190.0f, 0.55f, 110.0f, 0.12f, 0.38f, 0.85f},
            {"CH6 · LPG PLUCK", ChannelKind::SynthVoice, audio_core::dsp::Waveform::Triangle, 4,  2800.0f, 0.35f, 0.65f, 0.22f, 1.0f, 220.0f, 0.35f, 240.0f, 0.16f, 0.62f, 0.35f},
        }};

        for (int i = 0; i < kNumChannels; ++i) {
            auto& ch = channels[i];
            const auto& sp = specs[i];
            ch.index = i;
            ch.kind = sp.kind;
            ch.label = sp.name;
            ch.synth_waveform = sp.wf;
            ch.accent_rgb[0] = sp.r;
            ch.accent_rgb[1] = sp.g;
            ch.accent_rgb[2] = sp.b;

            ch.track = mixer.allocate_track(ch.label);
            ch.track->route_to_master();
            ch.track->set_gain(0.85f);

            std::shared_ptr<audio_core::sampling::AudioClip> initial_clip = nullptr;
            if (ch.kind == ChannelKind::SynthVoice) {
                initial_clip = make_polyblep_voice_clip(ch.synth_waveform, kSampleRate);
            }
            ch.seq = std::make_shared<audio_core::sequencer::StepSequencer>(initial_clip);
            ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Monophonic);
            ch.seq->set_amp_adsr(sp.env_a, sp.env_d, sp.env_s, sp.env_r);
            ch.seq->set_amp_env_enabled(sp.kind == ChannelKind::SynthVoice);
            ch.seq->set_loop_clip(sp.kind == ChannelKind::SynthVoice);
            ch.seq->set_live_synth(sp.kind == ChannelKind::SynthVoice, ch.synth_waveform);
            for (int p = 0; p < kNumPatterns; ++p) {
                ch.seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
                ch.seq->pattern(p).swing = swing;
            }
            ch.track->set_sequencer(ch.seq);
            ch.track->enable_sequencer(true);

            ch.ode_lpg = std::make_shared<LiquidOdeLpgInsert>();
            ch.ode_lpg->bind_sources(ch.seq.get(), &mixer.clock());
            ch.ode_lpg->init(kSampleRate);
            ch.ode_lpg->set_mode(sp.ode_mode);
            ch.ode_lpg->set_cutoff_hz(sp.cutoff);
            ch.ode_lpg->set_drive(sp.drive);
            ch.ode_lpg->set_memory_depth(sp.mem);
            ch.ode_lpg->set_purest_drive(sp.pdrive);
            ch.track->slot(0).set_processor(ch.ode_lpg);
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

        seed_starter_synth_pattern();
        init_browser_directory();

        if (std::filesystem::exists(default_kit_path())) {
            if (load_kit(default_kit_path())) {
                status_banner = "Loaded saved kit: " + default_kit_path();
            }
        }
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

    void sync_pattern_meta() {
        for (auto& ch : channels) {
            for (int p = 0; p < kNumPatterns; ++p) {
                ch.seq->pattern(p).num_steps = static_cast<uint32_t>(num_steps);
                ch.seq->pattern(p).swing = swing;
            }
        }
    }

    void select_pattern(int idx, bool immediate) {
        active_pattern = std::clamp(idx, 0, kNumPatterns - 1);
        for (auto& ch : channels) {
            if (immediate || !is_playing) {
                ch.seq->switch_pattern_immediate(static_cast<uint32_t>(active_pattern));
            } else {
                ch.seq->queue_pattern_switch(static_cast<uint32_t>(active_pattern),
                                             audio_core::sequencer::PatternSwitchMode::BarQuantized);
            }
        }
    }

    void swap_clip_safely(GrooveChannel& ch, std::shared_ptr<audio_core::sampling::AudioClip> new_clip) {
        ch.track->enable_sequencer(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ch.seq->stop();
        ch.seq->set_clip(std::move(new_clip));
        ch.track->enable_sequencer(true);
    }

    bool load_sample_into_channel(int ch_idx, const std::string& path) {
        if (ch_idx < 0 || ch_idx >= kNumChannels) return false;
        auto clip = load_wav_clip(path);
        if (!clip) {
            status_banner = "Failed to load WAV: " + path;
            return false;
        }
        auto& ch = channels[ch_idx];
        ch.kind = ChannelKind::SampleSlot;
        ch.wav_path = path;
        ch.wav_filename = std::filesystem::path(path).filename().string();
        ch.seq->set_live_synth(false);
        ch.seq->set_loop_clip(false);
        ch.seq->set_amp_env_enabled(false); // Pure One-Shot by default; user can toggle ENV ON anytime
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
        swap_clip_safely(ch, clip);
        ch.seq->trigger_slice(0, 0.9f);
        status_banner = "Loaded [" + ch.wav_filename + "] into CH" + std::to_string(ch_idx + 1);
        return true;
    }

    void set_synth_waveform(int ch_idx, audio_core::dsp::Waveform wf) {
        if (ch_idx < 0 || ch_idx >= kNumChannels) return;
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
        if (!was_synth) {
            auto clip = make_polyblep_voice_clip(wf, kSampleRate);
            swap_clip_safely(ch, clip);
        }
    }

    void audition_channel(int ch_idx, int midi_note = kRootMidiNote, float vel = 0.9f, bool sustained = false) {
        if (ch_idx < 0 || ch_idx >= kNumChannels) return;
        auto& ch = channels[ch_idx];
        if (!ch.seq->clip() && !ch.seq->is_live_synth_enabled()) return;
        const float auto_decay = (!sustained && ch.kind == ChannelKind::SynthVoice) ? 160.0f : 0.0f;
        ch.seq->trigger_slice(0, vel, midi_to_pitch_ratio(midi_note), false, 0.0f, 0,
                              20000.0f, 0.707f, audio_core::dsp::FilterType::Lowpass,
                              auto_decay, 0.0f);
    }

    void release_channel(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= kNumChannels) return;
        channels[ch_idx].seq->trigger_note_off();
    }

    void auto_chop_channel(int ch_idx) {
        if (ch_idx < 0 || ch_idx >= kNumChannels) return;
        auto& ch = channels[ch_idx];
        if (ch.kind != ChannelKind::SampleSlot || !ch.seq->clip()) return;
        ch.track->enable_sequencer(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        bool ok = ch.seq->auto_chop_and_groove(0.45f, static_cast<size_t>(active_pattern));
        ch.track->enable_sequencer(true);
        if (ok) {
            status_banner = "Auto-Chopped [" + ch.wav_filename + "] into " +
                            std::to_string(ch.seq->clip()->slices().size()) + " slices";
        }
    }

    void init_browser_directory() {
        const char* home = std::getenv("HOME");
        std::filesystem::path base = home ? std::filesystem::path(home) : std::filesystem::path("/");
        if (std::filesystem::is_directory(base / "Music" / "sounds")) {
            browser_dir = (base / "Music" / "sounds").string();
        } else if (std::filesystem::is_directory(base / "Music")) {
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
                if (ext == ".wav") {
                    browser_wavs.push_back(p);
                }
            }
        }
        std::sort(browser_dirs.begin(), browser_dirs.end());
        std::sort(browser_wavs.begin(), browser_wavs.end());
    }

    static std::string default_kit_path() {
        const char* home = std::getenv("HOME");
        std::filesystem::path dir = home ? (std::filesystem::path(home) / ".config" / "aethel_groove")
                                         : std::filesystem::path("/tmp/aethel_groove");
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return (dir / "default_kit.txt").string();
    }

    bool save_kit(const std::string& path) const {
        std::ofstream out(path);
        if (!out.is_open()) return false;
        out << "AETHEL_GROOVE_KIT_V2\n";
        out << "BPM " << bpm << "\n";
        out << "SWING " << swing << "\n";
        out << "STEPS " << num_steps << "\n";
        out << "COMP " << master_chain->comp_amount() << "\n";
        out << "LIMITER " << (master_chain->limiter_enabled() ? 1 : 0) << "\n";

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
        for (int c = 0; c < kNumChannels; ++c) {
            const auto& ch = channels[c];
            out << "CH " << c << " " << static_cast<int>(ch.kind) << " "
                << static_cast<int>(ch.synth_waveform) << " "
                << ch.track->gain() << " "
                << ch.ode_lpg->mode() << " "
                << ch.ode_lpg->cutoff_hz() << " "
                << ch.ode_lpg->drive() << " "
                << ch.ode_lpg->memory_depth() << " "
                << ch.ode_lpg->purest_drive() << "\n";
            out << "PAN " << c << " " << ch.track->pan() << "\n";
            out << "ENV1 " << c << " " << (ch.seq->is_amp_env_enabled() ? 1 : 0) << " "
                << ch.seq->env_attack_ms() << " " << ch.seq->env_decay_ms() << " "
                << ch.seq->env_sustain() << " " << ch.seq->env_release_ms() << "\n";
            save_mseg("MSEGA2", c, ch.ode_lpg->env_a());
            save_mseg("MSEGB2", c, ch.ode_lpg->env_b());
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
            if (!ch.wav_path.empty()) {
                out << "WAV " << c << " " << ch.wav_path << "\n";
            }
            for (int p = 0; p < kNumPatterns; ++p) {
                const auto& pat = ch.seq->pattern(p);
                for (uint32_t s = 0; s < audio_core::sequencer::Pattern::kMaxSteps; ++s) {
                    const auto& st = pat.steps[s];
                    if (st.note_off && !st.active) {
                        out << "OFF " << c << " " << p << " " << s << "\n";
                        continue;
                    }
                    if (!st.active) continue;
                    out << "STEP " << c << " " << p << " " << s << " "
                        << st.slice_id << " " << st.velocity << " " << st.pitch_ratio << " "
                        << static_cast<int>(st.probability) << " " << (st.reverse ? 1 : 0) << " "
                        << st.filter_cutoff << " " << st.decay_ms << " "
                        << static_cast<int>(st.ratchet_count) << " " << st.ratchet_decay << " "
                        << st.micro_timing << "\n";
                }
            }
        }
        return true;
    }

    bool load_kit(const std::string& path) {
        std::ifstream in(path);
        if (!in.is_open()) return false;
        std::string header;
        if (!std::getline(in, header) ||
            (header != "AETHEL_GROOVE_KIT_V1" && header != "AETHEL_GROOVE_KIT_V2")) {
            return false;
        }

        for (auto& ch : channels) {
            for (int p = 0; p < kNumPatterns; ++p) {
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
            if (tag == "BPM") {
                iss >> bpm;
                mixer.clock().set_bpm(bpm);
            } else if (tag == "SWING") {
                iss >> swing;
            } else if (tag == "STEPS") {
                iss >> num_steps;
                num_steps = (num_steps >= 32) ? 32 : 16;
            } else if (tag == "COMP") {
                float v = 0.25f;
                iss >> v;
                master_chain->set_comp_amount(v);
            } else if (tag == "LIMITER") {
                int en = 1;
                iss >> en;
                master_chain->set_limiter_enabled(en != 0);
            } else if (tag == "CH") {
                int c = 0, kind = 0, wf = 0, ode_m = 0;
                float gain = 0.85f, fc = 2400.0f, drv = 0.25f, mem = 0.45f, pdrv = 0.15f;
                if (iss >> c >> kind >> wf >> gain >> ode_m >> fc >> drv >> mem >> pdrv) {
                    if (c >= 0 && c < kNumChannels) {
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
            } else if (tag == "PAN") {
                int c = 0;
                float p = 0.0f;
                if (iss >> c >> p && c >= 0 && c < kNumChannels) {
                    channels[c].track->set_pan(p);
                }
            } else if (tag == "ENV1") {
                int c = 0, en = 0;
                float a = 2.0f, d = 180.0f, s = 0.55f, r = 140.0f;
                if (iss >> c >> en >> a >> d >> s >> r && c >= 0 && c < kNumChannels) {
                    channels[c].seq->set_amp_env_enabled(en != 0);
                    channels[c].seq->set_amp_adsr(a, d, s, r);
                }
            } else if (tag == "MSEGA" || tag == "MSEGB" || tag == "MSEGA2" || tag == "MSEGB2") {
                const bool is_v2 = (tag == "MSEGA2" || tag == "MSEGB2");
                const bool is_a  = (tag == "MSEGA"  || tag == "MSEGA2");
                int c = 0, sync = 0, div = 3, loop = 0, bip = 0, n = 0;
                float len = 240.0f, crv = 0.0f;
                if (iss >> c >> len >> sync >> div >> crv >> loop >> bip >> n && c >= 0 && c < kNumChannels) {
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
            } else if (tag == "LFO1V2") {
                int c = 0, wf = 0, sync = 1, div = 6, bip = 1, rst = 0;
                float hz = 1.5f, mrph = 0.0f;
                if (iss >> c >> wf >> hz >> sync >> div >> mrph >> bip >> rst && c >= 0 && c < kNumChannels) {
                    channels[c].ode_lpg->set_lfo1(wf, hz, sync != 0, div, mrph, bip != 0, rst != 0);
                }
            } else if (tag == "CHAOS") {
                int c = 0, div = 2, bip = 1;
                float lk = 0.75f, sl = 35.0f;
                if (iss >> c >> div >> lk >> sl >> bip && c >= 0 && c < kNumChannels) {
                    channels[c].ode_lpg->set_chaos(div, lk, sl, bip != 0);
                }
            } else if (tag == "MOD") {
                int c = 0, r = 0, src = 0, dst = 0, op = 0;
                float dep = 0.0f;
                if (iss >> c >> r >> src >> dst >> dep && c >= 0 && c < kNumChannels && r >= 0 && r < kMaxModRoutes) {
                    iss >> op;
                    channels[c].ode_lpg->set_route(static_cast<size_t>(r), true, src, dst, dep, op);
                }
            } else if (tag == "WAV") {
                int c = 0;
                iss >> c;
                std::string wav_p;
                std::getline(iss >> std::ws, wav_p);
                if (c >= 0 && c < kNumChannels && !wav_p.empty() && std::filesystem::exists(wav_p)) {
                    load_sample_into_channel(c, wav_p);
                }
            } else if (tag == "OFF") {
                int c = 0, p = 0, s = 0;
                if (iss >> c >> p >> s && c >= 0 && c < kNumChannels && p >= 0 && p < kNumPatterns && s >= 0 && s < 64) {
                    channels[c].seq->pattern(p).set_note_off(static_cast<size_t>(s));
                }
            } else if (tag == "STEP") {
                int c = 0, p = 0, s = 0, prob = 100, rev = 0, rat = 1;
                uint32_t slice = 0;
                float vel = 1.0f, pitch = 1.0f, fc = 20000.0f, dec = 0.0f, rdec = 1.0f, mt = 0.0f;
                if (iss >> c >> p >> s >> slice >> vel >> pitch >> prob >> rev >> fc >> dec >> rat >> rdec >> mt) {
                    if (c >= 0 && c < kNumChannels && p >= 0 && p < kNumPatterns && s >= 0 && s < 64) {
                        channels[c].seq->pattern(p).set_step(
                            static_cast<size_t>(s), slice, vel, pitch,
                            static_cast<uint8_t>(std::clamp(prob, 0, 100)), rev != 0,
                            0.0f, mt, 0.0f, 0, fc, 0.707f, audio_core::dsp::FilterType::Lowpass,
                            dec, 0.0f, 0.0f, 0.0f,
                            static_cast<uint8_t>(std::clamp(rat, 1, 8)), rdec);
                    }
                }
            }
        }
        sync_pattern_meta();
        return true;
    }
};

} // namespace aethel_groove

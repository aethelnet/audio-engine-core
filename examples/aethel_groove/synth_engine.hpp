#pragma once

#include "groove_dsp.hpp"

#include "audio_core/dsp/biquad_filter.hpp"
#include "audio_core/platform/platform_detect.hpp"
#include "audio_core/sampling/sfz_engine.hpp"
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

namespace aethel_groove {

enum class SynthEngineMode : int {
    NativeMultiOsc = 0,
    WasmSynth      = 1,
    SfzInstrument  = 2
};

enum class SynthVoiceMode : int {
    Mono   = 0,
    Legato = 1,
    Poly   = 2
};

// Matches audio_core::dsp::Waveform (0..3) + SuperSaw (4)
inline constexpr int kNumOsc1Waves = 5;
inline constexpr int kNumOsc2Waves = 4;
inline const char* osc_wave_label(int w) noexcept {
    switch (w) {
        case 0: return "SIN";
        case 1: return "SAW";
        case 2: return "SQR";
        case 3: return "TRI";
        case 4: return "SUP";
        default: return "SAW";
    }
}

inline constexpr int kNumSynthPresets = 7;
inline const char* synth_preset_name(int p) noexcept {
    switch (p) {
        case 0: return "Acid Saw Bass";
        case 1: return "Buchla FM Pluck";
        case 2: return "Juno Super Pad";
        case 3: return "Sub 808 Boom";
        case 4: return "Hard Sync Lead";
        case 5: return "FM Glass Keys";
        case 6: return "Init Saw";
        default: return "Init Saw";
    }
}

// ============================================================================
// ChannelSynthEngine: Dual-Mode RT Synthesizer Source (ISynthEngine)
//   Mode 0: Native 8-Voice Poly / Mono / Legato Multi-Osc Synthesizer
//           - OSC 1 (Sin/Saw/Sqr/Tri/SuperSaw, Oct, Shape/PWM/Fold)
//           - OSC 2 (Sin/Saw/Sqr/Tri, Semi, Fine, Mix, Phase-Mod FM, Hard Sync)
//           - SUB (-1/-2 Oct Sin/Sqr) + Stereo Noise Layer
//           - 1..3x Unison Detune & Stereo Spread + Exponential Glide
//           - Per-Voice Amp ADSR + Pitch/FM Punch Envelope + Step P-Lock Filter
//   Mode 1: Sovereign WASM3 Sandboxed Instrument (.wasm with sov_note_on/off)
//   Both modes receive live MOD/AUTO cross-modulation on Params 0..3 + live scope tap!
// ============================================================================
class ChannelSynthEngine : public audio_core::sequencer::ISynthEngine {
public:
    static constexpr size_t kMaxVoices = 8;
    static constexpr int kMaxUnison = 3;
    static constexpr int kMaxWasmParams = 8;
    static constexpr size_t kScopeSize = 512;

    void bind_sources(const audio_core::sequencer::StepSequencer* seq,
                      const LiquidOdeLpgInsert* mod_src) noexcept {
        m_seq = seq;
        m_mod_source = mod_src;
    }

    void init(uint32_t sample_rate) noexcept override {
        m_sr = (sample_rate > 1000u) ? sample_rate : 48000u;
        m_smooth_c = 1.0f - std::exp(-1.0f / (0.005f * static_cast<float>(m_sr)));
        for (auto& v : m_voices) v = Voice{};
        if (m_wasm && m_wasm->is_loaded()) {
            m_wasm->init(m_sr);
        }
        m_sfz.init(m_sr);
    }

    // ------------------------------------------------------------------------
    // Engine Mode & Sovereign WASM3 / Native SFZ Hot-Load (call with audio paused!)
    // ------------------------------------------------------------------------
    void set_engine_mode(SynthEngineMode m) noexcept {
        m_engine_mode.store(static_cast<int>(m), std::memory_order_release);
    }
    [[nodiscard]] SynthEngineMode engine_mode() const noexcept {
        return static_cast<SynthEngineMode>(std::clamp(m_engine_mode.load(std::memory_order_acquire), 0, 2));
    }

    // Install a pre-parsed SfzInstrument (call inside with_audio_paused!)
    void install_sfz_instrument(std::shared_ptr<audio_core::sampling::SfzInstrument> inst, uint32_t sample_rate) {
        m_sr = (sample_rate > 1000u) ? sample_rate : m_sr;
        m_sfz.init(m_sr);
        m_sfz.set_instrument(inst);
        if (inst) {
            m_sfz_path = inst->filepath;
            m_sfz_name = inst->name;
            // Map up to 4 SFZ <control> CC macros -> SynthP0..P3 (defaults: CC74, CC75, CC71, CC72)
            static constexpr int kDefaultCcs[4] = {74, 75, 71, 72};
            for (int i = 0; i < 4; ++i) {
                if (static_cast<size_t>(i) < inst->cc_macros.size()) {
                    m_sfz_mod_ccs[i] = inst->cc_macros[static_cast<size_t>(i)].cc_num;
                    m_sfz_mod_labels[i] = inst->cc_macros[static_cast<size_t>(i)].label;
                } else {
                    m_sfz_mod_ccs[i] = kDefaultCcs[i];
                    m_sfz_mod_labels[i] = (i == 0) ? "Filter Open" : (i == 1) ? "Warmth LPF"
                                        : (i == 2) ? "Resonance"   : "Amp Release";
                }
                const float def_v = inst->initial_cc[m_sfz_mod_ccs[i]];
                m_sfz_base_cc[m_sfz_mod_ccs[i]].store(def_v, std::memory_order_relaxed);
                m_eff_p[i].store(def_v, std::memory_order_relaxed);
            }
            for (int c = 0; c < 128; ++c) {
                m_sfz_base_cc[c].store(inst->initial_cc[c], std::memory_order_relaxed);
            }
            m_engine_mode.store(static_cast<int>(SynthEngineMode::SfzInstrument), std::memory_order_release);
        } else {
            m_sfz_path.clear();
            m_sfz_name.clear();
            m_engine_mode.store(static_cast<int>(SynthEngineMode::NativeMultiOsc), std::memory_order_release);
        }
    }

    void unload_sfz_instrument() noexcept {
        m_engine_mode.store(static_cast<int>(SynthEngineMode::NativeMultiOsc), std::memory_order_release);
        m_sfz.set_instrument(nullptr);
        m_sfz_path.clear();
        m_sfz_name.clear();
    }

    [[nodiscard]] bool has_sfz() const noexcept { return m_sfz.has_instrument(); }
    [[nodiscard]] bool is_sfz_active() const noexcept {
        return engine_mode() == SynthEngineMode::SfzInstrument && m_sfz.has_instrument();
    }
    [[nodiscard]] bool is_sfz_drum_kit() const noexcept {
        auto inst = m_sfz.instrument();
        return is_sfz_active() && inst && inst->is_drum_kit;
    }
    [[nodiscard]] const std::string& sfz_name() const noexcept { return m_sfz_name; }
    [[nodiscard]] const std::string& sfz_path() const noexcept { return m_sfz_path; }
    [[nodiscard]] audio_core::sampling::SfzPlayer& sfz() noexcept { return m_sfz; }
    [[nodiscard]] const audio_core::sampling::SfzPlayer& sfz() const noexcept { return m_sfz; }
    void set_sfz_cc_base(int cc_num, float v) noexcept {
        if (cc_num >= 0 && cc_num < 128) {
            const float cv = std::clamp(v, 0.0f, 1.0f);
            m_sfz_base_cc[cc_num].store(cv, std::memory_order_relaxed);
            m_sfz.set_cc(cc_num, cv);
        }
    }
    [[nodiscard]] float sfz_cc_base(int cc_num) const noexcept {
        return (cc_num >= 0 && cc_num < 128) ? m_sfz_base_cc[cc_num].load(std::memory_order_relaxed) : 0.0f;
    }

    bool load_wasm_synth(const std::string& filepath, uint32_t sample_rate) {
        auto plug = std::make_unique<audio_core::WasmDspPlugin>();
        if (!plug->load_from_file(filepath) || !plug->is_instrument()) return false;
        plug->set_gas_limit_per_frame(2500.0);
        if (!plug->init(sample_rate)) return false;

        const uint32_t n = std::min<uint32_t>(plug->get_num_parameters(), static_cast<uint32_t>(kMaxWasmParams));
        m_wasm_num_params = static_cast<int>(n);
        for (int i = 0; i < m_wasm_num_params; ++i) {
            std::string pname = plug->get_parameter_name(static_cast<uint32_t>(i));
            m_wasm_param_names[i] = pname.empty() ? ("Param " + std::to_string(i + 1)) : std::move(pname);
            const float def_v = std::clamp(plug->get_parameter(static_cast<uint32_t>(i)), 0.0f, 1.0f);
            m_wasm_params[i].store(def_v, std::memory_order_relaxed);
            m_eff_p[i].store(def_v, std::memory_order_relaxed);
        }
        m_wasm_path = filepath;
        m_wasm_name = std::filesystem::path(filepath).stem().string();
        m_wasm = std::move(plug);
        m_wasm_has_fault.store(false, std::memory_order_relaxed);
        m_wasm_traps.store(0, std::memory_order_relaxed);
        m_engine_mode.store(static_cast<int>(SynthEngineMode::WasmSynth), std::memory_order_release);
        return true;
    }

    void unload_wasm_synth() noexcept {
        m_engine_mode.store(static_cast<int>(SynthEngineMode::NativeMultiOsc), std::memory_order_release);
        m_wasm.reset();
        m_wasm_path.clear();
        m_wasm_name.clear();
        m_wasm_num_params = 0;
        m_wasm_has_fault.store(false, std::memory_order_relaxed);
        m_wasm_traps.store(0, std::memory_order_relaxed);
    }

    [[nodiscard]] bool has_wasm_synth() const noexcept { return m_wasm != nullptr && m_wasm->is_loaded(); }
    [[nodiscard]] const std::string& wasm_name() const noexcept { return m_wasm_name; }
    [[nodiscard]] const std::string& wasm_path() const noexcept { return m_wasm_path; }
    [[nodiscard]] int wasm_num_params() const noexcept { return m_wasm_num_params; }
    [[nodiscard]] const std::string& wasm_param_label(int idx) const noexcept {
        static const std::string kEmpty;
        return (idx >= 0 && idx < m_wasm_num_params) ? m_wasm_param_names[idx] : kEmpty;
    }
    void set_wasm_param(int idx, float v) noexcept {
        if (idx >= 0 && idx < kMaxWasmParams) {
            m_wasm_params[idx].store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed);
        }
    }
    [[nodiscard]] float wasm_param(int idx) const noexcept {
        return (idx >= 0 && idx < kMaxWasmParams) ? m_wasm_params[idx].load(std::memory_order_relaxed) : 0.0f;
    }
    [[nodiscard]] bool wasm_has_fault() const noexcept { return m_wasm_has_fault.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t wasm_trap_count() const noexcept { return m_wasm_traps.load(std::memory_order_relaxed); }

    // Universal 0..3 Synth Mod/Auto/Pin Param Labels & Normalized Values (works in ALL 3 modes!)
    [[nodiscard]] std::string synth_mod_param_label(int sp) const {
        if (is_sfz_active() && sp >= 0 && sp < 4) {
            return m_sfz_mod_labels[sp].empty() ? ("SFZ CC" + std::to_string(m_sfz_mod_ccs[sp])) : m_sfz_mod_labels[sp];
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && has_wasm_synth() && sp >= 0 && sp < m_wasm_num_params) {
            return m_wasm_param_names[sp];
        }
        switch (sp) {
            case 0: return "Osc Shape";
            case 1: return "FM Depth";
            case 2: return "Osc 2 Mix";
            case 3: return "Noise Lvl";
            default: return "Synth P";
        }
    }

    [[nodiscard]] float synth_mod_param_base(int sp) const noexcept {
        if (sp < 0 || sp >= 4) return 0.0f;
        if (is_sfz_active()) {
            return sfz_cc_base(m_sfz_mod_ccs[sp]);
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && has_wasm_synth()) {
            return m_wasm_params[sp].load(std::memory_order_relaxed);
        }
        switch (sp) {
            case 0: return osc1_shape.load(std::memory_order_relaxed);
            case 1: return fm_amount.load(std::memory_order_relaxed);
            case 2: return osc2_mix.load(std::memory_order_relaxed);
            case 3: return noise_level.load(std::memory_order_relaxed);
            default: return 0.0f;
        }
    }

    void set_synth_mod_param_base(int sp, float v) noexcept {
        const float cv = std::clamp(v, 0.0f, 1.0f);
        if (sp < 0 || sp >= 4) return;
        if (is_sfz_active()) {
            set_sfz_cc_base(m_sfz_mod_ccs[sp], cv);
            return;
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && has_wasm_synth()) {
            m_wasm_params[sp].store(cv, std::memory_order_relaxed);
            return;
        }
        switch (sp) {
            case 0: osc1_shape.store(cv, std::memory_order_relaxed); break;
            case 1: fm_amount.store(cv, std::memory_order_relaxed); break;
            case 2: osc2_mix.store(cv, std::memory_order_relaxed); break;
            case 3: noise_level.store(cv, std::memory_order_relaxed); break;
            default: break;
        }
    }

    [[nodiscard]] float eff_param(int idx) const noexcept {
        return (idx >= 0 && idx < kMaxWasmParams) ? m_eff_p[idx].load(std::memory_order_relaxed) : 0.0f;
    }

    // ------------------------------------------------------------------------
    // Native Multi-Oscillator Atomic Parameters (UI -> RT Lock-Free!)
    // ------------------------------------------------------------------------
    std::atomic<int>   osc1_wave{1};        // 0=Sin, 1=Saw, 2=Sqr, 3=Tri, 4=SuperSaw
    std::atomic<int>   osc1_oct{0};         // -2 .. +2
    std::atomic<float> osc1_shape{0.50f};   // 0..1 (PWM / SuperSaw spread / Wavefold warp) -> SynthP0

    std::atomic<int>   osc2_wave{0};        // 0=Sin, 1=Saw, 2=Sqr, 3=Tri
    std::atomic<int>   osc2_semi{0};        // -24 .. +24
    std::atomic<float> osc2_fine{7.0f};     // -50 .. +50 cents
    std::atomic<float> osc2_mix{0.0f};      // 0..1 -> SynthP2
    std::atomic<float> fm_amount{0.0f};     // 0..1 -> SynthP1
    std::atomic<bool>  hard_sync{false};

    std::atomic<float> sub_level{0.0f};     // 0..1
    std::atomic<int>   sub_oct{1};          // 1 = -1 Oct, 2 = -2 Oct
    std::atomic<bool>  sub_square{false};   // false=Sine, true=Square
    std::atomic<float> noise_level{0.0f};   // 0..1 -> SynthP3

    std::atomic<int>   voice_mode{0};       // 0=Mono, 1=Legato, 2=Poly(8v)
    std::atomic<float> glide_ms{0.0f};      // 0..500 ms
    std::atomic<int>   unison_voices{1};    // 1..3
    std::atomic<float> unison_detune{0.25f};// 0..1
    std::atomic<float> stereo_width{0.65f}; // 0..1

    std::atomic<float> mod_env_decay_ms{120.0f}; // 8..1500 ms
    std::atomic<float> pitch_env_semi{0.0f};     // -24..+24 st
    std::atomic<float> fm_env_amt{0.0f};         // 0..1

    // Modular Drone / Hold Latch (keeps gate open across tab switches; notes retune base pitch!)
    std::atomic<bool>  drone_hold{false};
    std::atomic<int>   drone_midi{57};           // Last latched base MIDI note (default A3)

    // Reset to clean single-osc backward-compatible patch for legacy saved kits
    void set_basic_waveform(audio_core::dsp::Waveform wf) noexcept {
        osc1_wave.store(static_cast<int>(wf), std::memory_order_relaxed);
        osc1_oct.store(0, std::memory_order_relaxed);
        osc1_shape.store(0.50f, std::memory_order_relaxed);
        osc2_mix.store(0.0f, std::memory_order_relaxed);
        fm_amount.store(0.0f, std::memory_order_relaxed);
        hard_sync.store(false, std::memory_order_relaxed);
        sub_level.store(0.0f, std::memory_order_relaxed);
        noise_level.store(0.0f, std::memory_order_relaxed);
        unison_voices.store(1, std::memory_order_relaxed);
        glide_ms.store(0.0f, std::memory_order_relaxed);
        pitch_env_semi.store(0.0f, std::memory_order_relaxed);
        fm_env_amt.store(0.0f, std::memory_order_relaxed);
    }

    // 7 Curated Studio Starting Presets
    void apply_preset(int preset_id, audio_core::sequencer::StepSequencer* seq_for_adsr = nullptr) noexcept {
        m_engine_mode.store(static_cast<int>(SynthEngineMode::NativeMultiOsc), std::memory_order_release);
        switch (preset_id) {
            case 0: // Acid Saw Bass
                osc1_wave.store(1); osc1_oct.store(0); osc1_shape.store(0.50f);
                osc2_wave.store(2); osc2_semi.store(0); osc2_fine.store(6.0f);
                osc2_mix.store(0.28f); fm_amount.store(0.06f); hard_sync.store(false);
                sub_level.store(0.45f); sub_oct.store(1); sub_square.store(false);
                noise_level.store(0.02f);
                voice_mode.store(1); glide_ms.store(32.0f);
                unison_voices.store(1); unison_detune.store(0.18f); stereo_width.store(0.35f);
                mod_env_decay_ms.store(65.0f); pitch_env_semi.store(0.0f); fm_env_amt.store(0.18f);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(2.0f, 190.0f, 0.55f, 110.0f);
                break;
            case 1: // Buchla FM Pluck
                osc1_wave.store(0); osc1_oct.store(0); osc1_shape.store(0.42f);
                osc2_wave.store(0); osc2_semi.store(12); osc2_fine.store(4.0f);
                osc2_mix.store(0.12f); fm_amount.store(0.34f); hard_sync.store(false);
                sub_level.store(0.18f); sub_oct.store(1); sub_square.store(false);
                noise_level.store(0.04f);
                voice_mode.store(2); glide_ms.store(0.0f);
                unison_voices.store(2); unison_detune.store(0.16f); stereo_width.store(0.60f);
                mod_env_decay_ms.store(130.0f); pitch_env_semi.store(2.0f); fm_env_amt.store(0.62f);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(1.5f, 440.0f, 0.45f, 360.0f);
                break;
            case 2: // Juno Super Pad
                osc1_wave.store(4); osc1_oct.store(0); osc1_shape.store(0.58f);
                osc2_wave.store(2); osc2_semi.store(12); osc2_fine.store(-9.0f);
                osc2_mix.store(0.32f); fm_amount.store(0.0f); hard_sync.store(false);
                sub_level.store(0.35f); sub_oct.store(1); sub_square.store(false);
                noise_level.store(0.06f);
                voice_mode.store(2); glide_ms.store(0.0f);
                unison_voices.store(2); unison_detune.store(0.38f); stereo_width.store(0.90f);
                mod_env_decay_ms.store(320.0f); pitch_env_semi.store(0.0f); fm_env_amt.store(0.0f);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(160.0f, 650.0f, 0.78f, 750.0f);
                break;
            case 3: // Sub 808 Boom
                osc1_wave.store(0); osc1_oct.store(-1); osc1_shape.store(0.22f);
                osc2_wave.store(3); osc2_semi.store(0); osc2_fine.store(0.0f);
                osc2_mix.store(0.08f); fm_amount.store(0.0f); hard_sync.store(false);
                sub_level.store(0.55f); sub_oct.store(1); sub_square.store(false);
                noise_level.store(0.0f);
                voice_mode.store(0); glide_ms.store(55.0f);
                unison_voices.store(1); unison_detune.store(0.0f); stereo_width.store(0.0f);
                mod_env_decay_ms.store(48.0f); pitch_env_semi.store(18.0f); fm_env_amt.store(0.0f);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(1.5f, 480.0f, 0.25f, 260.0f);
                break;
            case 4: // Hard Sync Lead
                osc1_wave.store(1); osc1_oct.store(0); osc1_shape.store(0.50f);
                osc2_wave.store(1); osc2_semi.store(7); osc2_fine.store(12.0f);
                osc2_mix.store(0.82f); fm_amount.store(0.0f); hard_sync.store(true);
                sub_level.store(0.28f); sub_oct.store(1); sub_square.store(true);
                noise_level.store(0.0f);
                voice_mode.store(1); glide_ms.store(65.0f);
                unison_voices.store(2); unison_detune.store(0.28f); stereo_width.store(0.65f);
                mod_env_decay_ms.store(220.0f); pitch_env_semi.store(14.0f); fm_env_amt.store(0.0f);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(2.0f, 260.0f, 0.70f, 180.0f);
                break;
            case 5: // FM Glass Keys
                osc1_wave.store(0); osc1_oct.store(0); osc1_shape.store(0.15f);
                osc2_wave.store(0); osc2_semi.store(19); osc2_fine.store(3.0f);
                osc2_mix.store(0.10f); fm_amount.store(0.26f); hard_sync.store(false);
                sub_level.store(0.0f); sub_oct.store(1); sub_square.store(false);
                noise_level.store(0.03f);
                voice_mode.store(2); glide_ms.store(0.0f);
                unison_voices.store(2); unison_detune.store(0.14f); stereo_width.store(0.75f);
                mod_env_decay_ms.store(240.0f); pitch_env_semi.store(0.0f); fm_env_amt.store(0.45f);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(2.0f, 520.0f, 0.30f, 450.0f);
                break;
            default: // Init Saw
                set_basic_waveform(audio_core::dsp::Waveform::Saw);
                voice_mode.store(0);
                if (seq_for_adsr) seq_for_adsr->set_amp_adsr(2.0f, 180.0f, 0.60f, 140.0f);
                break;
        }
    }

    // ------------------------------------------------------------------------
    // ISynthEngine Real-Time Interface (Audio Thread Only)
    // ------------------------------------------------------------------------
    void note_on(float freq_hz, float velocity, float pan,
                 float filter_cutoff, float filter_res,
                 audio_core::dsp::FilterType filter_type, float decay_ms,
                 float drive, uint32_t sample_rate) noexcept override {
        note_on_col(freq_hz, velocity, pan, filter_cutoff, filter_res, filter_type, decay_ms, drive, sample_rate, -1);
    }

    void note_on_col(float freq_hz, float velocity, float pan,
                     float filter_cutoff, float filter_res,
                     audio_core::dsp::FilterType filter_type, float decay_ms,
                     float drive, uint32_t sample_rate, int8_t note_col) noexcept override {
        m_sr = (sample_rate > 1000u) ? sample_rate : m_sr;
        const float safe_f = std::clamp(freq_hz, 16.0f, 14000.0f);
        const float safe_v = std::clamp(velocity, 0.02f, 1.0f);

        const bool is_drone = drone_hold.load(std::memory_order_relaxed);
        if (engine_mode() == SynthEngineMode::SfzInstrument && m_sfz.has_instrument()) {
            if (is_drone) {
                m_sfz.note_off();
            } else if (note_col >= 0 && note_col < 4 && m_sfz_col_midi[note_col] >= 0) {
                m_sfz.note_off_midi(m_sfz_col_midi[note_col]);
            }
            if (note_col >= 0 && note_col < 4) {
                const int est_midi = std::clamp(static_cast<int>(std::lround(69.0 + 12.0 * std::log2(static_cast<double>(safe_f) / 440.0))), 0, 127);
                m_sfz_col_midi[note_col] = est_midi;
            }
            m_sfz.note_on_freq(safe_f, safe_v, pan, filter_cutoff, filter_res,
                               is_drone ? 0.0f : decay_ms, m_sr);
            return;
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && m_wasm && m_wasm->is_loaded()) {
            if (is_drone) {
                // In Drone Hold mode: cleanly shift pitch without piling up clashing voices!
                m_wasm_gate_rem = 0u;
                m_wasm->note_off();
                m_wasm->note_on(safe_f, safe_v);
            } else {
                m_wasm->note_on(safe_f, safe_v);
                if (decay_ms > 0.0f) {
                    m_wasm_gate_rem = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround((decay_ms * 0.001f) * static_cast<float>(m_sr))));
                } else {
                    m_wasm_gate_rem = 0u;
                }
            }
            m_wasm_active.store(true, std::memory_order_relaxed);
            m_wasm_env_est = std::max(m_wasm_env_est, safe_v);
            m_wasm_has_fault.store(m_wasm->has_fault(), std::memory_order_relaxed);
            m_wasm_traps.store(m_wasm->trap_count(), std::memory_order_relaxed);
            return;
        }

        const bool seq_poly = (m_seq && m_seq->note_cols() > 1) || (note_col > 0);
        const auto vmode = seq_poly
            ? SynthVoiceMode::Poly
            : static_cast<SynthVoiceMode>(std::clamp(voice_mode.load(std::memory_order_relaxed), 0, 2));
        Voice* target = nullptr;
        bool is_legato_slide = false;

        if (is_drone) {
            // While Drone Hold is ON: retune existing held drone voice smoothly without re-triggering amp envelope!
            for (auto& v : m_voices) {
                if (v.active && !v.is_fading_out) {
                    target = &v;
                    is_legato_slide = true;
                    break;
                }
            }
        } else if (vmode == SynthVoiceMode::Poly && note_col >= 0) {
            // Renoise Polyphonic Note-Column Choke: new note in Col k gently fades previous voice in Col k ONLY!
            for (auto& v : m_voices) {
                if (v.active && !v.is_fading_out && v.note_col == note_col) {
                    v.is_fading_out = true;
                    v.fade_out_total = 192u;
                    v.fade_out_rem = 192u;
                }
            }
        } else if (vmode == SynthVoiceMode::Mono || vmode == SynthVoiceMode::Legato) {
            // Find an active non-fading voice for legato glide or choke
            for (auto& v : m_voices) {
                if (v.active && !v.is_fading_out) {
                    if (vmode == SynthVoiceMode::Legato && v.env_stage != EnvStage::Release) {
                        target = &v;
                        is_legato_slide = true;
                        break;
                    } else {
                        v.is_fading_out = true;
                        v.fade_out_total = 192u;
                        v.fade_out_rem = 192u;
                    }
                }
            }
        }

        if (!target) {
            for (auto& v : m_voices) {
                if (!v.active) { target = &v; break; }
            }
        }
        if (!target) {
            uint64_t oldest = UINT64_MAX;
            for (auto& v : m_voices) {
                if (v.is_fading_out) { target = &v; break; }
                if (v.age < oldest) { oldest = v.age; target = &v; }
            }
        }
        if (!target) return;

        const float prev_freq = m_last_note_hz;
        m_last_note_hz = safe_f;
        const bool do_glide = (glide_ms.load(std::memory_order_relaxed) > 1.0f) && (prev_freq > 15.0f) &&
                              (is_legato_slide || vmode != SynthVoiceMode::Poly);

        target->active = true;
        target->is_fading_out = false;
        target->fade_out_rem = 0;
        target->note_col = note_col;
        target->age = ++m_age_counter;
        target->target_freq = safe_f;
        if (is_legato_slide) {
            // Keep phases & amp envelope running smoothly (or smoothly shift drone base pitch!)
            target->velocity = safe_v;
            target->pan = std::clamp(pan, -1.0f, 1.0f);
            target->decay_frames = 0u;
            if (!is_drone) {
                target->mod_env = std::max(target->mod_env, 0.55f);
            }
            if (is_drone && target->env_stage == EnvStage::Release) {
                target->env_stage = EnvStage::Sustain;
            }
        } else {
            target->cur_freq = do_glide ? prev_freq : safe_f;
            target->velocity = safe_v;
            target->pan = std::clamp(pan, -1.0f, 1.0f);
            target->drive = std::clamp(drive, 0.0f, 1.0f);
            target->elapsed_frames = 0;
            target->decay_frames = (!is_drone && decay_ms > 0.0f) ? static_cast<uint32_t>((decay_ms * static_cast<float>(m_sr)) * 0.001f) : 0u;

            // Deterministic slight phase spread across unison layers for rich stereo onset
            for (int u = 0; u < kMaxUnison; ++u) {
                target->ph1[u] = (u == 0) ? 0.0f : (static_cast<float>(u) * 0.27f);
                target->ph2[u] = (u == 0) ? 0.0f : (static_cast<float>(u) * 0.19f);
                target->ph1_s1[u] = 0.33f;
                target->ph1_s2[u] = 0.67f;
            }
            target->ph_sub = 0.0f;
            target->mod_env = 1.0f;

            // Per-voice ADSR from StepSequencer (always synced with MOD / AUTO tab!)
            const float sr_f = static_cast<float>(m_sr);
            const bool env_on = !m_seq || m_seq->is_amp_env_enabled();
            if (env_on) {
                const float a_ms = std::max(1.5f, m_seq ? m_seq->env_attack_ms() : 2.0f);
                const float d_ms = std::max(4.0f, m_seq ? m_seq->env_decay_ms() : 180.0f);
                const float s_lvl = m_seq ? m_seq->env_sustain() : 0.55f;
                const float r_ms = std::max(4.0f, m_seq ? m_seq->env_release_ms() : 140.0f);
                target->env_stage = EnvStage::Attack;
                target->env_level = 0.0f;
                target->env_att_inc = 1.0f / std::max(1.0f, a_ms * 0.001f * sr_f);
                target->env_dec_c = std::exp(-4.6f / std::max(1.0f, d_ms * 0.001f * sr_f));
                target->env_sustain = s_lvl;
                target->env_rel_c = std::exp(-6.2f / std::max(1.0f, r_ms * 0.001f * sr_f));
            } else {
                target->env_stage = EnvStage::Sustain;
                target->env_level = 1.0f;
                target->env_sustain = 1.0f;
                target->env_rel_c = std::exp(-6.2f / std::max(1.0f, 0.04f * sr_f));
            }
        }

        // Per-step P-Lock Filter (0F)
        if (filter_cutoff < 19500.0f || filter_type != audio_core::dsp::FilterType::Lowpass || filter_res > 0.8f) {
            target->filter_on = true;
            target->flt_l.init(m_sr); target->flt_l.set_type(filter_type); target->flt_l.set_cutoff(filter_cutoff); target->flt_l.set_q(filter_res);
            target->flt_r.init(m_sr); target->flt_r.set_type(filter_type); target->flt_r.set_cutoff(filter_cutoff); target->flt_r.set_q(filter_res);
        } else {
            target->filter_on = false;
        }
    }

    void note_off() noexcept override {
        if (drone_hold.load(std::memory_order_relaxed)) {
            return; // Drone Hold keeps voice latched across key-up & tab switches!
        }
        m_wasm_gate_rem = 0u;
        m_sfz_col_midi.fill(-1);
        if (engine_mode() == SynthEngineMode::SfzInstrument && m_sfz.has_instrument()) {
            m_sfz.note_off();
            return;
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && m_wasm && m_wasm->is_loaded()) {
            m_wasm->note_off();
            return;
        }
        for (auto& v : m_voices) {
            if (!v.active) continue;
            if (v.env_stage != EnvStage::Release) {
                v.env_stage = EnvStage::Release;
            }
        }
    }

    void note_off_col(int8_t note_col) noexcept override {
        if (drone_hold.load(std::memory_order_relaxed)) return;
        if (note_col < 0) { note_off(); return; }
        if (engine_mode() == SynthEngineMode::SfzInstrument && m_sfz.has_instrument()) {
            if (note_col < 4 && m_sfz_col_midi[note_col] >= 0) {
                m_sfz.note_off_midi(m_sfz_col_midi[note_col]);
                m_sfz_col_midi[note_col] = -1;
            }
            return;
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && m_wasm && m_wasm->is_loaded()) {
            m_wasm->note_off();
            return;
        }
        for (auto& v : m_voices) {
            if (!v.active || v.note_col != note_col) continue;
            if (v.env_stage != EnvStage::Release) v.env_stage = EnvStage::Release;
        }
    }

    void note_off_freq(float freq_hz) noexcept override {
        if (drone_hold.load(std::memory_order_relaxed)) return;
        if (freq_hz <= 10.0f) { note_off(); return; }
        if (engine_mode() == SynthEngineMode::SfzInstrument && m_sfz.has_instrument()) {
            const int midi = std::clamp(static_cast<int>(std::lround(69.0 + 12.0 * std::log2(static_cast<double>(freq_hz) / 440.0))), 0, 127);
            m_sfz.note_off_midi(midi);
            return;
        }
        if (engine_mode() == SynthEngineMode::WasmSynth && m_wasm && m_wasm->is_loaded()) {
            m_wasm->note_off();
            return;
        }
        Voice* best = nullptr;
        float best_err = freq_hz * 0.025f;
        for (auto& v : m_voices) {
            if (!v.active || v.env_stage == EnvStage::Release) continue;
            const float err = std::abs(v.target_freq - freq_hz);
            if (err <= best_err) {
                best_err = err;
                best = &v;
            }
        }
        if (best) best->env_stage = EnvStage::Release;
    }

    void panic() noexcept override {
        drone_hold.store(false, std::memory_order_relaxed);
        m_wasm_gate_rem = 0u;
        m_sfz.panic();
        if (m_wasm && m_wasm->is_loaded()) {
            m_wasm->all_notes_off();
        }
        m_wasm_active.store(false, std::memory_order_relaxed);
        m_wasm_env_est = 0.0f;
        for (auto& v : m_voices) {
            if (!v.active) continue;
            v.is_fading_out = true;
            v.fade_out_total = 192u;
            v.fade_out_rem = 192u;
        }
    }

    void render_stereo(audio_core::Sample* out_l, audio_core::Sample* out_r, uint32_t frames) noexcept override {
        if (!out_l || !out_r || frames == 0) return;
        audio_core::platform::ScopedNoDenormals no_denormals;

        if (engine_mode() == SynthEngineMode::SfzInstrument && m_sfz.has_instrument()) {
            // Apply Pattern Automation + Channel Modulators to the 4 mapped SFZ CCs!
            for (int p = 0; p < 4; ++p) {
                const int cc_num = m_sfz_mod_ccs[p];
                const float base = (m_mod_source && m_mod_source->is_auto_synth_active(p))
                    ? m_mod_source->auto_synth_val(p)
                    : m_sfz_base_cc[cc_num].load(std::memory_order_relaxed);
                const float mod = m_mod_source ? m_mod_source->synth_mod_offset(p) : 0.0f;
                const float eff = std::clamp(base + mod, 0.0f, 1.0f);
                m_eff_p[p].store(eff, std::memory_order_relaxed);
                m_sfz.set_cc(cc_num, eff);
            }

            m_sfz.render_stereo(out_l, out_r, frames);

            uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
            for (uint32_t i = 0; i < frames; ++i) {
                float l = out_l[i], r = out_r[i];
                if (!std::isfinite(l)) l = 0.0f;
                if (!std::isfinite(r)) r = 0.0f;
                out_l[i] = l;
                out_r[i] = r;
                m_scope[wr & (kScopeSize - 1)].store(0.5f * (l + r), std::memory_order_relaxed);
                ++wr;
            }
            m_scope_wr.store(wr, std::memory_order_relaxed);
            m_amp_env_tel.store(m_sfz.amp_env_level(), std::memory_order_relaxed);
            m_active_voice_cnt.store(m_sfz.active_voice_count(), std::memory_order_relaxed);
            return;
        }

        if (engine_mode() == SynthEngineMode::WasmSynth && m_wasm && m_wasm->is_loaded()) {
            // Auto-release timed audition/step gates in WASM Synth mode (prevents stuck drones!)
            if (m_wasm_gate_rem > 0u && !drone_hold.load(std::memory_order_relaxed)) {
                if (frames >= m_wasm_gate_rem) {
                    m_wasm_gate_rem = 0u;
                    m_wasm->note_off();
                } else {
                    m_wasm_gate_rem -= frames;
                }
            }
            // Combine WASM Synth base params + Pattern Automation + Channel Modulators!
            for (int p = 0; p < m_wasm_num_params; ++p) {
                const float base = (p < 4 && m_mod_source && m_mod_source->is_auto_synth_active(p))
                    ? m_mod_source->auto_synth_val(p)
                    : m_wasm_params[p].load(std::memory_order_relaxed);
                const float mod = (p < 4 && m_mod_source) ? m_mod_source->synth_mod_offset(p) : 0.0f;
                const float eff = std::clamp(base + mod, 0.0f, 1.0f);
                m_eff_p[p].store(eff, std::memory_order_relaxed);
                m_wasm->set_parameter(static_cast<uint32_t>(p), eff);
            }

            // Pass zeroed input (synths generate output directly into out_l/out_r)
            std::memset(out_l, 0, frames * sizeof(float));
            std::memset(out_r, 0, frames * sizeof(float));
            m_wasm->process_stereo(out_l, out_r, out_l, out_r, frames);

            m_wasm_has_fault.store(m_wasm->has_fault(), std::memory_order_relaxed);
            m_wasm_traps.store(m_wasm->trap_count(), std::memory_order_relaxed);

            float peak = 0.0f;
            uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
            for (uint32_t i = 0; i < frames; ++i) {
                float l = out_l[i], r = out_r[i];
                if (!std::isfinite(l)) l = 0.0f;
                if (!std::isfinite(r)) r = 0.0f;
                out_l[i] = l; out_r[i] = r;
                const float m = std::max(std::abs(l), std::abs(r));
                if (m > peak) peak = m;
                m_scope[wr & (kScopeSize - 1)].store(0.5f * (l + r), std::memory_order_relaxed);
                ++wr;
            }
            m_scope_wr.store(wr, std::memory_order_relaxed);
            m_wasm_env_est = std::max(peak, m_wasm_env_est * 0.90f);
            m_wasm_active.store(m_wasm_env_est > 0.0005f, std::memory_order_relaxed);
            m_amp_env_tel.store(std::clamp(m_wasm_env_est * 1.4f, 0.0f, 1.0f), std::memory_order_relaxed);
            m_active_voice_cnt.store(m_wasm_env_est > 0.0005f ? 1 : 0, std::memory_order_relaxed);
            return;
        }

        // Native Multi-Oscillator Synthesis!
        const float sr_f = static_cast<float>(m_sr);
        const float inv_sr = 1.0f / sr_f;

        const int w1 = std::clamp(osc1_wave.load(std::memory_order_relaxed), 0, kNumOsc1Waves - 1);
        const int o1 = std::clamp(osc1_oct.load(std::memory_order_relaxed), -2, 2);
        const float o1_mult = std::pow(2.0f, static_cast<float>(o1));

        const int w2 = std::clamp(osc2_wave.load(std::memory_order_relaxed), 0, kNumOsc2Waves - 1);
        const int s2 = std::clamp(osc2_semi.load(std::memory_order_relaxed), -24, 24);
        const float f2 = std::clamp(osc2_fine.load(std::memory_order_relaxed), -50.0f, 50.0f);
        const float o2_mult = std::pow(2.0f, (static_cast<float>(s2) + f2 * 0.01f) / 12.0f);
        const bool hsync = hard_sync.load(std::memory_order_relaxed);

        const float sub_lvl = std::clamp(sub_level.load(std::memory_order_relaxed), 0.0f, 1.0f);
        const float sub_mult = (sub_oct.load(std::memory_order_relaxed) >= 2) ? 0.25f : 0.5f;
        const bool sub_sqr = sub_square.load(std::memory_order_relaxed);

        const int uni_n = std::clamp(unison_voices.load(std::memory_order_relaxed), 1, kMaxUnison);
        const float uni_det = std::clamp(unison_detune.load(std::memory_order_relaxed), 0.0f, 1.0f);
        const float st_w = std::clamp(stereo_width.load(std::memory_order_relaxed), 0.0f, 1.0f);
        const float g_ms = std::clamp(glide_ms.load(std::memory_order_relaxed), 0.0f, 500.0f);
        const float glide_c = (g_ms <= 1.0f) ? 1.0f : (1.0f - std::exp(-1.0f / (g_ms * 0.001f * sr_f)));

        const float menv_dec_ms = std::clamp(mod_env_decay_ms.load(std::memory_order_relaxed), 8.0f, 1500.0f);
        const float menv_dec_c = std::exp(-4.6f / (menv_dec_ms * 0.001f * sr_f));
        const float penv_semi = std::clamp(pitch_env_semi.load(std::memory_order_relaxed), -24.0f, 24.0f);
        const float fmenv_amt = std::clamp(fm_env_amt.load(std::memory_order_relaxed), 0.0f, 1.0f);

        // Combine base + Per-Pattern Automation + Channel Modulators for SynthP0..P3!
        auto resolve_p = [&](int sp, float static_val) noexcept -> float {
            const float base = (m_mod_source && m_mod_source->is_auto_synth_active(sp))
                ? m_mod_source->auto_synth_val(sp) : static_val;
            const float mod = m_mod_source ? m_mod_source->synth_mod_offset(sp) : 0.0f;
            const float eff = std::clamp(base + mod, 0.0f, 1.0f);
            m_eff_p[sp].store(eff, std::memory_order_relaxed);
            return eff;
        };
        const float tgt_shape = resolve_p(0, osc1_shape.load(std::memory_order_relaxed));
        const float tgt_fm    = resolve_p(1, fm_amount.load(std::memory_order_relaxed));
        const float tgt_o2mix = resolve_p(2, osc2_mix.load(std::memory_order_relaxed));
        const float tgt_noise = resolve_p(3, noise_level.load(std::memory_order_relaxed));

        // Precompute unison detune ratios & stereo pans
        float uni_ratio[kMaxUnison] = {1.0f, 1.0f, 1.0f};
        float uni_pan_l[kMaxUnison] = {1.0f, 1.0f, 1.0f};
        float uni_pan_r[kMaxUnison] = {1.0f, 1.0f, 1.0f};
        const float uni_scale = (uni_n == 1) ? 1.0f : ((uni_n == 2) ? 0.72f : 0.58f);
        if (uni_n == 2) {
            const float spread = uni_det * 0.016f;
            uni_ratio[0] = 1.0f - spread; uni_ratio[1] = 1.0f + spread;
            uni_pan_l[0] = 0.7f + 0.3f * st_w; uni_pan_r[0] = 0.7f - 0.5f * st_w;
            uni_pan_l[1] = 0.7f - 0.5f * st_w; uni_pan_r[1] = 0.7f + 0.3f * st_w;
        } else if (uni_n == 3) {
            const float spread = uni_det * 0.020f;
            uni_ratio[0] = 1.0f; uni_ratio[1] = 1.0f - spread; uni_ratio[2] = 1.0f + spread;
            uni_pan_l[0] = 0.80f; uni_pan_r[0] = 0.80f;
            uni_pan_l[1] = 0.75f + 0.25f * st_w; uni_pan_r[1] = 0.75f - 0.58f * st_w;
            uni_pan_l[2] = 0.75f - 0.58f * st_w; uni_pan_r[2] = 0.75f + 0.25f * st_w;
        }

        const float sc = m_smooth_c;
        uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        int active_cnt = 0;
        float max_env = 0.0f;

        for (uint32_t i = 0; i < frames; ++i) {
            m_sm_shape += sc * (tgt_shape - m_sm_shape);
            m_sm_fm    += sc * (tgt_fm - m_sm_fm);
            m_sm_o2mix += sc * (tgt_o2mix - m_sm_o2mix);
            m_sm_noise += sc * (tgt_noise - m_sm_noise);

            float sum_l = 0.0f;
            float sum_r = 0.0f;

            for (auto& v : m_voices) {
                if (!v.active) continue;

                // Fixed step decay gate
                if (v.decay_frames > 0 && v.elapsed_frames >= v.decay_frames && v.env_stage != EnvStage::Release) {
                    v.env_stage = EnvStage::Release;
                }
                ++v.elapsed_frames;

                // Smooth crossfade on choke/panic
                float fade_g = 1.0f;
                if (v.is_fading_out) {
                    if (v.fade_out_rem > 0) {
                        fade_g = static_cast<float>(v.fade_out_rem) / static_cast<float>(v.fade_out_total);
                        --v.fade_out_rem;
                    } else {
                        v.active = false;
                        v.is_fading_out = false;
                        continue;
                    }
                }

                // Step Amp ADSR (in Drone Hold mode, guarantee a lush audible sustain floor!)
                const bool v_drone = drone_hold.load(std::memory_order_relaxed);
                const float eff_sus = v_drone ? std::max(0.55f, v.env_sustain) : v.env_sustain;
                switch (v.env_stage) {
                    case EnvStage::Attack:
                        v.env_level += v.env_att_inc;
                        if (v.env_level >= 1.0f) { v.env_level = 1.0f; v.env_stage = EnvStage::Decay; }
                        break;
                    case EnvStage::Decay:
                        v.env_level = eff_sus + (v.env_level - eff_sus) * v.env_dec_c;
                        if (v.env_level <= eff_sus + 0.0008f) {
                            v.env_level = eff_sus;
                            v.env_stage = EnvStage::Sustain;
                            if (!v_drone && eff_sus <= 0.0005f) { v.active = false; continue; }
                        }
                        break;
                    case EnvStage::Sustain:
                        v.env_level += 0.002f * (eff_sus - v.env_level);
                        break;
                    case EnvStage::Release:
                        v.env_level *= v.env_rel_c;
                        if (v.env_level <= 0.0003f) { v.env_level = 0.0f; v.active = false; continue; }
                        break;
                }

                // Exponential Glide + Punch Pitch Envelope
                v.cur_freq += glide_c * (v.target_freq - v.cur_freq);
                v.mod_env *= menv_dec_c;
                const float p_mult = (std::abs(penv_semi) > 0.05f && v.mod_env > 0.001f)
                    ? std::pow(2.0f, (penv_semi * v.mod_env) / 12.0f)
                    : 1.0f;
                const float base_f = v.cur_freq * p_mult;
                const float f1_base = std::clamp(base_f * o1_mult, 12.0f, sr_f * 0.44f);
                const float f2_base = std::clamp(base_f * o2_mult, 12.0f, sr_f * 0.44f);
                const float fm_dev = (m_sm_fm + fmenv_amt * v.mod_env) * 0.95f;
                const float pw = std::clamp(0.06f + m_sm_shape * 0.88f, 0.06f, 0.94f);

                float vl = 0.0f, vr = 0.0f;
                for (int u = 0; u < uni_n; ++u) {
                    const float dt1 = f1_base * uni_ratio[u] * inv_sr;
                    const float dt2 = f2_base * uni_ratio[u] * inv_sr;

                    // OSC 2 first (so it can phase-modulate OSC 1!)
                    const float o2 = eval_osc(w2, v.ph2[u], dt2, 0.5f);

                    // OSC 1 (with optional Phase Modulation FM from OSC 2!)
                    float p1_mod = v.ph1[u] + o2 * fm_dev;
                    p1_mod -= std::floor(p1_mod);
                    float o1_l = 0.0f, o1_r = 0.0f;
                    if (w1 == 4) {
                        // 3-Osc Stereo SuperSaw!
                        const float sp = 0.004f + m_sm_shape * 0.022f;
                        const float s0 = eval_saw(p1_mod, dt1);
                        float ps1 = v.ph1_s1[u] + o2 * fm_dev; ps1 -= std::floor(ps1);
                        float ps2 = v.ph1_s2[u] + o2 * fm_dev; ps2 -= std::floor(ps2);
                        const float s1 = eval_saw(ps1, dt1 * (1.0f - sp));
                        const float s2_v = eval_saw(ps2, dt1 * (1.0f + sp));
                        o1_l = (s0 * 0.55f + s1 * 0.45f + s2_v * (0.20f * (1.0f - st_w)));
                        o1_r = (s0 * 0.55f + s2_v * 0.45f + s1 * (0.20f * (1.0f - st_w)));
                        v.ph1_s1[u] += dt1 * (1.0f - sp); if (v.ph1_s1[u] >= 1.0f) v.ph1_s1[u] -= 1.0f;
                        v.ph1_s2[u] += dt1 * (1.0f + sp); if (v.ph1_s2[u] >= 1.0f) v.ph1_s2[u] -= 1.0f;
                    } else {
                        float s = eval_osc(w1, p1_mod, dt1, pw);
                        // Gentle wavefold warp on Sine/Tri when shape moves away from center
                        if ((w1 == 0 || w1 == 3) && std::abs(m_sm_shape - 0.5f) > 0.02f) {
                            const float warp = 1.0f + std::abs(m_sm_shape - 0.5f) * 4.5f;
                            s = std::sin(s * warp * 1.5707963f);
                        }
                        o1_l = s;
                        o1_r = s;
                    }

                    const float mix_l = o1_l * (1.0f - m_sm_o2mix * 0.45f) + o2 * m_sm_o2mix;
                    const float mix_r = o1_r * (1.0f - m_sm_o2mix * 0.45f) + o2 * m_sm_o2mix;
                    vl += mix_l * uni_pan_l[u];
                    vr += mix_r * uni_pan_r[u];

                    // Advance phases (+ Hard Sync: OSC 1 wrap resets OSC 2!)
                    v.ph1[u] += dt1;
                    bool wrapped = false;
                    if (v.ph1[u] >= 1.0f) {
                        v.ph1[u] -= 1.0f;
                        wrapped = true;
                    }
                    if (hsync && wrapped) {
                        v.ph2[u] = v.ph1[u] * (dt2 / std::max(1e-6f, dt1));
                        v.ph2[u] -= std::floor(v.ph2[u]);
                    } else {
                        v.ph2[u] += dt2;
                        if (v.ph2[u] >= 1.0f) v.ph2[u] -= 1.0f;
                    }
                }
                vl *= uni_scale;
                vr *= uni_scale;

                // Sub Oscillator (-1 / -2 Oct)
                if (sub_lvl > 0.001f) {
                    const float dt_sub = std::clamp(base_f * sub_mult * inv_sr, 0.0001f, 0.45f);
                    const float sub_s = sub_sqr
                        ? eval_osc(2, v.ph_sub, dt_sub, 0.5f)
                        : std::sin(v.ph_sub * 2.0f * std::numbers::pi_v<float>);
                    vl += sub_s * sub_lvl * 0.72f;
                    vr += sub_s * sub_lvl * 0.72f;
                    v.ph_sub += dt_sub;
                    if (v.ph_sub >= 1.0f) v.ph_sub -= 1.0f;
                }

                // Stereo Noise Layer
                if (m_sm_noise > 0.001f) {
                    vl += next_noise() * m_sm_noise * 0.48f;
                    vr += next_noise() * m_sm_noise * 0.48f;
                }

                // Per-step P-Lock Filter & Drive
                if (v.filter_on) {
                    vl = v.flt_l.process_sample(vl);
                    vr = v.flt_r.process_sample(vr);
                }
                if (v.drive > 0.002f) {
                    const float dg = 1.0f + v.drive * 3.5f;
                    vl = std::tanh(vl * dg);
                    vr = std::tanh(vr * dg);
                }

                // Voice Gain & Pan
                const float gain = v.velocity * v.env_level * fade_g * 0.36f;
                const float theta = (v.pan + 1.0f) * 0.25f * std::numbers::pi_v<float>;
                const float pl = std::cos(theta) * 1.41421356f;
                const float pr = std::sin(theta) * 1.41421356f;
                sum_l += vl * gain * pl;
                sum_r += vr * gain * pr;
            }

            // Soft bus headroom safety (zero digital harsh clip on big 8-voice chords!)
            out_l[i] = std::tanh(sum_l);
            out_r[i] = std::tanh(sum_r);
            m_scope[wr & (kScopeSize - 1)].store(0.5f * (out_l[i] + out_r[i]), std::memory_order_relaxed);
            ++wr;
        }

        for (const auto& v : m_voices) {
            if (v.active) {
                ++active_cnt;
                if (v.env_level > max_env) max_env = v.env_level;
            }
        }
        m_scope_wr.store(wr, std::memory_order_relaxed);
        m_amp_env_tel.store(max_env, std::memory_order_relaxed);
        m_active_voice_cnt.store(active_cnt, std::memory_order_relaxed);
    }

    [[nodiscard]] float amp_env_level() const noexcept override {
        return m_amp_env_tel.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool is_active() const noexcept override {
        return m_active_voice_cnt.load(std::memory_order_relaxed) > 0;
    }

    [[nodiscard]] int active_voices() const noexcept {
        return m_active_voice_cnt.load(std::memory_order_relaxed);
    }

    void copy_scope(std::array<float, kScopeSize>& out) const noexcept {
        const uint32_t wr = m_scope_wr.load(std::memory_order_relaxed);
        for (size_t i = 0; i < kScopeSize; ++i) {
            out[i] = m_scope[(wr + i) & (kScopeSize - 1)].load(std::memory_order_relaxed);
        }
    }

private:
    enum class EnvStage : uint8_t { Attack = 0, Decay, Sustain, Release };

    struct Voice {
        bool active{false};
        bool is_fading_out{false};
        int8_t note_col{-1};
        uint32_t fade_out_rem{0};
        uint32_t fade_out_total{192};
        uint64_t age{0};
        float cur_freq{130.81f};
        float target_freq{130.81f};
        float velocity{1.0f};
        float pan{0.0f};
        float drive{0.0f};
        uint32_t elapsed_frames{0};
        uint32_t decay_frames{0};

        std::array<float, kMaxUnison> ph1{};
        std::array<float, kMaxUnison> ph2{};
        std::array<float, kMaxUnison> ph1_s1{};
        std::array<float, kMaxUnison> ph1_s2{};
        float ph_sub{0.0f};

        EnvStage env_stage{EnvStage::Release};
        float env_level{0.0f};
        float env_att_inc{0.01f};
        float env_dec_c{0.999f};
        float env_sustain{0.55f};
        float env_rel_c{0.999f};
        float mod_env{0.0f};

        bool filter_on{false};
        audio_core::dsp::BiquadFilter flt_l;
        audio_core::dsp::BiquadFilter flt_r;
    };

    static inline float poly_blep(float t, float dt) noexcept {
        if (dt <= 0.0f) return 0.0f;
        if (t < dt) { t /= dt; return (t + t) - (t * t) - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return (t * t) + (t + t) + 1.0f; }
        return 0.0f;
    }

    static inline float eval_saw(float ph, float dt) noexcept {
        return (2.0f * ph) - 1.0f - poly_blep(ph, dt);
    }

    static inline float eval_osc(int wf, float ph, float dt, float pw) noexcept {
        switch (wf) {
            case 0: return std::sin(ph * 2.0f * std::numbers::pi_v<float>);
            case 1: return eval_saw(ph, dt);
            case 2: {
                float y = (ph < pw) ? 1.0f : -1.0f;
                y += poly_blep(ph, dt);
                float p2 = ph + (1.0f - pw);
                if (p2 >= 1.0f) p2 -= 1.0f;
                y -= poly_blep(p2, dt);
                return y;
            }
            case 3:
                return 2.0f * std::abs(2.0f * (ph - std::floor(ph + 0.5f))) - 1.0f;
            default:
                return eval_saw(ph, dt);
        }
    }

    inline float next_noise() noexcept {
        m_rng ^= m_rng << 13;
        m_rng ^= m_rng >> 17;
        m_rng ^= m_rng << 5;
        return (static_cast<float>(m_rng & 0xFFFFu) / 32767.5f) - 1.0f;
    }

    const audio_core::sequencer::StepSequencer* m_seq{nullptr};
    const LiquidOdeLpgInsert* m_mod_source{nullptr};

    uint32_t m_sr{48000};
    float m_smooth_c{0.004f};
    float m_sm_shape{0.50f};
    float m_sm_fm{0.0f};
    float m_sm_o2mix{0.0f};
    float m_sm_noise{0.0f};
    float m_last_note_hz{130.81278f};
    uint64_t m_age_counter{0};
    uint32_t m_rng{0x9E3779B9u};

    std::atomic<int> m_engine_mode{static_cast<int>(SynthEngineMode::NativeMultiOsc)};
    std::array<Voice, kMaxVoices> m_voices{};

    // WASM3 Instrument Host
    std::unique_ptr<audio_core::WasmDspPlugin> m_wasm;
    std::string m_wasm_name;
    std::string m_wasm_path;
    int m_wasm_num_params{0};
    std::array<std::string, kMaxWasmParams> m_wasm_param_names{};
    std::array<std::atomic<float>, kMaxWasmParams> m_wasm_params{};
    std::array<std::atomic<float>, kMaxWasmParams> m_eff_p{};
    std::atomic<bool> m_wasm_active{false};
    float m_wasm_env_est{0.0f};
    uint32_t m_wasm_gate_rem{0};
    std::atomic<bool> m_wasm_has_fault{false};
    std::atomic<uint64_t> m_wasm_traps{0};

    // Native SFZ Polyphonic Multisample Host
    audio_core::sampling::SfzPlayer m_sfz;
    std::string m_sfz_name;
    std::string m_sfz_path;
    std::array<int, 4> m_sfz_mod_ccs{74, 75, 71, 72};
    std::array<std::string, 4> m_sfz_mod_labels{"Filter Open", "Warmth LPF", "Resonance", "Amp Release"};
    std::array<std::atomic<float>, 128> m_sfz_base_cc{};
    std::array<int, 4> m_sfz_col_midi{-1, -1, -1, -1};

    // Lock-free Scope & Telemetry
    std::atomic<float> m_amp_env_tel{0.0f};
    std::atomic<int> m_active_voice_cnt{0};
    std::array<std::atomic<float>, kScopeSize> m_scope{};
    std::atomic<uint32_t> m_scope_wr{0};
};

} // namespace aethel_groove

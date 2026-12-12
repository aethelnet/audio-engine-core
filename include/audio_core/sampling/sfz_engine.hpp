#pragma once

#include "audio_core/sampling/audio_clip.hpp"
#include "audio_core/sampling/audio_file_loader.hpp"
#include "audio_core/platform/platform_detect.hpp"
#include "audio_core/types.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <numbers>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace audio_core::sampling {

enum class SfzLoopMode : uint8_t {
    NoLoop = 0,
    OneShot = 1,
    LoopContinuous = 2,
    LoopSustain = 3
};

enum class SfzFilterType : uint8_t {
    None = 0,
    Lpf2p = 1,
    Lpf1p = 2,
    Hpf2p = 3,
    Bpf2p = 4
};

enum class SfzTrigger : uint8_t {
    Attack = 0,
    Release = 1
};

struct SfzCcMacro {
    int cc_num{74};
    std::string label;
    float default_val{0.0f}; // [0.0 .. 1.0]
};

struct SfzRegion {
    // Asset
    std::string sample_rel_path;
    std::string sample_abs_path;
    std::shared_ptr<AudioClip> clip;

    // Key & Velocity & Round-Robin Mapping
    int lokey{0};
    int hikey{127};
    int pitch_keycenter{60};
    float pitch_keytrack{100.0f}; // cents per semitone (100 = normal, 0 = fixed pitch)
    int lovel{0};
    int hivel{127};
    int seq_length{1};
    int seq_position{1};
    float lorand{0.0f};
    float hirand{1.0f};
    SfzTrigger trigger{SfzTrigger::Attack};

    // Sample Region & Seamless Sustain Loop (Live-editable in Sample Editor!)
    uint32_t offset{0};
    uint32_t end{0}; // 0 = full clip length
    SfzLoopMode loop_mode{SfzLoopMode::NoLoop};
    uint32_t loop_start{0};
    uint32_t loop_end{0};
    float loop_crossfade_sec{0.0f};
    bool reverse{false};

    // Pitch, Tuning, Bend & Vibrato LFO
    int transpose{0};
    float tune_cents{0.0f};
    float pitch_random_cents{0.0f};
    float bend_up_cents{200.0f};
    float bend_down_cents{-200.0f};
    float pitchlfo_freq{5.0f};
    float pitchlfo_depth_cents{0.0f};
    float pitchlfo_depth_cc1{0.0f};

    // Amp, Pan & Envelope
    float volume_db{0.0f};
    float pan{0.0f}; // [-100.0 .. +100.0]
    float amp_veltrack{100.0f}; // [-100.0 .. +100.0]
    float amp_random_db{0.0f};
    float ampeg_attack{0.001f};
    float ampeg_attack_oncc73{0.0f};
    float ampeg_hold{0.0f};
    float ampeg_decay{0.0f};
    float ampeg_sustain{100.0f}; // [0.0 .. 100.0] %
    float ampeg_release{0.05f};
    float ampeg_release_oncc72{0.0f};

    // Per-Voice Filter & CC Macros
    SfzFilterType fil_type{SfzFilterType::None};
    float cutoff_hz{20000.0f};
    float fil_veltrack{0.0f};  // cents
    float fil_keytrack{0.0f};  // cents/key
    float cutoff_oncc74{0.0f}; // cents at CC74=127
    float cutoff_oncc75{0.0f}; // cents at CC75=127
    float resonance_db{0.0f};
    float resonance_oncc71{0.0f};

    // Polyphony & Choke Groups
    int group{0};
    int off_by{0};
    bool off_mode_normal{false}; // false = fast (~4ms fade), true = normal (ampeg_release)
    int note_polyphony{0};       // 0 = unlimited

    // Internal In-Instrument FX Chain Routing (SFZ v2 output=0..4: 0=Main/Dry, 1..4=FX Chain 1..4)
    int output{0};

    // Friendly display name (computed during load)
    std::string label;
};

namespace sfz_detail {

inline std::string trim_ws(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

inline std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline std::string normalize_slashes(std::string s) {
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    return s;
}

inline int parse_sfz_note(const std::string& raw, int fallback = 60) noexcept {
    std::string s = trim_ws(raw);
    if (s.empty()) return fallback;
    char* endp = nullptr;
    long num = std::strtol(s.c_str(), &endp, 10);
    if (endp && endp != s.c_str() && *endp == '\0') {
        return std::clamp(static_cast<int>(num), 0, 127);
    }
    std::string lo = to_lower_ascii(s);
    int pc = -1;
    switch (lo[0]) {
        case 'c': pc = 0; break;
        case 'd': pc = 2; break;
        case 'e': pc = 4; break;
        case 'f': pc = 5; break;
        case 'g': pc = 7; break;
        case 'a': pc = 9; break;
        case 'b': pc = 11; break;
        default: return fallback;
    }
    size_t idx = 1;
    if (idx < lo.size()) {
        if (lo[idx] == '#') { pc += 1; ++idx; }
        else if (lo[idx] == 'b') { pc -= 1; ++idx; }
    }
    if (idx >= lo.size()) return fallback;
    int oct = std::atoi(lo.c_str() + idx);
    // Standard SFZ MIDI convention: C4 = 60, C-1 = 0
    return std::clamp((oct + 1) * 12 + pc, 0, 127);
}

inline std::string midi_note_label(int midi) {
    static constexpr const char* kNames[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    const int m = std::clamp(midi, 0, 127);
    const int oct = (m / 12) - 1;
    return std::string(kNames[m % 12]) + std::to_string(oct);
}

inline const char* gm_drum_name(int midi) noexcept {
    switch (midi) {
        case 35: return "Kick 2";
        case 36: return "Kick";
        case 37: return "Rimshot";
        case 38: return "Snare";
        case 39: return "Clap";
        case 40: return "E.Snare";
        case 41: return "Low Tom";
        case 42: return "Closed HH";
        case 43: return "Lo-Mid Tom";
        case 44: return "Pedal HH";
        case 45: return "Mid Tom";
        case 46: return "Open HH";
        case 47: return "Hi-Mid Tom";
        case 48: return "Hi Tom";
        case 49: return "Crash";
        case 50: return "High Tom";
        case 51: return "Ride";
        case 52: return "China";
        case 53: return "Ride Bell";
        case 54: return "Tambourine";
        case 55: return "Splash";
        case 56: return "Cowbell";
        case 57: return "Crash 2";
        case 58: return "Vibraslap";
        case 59: return "Ride 2";
        case 60: return "Hi Bongo";
        case 61: return "Lo Bongo";
        case 62: return "Mute Conga";
        case 63: return "Hi Conga";
        case 64: return "Lo Conga";
        case 65: return "Hi Timbale";
        case 66: return "Lo Timbale";
        case 67: return "Hi Agogo";
        case 68: return "Lo Agogo";
        case 69: return "Cabasa";
        case 70: return "Maracas";
        case 75: return "Claves";
        case 76: return "Hi Wood";
        case 77: return "Lo Wood";
        default: return nullptr;
    }
}

inline bool is_known_opcode_name(std::string_view key) noexcept {
    static constexpr std::string_view kPrefixes[] = {
        "sample", "default_path", "key", "lokey", "hikey", "lovel", "hivel",
        "pitch_", "loop_", "seq_", "lorand", "hirand", "trigger", "offset", "end",
        "volume", "pan", "amp_", "ampeg_", "fil_", "cutoff", "resonance",
        "group", "off_", "note_", "tune", "transpose", "bend_",
        "pitchlfo_", "amplfo_", "fillfo_", "label_cc", "set_cc",
        "locc", "hicc", "xfin_", "xfout_", "polyphony", "sw_", "rt_",
        "delay", "width", "effect", "eq", "output", "lfo", "eg", "fileg_", "pitcheg_",
        "gain_cc", "pan_oncc", "tune_oncc", "volume_oncc", "reverse"
    };
    if (key.size() < 2 || key.size() > 36) return false;
    for (char c : key) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    for (const auto& p : kPrefixes) {
        if (key.size() >= p.size() && key.compare(0, p.size(), p) == 0) return true;
    }
    return false;
}

} // namespace sfz_detail

// ============================================================================
// SfzInstrument: Complete SFZ v1/v2 Document Model, Loader & Saver
// - Full hierarchy: <control> / <global> / <master> / <group> / <region>
// - #include & #define support, space-safe sample= paths, WAV/FLAC/MP3/AIFF
// - Deduplicated AudioClip pool (fast load even on 500-region kits!)
// - Auto-detects Drum Kits (GM key map + human names) vs Chromatic Synths
// - Non-destructive .sfz export for edited loop points, trims, gain, pan, tune
// ============================================================================
class SfzInstrument {
public:
    std::string filepath;
    std::string name;
    std::string default_path;
    std::vector<SfzRegion> regions;
    std::vector<SfzCcMacro> cc_macros;
    std::array<float, 128> initial_cc{};

    bool is_drum_kit{false};
    std::vector<int> drum_keys;
    std::vector<std::string> drum_key_names;
    std::array<int8_t, 128> drum_fallback_map{}; // O(1) Smart GM Drum-Role Fallback (-1 = unmapped)

    size_t unique_samples_loaded{0};
    size_t missing_samples{0};

    SfzInstrument() {
        initial_cc.fill(0.0f);
        drum_fallback_map.fill(-1);
    }

    // Build O(1) Smart GM Drum-Role Fallback table so modular Drum Phrases work
    // across ALL 369+ drum kits (even minimal 4-pad vintage boxes like DR-55 / 606 / 808)!
    void build_drum_fallback_map() noexcept {
        drum_fallback_map.fill(-1);
        std::array<bool, 128> present{};
        for (const auto& r : regions) {
            const int lo = std::clamp(r.lokey, 0, 127);
            const int hi = std::clamp(r.hikey, lo, 127);
            for (int k = lo; k <= hi; ++k) present[static_cast<size_t>(k)] = true;
        }
        for (int k = 0; k < 128; ++k) {
            if (present[static_cast<size_t>(k)]) drum_fallback_map[static_cast<size_t>(k)] = static_cast<int8_t>(k);
        }
        if (!is_drum_kit) return;

        auto assign_fallback = [&](int gm_key, std::initializer_list<int> chain) {
            if (gm_key < 0 || gm_key >= 128 || present[static_cast<size_t>(gm_key)]) return;
            for (int cand : chain) {
                if (cand >= 0 && cand < 128 && present[static_cast<size_t>(cand)]) {
                    drum_fallback_map[static_cast<size_t>(gm_key)] = static_cast<int8_t>(cand);
                    return;
                }
            }
        };

        // Musical sibling-role chains (preserving Zero-Frankenstein authenticity!)
        assign_fallback(35, {36, 41, 43});                   // Kick 2 -> Kick -> Low Tom
        assign_fallback(36, {35, 41, 43, 45});               // Kick -> Kick 2 -> Low Tom
        assign_fallback(37, {57, 39, 40, 38, 56});           // Rimshot -> Clave -> Clap -> Snare 2 -> Snare
        assign_fallback(38, {40, 39, 37, 45, 47});           // Snare -> Snare 2 -> Clap -> Rim
        assign_fallback(39, {40, 38, 37, 57});               // Clap -> Snare 2 -> Snare -> Rim
        assign_fallback(40, {38, 39, 37, 47});               // Snare 2 / Ghost -> Snare -> Clap -> Rim
        assign_fallback(41, {43, 45, 48, 36, 47});           // Low Tom -> Lo-Mid -> Mid -> Low Conga
        assign_fallback(42, {44, 46, 55, 54, 53, 49});       // Closed HH -> Pedal HH -> Open HH -> Shaker -> Tamb
        assign_fallback(43, {41, 45, 47, 48});               // Lo-Mid Tom -> Low -> Mid -> Hi
        assign_fallback(44, {42, 46, 55, 54});               // Pedal HH -> Closed HH -> Open HH -> Shaker
        assign_fallback(45, {43, 47, 41, 48, 50});           // Mid Tom -> Lo-Mid -> Hi -> Low -> Congas
        assign_fallback(46, {42, 44, 49, 51, 54, 55});       // Open HH -> Closed HH -> Pedal HH -> Crash -> Ride
        assign_fallback(47, {45, 50, 48, 43, 41});           // Hi-Mid Tom -> Mid -> Hi Conga -> Low Conga
        assign_fallback(48, {50, 41, 45, 43, 47});           // Low Conga -> Hi Conga -> Toms
        assign_fallback(49, {51, 46, 52, 53, 42});           // Crash -> Ride -> Open HH -> China/FX -> Bell
        assign_fallback(50, {48, 47, 45, 57, 37});           // Hi Conga -> Low Conga -> Hi Tom -> Clave
        assign_fallback(51, {49, 46, 53, 42, 54, 55});       // Ride -> Crash -> Open HH -> Bell -> Closed HH
        assign_fallback(53, {56, 51, 49, 57, 42});           // Bell/Agogo -> Cowbell -> Ride -> Crash -> Clave
        assign_fallback(54, {55, 42, 46, 44, 53});           // Tambourine -> Shaker -> Closed HH -> Open HH
        assign_fallback(55, {54, 42, 44, 46, 58});           // Shaker -> Tambourine -> Closed HH -> Pedal HH
        assign_fallback(56, {53, 57, 37, 50, 47});           // Cowbell -> Bell -> Clave -> Rim
        assign_fallback(57, {37, 56, 53, 50, 40});           // Clave/Wood -> Rim -> Cowbell -> Bell
        assign_fallback(58, {55, 54, 57, 37, 52});           // Guiro/Perc -> Shaker -> Tamb -> Clave
    }

    [[nodiscard]] bool load_from_file(const std::string& sfz_path, bool load_audio = true) {
        filepath = sfz_path;
        name = std::filesystem::path(sfz_path).stem().string();
        default_path.clear();
        regions.clear();
        cc_macros.clear();
        initial_cc.fill(0.0f);
        is_drum_kit = false;
        drum_keys.clear();
        drum_key_names.clear();
        drum_fallback_map.fill(-1);
        unique_samples_loaded = 0;
        missing_samples = 0;

        std::unordered_map<std::string, std::string> defines;
        std::unordered_map<int, std::string> comment_key_names;
        std::unordered_map<int, std::string> cc_labels;
        std::unordered_map<int, float> cc_defaults;
        std::vector<int> cc_order;

        enum class Section { None, Control, Global, Master, Group, Region, Other };
        Section sec = Section::None;

        SfzRegion global_st{};
        SfzRegion master_st{};
        SfzRegion group_st{};
        SfzRegion cur_region{};
        bool has_open_region = false;
        bool has_global = false;
        bool has_master = false;
        bool has_group = false;

        auto flush_region = [&]() {
            if (has_open_region && !cur_region.sample_rel_path.empty()) {
                regions.push_back(cur_region);
            }
            has_open_region = false;
        };

        auto apply_opcode = [&](SfzRegion& r, const std::string& k, const std::string& v) {
            if (k == "sample") {
                r.sample_rel_path = sfz_detail::normalize_slashes(sfz_detail::trim_ws(v));
            } else if (k == "key") {
                const int n = sfz_detail::parse_sfz_note(v, 60);
                r.lokey = n; r.hikey = n; r.pitch_keycenter = n;
            } else if (k == "lokey") {
                r.lokey = sfz_detail::parse_sfz_note(v, 0);
            } else if (k == "hikey") {
                r.hikey = sfz_detail::parse_sfz_note(v, 127);
            } else if (k == "pitch_keycenter") {
                r.pitch_keycenter = sfz_detail::parse_sfz_note(v, 60);
            } else if (k == "pitch_keytrack") {
                r.pitch_keytrack = std::strtof(v.c_str(), nullptr);
            } else if (k == "lovel") {
                r.lovel = std::clamp(std::atoi(v.c_str()), 0, 127);
            } else if (k == "hivel") {
                r.hivel = std::clamp(std::atoi(v.c_str()), 0, 127);
            } else if (k == "seq_length") {
                r.seq_length = std::max(1, std::atoi(v.c_str()));
            } else if (k == "seq_position") {
                r.seq_position = std::max(1, std::atoi(v.c_str()));
            } else if (k == "lorand") {
                r.lorand = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 1.0f);
            } else if (k == "hirand") {
                r.hirand = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 1.0f);
            } else if (k == "trigger") {
                const std::string lo = sfz_detail::to_lower_ascii(v);
                r.trigger = (lo == "release" || lo == "release_key") ? SfzTrigger::Release : SfzTrigger::Attack;
            } else if (k == "offset") {
                r.offset = static_cast<uint32_t>(std::max<long long>(0LL, std::strtoll(v.c_str(), nullptr, 10)));
            } else if (k == "end") {
                r.end = static_cast<uint32_t>(std::max<long long>(0LL, std::strtoll(v.c_str(), nullptr, 10)));
            } else if (k == "loop_mode") {
                const std::string lo = sfz_detail::to_lower_ascii(v);
                if (lo == "one_shot") r.loop_mode = SfzLoopMode::OneShot;
                else if (lo == "loop_continuous") r.loop_mode = SfzLoopMode::LoopContinuous;
                else if (lo == "loop_sustain") r.loop_mode = SfzLoopMode::LoopSustain;
                else r.loop_mode = SfzLoopMode::NoLoop;
            } else if (k == "loop_start") {
                r.loop_start = static_cast<uint32_t>(std::max<long long>(0LL, std::strtoll(v.c_str(), nullptr, 10)));
            } else if (k == "loop_end") {
                r.loop_end = static_cast<uint32_t>(std::max<long long>(0LL, std::strtoll(v.c_str(), nullptr, 10)));
            } else if (k == "loop_crossfade") {
                r.loop_crossfade_sec = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 2.0f);
            } else if (k == "reverse") {
                r.reverse = (std::atoi(v.c_str()) != 0 || sfz_detail::to_lower_ascii(v) == "on");
            } else if (k == "volume") {
                r.volume_db = std::clamp(std::strtof(v.c_str(), nullptr), -96.0f, 24.0f);
            } else if (k == "pan") {
                r.pan = std::clamp(std::strtof(v.c_str(), nullptr), -100.0f, 100.0f);
            } else if (k == "amp_veltrack") {
                r.amp_veltrack = std::clamp(std::strtof(v.c_str(), nullptr), -100.0f, 100.0f);
            } else if (k == "amp_random") {
                r.amp_random_db = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 24.0f);
            } else if (k == "transpose") {
                r.transpose = std::clamp(std::atoi(v.c_str()), -48, 48);
            } else if (k == "tune") {
                r.tune_cents = std::clamp(std::strtof(v.c_str(), nullptr), -1200.0f, 1200.0f);
            } else if (k == "pitch_random") {
                r.pitch_random_cents = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 1200.0f);
            } else if (k == "bend_up") {
                r.bend_up_cents = std::clamp(std::strtof(v.c_str(), nullptr), -4800.0f, 4800.0f);
            } else if (k == "bend_down") {
                r.bend_down_cents = std::clamp(std::strtof(v.c_str(), nullptr), -4800.0f, 4800.0f);
            } else if (k == "pitchlfo_freq") {
                r.pitchlfo_freq = std::clamp(std::strtof(v.c_str(), nullptr), 0.05f, 30.0f);
            } else if (k == "pitchlfo_depth") {
                r.pitchlfo_depth_cents = std::clamp(std::strtof(v.c_str(), nullptr), -1200.0f, 1200.0f);
            } else if (k == "pitchlfo_depthcc1") {
                r.pitchlfo_depth_cc1 = std::clamp(std::strtof(v.c_str(), nullptr), -1200.0f, 1200.0f);
            } else if (k == "ampeg_attack") {
                r.ampeg_attack = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 30.0f);
            } else if (k == "ampeg_attack_oncc73") {
                r.ampeg_attack_oncc73 = std::clamp(std::strtof(v.c_str(), nullptr), -10.0f, 30.0f);
            } else if (k == "ampeg_hold") {
                r.ampeg_hold = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 30.0f);
            } else if (k == "ampeg_decay") {
                r.ampeg_decay = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 30.0f);
            } else if (k == "ampeg_sustain") {
                r.ampeg_sustain = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 100.0f);
            } else if (k == "ampeg_release") {
                r.ampeg_release = std::clamp(std::strtof(v.c_str(), nullptr), 0.001f, 30.0f);
            } else if (k == "ampeg_release_oncc72") {
                r.ampeg_release_oncc72 = std::clamp(std::strtof(v.c_str(), nullptr), -10.0f, 30.0f);
            } else if (k == "fil_type") {
                const std::string lo = sfz_detail::to_lower_ascii(v);
                if (lo == "lpf_1p") r.fil_type = SfzFilterType::Lpf1p;
                else if (lo == "hpf_2p" || lo == "hpf_1p" || lo == "hpf_4p") r.fil_type = SfzFilterType::Hpf2p;
                else if (lo == "bpf_2p" || lo == "bpf_1p") r.fil_type = SfzFilterType::Bpf2p;
                else r.fil_type = SfzFilterType::Lpf2p;
            } else if (k == "cutoff") {
                r.cutoff_hz = std::clamp(std::strtof(v.c_str(), nullptr), 20.0f, 22000.0f);
                if (r.fil_type == SfzFilterType::None) r.fil_type = SfzFilterType::Lpf2p;
            } else if (k == "fil_veltrack") {
                r.fil_veltrack = std::clamp(std::strtof(v.c_str(), nullptr), -9600.0f, 9600.0f);
            } else if (k == "fil_keytrack") {
                r.fil_keytrack = std::clamp(std::strtof(v.c_str(), nullptr), -1200.0f, 1200.0f);
            } else if (k == "cutoff_oncc74") {
                r.cutoff_oncc74 = std::clamp(std::strtof(v.c_str(), nullptr), -9600.0f, 9600.0f);
            } else if (k == "cutoff_oncc75") {
                r.cutoff_oncc75 = std::clamp(std::strtof(v.c_str(), nullptr), -9600.0f, 9600.0f);
            } else if (k == "resonance") {
                r.resonance_db = std::clamp(std::strtof(v.c_str(), nullptr), 0.0f, 24.0f);
            } else if (k == "resonance_oncc71") {
                r.resonance_oncc71 = std::clamp(std::strtof(v.c_str(), nullptr), -24.0f, 24.0f);
            } else if (k == "group") {
                r.group = std::atoi(v.c_str());
            } else if (k == "off_by") {
                r.off_by = std::atoi(v.c_str());
            } else if (k == "off_mode") {
                r.off_mode_normal = (sfz_detail::to_lower_ascii(v) == "normal");
            } else if (k == "note_polyphony") {
                r.note_polyphony = std::max(0, std::atoi(v.c_str()));
            } else if (k == "output") {
                r.output = std::clamp(std::atoi(v.c_str()), 0, 4);
            }
        };

        // Recursive file parser supporting #include & #define
        auto parse_file = [&](auto&& self, const std::filesystem::path& fpath, int depth) -> bool {
            if (depth > 8) return false;
            std::ifstream in(fpath);
            if (!in.is_open()) return false;

            std::string line;
            bool in_block_comment = false;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();

                // Strip /* ... */ block comments
                if (in_block_comment) {
                    const size_t end_c = line.find("*/");
                    if (end_c == std::string::npos) continue;
                    line = line.substr(end_c + 2);
                    in_block_comment = false;
                }
                while (true) {
                    const size_t sc = line.find("/*");
                    if (sc == std::string::npos) break;
                    const size_t ec = line.find("*/", sc + 2);
                    if (ec == std::string::npos) {
                        line = line.substr(0, sc);
                        in_block_comment = true;
                        break;
                    }
                    line.erase(sc, (ec + 2) - sc);
                }

                // Capture friendly drum section comments like "// --- MIDI 36: Kick (..."
                const size_t sl = line.find("//");
                if (sl != std::string::npos) {
                    const std::string cmt = line.substr(sl + 2);
                    const size_t mp = cmt.find("MIDI ");
                    if (mp != std::string::npos) {
                        const char* p = cmt.c_str() + mp + 5;
                        char* endp = nullptr;
                        long mnum = std::strtol(p, &endp, 10);
                        if (endp && endp != p && mnum >= 0 && mnum <= 127) {
                            const size_t col = cmt.find(':', static_cast<size_t>(endp - cmt.c_str()));
                            if (col != std::string::npos) {
                                std::string nm = cmt.substr(col + 1);
                                const size_t lp = nm.find('(');
                                if (lp != std::string::npos) nm = nm.substr(0, lp);
                                const size_t dash = nm.find("---");
                                if (dash != std::string::npos) nm = nm.substr(0, dash);
                                nm = sfz_detail::trim_ws(nm);
                                if (!nm.empty()) comment_key_names[static_cast<int>(mnum)] = nm;
                            }
                        }
                    }
                    line = line.substr(0, sl);
                }

                std::string trimmed = sfz_detail::trim_ws(line);
                if (trimmed.empty()) continue;

                // Preprocessor directives: #define & #include
                if (trimmed[0] == '#') {
                    if (trimmed.rfind("#define", 0) == 0) {
                        std::istringstream diss(trimmed.substr(7));
                        std::string var;
                        if (diss >> var) {
                            std::string val;
                            std::getline(diss >> std::ws, val);
                            defines[var] = sfz_detail::trim_ws(val);
                        }
                    } else if (trimmed.rfind("#include", 0) == 0) {
                        std::string inc = sfz_detail::trim_ws(trimmed.substr(8));
                        if (inc.size() >= 2 && (inc.front() == '"' || inc.front() == '\'')) {
                            inc = inc.substr(1, inc.size() - 2);
                        }
                        inc = sfz_detail::normalize_slashes(inc);
                        if (!inc.empty()) {
                            self(self, (fpath.parent_path() / inc).lexically_normal(), depth + 1);
                        }
                    }
                    continue;
                }

                // Expand #define macros if present
                if (!defines.empty() && trimmed.find('$') != std::string::npos) {
                    for (const auto& [dk, dv] : defines) {
                        size_t pos = 0;
                        while ((pos = trimmed.find(dk, pos)) != std::string::npos) {
                            trimmed.replace(pos, dk.size(), dv);
                            pos += dv.size();
                        }
                    }
                }

                // Parse headers & opcodes on this line (supports spaces inside sample=, default_path=, label_ccN=)
                size_t i = 0;
                const size_t n = trimmed.size();
                while (i < n) {
                    while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;
                    if (i >= n) break;

                    // Header tag: <control>, <global>, <master>, <group>, <region>, ...
                    if (trimmed[i] == '<') {
                        const size_t gt = trimmed.find('>', i + 1);
                        if (gt == std::string::npos) break;
                        const std::string hdr = sfz_detail::to_lower_ascii(trimmed.substr(i + 1, gt - i - 1));
                        flush_region();
                        if (hdr == "control") {
                            sec = Section::Control;
                        } else if (hdr == "global") {
                            sec = Section::Global;
                            global_st = SfzRegion{};
                            has_global = true;
                            has_master = false;
                            has_group = false;
                        } else if (hdr == "master") {
                            sec = Section::Master;
                            master_st = has_global ? global_st : SfzRegion{};
                            has_master = true;
                            has_group = false;
                        } else if (hdr == "group") {
                            sec = Section::Group;
                            group_st = has_master ? master_st : (has_global ? global_st : SfzRegion{});
                            has_group = true;
                        } else if (hdr == "region") {
                            sec = Section::Region;
                            cur_region = has_group ? group_st
                                       : (has_master ? master_st
                                       : (has_global ? global_st : SfzRegion{}));
                            has_open_region = true;
                        } else {
                            sec = Section::Other;
                        }
                        i = gt + 1;
                        continue;
                    }

                    // Opcode: key=value
                    const size_t eq = trimmed.find('=', i);
                    if (eq == std::string::npos) break;
                    const std::string key = sfz_detail::to_lower_ascii(sfz_detail::trim_ws(trimmed.substr(i, eq - i)));
                    const size_t val_start = eq + 1;
                    size_t val_end = n;

                    const bool space_capable = (key == "sample" || key == "default_path" || key.rfind("label_cc", 0) == 0);
                    if (space_capable) {
                        // Scan until next <header> or whitespace followed by a recognized opcode=
                        size_t j = val_start;
                        while (j < n) {
                            if (std::isspace(static_cast<unsigned char>(trimmed[j]))) {
                                size_t k = j;
                                while (k < n && std::isspace(static_cast<unsigned char>(trimmed[k]))) ++k;
                                if (k >= n) { val_end = j; break; }
                                if (trimmed[k] == '<') { val_end = j; break; }
                                // Check if token starting at k is a known_opcode=
                                size_t eq2 = k;
                                while (eq2 < n && !std::isspace(static_cast<unsigned char>(trimmed[eq2])) && trimmed[eq2] != '=') {
                                    ++eq2;
                                }
                                if (eq2 < n && trimmed[eq2] == '=') {
                                    const std::string cand = sfz_detail::to_lower_ascii(trimmed.substr(k, eq2 - k));
                                    if (sfz_detail::is_known_opcode_name(cand)) {
                                        val_end = j;
                                        break;
                                    }
                                }
                                j = k;
                            } else {
                                ++j;
                            }
                        }
                    } else {
                        // Normal scalar opcode value: ends at whitespace or '<'
                        size_t j = val_start;
                        while (j < n && !std::isspace(static_cast<unsigned char>(trimmed[j])) && trimmed[j] != '<') {
                            ++j;
                        }
                        val_end = j;
                    }

                    const std::string val = sfz_detail::trim_ws(trimmed.substr(val_start, val_end - val_start));
                    i = val_end;

                    if (sec == Section::Control) {
                        if (key == "default_path") {
                            default_path = sfz_detail::normalize_slashes(val);
                        } else if (key.rfind("label_cc", 0) == 0) {
                            const int cc = std::atoi(key.c_str() + 8);
                            if (cc >= 0 && cc < 128) {
                                if (cc_labels.find(cc) == cc_labels.end()) cc_order.push_back(cc);
                                cc_labels[cc] = val;
                            }
                        } else if (key.rfind("set_cc", 0) == 0) {
                            const int cc = std::atoi(key.c_str() + 6);
                            if (cc >= 0 && cc < 128) {
                                const float norm = std::clamp(std::strtof(val.c_str(), nullptr) / 127.0f, 0.0f, 1.0f);
                                initial_cc[cc] = norm;
                                cc_defaults[cc] = norm;
                            }
                        }
                    } else if (sec == Section::Global) {
                        apply_opcode(global_st, key, val);
                    } else if (sec == Section::Master) {
                        apply_opcode(master_st, key, val);
                    } else if (sec == Section::Group) {
                        apply_opcode(group_st, key, val);
                    } else if (sec == Section::Region) {
                        apply_opcode(cur_region, key, val);
                    }
                }
            }
            return true;
        };

        std::error_code canon_ec;
        const std::filesystem::path canon_sfz = std::filesystem::canonical(sfz_path, canon_ec);
        const std::filesystem::path root_sfz = (!canon_ec && !canon_sfz.empty()) ? canon_sfz : std::filesystem::path(sfz_path);
        if (!parse_file(parse_file, root_sfz, 0)) {
            return false;
        }
        flush_region();
        if (regions.empty()) {
            return false;
        }

        // Build ordered CC macro descriptors from <control>
        for (int cc : cc_order) {
            SfzCcMacro m;
            m.cc_num = cc;
            m.label = cc_labels[cc];
            m.default_val = initial_cc[cc];
            cc_macros.push_back(std::move(m));
        }

        // Resolve sample paths & load deduplicated AudioClips
        const std::filesystem::path base_dir = root_sfz.parent_path();
        std::unordered_map<std::string, std::shared_ptr<AudioClip>> clip_cache;
        clip_cache.reserve(regions.size());

        std::error_code ec;
        for (auto& r : regions) {
            std::filesystem::path rel = default_path.empty()
                ? std::filesystem::path(r.sample_rel_path)
                : (std::filesystem::path(default_path) / r.sample_rel_path);
            std::filesystem::path full = (base_dir / rel).lexically_normal();
            r.sample_abs_path = full.string();

            if (load_audio) {
                auto it = clip_cache.find(r.sample_abs_path);
                if (it != clip_cache.end()) {
                    r.clip = it->second;
                } else {
                    std::shared_ptr<AudioClip> loaded;
                    if (std::filesystem::is_regular_file(full, ec)) {
                        // Fast load: build waveform overview lazily on demand in Sample Editor!
                        loaded = load_audio_clip(r.sample_abs_path, /*build_overview=*/false);
                    }
                    clip_cache[r.sample_abs_path] = loaded;
                    if (loaded) {
                        ++unique_samples_loaded;
                        r.clip = loaded;
                    } else {
                        ++missing_samples;
                    }
                }

                // Sanitize frame boundaries against actual clip length
                if (r.clip && r.clip->num_frames() > 0) {
                    const uint32_t nf = r.clip->num_frames();
                    if (r.offset >= nf) r.offset = 0;
                    if (r.end == 0 || r.end > nf) r.end = nf;
                    if (r.end <= r.offset) r.end = nf;
                    if (r.loop_mode == SfzLoopMode::LoopContinuous || r.loop_mode == SfzLoopMode::LoopSustain) {
                        if (r.loop_end == 0 || r.loop_end > r.end) r.loop_end = r.end;
                        if (r.loop_start >= r.loop_end) {
                            r.loop_start = r.offset;
                            if (r.loop_end <= r.loop_start + 16u) {
                                r.loop_mode = SfzLoopMode::NoLoop;
                            }
                        }
                    }
                }
            }

            // Build friendly region display label
            std::string key_str;
            if (r.lokey == r.hikey) {
                auto cit = comment_key_names.find(r.lokey);
                const char* gm = sfz_detail::gm_drum_name(r.lokey);
                if (cit != comment_key_names.end()) {
                    key_str = std::to_string(r.lokey) + " " + cit->second;
                } else if (gm) {
                    key_str = std::to_string(r.lokey) + " " + gm;
                } else {
                    key_str = sfz_detail::midi_note_label(r.lokey);
                }
            } else {
                key_str = sfz_detail::midi_note_label(r.lokey) + ".." + sfz_detail::midi_note_label(r.hikey);
            }
            std::string vel_str = "V" + std::to_string(r.lovel) + "-" + std::to_string(r.hivel);
            std::string rr_str = (r.seq_length > 1)
                ? (" RR" + std::to_string(r.seq_position) + "/" + std::to_string(r.seq_length))
                : "";
            std::string lr_str = (r.pan <= -90.0f) ? " [L]" : ((r.pan >= 90.0f) ? " [R]" : "");
            r.label = key_str + " · " + vel_str + rr_str + lr_str;
        }

        // Auto-detect Drum Kit vs Chromatic Synth
        size_t single_key_cnt = 0;
        size_t oneshot_cnt = 0;
        std::array<bool, 128> key_present{};
        for (const auto& r : regions) {
            if (r.lokey == r.hikey) {
                ++single_key_cnt;
                if (r.lokey >= 0 && r.lokey < 128) key_present[r.lokey] = true;
            }
            if (r.loop_mode == SfzLoopMode::OneShot) ++oneshot_cnt;
        }
        int unique_single_keys = 0;
        for (int k = 0; k < 128; ++k) {
            if (key_present[k]) ++unique_single_keys;
        }
        is_drum_kit = (single_key_cnt * 4 >= regions.size() * 3) &&
                      (oneshot_cnt * 2 >= regions.size()) &&
                      (unique_single_keys >= 1 && unique_single_keys <= 48);

        if (is_drum_kit) {
            for (int k = 0; k < 128; ++k) {
                if (!key_present[k]) continue;
                drum_keys.push_back(k);
                auto cit = comment_key_names.find(k);
                if (cit != comment_key_names.end()) {
                    drum_key_names.push_back(cit->second);
                } else if (const char* gm = sfz_detail::gm_drum_name(k)) {
                    drum_key_names.push_back(gm);
                } else {
                    drum_key_names.push_back(sfz_detail::midi_note_label(k));
                }
            }
        }
        build_drum_fallback_map();

        return !load_audio || (unique_samples_loaded > 0);
    }

    // Export current (edited) SFZ instrument to a new .sfz file without touching original WAVs!
    [[nodiscard]] bool save_to_file(const std::string& out_path,
                                    const std::array<float, 128>* live_cc = nullptr) const {
        std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;

        const std::filesystem::path out_dir = std::filesystem::path(out_path).parent_path();
        out << "// ==========================================================================\n";
        out << "// " << name << " (Edited in AethelGroove Sample & SFZ Workbench)\n";
        out << "// Regions: " << regions.size() << "\n";
        out << "// ==========================================================================\n\n";

        if (!cc_macros.empty()) {
            out << "<control>\n";
            for (const auto& m : cc_macros) {
                out << "label_cc" << m.cc_num << "=" << m.label << "\n";
            }
            for (const auto& m : cc_macros) {
                const float v = live_cc ? (*live_cc)[m.cc_num] : initial_cc[m.cc_num];
                out << "set_cc" << m.cc_num << "=" << std::clamp(static_cast<int>(std::lround(v * 127.0f)), 0, 127) << "\n";
            }
            out << "\n";
        }

        out << std::fixed << std::setprecision(4);
        std::error_code ec;
        for (const auto& r : regions) {
            out << "<region>";
            if (r.lokey == r.hikey && r.lokey == r.pitch_keycenter) {
                out << " key=" << r.lokey;
            } else {
                out << " lokey=" << r.lokey << " hikey=" << r.hikey << " pitch_keycenter=" << r.pitch_keycenter;
            }
            if (std::abs(r.pitch_keytrack - 100.0f) > 0.01f) out << " pitch_keytrack=" << r.pitch_keytrack;
            if (r.lovel > 0 || r.hivel < 127) out << " lovel=" << r.lovel << " hivel=" << r.hivel;
            if (r.seq_length > 1) out << " seq_length=" << r.seq_length << " seq_position=" << r.seq_position;
            if (r.lorand > 0.0f || r.hirand < 1.0f) out << " lorand=" << r.lorand << " hirand=" << r.hirand;
            if (r.trigger == SfzTrigger::Release) out << " trigger=release";

            if (r.offset > 0) out << " offset=" << r.offset;
            if (r.end > 0 && (!r.clip || r.end < r.clip->num_frames())) out << " end=" << r.end;

            switch (r.loop_mode) {
                case SfzLoopMode::OneShot: out << " loop_mode=one_shot"; break;
                case SfzLoopMode::LoopContinuous:
                    out << " loop_mode=loop_continuous loop_start=" << r.loop_start << " loop_end=" << r.loop_end;
                    break;
                case SfzLoopMode::LoopSustain:
                    out << " loop_mode=loop_sustain loop_start=" << r.loop_start << " loop_end=" << r.loop_end;
                    break;
                case SfzLoopMode::NoLoop:
                    out << " loop_mode=no_loop";
                    break;
            }
            if (r.loop_crossfade_sec > 0.0001f) out << " loop_crossfade=" << r.loop_crossfade_sec;
            if (r.reverse) out << " reverse=1";
            if (std::abs(r.volume_db) > 0.01f) out << " volume=" << std::setprecision(2) << r.volume_db << std::setprecision(4);
            if (std::abs(r.pan) > 0.01f) out << " pan=" << std::setprecision(1) << r.pan << std::setprecision(4);
            if (r.transpose != 0) out << " transpose=" << r.transpose;
            if (std::abs(r.tune_cents) > 0.01f) out << " tune=" << std::setprecision(1) << r.tune_cents << std::setprecision(4);
            if (std::abs(r.amp_veltrack - 100.0f) > 0.01f) out << " amp_veltrack=" << std::setprecision(1) << r.amp_veltrack << std::setprecision(4);
            if (r.amp_random_db > 0.001f) out << " amp_random=" << std::setprecision(2) << r.amp_random_db << std::setprecision(4);
            if (r.pitch_random_cents > 0.001f) out << " pitch_random=" << std::setprecision(2) << r.pitch_random_cents << std::setprecision(4);

            out << " ampeg_attack=" << r.ampeg_attack << " ampeg_release=" << r.ampeg_release;
            if (std::abs(r.ampeg_attack_oncc73) > 0.0001f) out << " ampeg_attack_oncc73=" << r.ampeg_attack_oncc73;
            if (std::abs(r.ampeg_release_oncc72) > 0.0001f) out << " ampeg_release_oncc72=" << r.ampeg_release_oncc72;
            if (r.ampeg_hold > 0.0001f) out << " ampeg_hold=" << r.ampeg_hold;
            if (r.ampeg_decay > 0.0001f) out << " ampeg_decay=" << r.ampeg_decay;
            if (std::abs(r.ampeg_sustain - 100.0f) > 0.01f) out << " ampeg_sustain=" << std::setprecision(1) << r.ampeg_sustain << std::setprecision(4);

            if (r.fil_type != SfzFilterType::None) {
                const char* ft = (r.fil_type == SfzFilterType::Lpf1p) ? "lpf_1p"
                               : (r.fil_type == SfzFilterType::Hpf2p) ? "hpf_2p"
                               : (r.fil_type == SfzFilterType::Bpf2p) ? "bpf_2p" : "lpf_2p";
                out << " fil_type=" << ft << " cutoff=" << std::setprecision(1) << r.cutoff_hz << std::setprecision(4);
                if (std::abs(r.fil_veltrack) > 0.1f) out << " fil_veltrack=" << std::setprecision(1) << r.fil_veltrack << std::setprecision(4);
                if (std::abs(r.cutoff_oncc74) > 0.1f) out << " cutoff_oncc74=" << std::setprecision(1) << r.cutoff_oncc74 << std::setprecision(4);
                if (std::abs(r.cutoff_oncc75) > 0.1f) out << " cutoff_oncc75=" << std::setprecision(1) << r.cutoff_oncc75 << std::setprecision(4);
                if (std::abs(r.resonance_db) > 0.01f) out << " resonance=" << std::setprecision(2) << r.resonance_db << std::setprecision(4);
                if (std::abs(r.resonance_oncc71) > 0.01f) out << " resonance_oncc71=" << std::setprecision(2) << r.resonance_oncc71 << std::setprecision(4);
            }
            if (std::abs(r.pitchlfo_depth_cc1) > 0.01f) {
                out << " pitchlfo_freq=" << std::setprecision(2) << r.pitchlfo_freq
                    << " pitchlfo_depthcc1=" << r.pitchlfo_depth_cc1 << std::setprecision(4);
            }
            if (r.group > 0) out << " group=" << r.group;
            if (r.off_by > 0) out << " off_by=" << r.off_by << " off_mode=" << (r.off_mode_normal ? "normal" : "fast");
            if (r.note_polyphony > 0) out << " note_polyphony=" << r.note_polyphony;
            if (r.output > 0) out << " output=" << std::clamp(r.output, 0, 4);

            // Compute relative path from out_dir to r.sample_abs_path
            std::string rel_str = r.sample_rel_path;
            if (!r.sample_abs_path.empty()) {
                auto rp = std::filesystem::relative(r.sample_abs_path, out_dir, ec);
                if (!ec && !rp.empty()) rel_str = sfz_detail::normalize_slashes(rp.string());
                else rel_str = sfz_detail::normalize_slashes(r.sample_abs_path);
            }
            out << " sample=" << rel_str << "\n";
        }
        out.flush();
        return out.good();
    }
};

// ============================================================================
// SfzPlayer: 32-Voice Lock-Free Real-Time Polyphonic SFZ Engine
// - Zero heap allocations in audio thread
// - 4-point Hermite cubic interpolation + exact equal-power loop_crossfade
// - Cytomic ZDF SVF per-voice filter with live CC74/CC75/CC71 & veltrack
// - True Round-Robin (seq_length/seq_position), Choke groups (group/off_by),
//   Stereo-pair-safe note_polyphony, Vibrato LFO (CC1), Amp AHDSR (CC73/CC72)
// - Live region playhead & last-triggered telemetry for F2 SAMPLE Editor!
// ============================================================================
class SfzPlayer {
public:
    static constexpr size_t kMaxVoices = 32;
    static constexpr int kNumOutputBuses = 5; // 0 = Main (Dry), 1..4 = Internal FX Chains 1..4

    SfzPlayer() {
        for (auto& c : m_cc) c.store(0.0f, std::memory_order_relaxed);
        for (auto& t : m_bus_trig_counter) t.store(0, std::memory_order_relaxed);
        for (auto& pk : m_bus_peak) pk.store(0.0f, std::memory_order_relaxed);
    }

    void init(uint32_t sample_rate) noexcept {
        m_sr = (sample_rate > 1000u) ? sample_rate : 48000u;
        for (auto& v : m_voices) v = Voice{};
        m_active_voices.store(0, std::memory_order_relaxed);
        m_amp_env_tel.store(0.0f, std::memory_order_relaxed);
        m_last_playhead_norm.store(-1.0f, std::memory_order_relaxed);
    }

    // Call with audio paused!
    void set_instrument(std::shared_ptr<SfzInstrument> inst) {
        for (auto& v : m_voices) v = Voice{};
        m_rr_counters.fill(0);
        m_trigger_serial = 0;
        m_inst = std::move(inst);
        if (m_inst) {
            for (int i = 0; i < 128; ++i) {
                m_cc[i].store(m_inst->initial_cc[i], std::memory_order_relaxed);
            }
        } else {
            for (int i = 0; i < 128; ++i) m_cc[i].store(0.0f, std::memory_order_relaxed);
        }
        m_last_region_idx.store(m_inst && !m_inst->regions.empty() ? 0 : -1, std::memory_order_relaxed);
        m_active_voices.store(0, std::memory_order_relaxed);
        m_amp_env_tel.store(0.0f, std::memory_order_relaxed);
        m_last_playhead_norm.store(-1.0f, std::memory_order_relaxed);
    }

    [[nodiscard]] std::shared_ptr<SfzInstrument> instrument() const noexcept { return m_inst; }
    [[nodiscard]] bool has_instrument() const noexcept { return m_inst != nullptr && !m_inst->regions.empty(); }

    void set_cc(int cc_num, float norm_0_1) noexcept {
        if (cc_num >= 0 && cc_num < 128) {
            m_cc[cc_num].store(std::clamp(norm_0_1, 0.0f, 1.0f), std::memory_order_relaxed);
        }
    }
    [[nodiscard]] float cc(int cc_num) const noexcept {
        return (cc_num >= 0 && cc_num < 128) ? m_cc[cc_num].load(std::memory_order_relaxed) : 0.0f;
    }
    void set_pitch_bend(float norm_m1_p1) noexcept {
        m_pitch_bend.store(std::clamp(norm_m1_p1, -1.0f, 1.0f), std::memory_order_relaxed);
    }
    [[nodiscard]] float pitch_bend() const noexcept { return m_pitch_bend.load(std::memory_order_relaxed); }

    // Set which region index the Sample Editor is currently inspecting (for live playhead tracking)
    void set_inspected_region(int idx) noexcept {
        m_inspected_region.store(idx, std::memory_order_relaxed);
    }

    // Telemetry getters (safe from UI thread!)
    [[nodiscard]] int last_region_idx() const noexcept { return m_last_region_idx.load(std::memory_order_relaxed); }
    [[nodiscard]] int last_midi_note() const noexcept { return m_last_midi_note.load(std::memory_order_relaxed); }
    [[nodiscard]] int last_velocity() const noexcept { return m_last_velocity.load(std::memory_order_relaxed); }
    [[nodiscard]] float last_playhead_norm() const noexcept { return m_last_playhead_norm.load(std::memory_order_relaxed); }
    [[nodiscard]] int active_voice_count() const noexcept { return m_active_voices.load(std::memory_order_relaxed); }
    [[nodiscard]] float amp_env_level() const noexcept { return m_amp_env_tel.load(std::memory_order_relaxed); }
    [[nodiscard]] bool is_active() const noexcept { return m_active_voices.load(std::memory_order_relaxed) > 0; }
    [[nodiscard]] uint64_t bus_trigger_counter(int bus) const noexcept {
        return (bus >= 0 && bus < kNumOutputBuses) ? m_bus_trig_counter[static_cast<size_t>(bus)].load(std::memory_order_relaxed) : 0u;
    }
    [[nodiscard]] float bus_peak(int bus) const noexcept {
        return (bus >= 0 && bus < kNumOutputBuses) ? m_bus_peak[static_cast<size_t>(bus)].load(std::memory_order_relaxed) : 0.0f;
    }

    // Lock-free UI-thread request to audition an exact region index on the audio thread!
    void request_audition_region(int region_idx, float velocity = 0.9f) noexcept {
        m_pending_direct_vel.store(std::clamp(velocity, 0.05f, 1.0f), std::memory_order_relaxed);
        m_pending_direct_region.store(region_idx, std::memory_order_release);
    }

    // Trigger a specific region index directly (call from audio thread or offline tests!)
    void trigger_region_direct(int region_idx, float velocity = 0.9f, float gate_ms = 0.0f) noexcept {
        if (!m_inst || region_idx < 0 || static_cast<size_t>(region_idx) >= m_inst->regions.size()) return;
        const auto& r = m_inst->regions[static_cast<size_t>(region_idx)];
        if (!r.clip || r.clip->num_frames() == 0) return;
        const uint64_t serial = ++m_trigger_serial;
        const int midi = std::clamp(r.pitch_keycenter, 0, 127);
        const float safe_v = std::clamp(velocity, 0.02f, 1.0f);
        start_voice_for_region(region_idx, r, midi, 0.0f, safe_v, 0.0f, 20000.0f, 0.707f, gate_ms, serial);
        m_last_region_idx.store(region_idx, std::memory_order_relaxed);
        m_last_midi_note.store(midi, std::memory_order_relaxed);
        m_last_velocity.store(std::clamp(static_cast<int>(std::lround(safe_v * 127.0f)), 1, 127), std::memory_order_relaxed);
    }

    // Main Note-On entry from ISynthEngine (recovers exact MIDI note + microtonal fraction from freq_hz!)
    void note_on_freq(float freq_hz, float velocity, float pan_offset,
                      float step_cutoff, float step_res,
                      float decay_ms, uint32_t sample_rate) noexcept {
        if (sample_rate > 1000u) m_sr = sample_rate;
        if (!m_inst || m_inst->regions.empty()) return;

        const float safe_hz = std::clamp(freq_hz, 8.0f, 16000.0f);
        const float midi_f = 69.0f + 12.0f * std::log2(safe_hz / 440.0f);
        const int midi_note = std::clamp(static_cast<int>(std::lround(midi_f)), 0, 127);
        const float frac_cents = (midi_f - static_cast<float>(midi_note)) * 100.0f;

        note_on_midi(midi_note, velocity, frac_cents, pan_offset, step_cutoff, step_res, decay_ms);
    }

    void note_on_midi(int midi_note, float velocity, float frac_cents = 0.0f,
                      float pan_offset = 0.0f, float step_cutoff = 20000.0f,
                      float step_res = 0.707f, float decay_ms = 0.0f) noexcept {
        if (!m_inst || m_inst->regions.empty()) return;
        int note = std::clamp(midi_note, 0, 127);
        if (m_inst->is_drum_kit && m_inst->drum_fallback_map[static_cast<size_t>(note)] >= 0) {
            note = static_cast<int>(m_inst->drum_fallback_map[static_cast<size_t>(note)]);
        }
        const float safe_v = std::clamp(velocity, 0.01f, 1.0f);
        const int vel127 = std::clamp(static_cast<int>(std::lround(safe_v * 127.0f)), 1, 127);

        // Advance per-note Round-Robin counter & draw shared lorand/hirand roll once per note_on
        const uint32_t rr_idx = m_rr_counters[note]++;
        const float rand_roll = next_rand_01();
        const uint64_t serial = ++m_trigger_serial;

        int first_triggered_region = -1;
        const size_t n_reg = m_inst->regions.size();
        for (size_t ri = 0; ri < n_reg; ++ri) {
            const auto& r = m_inst->regions[ri];
            if (r.trigger != SfzTrigger::Attack) continue;
            if (!r.clip || r.clip->num_frames() == 0) continue;
            if (note < r.lokey || note > r.hikey) continue;
            if (vel127 < r.lovel || vel127 > r.hivel) continue;
            if (r.seq_length > 1) {
                const int target_pos = static_cast<int>(rr_idx % static_cast<uint32_t>(r.seq_length)) + 1;
                if (target_pos != r.seq_position) continue;
            }
            if (rand_roll < r.lorand || rand_roll >= r.hirand) continue;

            start_voice_for_region(static_cast<int>(ri), r, note, frac_cents, safe_v,
                                   pan_offset, step_cutoff, step_res, decay_ms, serial);
            if (first_triggered_region < 0) {
                first_triggered_region = static_cast<int>(ri);
            }
        }

        if (first_triggered_region >= 0) {
            m_last_region_idx.store(first_triggered_region, std::memory_order_relaxed);
            m_last_midi_note.store(note, std::memory_order_relaxed);
            m_last_velocity.store(vel127, std::memory_order_relaxed);
        }
        int cnt = 0;
        for (const auto& v : m_voices) {
            if (v.active) ++cnt;
        }
        m_active_voices.store(cnt, std::memory_order_relaxed);
    }

    void note_off() noexcept {
        for (auto& v : m_voices) {
            if (!v.active || v.is_oneshot) continue;
            if (v.env_stage != EnvStage::Release) {
                v.env_stage = EnvStage::Release;
                v.gate_held = false;
            }
        }
    }

    void note_off_midi(int midi_note) noexcept {
        for (auto& v : m_voices) {
            if (!v.active || v.is_oneshot || v.midi_note != midi_note) continue;
            if (v.env_stage != EnvStage::Release) {
                v.env_stage = EnvStage::Release;
                v.gate_held = false;
            }
        }
    }

    void panic() noexcept {
        for (auto& v : m_voices) {
            if (!v.active) continue;
            v.is_fading_out = true;
            v.fade_out_total = 192u;
            v.fade_out_rem = 192u;
        }
    }

    void render_stereo(Sample* out_l, Sample* out_r, uint32_t frames) noexcept {
        Sample* bl[kNumOutputBuses] = {out_l, nullptr, nullptr, nullptr, nullptr};
        Sample* br[kNumOutputBuses] = {out_r, nullptr, nullptr, nullptr, nullptr};
        render_stereo_multibus(bl, br, frames);
    }

    // Zero-allocation Multi-Bus Render: routes each voice directly to Main (0) or Internal FX Chain 1..4!
    void render_stereo_multibus(Sample* bus_l[kNumOutputBuses], Sample* bus_r[kNumOutputBuses], uint32_t frames) noexcept {
        if (!bus_l || !bus_r || !bus_l[0] || !bus_r[0] || frames == 0) return;
        platform::ScopedNoDenormals no_denormals;
        for (int b = 0; b < kNumOutputBuses; ++b) {
            if (bus_l[b]) std::memset(bus_l[b], 0, frames * sizeof(float));
            if (bus_r[b]) std::memset(bus_r[b], 0, frames * sizeof(float));
        }

        if (!m_inst) {
            m_pending_direct_region.store(-1, std::memory_order_relaxed);
            m_active_voices.store(0, std::memory_order_relaxed);
            m_amp_env_tel.store(0.0f, std::memory_order_relaxed);
            m_last_playhead_norm.store(-1.0f, std::memory_order_relaxed);
            for (auto& pk : m_bus_peak) pk.store(0.0f, std::memory_order_relaxed);
            return;
        }

        // Poll lock-free Sample Editor direct-region audition request
        const int req_reg = m_pending_direct_region.exchange(-1, std::memory_order_acquire);
        if (req_reg >= 0) {
            const float req_vel = m_pending_direct_vel.load(std::memory_order_relaxed);
            // Audition looped regions with a clean 1.2s gate so they don't drone forever on single click
            trigger_region_direct(req_reg, req_vel, 1200.0f);
        }

        const float sr_f = static_cast<float>(m_sr);
        const float inv_sr = 1.0f / sr_f;
        const float cc1  = m_cc[1].load(std::memory_order_relaxed);
        const float cc71 = m_cc[71].load(std::memory_order_relaxed);
        const float cc72 = m_cc[72].load(std::memory_order_relaxed);
        const float cc74 = m_cc[74].load(std::memory_order_relaxed);
        const float cc75 = m_cc[75].load(std::memory_order_relaxed);
        const float bend = m_pitch_bend.load(std::memory_order_relaxed);
        const int track_reg = m_inspected_region.load(std::memory_order_relaxed);
        const int last_reg = m_last_region_idx.load(std::memory_order_relaxed);
        const int watch_reg = (track_reg >= 0) ? track_reg : last_reg;

        int active_cnt = 0;
        float max_env = 0.0f;
        float watch_playhead = -1.0f;
        uint64_t watch_age = 0;

        for (auto& v : m_voices) {
            if (!v.active || !v.clip) continue;
            const uint32_t nf = v.clip->num_frames();
            if (nf == 0) { v.active = false; continue; }

            // Refresh editable region bounds safely
            uint32_t r_start = v.start_frame;
            uint32_t r_end = v.end_frame;
            uint32_t lp_start = v.loop_start;
            uint32_t lp_end = v.loop_end;
            float lp_xfade_sec = v.loop_crossfade_sec;
            SfzLoopMode lmode = v.loop_mode;
            bool rev = v.reverse;
            if (v.region_idx >= 0 && static_cast<size_t>(v.region_idx) < m_inst->regions.size()) {
                const auto& r = m_inst->regions[static_cast<size_t>(v.region_idx)];
                r_start = std::min(r.offset, nf > 1u ? nf - 1u : 0u);
                r_end = (r.end > r_start && r.end <= nf) ? r.end : nf;
                lmode = r.loop_mode;
                lp_start = std::clamp(r.loop_start, r_start, r_end > 1u ? r_end - 1u : r_start);
                lp_end = (r.loop_end > lp_start + 16u && r.loop_end <= r_end) ? r.loop_end : r_end;
                lp_xfade_sec = r.loop_crossfade_sec;
                rev = r.reverse;
            }

            const bool can_loop = !rev &&
                ((lmode == SfzLoopMode::LoopContinuous) ||
                 (lmode == SfzLoopMode::LoopSustain && v.gate_held)) &&
                (lp_end > lp_start + 16u);
            const double lp_len = static_cast<double>(lp_end - lp_start);
            const double xf_frames = can_loop
                ? std::min(static_cast<double>(lp_xfade_sec) * static_cast<double>(v.clip->sample_rate()),
                           lp_len * 0.48)
                : 0.0;

            // Live Release rate (incorporates CC72 Amp Release!)
            const float rel_sec = std::max(0.002f, v.ampeg_release + v.ampeg_release_oncc72 * cc72);
            const float rel_c = std::exp(-6.9f / std::max(1.0f, rel_sec * sr_f));

            // Live Filter Coefficients (Cytomic ZDF SVF, updated per block!)
            const bool flt_active = (v.fil_type != SfzFilterType::None) || (v.step_cutoff < 19500.0f);
            float g = 0.5f, k = 1.41421356f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
            float lp1_g = 0.5f;
            if (flt_active) {
                const float cc_cents = v.cutoff_oncc74 * cc74 + v.cutoff_oncc75 * cc75;
                float fc = v.base_cutoff_hz * std::pow(2.0f, cc_cents / 1200.0f);
                if (v.step_cutoff < 19500.0f) fc = std::min(fc, v.step_cutoff);
                fc = std::clamp(fc, 22.0f, sr_f * 0.44f);

                const float res_db = std::clamp(v.resonance_db + v.resonance_oncc71 * cc71, 0.0f, 22.0f);
                const float q = std::clamp(0.70710678f * std::pow(10.0f, res_db / 20.0f), 0.5f, 10.0f);
                g = std::tan(std::numbers::pi_v<float> * fc * inv_sr);
                k = 1.0f / q;
                a1 = 1.0f / (1.0f + g * (g + k));
                a2 = g * a1;
                a3 = g * a2;
                lp1_g = g / (1.0f + g);
            }

            // Live Pitch Bend + Pitch LFO Vibrato (CC1)
            const float bend_cents = (bend >= 0.0f) ? (bend * v.bend_up_cents) : (-bend * v.bend_down_cents);
            const float bend_mult = (std::abs(bend_cents) > 0.01f) ? std::pow(2.0f, bend_cents / 1200.0f) : 1.0f;
            const float vib_depth = v.pitchlfo_depth_cents + v.pitchlfo_depth_cc1 * cc1;
            const bool has_vib = (std::abs(vib_depth) > 0.05f);
            const float lfo_inc = (2.0f * std::numbers::pi_v<float> * v.pitchlfo_freq) * inv_sr;

            const float* ch_l = v.clip->channel(0);
            const float* ch_r = (v.clip->num_channels() > 1) ? v.clip->channel(1) : ch_l;

            auto read_hermite = [&](const float* data, double pos) noexcept -> float {
                const int64_t idx = static_cast<int64_t>(std::floor(pos));
                const float f = static_cast<float>(pos - static_cast<double>(idx));
                auto at = [&](int64_t k_i) noexcept -> float {
                    if (k_i < 0) return data[0];
                    if (k_i >= static_cast<int64_t>(nf)) return data[nf - 1];
                    return data[k_i];
                };
                const float y0 = at(idx - 1);
                const float y1 = at(idx);
                const float y2 = at(idx + 1);
                const float y3 = at(idx + 2);
                const float c0 = y1;
                const float c1 = 0.5f * (y2 - y0);
                const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
                const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                return ((c3 * f + c2) * f + c1) * f + c0;
            };

            for (uint32_t i = 0; i < frames; ++i) {
                if (!v.active) break;

                // Timed gate auto-release (for step sequencer / short auditions)
                if (v.gate_rem > 0u) {
                    if (--v.gate_rem == 0u && !v.is_oneshot && v.env_stage != EnvStage::Release) {
                        v.env_stage = EnvStage::Release;
                        v.gate_held = false;
                    }
                }

                // Compute playback increment (with optional live vibrato LFO)
                double inc = v.base_step_inc * static_cast<double>(bend_mult);
                if (has_vib) {
                    const float lfo_s = std::sin(v.lfo_phase);
                    v.lfo_phase += lfo_inc;
                    if (v.lfo_phase >= 2.0f * std::numbers::pi_v<float>) {
                        v.lfo_phase -= 2.0f * std::numbers::pi_v<float>;
                    }
                    inc *= static_cast<double>(std::pow(2.0f, (vib_depth * lfo_s) / 1200.0f));
                }

                // Sample read with exact equal-power loop crossfade!
                float sl = read_hermite(ch_l, v.pos);
                float sr_s = read_hermite(ch_r, v.pos);

                if (can_loop && xf_frames >= 4.0) {
                    const double xf_start = static_cast<double>(lp_end) - xf_frames;
                    if (v.pos >= xf_start && v.pos < static_cast<double>(lp_end)) {
                        const double t = std::clamp((v.pos - xf_start) / xf_frames, 0.0, 1.0);
                        const float ang = static_cast<float>(t * (std::numbers::pi * 0.5));
                        const float g_out = std::cos(ang);
                        const float g_in  = std::sin(ang);
                        double pre_pos = static_cast<double>(lp_start) - xf_frames + (v.pos - xf_start);
                        if (pre_pos < static_cast<double>(r_start)) {
                            pre_pos = static_cast<double>(lp_start) + (v.pos - xf_start);
                        }
                        const float pl = read_hermite(ch_l, pre_pos);
                        const float pr = read_hermite(ch_r, pre_pos);
                        sl = sl * g_out + pl * g_in;
                        sr_s = sr_s * g_out + pr * g_in;
                    }
                }

                // Advance playhead
                if (rev) {
                    v.pos -= inc;
                    if (v.pos <= static_cast<double>(r_start)) {
                        v.active = false;
                        break;
                    }
                } else {
                    v.pos += inc;
                    if (can_loop && v.pos >= static_cast<double>(lp_end)) {
                        v.pos -= lp_len;
                        if (v.pos < static_cast<double>(lp_start)) v.pos = static_cast<double>(lp_start);
                    } else if (v.pos >= static_cast<double>(r_end)) {
                        v.active = false;
                        break;
                    }
                }

                // Per-Voice Amp AHDSR
                if (!v.is_oneshot) {
                    switch (v.env_stage) {
                        case EnvStage::Attack:
                            v.env_level += v.env_att_inc;
                            if (v.env_level >= 1.0f) {
                                v.env_level = 1.0f;
                                v.env_stage = (v.env_hold_rem > 0u) ? EnvStage::Hold
                                            : ((v.env_dec_c < 0.99999f) ? EnvStage::Decay : EnvStage::Sustain);
                            }
                            break;
                        case EnvStage::Hold:
                            if (--v.env_hold_rem == 0u) {
                                v.env_stage = (v.env_dec_c < 0.99999f) ? EnvStage::Decay : EnvStage::Sustain;
                            }
                            break;
                        case EnvStage::Decay:
                            v.env_level = v.env_sustain + (v.env_level - v.env_sustain) * v.env_dec_c;
                            if (std::abs(v.env_level - v.env_sustain) < 1e-4f) {
                                v.env_level = v.env_sustain;
                                v.env_stage = EnvStage::Sustain;
                            }
                            break;
                        case EnvStage::Sustain:
                            v.env_level = v.env_sustain;
                            break;
                        case EnvStage::Release:
                            v.env_level *= rel_c;
                            if (v.env_level < 1e-4f) {
                                v.env_level = 0.0f;
                                v.active = false;
                                break;
                            }
                            break;
                    }
                }

                // Click-free Choke / Steal / Panic micro-fade
                float choke_g = 1.0f;
                if (v.is_fading_out) {
                    if (v.fade_out_rem == 0u) {
                        v.active = false;
                        break;
                    }
                    choke_g = static_cast<float>(v.fade_out_rem) / static_cast<float>(std::max<uint32_t>(1u, v.fade_out_total));
                    --v.fade_out_rem;
                }

                // Per-Voice Cytomic ZDF SVF Filter
                if (flt_active) {
                    if (v.fil_type == SfzFilterType::Lpf1p) {
                        const float vl = (sl - v.ic1_l) * lp1_g;
                        sl = vl + v.ic1_l;
                        v.ic1_l = sl + vl;
                        const float vr = (sr_s - v.ic1_r) * lp1_g;
                        sr_s = vr + v.ic1_r;
                        v.ic1_r = sr_s + vr;
                    } else {
                        const float v3l = sl - v.ic2_l;
                        const float v1l = a1 * v.ic1_l + a2 * v3l;
                        const float v2l = v.ic2_l + a2 * v.ic1_l + a3 * v3l;
                        v.ic1_l = 2.0f * v1l - v.ic1_l;
                        v.ic2_l = 2.0f * v2l - v.ic2_l;

                        const float v3r = sr_s - v.ic2_r;
                        const float v1r = a1 * v.ic1_r + a2 * v3r;
                        const float v2r = v.ic2_r + a2 * v.ic1_r + a3 * v3r;
                        v.ic1_r = 2.0f * v1r - v.ic1_r;
                        v.ic2_r = 2.0f * v2r - v.ic2_r;

                        if (v.fil_type == SfzFilterType::Hpf2p) {
                            sl = sl - k * v1l - v2l;
                            sr_s = sr_s - k * v1r - v2r;
                        } else if (v.fil_type == SfzFilterType::Bpf2p) {
                            sl = v1l;
                            sr_s = v1r;
                        } else {
                            sl = v2l;
                            sr_s = v2r;
                        }
                    }
                }

                const float amp = v.amp_gain * v.env_level * choke_g;
                const int obus = (v.output >= 0 && v.output < kNumOutputBuses && bus_l[v.output] && bus_r[v.output]) ? v.output : 0;
                bus_l[obus][i] += sl * amp * v.pan_l;
                bus_r[obus][i] += sr_s * amp * v.pan_r;
            }

            if (v.active) {
                ++active_cnt;
                max_env = std::max(max_env, v.env_level * v.velocity);
                if (v.region_idx == watch_reg && v.age >= watch_age) {
                    watch_age = v.age;
                    watch_playhead = std::clamp(static_cast<float>(v.pos / static_cast<double>(nf)), 0.0f, 1.0f);
                }
            }
        }

        for (int b = 0; b < kNumOutputBuses; ++b) {
            float pk = 0.0f;
            if (bus_l[b] && bus_r[b]) {
                for (uint32_t i = 0; i < frames; ++i) {
                    pk = std::max(pk, std::max(std::abs(bus_l[b][i]), std::abs(bus_r[b][i])));
                }
            }
            const float prev_pk = m_bus_peak[static_cast<size_t>(b)].load(std::memory_order_relaxed);
            m_bus_peak[static_cast<size_t>(b)].store(std::max(pk, prev_pk * 0.86f), std::memory_order_relaxed);
        }

        m_active_voices.store(active_cnt, std::memory_order_relaxed);
        m_amp_env_tel.store(std::clamp(max_env, 0.0f, 1.0f), std::memory_order_relaxed);
        m_last_playhead_norm.store(watch_playhead, std::memory_order_relaxed);
    }

private:
    enum class EnvStage : uint8_t { Attack = 0, Hold, Decay, Sustain, Release };

    struct Voice {
        bool active{false};
        bool is_oneshot{false};
        bool gate_held{true};
        bool reverse{false};
        bool is_fading_out{false};
        uint32_t fade_out_total{192};
        uint32_t fade_out_rem{0};
        uint32_t gate_rem{0};

        uint64_t age{0};
        uint64_t trigger_serial{0};
        int region_idx{-1};
        int midi_note{60};
        int group{0};
        int off_by{0};
        int output{0};
        bool off_mode_normal{false};
        float velocity{1.0f};

        const AudioClip* clip{nullptr};
        double pos{0.0};
        double base_step_inc{1.0};
        uint32_t start_frame{0};
        uint32_t end_frame{0};
        SfzLoopMode loop_mode{SfzLoopMode::NoLoop};
        uint32_t loop_start{0};
        uint32_t loop_end{0};
        float loop_crossfade_sec{0.0f};

        float amp_gain{1.0f};
        float pan_l{1.0f};
        float pan_r{1.0f};

        // Pitch Bend & LFO
        float bend_up_cents{200.0f};
        float bend_down_cents{-200.0f};
        float pitchlfo_freq{5.0f};
        float pitchlfo_depth_cents{0.0f};
        float pitchlfo_depth_cc1{0.0f};
        float lfo_phase{0.0f};

        // Amp AHDSR
        EnvStage env_stage{EnvStage::Attack};
        float env_level{0.0f};
        float env_att_inc{1.0f};
        uint32_t env_hold_rem{0};
        float env_dec_c{1.0f};
        float env_sustain{1.0f};
        float ampeg_release{0.05f};
        float ampeg_release_oncc72{0.0f};

        // Per-voice Cytomic SVF Filter
        SfzFilterType fil_type{SfzFilterType::None};
        float base_cutoff_hz{20000.0f};
        float cutoff_oncc74{0.0f};
        float cutoff_oncc75{0.0f};
        float resonance_db{0.0f};
        float resonance_oncc71{0.0f};
        float step_cutoff{20000.0f};
        float ic1_l{0.0f}, ic2_l{0.0f};
        float ic1_r{0.0f}, ic2_r{0.0f};
    };

    uint32_t next_rng() noexcept {
        uint32_t x = m_rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        m_rng = x ? x : 0xA341316Cu;
        return m_rng;
    }

    float next_rand_01() noexcept {
        return static_cast<float>(next_rng() & 0x00FFFFFFu) * (1.0f / 16777216.0f);
    }

    float next_rand_bipolar() noexcept {
        return next_rand_01() * 2.0f - 1.0f;
    }

    void start_voice_for_region(int region_idx, const SfzRegion& r, int midi_note,
                                float frac_cents, float vel_0_1, float pan_offset,
                                float step_cutoff, float /*step_res*/, float decay_ms,
                                uint64_t serial) noexcept {
        if (!r.clip || r.clip->num_frames() == 0) return;

        // 1. Choke Groups: if this region belongs to group G > 0, choke any active voice with off_by == G
        //    (excluding sibling voices from the exact same trigger_serial!)
        if (r.group > 0) {
            for (auto& v : m_voices) {
                if (!v.active || v.trigger_serial == serial) continue;
                if (v.off_by == r.group) {
                    if (v.off_mode_normal && !v.is_oneshot) {
                        v.env_stage = EnvStage::Release;
                        v.gate_held = false;
                    } else {
                        v.is_fading_out = true;
                        v.fade_out_total = std::max<uint32_t>(64u, (m_sr * 4u) / 1000u); // 4ms click-free fast choke
                        v.fade_out_rem = v.fade_out_total;
                    }
                }
            }
        }

        // 2. note_polyphony (e.g., 1 for Mono Bass/Lead, 2 for Pads) — stereo-pair-safe via trigger_serial!
        if (r.note_polyphony > 0) {
            uint64_t distinct_serials[kMaxVoices]{};
            int n_distinct = 0;
            uint64_t oldest_serial = UINT64_MAX;
            for (const auto& v : m_voices) {
                if (!v.active || v.is_fading_out || v.midi_note != midi_note || v.trigger_serial == serial) continue;
                bool seen = false;
                for (int k = 0; k < n_distinct; ++k) {
                    if (distinct_serials[k] == v.trigger_serial) { seen = true; break; }
                }
                if (!seen && n_distinct < static_cast<int>(kMaxVoices)) {
                    distinct_serials[n_distinct++] = v.trigger_serial;
                    if (v.trigger_serial < oldest_serial) oldest_serial = v.trigger_serial;
                }
            }
            if (n_distinct >= r.note_polyphony && oldest_serial != UINT64_MAX) {
                for (auto& v : m_voices) {
                    if (v.active && v.trigger_serial == oldest_serial) {
                        if (r.off_mode_normal && !v.is_oneshot) {
                            v.env_stage = EnvStage::Release;
                            v.gate_held = false;
                        } else {
                            v.is_fading_out = true;
                            v.fade_out_total = std::max<uint32_t>(64u, (m_sr * 6u) / 1000u);
                            v.fade_out_rem = v.fade_out_total;
                        }
                    }
                }
            }
        }

        // 3. Allocate a voice (free -> fading out -> oldest releasing -> oldest active)
        Voice* target = nullptr;
        for (auto& v : m_voices) {
            if (!v.active) { target = &v; break; }
        }
        if (!target) {
            uint64_t oldest = UINT64_MAX;
            for (auto& v : m_voices) {
                if (v.is_fading_out && v.age < oldest) { oldest = v.age; target = &v; }
            }
        }
        if (!target) {
            uint64_t oldest = UINT64_MAX;
            for (auto& v : m_voices) {
                if (v.age < oldest) { oldest = v.age; target = &v; }
            }
        }
        if (!target) return;

        const uint32_t nf = r.clip->num_frames();
        const uint32_t r_start = std::min(r.offset, nf > 1u ? nf - 1u : 0u);
        const uint32_t r_end = (r.end > r_start && r.end <= nf) ? r.end : nf;

        const float sr_f = static_cast<float>(m_sr);
        const float cc73 = m_cc[73].load(std::memory_order_relaxed);

        // Pitch math: (clip_sr / engine_sr) * 2^(total_cents / 1200)
        const float key_diff = static_cast<float>(midi_note - r.pitch_keycenter);
        const float pitch_rnd = (r.pitch_random_cents > 0.0f) ? (next_rand_bipolar() * r.pitch_random_cents) : 0.0f;
        const float total_cents = key_diff * r.pitch_keytrack +
                                  static_cast<float>(r.transpose) * 100.0f +
                                  r.tune_cents + frac_cents + pitch_rnd;
        const double sr_ratio = static_cast<double>(std::max(1u, r.clip->sample_rate())) / static_cast<double>(m_sr);
        const double pitch_ratio = std::pow(2.0, static_cast<double>(total_cents) / 1200.0);

        // Amp gain: volume_db + amp_random_db + SFZ quadratic amp_veltrack
        const float amp_rnd = (r.amp_random_db > 0.0f) ? (next_rand_bipolar() * r.amp_random_db) : 0.0f;
        const float db_gain = std::pow(10.0f, (r.volume_db + amp_rnd) / 20.0f);
        const float vt = std::clamp(r.amp_veltrack * 0.01f, -1.0f, 1.0f);
        const float vel_curve = (vt >= 0.0f)
            ? ((1.0f - vt) + vt * vel_0_1 * vel_0_1)
            : (1.0f + vt * (1.0f - vel_0_1 * vel_0_1));

        // Stereo Balance/Panning (-100..+100):
        // At pan=0 -> pan_l=1, pan_r=1 (full stereo unity!)
        // At pan=-100 -> pan_l=1, pan_r=0 (exact Left for stereo-split patches!)
        // At pan=+100 -> pan_l=0, pan_r=1 (exact Right for stereo-split patches!)
        const float eff_pan = std::clamp(r.pan * 0.01f + pan_offset, -1.0f, 1.0f);
        const float pan_l = (eff_pan <= 0.0f) ? 1.0f : std::cos(eff_pan * (std::numbers::pi_v<float> * 0.5f));
        const float pan_r = (eff_pan >= 0.0f) ? 1.0f : std::cos((-eff_pan) * (std::numbers::pi_v<float> * 0.5f));

        // Amp AHDSR setup
        const bool oneshot = (r.loop_mode == SfzLoopMode::OneShot);
        const float att_sec = std::max(0.0005f, r.ampeg_attack + r.ampeg_attack_oncc73 * cc73);
        const float dec_sec = std::max(0.0f, r.ampeg_decay);

        // Per-voice filter base cutoff (incorporates fil_veltrack + fil_keytrack!)
        const float fil_cents = r.fil_veltrack * vel_0_1 + r.fil_keytrack * key_diff;
        const float base_fc = std::clamp(r.cutoff_hz * std::pow(2.0f, fil_cents / 1200.0f), 22.0f, sr_f * 0.44f);

        *target = Voice{};
        target->active = true;
        target->is_oneshot = oneshot;
        target->gate_held = true;
        target->reverse = r.reverse;
        target->age = ++m_age_counter;
        target->trigger_serial = serial;
        target->region_idx = region_idx;
        target->midi_note = midi_note;
        target->group = r.group;
        target->off_by = r.off_by;
        target->output = std::clamp(r.output, 0, kNumOutputBuses - 1);
        target->off_mode_normal = r.off_mode_normal;
        target->velocity = vel_0_1;
        m_bus_trig_counter[static_cast<size_t>(target->output)].fetch_add(1, std::memory_order_relaxed);

        target->clip = r.clip.get();
        target->start_frame = r_start;
        target->end_frame = r_end;
        target->pos = r.reverse ? static_cast<double>(r_end > 1u ? r_end - 1u : 0u) : static_cast<double>(r_start);
        target->base_step_inc = std::clamp(sr_ratio * pitch_ratio, 0.02, 16.0);
        target->loop_mode = r.loop_mode;
        target->loop_start = r.loop_start;
        target->loop_end = r.loop_end;
        target->loop_crossfade_sec = r.loop_crossfade_sec;

        target->amp_gain = db_gain * std::max(0.0f, vel_curve);
        target->pan_l = pan_l;
        target->pan_r = pan_r;

        target->bend_up_cents = r.bend_up_cents;
        target->bend_down_cents = r.bend_down_cents;
        target->pitchlfo_freq = r.pitchlfo_freq;
        target->pitchlfo_depth_cents = r.pitchlfo_depth_cents;
        target->pitchlfo_depth_cc1 = r.pitchlfo_depth_cc1;
        target->lfo_phase = 0.0f;

        if (oneshot) {
            target->env_stage = EnvStage::Sustain;
            target->env_level = 1.0f;
            target->env_sustain = 1.0f;
        } else {
            target->env_stage = EnvStage::Attack;
            target->env_level = 0.0f;
            target->env_att_inc = 1.0f / std::max(1.0f, att_sec * sr_f);
            target->env_hold_rem = (r.ampeg_hold > 0.0005f) ? static_cast<uint32_t>(r.ampeg_hold * sr_f) : 0u;
            target->env_dec_c = (dec_sec > 0.001f) ? std::exp(-4.6f / (dec_sec * sr_f)) : 1.0f;
            target->env_sustain = std::clamp(r.ampeg_sustain * 0.01f, 0.0f, 1.0f);
        }
        target->ampeg_release = std::max(0.002f, r.ampeg_release);
        target->ampeg_release_oncc72 = r.ampeg_release_oncc72;

        if (!oneshot && decay_ms > 0.0f) {
            target->gate_rem = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(decay_ms * 0.001f * sr_f)));
        }

        target->fil_type = r.fil_type;
        target->base_cutoff_hz = base_fc;
        target->cutoff_oncc74 = r.cutoff_oncc74;
        target->cutoff_oncc75 = r.cutoff_oncc75;
        target->resonance_db = r.resonance_db;
        target->resonance_oncc71 = r.resonance_oncc71;
        target->step_cutoff = step_cutoff;
    }

    uint32_t m_sr{48000};
    std::shared_ptr<SfzInstrument> m_inst;
    std::array<Voice, kMaxVoices> m_voices{};
    std::array<std::atomic<float>, 128> m_cc{};
    std::atomic<float> m_pitch_bend{0.0f};
    std::array<uint32_t, 128> m_rr_counters{};
    uint64_t m_age_counter{0};
    uint64_t m_trigger_serial{0};
    uint32_t m_rng{0x9E3779B9u};

    std::atomic<int> m_pending_direct_region{-1};
    std::atomic<float> m_pending_direct_vel{0.9f};
    std::atomic<int> m_inspected_region{-1};
    std::atomic<int> m_last_region_idx{-1};
    std::atomic<int> m_last_midi_note{60};
    std::atomic<int> m_last_velocity{100};
    std::atomic<float> m_last_playhead_norm{-1.0f};
    std::atomic<int> m_active_voices{0};
    std::atomic<float> m_amp_env_tel{0.0f};
    std::array<std::atomic<uint64_t>, kNumOutputBuses> m_bus_trig_counter{};
    std::array<std::atomic<float>, kNumOutputBuses> m_bus_peak{};
};

} // namespace audio_core::sampling

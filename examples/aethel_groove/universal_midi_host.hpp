#pragma once
// ============================================================================
// AethelGroove — Universal Plug-and-Play MIDI Controller Host & 1-Click Learn
// ============================================================================
// Zero-dialog auto-discovery & curated profiles covering ~90% of studio MIDI
// hardware (without colliding with dedicated BeatStepHwLab / FaderPort2 drivers):
//   - Grids & Pads: Novation Launchpad (Classic/S/Mini/MK2/MK3/X/Pro + LEDs),
//                   Akai APC Mini / MK2 / APC40, Push/Maschine/Generic 8x8
//   - Keys & Pads:  Akai MPK Mini (MK1/MK2/MK3/Play) / MPD, Arturia KeyStep /
//                   MiniLab / KeyLab, Novation Launchkey, Generic Keyboards
//   - Faders/Mix:   Korg nanoKONTROL2, Akai MIDIMix, Novation Launch Control XL,
//                   Mackie Control Universal (MCU) / Behringer X-Touch / BCF2000
//   - 1-Click MIDI Learn (Ableton-style) + Firmware-safe Auto Relative/Abs
//     Encoder Detection + Per-Device Map Persistence (~/.config/aethel_groove/midi_maps/)
//   - Built-In Gesture-Grids Performative Rhythm Conductor (pressure/tap energy
//     drives quantized Phrase Density Gate + soft-window bar pattern matcher!)
// ============================================================================

#include "groove_state.hpp"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
#include <alsa/asoundlib.h>
#endif

namespace aethel_groove {

enum class MidiProfileKind : int {
    Auto = 0,
    LaunchpadMk23,    // Novation Launchpad MK2 / MK3 / Mini MK3 / X / Pro
    LaunchpadClassic, // Novation Launchpad Classic / S / Mini MK1
    AkaiApcMini,      // Akai APC Mini / MK2 / APC40
    GridGeneric8x8,   // Push User / Maschine Jam / Generic 8x8 Grid
    AkaiMpkMini,      // Akai MPK Mini MK1..MK3 / Play / MPD
    ArturiaKeys,      // Arturia MiniLab / KeyLab / KeyStep
    NovationLaunchkey,// Novation Launchkey / Mini
    KorgNanoKontrol,  // Korg nanoKONTROL2 / Studio
    AkaiMidiMix,      // Akai MIDIMix
    LaunchControlXL,  // Novation Launch Control / XL
    MackieMcu,        // Mackie Control Universal / Behringer X-Touch / BCF2000
    GenericMidi       // Universal fallback for any MIDI keyboard / controller
};

inline const char* midi_profile_label(MidiProfileKind k) noexcept {
    switch (k) {
        case MidiProfileKind::Auto:              return "Auto";
        case MidiProfileKind::LaunchpadMk23:     return "Launchpad MK2/MK3/X/Pro";
        case MidiProfileKind::LaunchpadClassic:  return "Launchpad Classic/S/Mini";
        case MidiProfileKind::AkaiApcMini:       return "Akai APC Mini / APC40";
        case MidiProfileKind::GridGeneric8x8:    return "8x8 Grid (Push/Generic)";
        case MidiProfileKind::AkaiMpkMini:       return "Akai MPK Mini / MPD";
        case MidiProfileKind::ArturiaKeys:       return "Arturia KeyStep/MiniLab/KeyLab";
        case MidiProfileKind::NovationLaunchkey: return "Novation Launchkey";
        case MidiProfileKind::KorgNanoKontrol:   return "Korg nanoKONTROL2";
        case MidiProfileKind::AkaiMidiMix:       return "Akai MIDIMix";
        case MidiProfileKind::LaunchControlXL:   return "Novation Launch Control XL";
        case MidiProfileKind::MackieMcu:         return "Mackie MCU / X-Touch";
        case MidiProfileKind::GenericMidi:       return "Generic MIDI Keyboard";
    }
    return "Generic MIDI";
}

enum class GridMode : int {
    StepAndMatrix = 0, // Rows 0-1: 16-Step Seq | Rows 2-5: 8x4 Matrix | Row 6: Mute | Row 7: Track Select
    ScaleKeyboard = 1, // Isomorphic 4th-tuned keyboard locked to active Root & Scale
    DrumSlices    = 2, // 4x4 GM Drum Pads / Sample Slices + right-side Track/Pattern control
    GestureGrids  = 3  // Performative Rhythm Conductor: tap energy opens quantized Phrase Density Gate!
};

inline const char* grid_mode_label(GridMode m) noexcept {
    switch (m) {
        case GridMode::StepAndMatrix: return "Step + Matrix";
        case GridMode::ScaleKeyboard: return "Scale Keys";
        case GridMode::DrumSlices:    return "Drum / Slices";
        case GridMode::GestureGrids:  return "Gesture-Grids";
    }
    return "Step + Matrix";
}

enum class MidiEncoding : int {
    Auto = 0,     // Auto-detects Abs 0..127 vs Relative 63/65 vs Relative 1/127
    Absolute = 1, // Standard 0..127 fader/pot
    Rel63_65 = 2, // Binary offset (64 +/- delta, Arturia/Novation/Mackie)
    Rel1_127 = 3, // Two's complement (1..63 = +, 127..65 = -, Akai/Ableton/NI)
    Rel1_65  = 4, // Sign-magnitude (1..63 = +, 65..127 = -, Mackie V-Pot)
    Toggle   = 5, // Button press toggles 0/1
    Momentary= 6  // Press = 1, Release = 0
};

inline const char* midi_encoding_label(MidiEncoding e) noexcept {
    switch (e) {
        case MidiEncoding::Auto:      return "Auto";
        case MidiEncoding::Absolute:  return "Abs 0-127";
        case MidiEncoding::Rel63_65:  return "Rel 63/65";
        case MidiEncoding::Rel1_127:  return "Rel 1/127";
        case MidiEncoding::Rel1_65:   return "Rel 1/65";
        case MidiEncoding::Toggle:    return "Toggle";
        case MidiEncoding::Momentary: return "Momentary";
    }
    return "Auto";
}

enum class MidiMsgKind : int {
    CC = 0,
    Note = 1,
    PitchBend = 2
};

enum class MidiTargetKind : int {
    None = 0,
    SelOdeCutoff,
    SelOdeDrive,
    SelDarkMemory,
    SelPurestDrive,
    SelWasmP1,
    SelWasmP2,
    SelWasmP3,
    SelWasmP4,
    SelTrackVol,
    SelTrackPan,
    SelTrackMute,
    SelTrackSolo,
    SelPhraseDensity,
    MasterVol,
    Bpm,
    Swing,
    TwoBusMorph,
    TransportPlay,
    TransportStop,
    TransportRec,
    PatternPrev,
    PatternNext,
    FixedTrackVol,    // sub_idx = 0..15
    FixedTrackPan,    // sub_idx = 0..15
    FixedTrackMute,   // sub_idx = 0..15
    FixedTrackSolo,   // sub_idx = 0..15
    FixedTrackCutoff  // sub_idx = 0..15
};

struct MidiTarget {
    MidiTargetKind kind{MidiTargetKind::None};
    int sub_idx{0}; // Track index for FixedTrack* targets

    bool operator==(const MidiTarget& o) const noexcept {
        return kind == o.kind && sub_idx == o.sub_idx;
    }
    [[nodiscard]] bool valid() const noexcept { return kind != MidiTargetKind::None; }

    [[nodiscard]] std::string label() const {
        switch (kind) {
            case MidiTargetKind::None:             return "None";
            case MidiTargetKind::SelOdeCutoff:     return "Selected: ODE Cutoff";
            case MidiTargetKind::SelOdeDrive:      return "Selected: ODE Drive";
            case MidiTargetKind::SelDarkMemory:    return "Selected: Dark Memory";
            case MidiTargetKind::SelPurestDrive:   return "Selected: PurestDrive";
            case MidiTargetKind::SelWasmP1:        return "Selected: WASM FX P1";
            case MidiTargetKind::SelWasmP2:        return "Selected: WASM FX P2";
            case MidiTargetKind::SelWasmP3:        return "Selected: WASM FX P3";
            case MidiTargetKind::SelWasmP4:        return "Selected: WASM FX P4";
            case MidiTargetKind::SelTrackVol:      return "Selected: Track Volume";
            case MidiTargetKind::SelTrackPan:      return "Selected: Track Pan";
            case MidiTargetKind::SelTrackMute:     return "Selected: Track Mute";
            case MidiTargetKind::SelTrackSolo:     return "Selected: Track Solo";
            case MidiTargetKind::SelPhraseDensity: return "Selected: Phrase Density (Grids)";
            case MidiTargetKind::MasterVol:        return "Master Volume";
            case MidiTargetKind::Bpm:              return "Tempo (BPM)";
            case MidiTargetKind::Swing:            return "Global Swing";
            case MidiTargetKind::TwoBusMorph:      return "2-Bus Snapshot Morph";
            case MidiTargetKind::TransportPlay:    return "Transport: Play / Pause";
            case MidiTargetKind::TransportStop:    return "Transport: Stop";
            case MidiTargetKind::TransportRec:     return "Transport: Edit / Rec";
            case MidiTargetKind::PatternPrev:      return "Pattern: Previous";
            case MidiTargetKind::PatternNext:      return "Pattern: Next";
            case MidiTargetKind::FixedTrackVol:    return "CH" + std::to_string(sub_idx + 1) + " Volume";
            case MidiTargetKind::FixedTrackPan:    return "CH" + std::to_string(sub_idx + 1) + " Pan";
            case MidiTargetKind::FixedTrackMute:   return "CH" + std::to_string(sub_idx + 1) + " Mute";
            case MidiTargetKind::FixedTrackSolo:   return "CH" + std::to_string(sub_idx + 1) + " Solo";
            case MidiTargetKind::FixedTrackCutoff: return "CH" + std::to_string(sub_idx + 1) + " ODE Cutoff";
        }
        return "Target";
    }
};

struct MidiLearnBinding {
    std::string device_slug; // "*" = any controller, or specific device slug
    MidiMsgKind msg_kind{MidiMsgKind::CC};
    int channel{-1};         // -1 = any channel, 0..15 = specific channel
    int number{0};           // CC number or Note number (ignored for PitchBend)
    MidiEncoding encoding{MidiEncoding::Auto};
    MidiTarget target{};
    float min_norm{0.0f};
    float max_norm{1.0f};
    bool invert{false};
};

struct ConnectedMidiDevice {
    int alsa_client{-1};
    int alsa_port{-1};
    bool has_output{false};
    int out_port{-1};
    std::string name;
    std::string slug;
    MidiProfileKind detected_profile{MidiProfileKind::GenericMidi};
    MidiProfileKind override_profile{MidiProfileKind::Auto}; // Auto = use detected_profile
    GridMode grid_mode{GridMode::StepAndMatrix};
    bool enabled{true};

    // Per-CC Auto-Encoder telemetry (tracks consecutive ticks to classify Abs vs Rel63/65 vs Rel1/127!)
    std::array<int, 128> last_cc{};
    std::array<int, 128> rel64_votes{};
    std::array<int, 128> rel01_votes{};
    std::array<float, 128> pre_auto_norm{};
    std::array<uint8_t, 128> led_cache{};

    ConnectedMidiDevice() {
        last_cc.fill(-1);
        rel64_votes.fill(0);
        rel01_votes.fill(0);
        pre_auto_norm.fill(-1.0f);
        led_cache.fill(0xFF);
    }

    [[nodiscard]] MidiProfileKind active_profile() const noexcept {
        return (override_profile == MidiProfileKind::Auto) ? detected_profile : override_profile;
    }

    [[nodiscard]] bool is_grid_profile() const noexcept {
        const auto p = active_profile();
        return p == MidiProfileKind::LaunchpadMk23 ||
               p == MidiProfileKind::LaunchpadClassic ||
               p == MidiProfileKind::AkaiApcMini ||
               p == MidiProfileKind::GridGeneric8x8;
    }
};

class UniversalMidiHost {
public:
    bool show_panel{false};
    bool learn_mode{false};
    MidiTarget learn_armed_target{};
    std::string last_raw_midi{"Waiting for MIDI..."};
    std::string last_action{"Plug in any USB MIDI controller (auto-detects 90%+ zero-config)"};

    // Gesture-Grids Performative Rhythm Conductor State
    bool conductor_enabled{false};
    bool conductor_latch{false};       // OFF = Momentary Dub Drop decay | ON = holds energy after releasing pads
    bool conductor_auto_match{true};   // Soft-window bar histogram matches sloppy taps to nearest quantized Phrase!
    float conductor_energy{0.75f};     // Live density envelope [0..1]
    float conductor_decay_rate{0.35f}; // Energy decay per second when not latching
    float conductor_floor{0.0f};       // Minimum density floor when released
    std::array<float, 16> conductor_tap_hist{}; // Rolling soft-window onset histogram across 16 steps
    int conductor_last_bar{-1};
    int conductor_taps_this_bar{0};

    std::vector<ConnectedMidiDevice> devices;
    std::vector<MidiLearnBinding> bindings;

    ~UniversalMidiHost() { shutdown(); }

    static std::string to_lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    }

    static std::string make_slug(const std::string& s) {
        std::string out;
        for (unsigned char c : s) {
            if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
            else if (c == ' ' || c == '-' || c == '_') {
                if (!out.empty() && out.back() != '_') out.push_back('_');
            }
            if (out.size() >= 36) break;
        }
        while (!out.empty() && out.back() == '_') out.pop_back();
        return out.empty() ? std::string("generic_midi") : out;
    }

    // Zero-Config Device Name -> Profile Matcher (covers ~90% of hardware & firmware revisions!)
    static MidiProfileKind detect_profile_from_name(const std::string& dev_name) noexcept {
        const std::string n = to_lower(dev_name);
        if (n.find("launchpad") != std::string::npos) {
            if (n.find("mk2") != std::string::npos || n.find("mk3") != std::string::npos ||
                n.find("pro") != std::string::npos || n.find(" x") != std::string::npos ||
                n.find("lpx") != std::string::npos || n.find("lpm") != std::string::npos) {
                return MidiProfileKind::LaunchpadMk23;
            }
            return MidiProfileKind::LaunchpadClassic;
        }
        if (n.find("apc mini") != std::string::npos || n.find("apcmini") != std::string::npos ||
            n.find("apc40") != std::string::npos || n.find("apc key") != std::string::npos) {
            return MidiProfileKind::AkaiApcMini;
        }
        if (n.find("push") != std::string::npos || n.find("monome") != std::string::npos ||
            n.find("linnstrument") != std::string::npos || n.find("maschine jam") != std::string::npos ||
            n.find("grid") != std::string::npos) {
            return MidiProfileKind::GridGeneric8x8;
        }
        if (n.find("midimix") != std::string::npos || n.find("midi mix") != std::string::npos) {
            return MidiProfileKind::AkaiMidiMix;
        }
        if (n.find("mpk") != std::string::npos || n.find("mpd") != std::string::npos ||
            n.find("lpd8") != std::string::npos || n.find("lpk") != std::string::npos) {
            return MidiProfileKind::AkaiMpkMini;
        }
        if (n.find("launch control") != std::string::npos || n.find("launchcontrol") != std::string::npos) {
            return MidiProfileKind::LaunchControlXL;
        }
        if (n.find("launchkey") != std::string::npos || n.find("sl mk") != std::string::npos ||
            n.find("impulse") != std::string::npos) {
            return MidiProfileKind::NovationLaunchkey;
        }
        if (n.find("nanokontrol") != std::string::npos || n.find("nano kontrol") != std::string::npos) {
            return MidiProfileKind::KorgNanoKontrol;
        }
        if (n.find("minilab") != std::string::npos || n.find("keylab") != std::string::npos ||
            n.find("keystep") != std::string::npos || n.find("microlab") != std::string::npos ||
            n.find("arturia") != std::string::npos) {
            return MidiProfileKind::ArturiaKeys;
        }
        if (n.find("x-touch") != std::string::npos || n.find("xtouch") != std::string::npos ||
            n.find("mackie") != std::string::npos || n.find("mcu") != std::string::npos ||
            n.find("bcf2000") != std::string::npos || n.find("bcr2000") != std::string::npos ||
            n.find("qcon") != std::string::npos || n.find("platform m") != std::string::npos) {
            return MidiProfileKind::MackieMcu;
        }
        return MidiProfileKind::GenericMidi;
    }

    bool init(const std::string& config_dir) {
        m_maps_dir = (std::filesystem::path(config_dir) / "midi_maps").string();
        std::error_code ec;
        std::filesystem::create_directories(m_maps_dir, ec);
        load_all_saved_maps();

#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq) {
            if (snd_seq_open(&m_seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
                m_seq = nullptr;
                return false;
            }
            snd_seq_set_client_name(m_seq, "AethelGroove Universal MIDI");
            m_local_port = snd_seq_create_simple_port(
                m_seq, "Universal MIDI I/O",
                SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ |
                SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
                SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
            if (m_local_port < 0) {
                shutdown();
                return false;
            }
        }
#endif
        return true;
    }

    void shutdown() {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (m_seq) {
            snd_seq_close(m_seq);
            m_seq = nullptr;
            m_local_port = -1;
        }
#endif
        devices.clear();
    }

    // Add a virtual/test device (used in headless unit tests & simulator)
    int register_virtual_device(const std::string& name, MidiProfileKind override_prof = MidiProfileKind::Auto) {
        ConnectedMidiDevice d{};
        d.name = name;
        d.slug = make_slug(name);
        d.detected_profile = detect_profile_from_name(name);
        d.override_profile = override_prof;
        devices.push_back(std::move(d));
        return static_cast<int>(devices.size()) - 1;
    }

    // Hot-Plug ALSA MIDI Scanner (skips BeatStep / FaderPort2 when their dedicated drivers are connected!)
    void scan_and_connect(bool skip_beatstep, bool skip_faderport, GrooveApp& app) {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq) return;
        const int my_client = snd_seq_client_id(m_seq);

        snd_seq_client_info_t* cinfo = nullptr;
        snd_seq_port_info_t* pinfo = nullptr;
        snd_seq_client_info_alloca(&cinfo);
        snd_seq_port_info_alloca(&pinfo);

        std::vector<std::pair<int, int>> seen_ports;
        snd_seq_client_info_set_client(cinfo, -1);
        while (snd_seq_query_next_client(m_seq, cinfo) >= 0) {
            const int cid = snd_seq_client_info_get_client(cinfo);
            if (cid == 0 || cid == my_client) continue;
            const char* cname_c = snd_seq_client_info_get_name(cinfo);
            if (!cname_c) continue;
            const std::string cname(cname_c);
            const std::string clow = to_lower(cname);

            // Skip virtual plumbing & dedicated drivers already owning BeatStep / FaderPort2
            if (clow.find("midi through") != std::string::npos ||
                clow.find("pipewire") != std::string::npos ||
                clow.find("aethelgroove") != std::string::npos) {
                continue;
            }
            if (skip_beatstep && clow.find("beatstep") != std::string::npos) continue;
            if (skip_faderport && (clow.find("faderport") != std::string::npos || clow.find("presonus") != std::string::npos)) continue;

            snd_seq_port_info_set_client(pinfo, cid);
            snd_seq_port_info_set_port(pinfo, -1);
            while (snd_seq_query_next_port(m_seq, pinfo) >= 0) {
                const unsigned int caps = snd_seq_port_info_get_capability(pinfo);
                const bool can_read = (caps & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) ==
                                      (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
                const bool can_write = (caps & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) ==
                                       (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);
                if (!can_read) continue;

                const int pid = snd_seq_port_info_get_port(pinfo);
                const char* pname_c = snd_seq_port_info_get_name(pinfo);
                const std::string pname = pname_c ? std::string(pname_c) : cname;
                const std::string full_name = (pname.find(cname) != std::string::npos) ? pname : (cname + " " + pname);
                seen_ports.emplace_back(cid, pid);

                // Already tracked?
                bool found = false;
                for (const auto& d : devices) {
                    if (d.alsa_client == cid && d.alsa_port == pid) { found = true; break; }
                }
                if (found) continue;

                // Subscribe input (and output if bidirectional LEDs supported)
                if (snd_seq_connect_from(m_seq, m_local_port, cid, pid) >= 0) {
                    ConnectedMidiDevice d{};
                    d.alsa_client = cid;
                    d.alsa_port = pid;
                    d.name = full_name;
                    d.slug = make_slug(full_name);
                    d.detected_profile = detect_profile_from_name(full_name);
                    if (can_write && snd_seq_connect_to(m_seq, m_local_port, cid, pid) >= 0) {
                        d.has_output = true;
                        d.out_port = pid;
                    }
                    devices.push_back(d);
                    send_device_init_sysex(devices.back());
                    app.status_banner = "MIDI Connected: " + full_name + " [" +
                                        midi_profile_label(devices.back().active_profile()) + "]";
                    last_action = app.status_banner;
                }
            }
        }

        // Remove unplugged ALSA devices cleanly
        devices.erase(std::remove_if(devices.begin(), devices.end(), [&](const ConnectedMidiDevice& d) {
            if (d.alsa_client < 0) return false; // Keep virtual test devices
            for (const auto& sp : seen_ports) {
                if (sp.first == d.alsa_client && sp.second == d.alsa_port) return false;
            }
            return true;
        }), devices.end());
#else
        (void)skip_beatstep; (void)skip_faderport; (void)app;
#endif
    }

    // 1-Click MIDI Learn Control API
    void arm_learn(MidiTarget tgt) {
        learn_mode = true;
        learn_armed_target = tgt;
        last_action = "MIDI LEARN: Move any knob/fader/pad for [" + tgt.label() + "]...";
    }

    void cancel_learn() {
        learn_armed_target = MidiTarget{};
        learn_mode = false;
    }

    const MidiLearnBinding* find_binding_for_target(const MidiTarget& tgt) const noexcept {
        for (const auto& b : bindings) {
            if (b.target == tgt) return &b;
        }
        return nullptr;
    }

    void remove_bindings_for_target(const MidiTarget& tgt) {
        std::vector<std::string> touched_slugs;
        bindings.erase(std::remove_if(bindings.begin(), bindings.end(), [&](const MidiLearnBinding& b) {
            if (b.target == tgt) {
                touched_slugs.push_back(b.device_slug);
                return true;
            }
            return false;
        }), bindings.end());
        for (const auto& s : touched_slugs) save_device_map(s);
    }

    // Gesture-Grids Conductor: call on pad tap (from hardware OR UI test pad!)
    void trigger_conductor_tap(GrooveApp& app, float velocity, int lane_hint = -1) {
        (void)lane_hint;
        const float v = std::clamp(velocity, 0.12f, 1.0f);
        conductor_energy = std::clamp(std::max(conductor_energy * 0.72f + v * 0.62f, v), 0.15f, 1.0f);

        // Ensure a phrase is armed on the active channel if user starts tapping in Conductor mode
        auto& ch = app.channels[app.selected_ch];
        if (ch.seq->active_phrase_id() == 0) {
            // Arm Z01 (load a classic groove if Z01 is empty!)
            if (!ch.seq->phrase(0).has_any_active()) {
                const auto& lib = get_phrase_library();
                if (!lib.empty()) app.apply_phrase_preset(app.selected_ch, 0, 0, true, false);
            } else {
                ch.seq->set_active_phrase_id(1);
            }
        }
        ch.seq->set_phrase_density(conductor_energy);

        // Soft Gaussian onset bucket into 16-step bar histogram (tolerates +/- 55ms human slop!)
        if (app.is_playing) {
            const double bpm = std::max(40.0, static_cast<double>(app.bpm));
            const double sp_step = (60.0 / bpm) * 0.25 * static_cast<double>(GrooveApp::kSampleRate);
            const double step_f = std::fmod(static_cast<double>(app.mixer.clock().sample_position()) / std::max(1.0, sp_step), 16.0);
            for (int s = 0; s < 16; ++s) {
                double dist = std::abs(step_f - static_cast<double>(s));
                if (dist > 8.0) dist = 16.0 - dist;
                if (dist < 1.35) {
                    const float w = static_cast<float>(std::exp(-(dist * dist) / 0.45));
                    conductor_tap_hist[static_cast<size_t>(s)] = std::min(2.0f, conductor_tap_hist[static_cast<size_t>(s)] + w * v);
                }
            }
            ++conductor_taps_this_bar;
        }
    }

    // Core message dispatcher (callable BOTH from ALSA live poll AND headless unit tests!)
    void inject_midi_message(int dev_idx, uint8_t status, uint8_t d1, uint8_t d2, GrooveApp& app) {
        if (dev_idx < 0 || static_cast<size_t>(dev_idx) >= devices.size()) return;
        auto& dev = devices[static_cast<size_t>(dev_idx)];
        if (!dev.enabled) return;

        const uint8_t type = status & 0xF0u;
        const int ch = static_cast<int>(status & 0x0Fu);

        // Update Raw MIDI Monitor HUD
        {
            char buf[64];
            if (type == 0xB0u) std::snprintf(buf, sizeof(buf), "CH%d CC %u = %u", ch + 1, d1, d2);
            else if (type == 0x90u && d2 > 0) std::snprintf(buf, sizeof(buf), "CH%d NoteOn %u vel %u", ch + 1, d1, d2);
            else if (type == 0x80u || (type == 0x90u && d2 == 0)) std::snprintf(buf, sizeof(buf), "CH%d NoteOff %u", ch + 1, d1);
            else if (type == 0xE0u) std::snprintf(buf, sizeof(buf), "CH%d PitchBend %d", ch + 1, (static_cast<int>(d2) << 7) | d1);
            else std::snprintf(buf, sizeof(buf), "0x%02X %u %u", status, d1, d2);
            last_raw_midi = dev.name.substr(0, 18) + ": " + buf;
        }

        // 1. Intercept for 1-Click MIDI Learn when armed!
        if (learn_mode && learn_armed_target.valid()) {
            bool can_capture = false;
            MidiLearnBinding nb{};
            nb.device_slug = dev.slug;
            nb.channel = ch;
            nb.target = learn_armed_target;
            if (type == 0xB0u) {
                nb.msg_kind = MidiMsgKind::CC;
                nb.number = d1;
                nb.encoding = MidiEncoding::Auto;
                can_capture = true;
            } else if (type == 0x90u && d2 > 0) {
                nb.msg_kind = MidiMsgKind::Note;
                nb.number = d1;
                nb.encoding = is_trigger_target(learn_armed_target.kind) ? MidiEncoding::Toggle : MidiEncoding::Momentary;
                can_capture = true;
            } else if (type == 0xE0u) {
                nb.msg_kind = MidiMsgKind::PitchBend;
                nb.number = 0;
                nb.encoding = MidiEncoding::Absolute;
                can_capture = true;
            }
            if (can_capture) {
                // Replace any existing binding for the exact same (device, kind, ch, number) or target
                bindings.erase(std::remove_if(bindings.begin(), bindings.end(), [&](const MidiLearnBinding& b) {
                    return (b.target == nb.target) ||
                           (b.device_slug == nb.device_slug && b.msg_kind == nb.msg_kind &&
                            b.channel == nb.channel && b.number == nb.number);
                }), bindings.end());
                bindings.push_back(nb);
                save_device_map(dev.slug);
                app.status_banner = "MIDI Learned: " + last_raw_midi + " -> " + nb.target.label();
                last_action = app.status_banner;
                learn_armed_target = MidiTarget{};
                return;
            }
        }

        // 2. Check User-Learned Bindings FIRST (always overrides built-in profile!)
        if (dispatch_learned_bindings(dev, type, ch, d1, d2, app)) {
            return;
        }

        // 3. Dispatch to Zero-Config Built-In Profile!
        const auto prof = dev.active_profile();
        switch (prof) {
            case MidiProfileKind::LaunchpadMk23:
            case MidiProfileKind::LaunchpadClassic:
            case MidiProfileKind::AkaiApcMini:
            case MidiProfileKind::GridGeneric8x8:
                handle_grid_profile(dev, prof, type, ch, d1, d2, app);
                break;
            case MidiProfileKind::KorgNanoKontrol:
                handle_nanokontrol(dev, type, d1, d2, app);
                break;
            case MidiProfileKind::AkaiMidiMix:
                handle_midimix(dev, type, d1, d2, app);
                break;
            case MidiProfileKind::LaunchControlXL:
                handle_launchcontrol_xl(dev, type, d1, d2, app);
                break;
            case MidiProfileKind::MackieMcu:
                handle_mackie_mcu(dev, type, ch, d1, d2, app);
                break;
            case MidiProfileKind::AkaiMpkMini:
            case MidiProfileKind::ArturiaKeys:
            case MidiProfileKind::NovationLaunchkey:
            case MidiProfileKind::GenericMidi:
            case MidiProfileKind::Auto:
                handle_keys_and_macros(dev, prof, type, ch, d1, d2, app);
                break;
        }
    }

    void poll_and_sync(GrooveApp& app, bool beatstep_connected, bool faderport_connected) {
        const auto now = std::chrono::steady_clock::now();

        // Hot-plug device discovery every 1.5s
        if (std::chrono::duration<double>(now - m_last_scan_tp).count() >= 1.5) {
            m_last_scan_tp = now;
            scan_and_connect(beatstep_connected, faderport_connected, app);
        }

        // Poll ALSA Sequencer events non-blocking
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (m_seq) {
            snd_seq_event_t* ev = nullptr;
            while (snd_seq_event_input(m_seq, &ev) > 0 && ev) {
                int dev_idx = -1;
                for (size_t i = 0; i < devices.size(); ++i) {
                    if (devices[i].alsa_client == ev->source.client &&
                        devices[i].alsa_port == ev->source.port) {
                        dev_idx = static_cast<int>(i);
                        break;
                    }
                }
                if (dev_idx >= 0) {
                    if (ev->type == SND_SEQ_EVENT_NOTEON) {
                        inject_midi_message(dev_idx, static_cast<uint8_t>(0x90u | (ev->data.note.channel & 0x0Fu)),
                                            ev->data.note.note, ev->data.note.velocity, app);
                    } else if (ev->type == SND_SEQ_EVENT_NOTEOFF) {
                        inject_midi_message(dev_idx, static_cast<uint8_t>(0x80u | (ev->data.note.channel & 0x0Fu)),
                                            ev->data.note.note, ev->data.note.velocity, app);
                    } else if (ev->type == SND_SEQ_EVENT_CONTROLLER) {
                        inject_midi_message(dev_idx, static_cast<uint8_t>(0xB0u | (ev->data.control.channel & 0x0Fu)),
                                            static_cast<uint8_t>(ev->data.control.param & 0x7Fu),
                                            static_cast<uint8_t>(ev->data.control.value & 0x7Fu), app);
                    } else if (ev->type == SND_SEQ_EVENT_PITCHBEND) {
                        const int v14 = std::clamp(ev->data.control.value + 8192, 0, 16383);
                        inject_midi_message(dev_idx, static_cast<uint8_t>(0xE0u | (ev->data.control.channel & 0x0Fu)),
                                            static_cast<uint8_t>(v14 & 0x7Fu),
                                            static_cast<uint8_t>((v14 >> 7) & 0x7Fu), app);
                    } else if (ev->type == SND_SEQ_EVENT_CHANPRESS) {
                        // Channel Aftertouch -> live Gesture-Grids Conductor pressure!
                        if (conductor_enabled) {
                            const float press = std::clamp(static_cast<float>(ev->data.control.value) / 127.0f, 0.0f, 1.0f);
                            conductor_energy = std::clamp(0.85f * conductor_energy + 0.15f * std::max(conductor_floor, press), 0.0f, 1.0f);
                            app.channels[app.selected_ch].seq->set_phrase_density(conductor_energy);
                        }
                    } else if (ev->type == SND_SEQ_EVENT_SYSEX && ev->data.ext.len >= 6) {
                        // Universal MMC Transport SysEx: F0 7F <dev> 06 <cmd> F7 (Stop=01, Play=02, Rec=06)
                        const auto* syx = static_cast<const uint8_t*>(ev->data.ext.ptr);
                        if (syx[0] == 0xF0u && syx[1] == 0x7Fu && syx[3] == 0x06u) {
                            if (syx[4] == 0x01u) app.set_playing(false);
                            else if (syx[4] == 0x02u) app.set_playing(true);
                            else if (syx[4] == 0x06u) app.rec_armed = !app.rec_armed;
                        }
                    }
                }
                snd_seq_free_event(ev);
            }
        }
#endif

        // Tick Gesture-Grids Conductor energy decay & bar-quantized soft-window Phrase Matcher!
        const double dt = std::clamp(std::chrono::duration<double>(now - m_last_tick_tp).count(), 0.001, 0.1);
        m_last_tick_tp = now;
        tick_conductor(app, static_cast<float>(dt));

        // Bidirectional Grid LED feedback at ~25 Hz
        if (std::chrono::duration<double>(now - m_last_led_tp).count() >= 0.04) {
            m_last_led_tp = now;
            sync_grid_leds(app);
        }
    }

    // Save/Load Per-Device Maps in ~/.config/aethel_groove/midi_maps/<slug>.txt
    bool save_device_map(const std::string& slug) const {
        if (m_maps_dir.empty() || slug.empty()) return false;
        const std::filesystem::path fp = std::filesystem::path(m_maps_dir) / (slug + ".txt");
        std::ofstream out(fp);
        if (!out.is_open()) return false;
        out << "# Aethel Groove MIDI Learn Map v1\n";
        for (const auto& b : bindings) {
            if (b.device_slug != slug) continue;
            out << "MAP " << static_cast<int>(b.msg_kind) << " " << b.channel << " " << b.number << " "
                << static_cast<int>(b.encoding) << " " << static_cast<int>(b.target.kind) << " "
                << b.target.sub_idx << " " << b.min_norm << " " << b.max_norm << " "
                << (b.invert ? 1 : 0) << "\n";
        }
        return out.good();
    }

    void load_all_saved_maps() {
        bindings.clear();
        if (m_maps_dir.empty()) return;
        std::error_code ec;
        if (!std::filesystem::is_directory(m_maps_dir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(m_maps_dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) || entry.path().extension() != ".txt") continue;
            const std::string slug = entry.path().stem().string();
            std::ifstream in(entry.path());
            std::string line;
            while (std::getline(in, line)) {
                if (line.empty() || line[0] == '#') continue;
                std::istringstream iss(line);
                std::string tag;
                int mk = 0, ch = -1, num = 0, enc = 0, tk = 0, sub = 0, inv = 0;
                float lo = 0.0f, hi = 1.0f;
                if (iss >> tag >> mk >> ch >> num >> enc >> tk >> sub >> lo >> hi >> inv && tag == "MAP") {
                    MidiLearnBinding b{};
                    b.device_slug = slug;
                    b.msg_kind = static_cast<MidiMsgKind>(std::clamp(mk, 0, 2));
                    b.channel = std::clamp(ch, -1, 15);
                    b.number = std::clamp(num, 0, 127);
                    b.encoding = static_cast<MidiEncoding>(std::clamp(enc, 0, 6));
                    b.target.kind = static_cast<MidiTargetKind>(tk);
                    b.target.sub_idx = std::clamp(sub, 0, 15);
                    b.min_norm = std::clamp(lo, 0.0f, 1.0f);
                    b.max_norm = std::clamp(hi, 0.0f, 1.0f);
                    b.invert = (inv != 0);
                    if (b.target.valid()) bindings.push_back(b);
                }
            }
        }
    }

    // ========================================================================
    // Clean Calm MIDI Devices, 1-Click Learn & Gesture-Grids Drawer UI
    // ========================================================================
    void render_panel(GrooveApp& app) {
        if (!show_panel) return;
        ImGui::SetNextWindowSize(ImVec2(app.sc(520.0f), app.sc(470.0f)), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("MIDI Controllers & 1-Click Learn##UniversalMidiPanel", &show_panel)) {
            ImGui::End();
            return;
        }
        const float sh = app.sm_btn_h();

        // Top Bar: 1-Click Learn Toggle + Rescan + Live Raw MIDI Monitor
        if (learn_mode) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.54f, 0.24f, 0.82f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(learn_mode ? "MIDI Learn: ON" : "MIDI Learn", ImVec2(0.0f, sh))) {
            learn_mode = !learn_mode;
            if (!learn_mode) learn_armed_target = MidiTarget{};
        }
        if (learn_mode) ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, app.sc(6.0f));
        if (ImGui::Button("Rescan USB MIDI", ImVec2(0.0f, sh))) {
            m_last_scan_tp = std::chrono::steady_clock::time_point{};
        }
        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::TextDisabled("%s", last_raw_midi.c_str());

        if (learn_mode) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.20f, 0.72f, 1.0f));
            if (learn_armed_target.valid()) {
                ImGui::TextWrapped("ARMED: Move any knob, fader, or pad to map -> %s", learn_armed_target.label().c_str());
            } else {
                ImGui::TextWrapped("Click any highlighted slider in Aethel Groove (or pick a target below), then move hardware.");
            }
            ImGui::PopStyleColor();
        }
        ImGui::Separator();

        // 1. Connected Hardware Devices (with Zero-Config Auto-Profile + Manual Override)
        ImGui::TextDisabled("CONNECTED MIDI DEVICES (%zu)", devices.size());
        if (devices.empty()) {
            ImGui::TextDisabled("No generic MIDI controllers detected yet. Plug in any Launchpad, APC, MPK, KeyStep, nanoKONTROL2, MIDIMix, MCU, or Keyboard — auto-connects in 1.5s.");
        } else {
            for (size_t di = 0; di < devices.size(); ++di) {
                auto& d = devices[di];
                ImGui::PushID(static_cast<int>(di + 500));
                ImGui::Checkbox("##en", &d.enabled);
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::Text("%s", d.name.c_str());
                ImGui::SameLine(0.0f, 8.0f);
                ImGui::SetNextItemWidth(app.sc(178.0f));
                const char* cur_pl = midi_profile_label(d.override_profile == MidiProfileKind::Auto ? d.detected_profile : d.override_profile);
                char pl_buf[64];
                std::snprintf(pl_buf, sizeof(pl_buf), "%s%s", (d.override_profile == MidiProfileKind::Auto ? "Auto: " : ""), cur_pl);
                if (ImGui::BeginCombo("##prof", pl_buf)) {
                    for (int pk = 0; pk <= static_cast<int>(MidiProfileKind::GenericMidi); ++pk) {
                        const auto kp = static_cast<MidiProfileKind>(pk);
                        if (ImGui::Selectable(midi_profile_label(kp), d.override_profile == kp)) {
                            d.override_profile = kp;
                            send_device_init_sysex(d);
                        }
                    }
                    ImGui::EndCombo();
                }
                if (d.is_grid_profile()) {
                    ImGui::SameLine(0.0f, 4.0f);
                    ImGui::SetNextItemWidth(app.sc(110.0f));
                    if (ImGui::BeginCombo("##gmode", grid_mode_label(d.grid_mode))) {
                        for (int gm = 0; gm <= 3; ++gm) {
                            const auto m = static_cast<GridMode>(gm);
                            if (ImGui::Selectable(grid_mode_label(m), d.grid_mode == m)) {
                                d.grid_mode = m;
                                d.led_cache.fill(0xFF);
                                if (m == GridMode::GestureGrids) conductor_enabled = true;
                            }
                        }
                        ImGui::EndCombo();
                    }
                }
                ImGui::PopID();
            }
        }

        ImGui::Spacing();
        ImGui::Separator();

        // 2. Gesture-Grids Performative Rhythm Conductor (Quantized Density Gate + Pattern Matcher)
        if (ImGui::CollapsingHeader("Gesture-Grids Rhythm Conductor (Quantized Density Gate)", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::Checkbox("Enable Conductor", &conductor_enabled)) {
                if (!conductor_enabled) {
                    app.channels[app.selected_ch].seq->set_phrase_density(1.0f);
                } else {
                    app.channels[app.selected_ch].seq->set_phrase_density(conductor_energy);
                }
            }
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::Checkbox("Latch", &conductor_latch);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("OFF: Momentary Dub Drop (decays when you lift hands)\nON: Holds density after tapping");
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::Checkbox("Auto-Match Z01..Z08", &conductor_auto_match);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Matches your rough tap rhythm (+/-55ms tolerant) to the closest quantized Phrase slot at bar boundaries!");

            float dens_pct = conductor_energy * 100.0f;
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - app.sc(116.0f));
            if (ImGui::SliderFloat("##cond_dens", &dens_pct, 0.0f, 100.0f, "Quantized Density  %.0f%%")) {
                conductor_energy = dens_pct * 0.01f;
                conductor_enabled = true;
                app.channels[app.selected_ch].seq->set_phrase_density(conductor_energy);
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::Button("Tap Pad", ImVec2(-1.0f, sh))) {
                conductor_enabled = true;
                trigger_conductor_tap(app, 0.90f);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click repeatedly to conduct the active Phrase's quantized density gate (or tap pads on any Grid/BeatStep!)");
        }

        ImGui::Spacing();
        ImGui::Separator();

        // 3. Quick-Learn Target Picker & Active Learned Mappings Table
        if (ImGui::CollapsingHeader("Quick-Learn Targets & Saved Mappings", ImGuiTreeNodeFlags_DefaultOpen)) {
            static constexpr MidiTargetKind kQuickTargets[] = {
                MidiTargetKind::SelOdeCutoff, MidiTargetKind::SelOdeDrive, MidiTargetKind::SelDarkMemory,
                MidiTargetKind::SelPurestDrive, MidiTargetKind::SelWasmP1, MidiTargetKind::SelWasmP2,
                MidiTargetKind::SelWasmP3, MidiTargetKind::SelWasmP4, MidiTargetKind::SelTrackVol,
                MidiTargetKind::SelTrackPan, MidiTargetKind::SelPhraseDensity, MidiTargetKind::MasterVol,
                MidiTargetKind::Bpm, MidiTargetKind::Swing, MidiTargetKind::TwoBusMorph,
                MidiTargetKind::TransportPlay, MidiTargetKind::TransportStop, MidiTargetKind::TransportRec,
                MidiTargetKind::PatternPrev, MidiTargetKind::PatternNext
            };
            static int s_pick_idx = 0;
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - app.sc(84.0f));
            const MidiTarget preview_t{kQuickTargets[s_pick_idx], 0};
            if (ImGui::BeginCombo("##QuickLearnTarget", preview_t.label().c_str())) {
                for (int i = 0; i < static_cast<int>(sizeof(kQuickTargets) / sizeof(kQuickTargets[0])); ++i) {
                    const MidiTarget t{kQuickTargets[i], 0};
                    if (ImGui::Selectable(t.label().c_str(), s_pick_idx == i)) s_pick_idx = i;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::Button("Learn##qlearn", ImVec2(-1.0f, sh))) {
                arm_learn(MidiTarget{kQuickTargets[s_pick_idx], 0});
            }

            if (bindings.empty()) {
                ImGui::TextDisabled("No custom MIDI Learn overrides yet (all built-in controller profiles active).");
            } else if (ImGui::BeginChild("##MidiBindingsList", ImVec2(0.0f, app.sc(130.0f)), true)) {
                int remove_i = -1;
                for (size_t i = 0; i < bindings.size(); ++i) {
                    auto& b = bindings[i];
                    ImGui::PushID(static_cast<int>(i + 900));
                    if (ImGui::SmallButton("x")) remove_i = static_cast<int>(i);
                    ImGui::SameLine(0.0f, 4.0f);
                    const char* mk = (b.msg_kind == MidiMsgKind::CC) ? "CC" : (b.msg_kind == MidiMsgKind::Note ? "Note" : "PB");
                    ImGui::Text("%s %d -> %s", mk, b.number, b.target.label().c_str());
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - app.sc(86.0f));
                    ImGui::SetNextItemWidth(app.sc(84.0f));
                    if (ImGui::BeginCombo("##enc", midi_encoding_label(b.encoding))) {
                        for (int ek = 0; ek <= 6; ++ek) {
                            const auto en = static_cast<MidiEncoding>(ek);
                            if (ImGui::Selectable(midi_encoding_label(en), b.encoding == en)) {
                                b.encoding = en;
                                save_device_map(b.device_slug);
                            }
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::PopID();
                }
                if (remove_i >= 0) {
                    const std::string slug = bindings[static_cast<size_t>(remove_i)].device_slug;
                    bindings.erase(bindings.begin() + remove_i);
                    save_device_map(slug);
                }
                ImGui::EndChild();
            }
        }
        ImGui::End();
    }

    // Lightweight inline hook for ANY slider in Inspector / Mixer (Learn Mode 1-Click + optional Right-Click!)
    void attach_slider_learn(GrooveApp& app, MidiTarget tgt, const char* id_suffix, bool enable_right_click = true) {
        if (learn_mode) {
            const ImVec2 rmin = ImGui::GetItemRectMin();
            const ImVec2 rmax = ImGui::GetItemRectMax();
            const bool armed = (learn_armed_target == tgt);
            const bool mapped = (find_binding_for_target(tgt) != nullptr);
            const ImU32 col = armed ? IM_COL32(215, 70, 235, 235)
                            : mapped ? IM_COL32(45, 165, 130, 210)
                                     : IM_COL32(120, 95, 225, 155);
            ImGui::GetWindowDrawList()->AddRect(rmin, rmax, col, 3.0f, 0, armed ? 2.0f : 1.0f);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                arm_learn(tgt);
            }
        }
        if (!enable_right_click) return;
        char pop_id[48];
        std::snprintf(pop_id, sizeof(pop_id), "##mlpop_%s", id_suffix);
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !ImGui::GetIO().KeyShift) {
            if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
                ImGui::OpenPopup(pop_id);
            }
        }
        if (ImGui::BeginPopup(pop_id)) {
            ImGui::TextDisabled("MIDI LEARN: %s", tgt.label().c_str());
            if (ImGui::Selectable("Learn Hardware Control...")) {
                arm_learn(tgt);
                show_panel = true;
            }
            if (const auto* b = find_binding_for_target(tgt)) {
                const char* mk = (b->msg_kind == MidiMsgKind::CC) ? "CC" : (b->msg_kind == MidiMsgKind::Note ? "Note" : "PB");
                char clr[64];
                std::snprintf(clr, sizeof(clr), "Clear Binding (%s %d)", mk, b->number);
                if (ImGui::Selectable(clr)) {
                    remove_bindings_for_target(tgt);
                    app.status_banner = "Cleared MIDI mapping for " + tgt.label();
                }
            }
            ImGui::EndPopup();
        }
    }

private:
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
    snd_seq_t* m_seq{nullptr};
    int m_local_port{-1};
#endif
    std::string m_maps_dir;
    std::chrono::steady_clock::time_point m_last_scan_tp{};
    std::chrono::steady_clock::time_point m_last_tick_tp{std::chrono::steady_clock::now()};
    std::chrono::steady_clock::time_point m_last_led_tp{};

    static bool is_trigger_target(MidiTargetKind k) noexcept {
        return k == MidiTargetKind::SelTrackMute || k == MidiTargetKind::SelTrackSolo ||
               k == MidiTargetKind::TransportPlay || k == MidiTargetKind::TransportStop ||
               k == MidiTargetKind::TransportRec || k == MidiTargetKind::PatternPrev ||
               k == MidiTargetKind::PatternNext || k == MidiTargetKind::FixedTrackMute ||
               k == MidiTargetKind::FixedTrackSolo;
    }

    // Firmware-safe Auto Relative vs Absolute CC Decoder!
    float decode_cc_delta_or_abs(ConnectedMidiDevice& dev, uint8_t cc, uint8_t val,
                                 MidiEncoding enc, float cur_norm) noexcept {
        if (enc == MidiEncoding::Absolute) {
            return static_cast<float>(val) / 127.0f;
        }
        if (enc == MidiEncoding::Rel63_65) {
            const int d = static_cast<int>(val) - 64;
            return std::clamp(cur_norm + static_cast<float>(d) * 0.012f, 0.0f, 1.0f);
        }
        if (enc == MidiEncoding::Rel1_127) {
            const int d = (val < 64) ? static_cast<int>(val) : (static_cast<int>(val) - 128);
            return std::clamp(cur_norm + static_cast<float>(d) * 0.012f, 0.0f, 1.0f);
        }
        if (enc == MidiEncoding::Rel1_65) {
            const int d = (val < 64) ? static_cast<int>(val) : -(static_cast<int>(val) - 64);
            return std::clamp(cur_norm + static_cast<float>(d) * 0.012f, 0.0f, 1.0f);
        }

        // Auto detection: distinguish repeated relative encoder ticks from monotonic absolute sweeps!
        const int prev = dev.last_cc[cc];
        dev.last_cc[cc] = static_cast<int>(val);
        const bool was_rel64 = (dev.rel64_votes[cc] >= 3);
        const bool was_rel01 = (dev.rel01_votes[cc] >= 3);

        if ((val == 63 || val == 65 || val == 62 || val == 66) &&
            (prev == static_cast<int>(val) || (prev == 63 && val == 65) || (prev == 65 && val == 63))) {
            dev.rel64_votes[cc] = std::min(10, dev.rel64_votes[cc] + 3);
        } else if (val == 0 || val == 127 || val == 64 || std::abs(static_cast<int>(val) - 64) > 16) {
            dev.rel64_votes[cc] = std::max(0, dev.rel64_votes[cc] - 1);
        }
        if ((val == 1 || val == 2 || val == 127 || val == 126) &&
            (prev == static_cast<int>(val) || (prev >= 0 && std::abs(static_cast<int>(val) - prev) >= 120))) {
            dev.rel01_votes[cc] = std::min(10, dev.rel01_votes[cc] + 3);
        } else if (val > 8 && val < 120) {
            dev.rel01_votes[cc] = std::max(0, dev.rel01_votes[cc] - 2);
        }

        if (dev.rel64_votes[cc] >= 3) {
            const float base = (!was_rel64 && dev.pre_auto_norm[cc] >= 0.0f) ? dev.pre_auto_norm[cc] : cur_norm;
            const int d = static_cast<int>(val) - 64;
            const int mult = (!was_rel64 && dev.pre_auto_norm[cc] >= 0.0f) ? 2 : 1;
            dev.pre_auto_norm[cc] = -1.0f;
            return std::clamp(base + static_cast<float>(d * mult) * 0.012f, 0.0f, 1.0f);
        }
        if (dev.rel01_votes[cc] >= 3) {
            const float base = (!was_rel01 && dev.pre_auto_norm[cc] >= 0.0f) ? dev.pre_auto_norm[cc] : cur_norm;
            const int d = (val < 64) ? static_cast<int>(val) : (static_cast<int>(val) - 128);
            const int mult = (!was_rel01 && dev.pre_auto_norm[cc] >= 0.0f) ? 2 : 1;
            dev.pre_auto_norm[cc] = -1.0f;
            return std::clamp(base + static_cast<float>(d * mult) * 0.012f, 0.0f, 1.0f);
        }
        if (val == 63 || val == 65 || val == 62 || val == 66 || val == 1 || val == 2 || val == 126 || val == 127) {
            dev.pre_auto_norm[cc] = cur_norm;
        } else {
            dev.pre_auto_norm[cc] = -1.0f;
        }
        return static_cast<float>(val) / 127.0f;
    }

    float get_target_norm(const GrooveApp& app, const MidiTarget& t) const noexcept {
        const int sc = std::clamp(app.selected_ch, 0, app.num_channels - 1);
        const int fc = std::clamp(t.sub_idx, 0, app.num_channels - 1);
        auto cut_to_norm = [](float hz) {
            return std::clamp(std::log2(std::clamp(hz, 40.0f, 18000.0f) / 40.0f) / std::log2(18000.0f / 40.0f), 0.0f, 1.0f);
        };
        switch (t.kind) {
            case MidiTargetKind::SelOdeCutoff:     return cut_to_norm(app.channels[sc].ode_lpg->cutoff_hz());
            case MidiTargetKind::SelOdeDrive:      return app.channels[sc].ode_lpg->drive();
            case MidiTargetKind::SelDarkMemory:    return app.channels[sc].ode_lpg->memory_depth();
            case MidiTargetKind::SelPurestDrive:   return app.channels[sc].ode_lpg->purest_drive();
            case MidiTargetKind::SelWasmP1:        return app.channels[sc].wasm_fx ? app.channels[sc].wasm_fx->get_parameter(0) : 0.0f;
            case MidiTargetKind::SelWasmP2:        return app.channels[sc].wasm_fx ? app.channels[sc].wasm_fx->get_parameter(1) : 0.0f;
            case MidiTargetKind::SelWasmP3:        return app.channels[sc].wasm_fx ? app.channels[sc].wasm_fx->get_parameter(2) : 0.0f;
            case MidiTargetKind::SelWasmP4:        return app.channels[sc].wasm_fx ? app.channels[sc].wasm_fx->get_parameter(3) : 0.0f;
            case MidiTargetKind::SelTrackVol:      return std::clamp(app.channels[sc].track->gain() / 1.5f, 0.0f, 1.0f);
            case MidiTargetKind::SelTrackPan:      return std::clamp(app.channels[sc].track->pan() * 0.5f + 0.5f, 0.0f, 1.0f);
            case MidiTargetKind::SelPhraseDensity: return conductor_energy;
            case MidiTargetKind::MasterVol:        return std::clamp(app.mixer.master_volume() / 1.5f, 0.0f, 1.0f);
            case MidiTargetKind::Bpm:              return std::clamp((app.bpm - 40.0f) / 200.0f, 0.0f, 1.0f);
            case MidiTargetKind::Swing:            return std::clamp(app.swing / 0.75f, 0.0f, 1.0f);
            case MidiTargetKind::TwoBusMorph:      return app.two_bus_morph;
            case MidiTargetKind::FixedTrackVol:    return std::clamp(app.channels[fc].track->gain() / 1.5f, 0.0f, 1.0f);
            case MidiTargetKind::FixedTrackPan:    return std::clamp(app.channels[fc].track->pan() * 0.5f + 0.5f, 0.0f, 1.0f);
            case MidiTargetKind::FixedTrackCutoff: return cut_to_norm(app.channels[fc].ode_lpg->cutoff_hz());
            default: return 0.0f;
        }
    }

    void apply_target_norm(GrooveApp& app, const MidiTarget& t, float norm, bool is_press_edge = true) {
        const float n = std::clamp(norm, 0.0f, 1.0f);
        const int sc = std::clamp(app.selected_ch, 0, app.num_channels - 1);
        const int fc = std::clamp(t.sub_idx, 0, app.num_channels - 1);
        auto norm_to_cut = [](float x) {
            return 40.0f * std::pow(18000.0f / 40.0f, std::clamp(x, 0.0f, 1.0f));
        };
        switch (t.kind) {
            case MidiTargetKind::None: break;
            case MidiTargetKind::SelOdeCutoff:
                app.channels[sc].ode_lpg->set_cutoff_hz(norm_to_cut(n));
                break;
            case MidiTargetKind::SelOdeDrive:
                app.channels[sc].ode_lpg->set_drive(n);
                break;
            case MidiTargetKind::SelDarkMemory:
                app.channels[sc].ode_lpg->set_memory_depth(n);
                break;
            case MidiTargetKind::SelPurestDrive:
                app.channels[sc].ode_lpg->set_purest_drive(n);
                break;
            case MidiTargetKind::SelWasmP1:
            case MidiTargetKind::SelWasmP2:
            case MidiTargetKind::SelWasmP3:
            case MidiTargetKind::SelWasmP4: {
                const uint32_t pi = static_cast<uint32_t>(static_cast<int>(t.kind) - static_cast<int>(MidiTargetKind::SelWasmP1));
                if (app.channels[sc].wasm_fx && static_cast<int>(pi) < app.channels[sc].wasm_fx->num_params()) {
                    app.channels[sc].wasm_fx->set_parameter(pi, n);
                }
                break;
            }
            case MidiTargetKind::SelTrackVol:
                app.channels[sc].track->set_gain(n * 1.5f);
                break;
            case MidiTargetKind::SelTrackPan:
                app.channels[sc].track->set_pan(n * 2.0f - 1.0f);
                break;
            case MidiTargetKind::SelTrackMute:
                if (is_press_edge) app.channels[sc].track->set_mute(!app.channels[sc].track->is_muted());
                break;
            case MidiTargetKind::SelTrackSolo:
                if (is_press_edge) app.channels[sc].track->set_solo(!app.channels[sc].track->is_solo());
                break;
            case MidiTargetKind::SelPhraseDensity:
                conductor_enabled = true;
                conductor_energy = n;
                app.channels[sc].seq->set_phrase_density(n);
                break;
            case MidiTargetKind::MasterVol:
                app.mixer.set_master_volume(n * 1.5f);
                break;
            case MidiTargetKind::Bpm:
                app.bpm = 40.0f + n * 200.0f;
                app.mixer.clock().set_bpm(app.bpm);
                break;
            case MidiTargetKind::Swing:
                app.swing = n * 0.75f;
                app.sync_swing_meta();
                break;
            case MidiTargetKind::TwoBusMorph:
                app.apply_two_bus_morph(n);
                break;
            case MidiTargetKind::TransportPlay:
                if (is_press_edge) app.set_playing(!app.is_playing);
                break;
            case MidiTargetKind::TransportStop:
                if (is_press_edge) app.set_playing(false);
                break;
            case MidiTargetKind::TransportRec:
                if (is_press_edge) app.rec_armed = !app.rec_armed;
                break;
            case MidiTargetKind::PatternPrev:
                if (is_press_edge) app.select_pattern((app.active_pattern + app.num_patterns - 1) % std::max(1, app.num_patterns), !app.is_playing);
                break;
            case MidiTargetKind::PatternNext:
                if (is_press_edge) app.select_pattern((app.active_pattern + 1) % std::max(1, app.num_patterns), !app.is_playing);
                break;
            case MidiTargetKind::FixedTrackVol:
                app.channels[fc].track->set_gain(n * 1.5f);
                break;
            case MidiTargetKind::FixedTrackPan:
                app.channels[fc].track->set_pan(n * 2.0f - 1.0f);
                break;
            case MidiTargetKind::FixedTrackMute:
                if (is_press_edge) app.channels[fc].track->set_mute(!app.channels[fc].track->is_muted());
                break;
            case MidiTargetKind::FixedTrackSolo:
                if (is_press_edge) app.channels[fc].track->set_solo(!app.channels[fc].track->is_solo());
                break;
            case MidiTargetKind::FixedTrackCutoff:
                app.channels[fc].ode_lpg->set_cutoff_hz(norm_to_cut(n));
                break;
        }
    }

    bool dispatch_learned_bindings(ConnectedMidiDevice& dev, uint8_t type, int ch, uint8_t d1, uint8_t d2, GrooveApp& app) {
        bool matched = false;
        for (const auto& b : bindings) {
            if (b.device_slug != "*" && b.device_slug != dev.slug) continue;
            if (b.channel >= 0 && b.channel != ch) continue;
            if (b.msg_kind == MidiMsgKind::CC && type == 0xB0u && b.number == static_cast<int>(d1)) {
                if (b.encoding == MidiEncoding::Toggle) {
                    if (d2 >= 64) apply_target_norm(app, b.target, 1.0f, true);
                } else {
                    const float cur = get_target_norm(app, b.target);
                    float n = decode_cc_delta_or_abs(dev, d1, d2, b.encoding, cur);
                    if (b.invert) n = 1.0f - n;
                    n = b.min_norm + n * (b.max_norm - b.min_norm);
                    apply_target_norm(app, b.target, n, true);
                }
                matched = true;
            } else if (b.msg_kind == MidiMsgKind::Note && (type == 0x90u || type == 0x80u) && b.number == static_cast<int>(d1)) {
                const bool on = (type == 0x90u && d2 > 0);
                if (b.encoding == MidiEncoding::Toggle) {
                    if (on) apply_target_norm(app, b.target, 1.0f, true);
                } else {
                    apply_target_norm(app, b.target, on ? (static_cast<float>(d2) / 127.0f) : 0.0f, on);
                }
                matched = true;
            } else if (b.msg_kind == MidiMsgKind::PitchBend && type == 0xE0u) {
                const int v14 = (static_cast<int>(d2) << 7) | static_cast<int>(d1);
                float n = static_cast<float>(v14) / 16383.0f;
                if (b.invert) n = 1.0f - n;
                apply_target_norm(app, b.target, n, true);
                matched = true;
            }
        }
        return matched;
    }

    // Play a live musical MIDI note (with Scale Lock + live polyphonic recording when Edit/Rec is ON!)
    void play_live_midi_note(GrooveApp& app, int raw_midi, float vel, bool note_on, bool bypass_scale = false) {
        const int ch_idx = (app.view == Perspective::RenoiseTracker) ? app.tracker_ch : app.selected_ch;
        const bool is_drum = app.is_sfz_drum_kit(ch_idx);
        const int midi = (bypass_scale || is_drum)
            ? std::clamp(raw_midi, 12, 108)
            : quantize_midi_to_scale(std::clamp(raw_midi, 12, 108), app.scale_root, app.scale_type);

        if (note_on) {
            app.set_brush_midi(midi);
            app.audition_channel(ch_idx, midi, vel, true);
            if (app.rec_armed) {
                auto& pat = app.effective_pattern_for_edit(ch_idx, app.active_pattern);
                if (app.is_playing) {
                    const size_t st = static_cast<size_t>(app.live_step_index());
                    pat.set_step(st, 0u, vel, midi_to_pitch_ratio(midi));
                } else if (app.view == Perspective::RenoiseTracker) {
                    const int r = std::clamp(app.tracker_row, 0, app.num_steps - 1);
                    pat.set_step(static_cast<size_t>(r), 0u, vel, midi_to_pitch_ratio(midi));
                    app.tracker_row = (r + app.tracker_edit_step) % std::max(1, app.num_steps);
                }
            }
        } else {
            if (!is_drum) app.release_channel_note(ch_idx, midi);
        }
    }

    // ========================================================================
    // Built-In Profile Handlers (Zero-Config for ~90% of Controllers!)
    // ========================================================================
    void handle_grid_profile(ConnectedMidiDevice& dev, MidiProfileKind prof, uint8_t type, int /*ch*/, uint8_t d1, uint8_t d2, GrooveApp& app) {
        // APC Mini / APC40 faders (CC 48..55 = CH1..8 Vol, CC 56 = Master Vol)
        if (prof == MidiProfileKind::AkaiApcMini && type == 0xB0u) {
            if (d1 >= 48 && d1 <= 55) {
                apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackVol, static_cast<int>(d1 - 48)},
                                  static_cast<float>(d2) / 127.0f);
                return;
            }
            if (d1 == 56) {
                apply_target_norm(app, MidiTarget{MidiTargetKind::MasterVol, 0}, static_cast<float>(d2) / 127.0f);
                return;
            }
        }

        // Launchpad MK2/MK3/X/Pro Top Row CC 91..98 -> Grid Mode + Transport!
        if (prof == MidiProfileKind::LaunchpadMk23 && type == 0xB0u && d2 > 0) {
            if (d1 == 91) { dev.grid_mode = GridMode::StepAndMatrix; dev.led_cache.fill(0xFF); app.status_banner = "Grid -> Step + Matrix"; return; }
            if (d1 == 92) { dev.grid_mode = GridMode::ScaleKeyboard; dev.led_cache.fill(0xFF); app.status_banner = "Grid -> Isomorphic Scale Keys"; return; }
            if (d1 == 93) { dev.grid_mode = GridMode::DrumSlices;    dev.led_cache.fill(0xFF); app.status_banner = "Grid -> Drum / Slice Pads"; return; }
            if (d1 == 94) { dev.grid_mode = GridMode::GestureGrids;  dev.led_cache.fill(0xFF); conductor_enabled = true; app.status_banner = "Grid -> Gesture-Grids Conductor"; return; }
            if (d1 == 95) { app.set_playing(!app.is_playing); return; }
            if (d1 == 96) { app.rec_armed = !app.rec_armed; return; }
            if (d1 == 97) { app.select_pattern((app.active_pattern + app.num_patterns - 1) % std::max(1, app.num_patterns), !app.is_playing); return; }
            if (d1 == 98) { app.select_pattern((app.active_pattern + 1) % std::max(1, app.num_patterns), !app.is_playing); return; }
        }

        if (type != 0x90u && type != 0x80u) return;
        const bool is_on = (type == 0x90u && d2 > 0);
        const float vel = std::clamp(static_cast<float>(d2) / 127.0f, 0.1f, 1.0f);

        // APC Mini Scene buttons 82..85 -> switch Grid Mode; 86 = Play/Stop; 87 = Rec; 64..71 = Track Select
        if (prof == MidiProfileKind::AkaiApcMini) {
            if (is_on && d1 >= 82 && d1 <= 85) {
                dev.grid_mode = static_cast<GridMode>(d1 - 82);
                dev.led_cache.fill(0xFF);
                if (dev.grid_mode == GridMode::GestureGrids) conductor_enabled = true;
                app.status_banner = std::string("APC Grid -> ") + grid_mode_label(dev.grid_mode);
                return;
            }
            if (is_on && d1 == 86) { app.set_playing(!app.is_playing); return; }
            if (is_on && d1 == 87) { app.rec_armed = !app.rec_armed; return; }
            if (is_on && d1 >= 64 && d1 <= 71 && static_cast<int>(d1 - 64) < app.num_channels) {
                app.selected_ch = static_cast<int>(d1 - 64);
                app.tracker_ch = app.selected_ch;
                return;
            }
        }

        // Convert hardware note into canonical 8x8 (row 0 = top, col 0 = left)
        int row = -1, col = -1;
        if (prof == MidiProfileKind::LaunchpadMk23) {
            const int r_bot = static_cast<int>(d1 / 10) - 1;
            const int c_x = static_cast<int>(d1 % 10) - 1;
            if (r_bot >= 0 && r_bot < 8 && c_x >= 0 && c_x < 8) {
                row = 7 - r_bot;
                col = c_x;
            }
        } else if (prof == MidiProfileKind::LaunchpadClassic) {
            const int r_top = static_cast<int>(d1 / 16);
            const int c_x = static_cast<int>(d1 % 16);
            if (r_top >= 0 && r_top < 8 && c_x >= 0 && c_x < 8) {
                row = r_top;
                col = c_x;
            }
        } else if (prof == MidiProfileKind::AkaiApcMini) {
            if (d1 < 64) {
                const int r_bot = static_cast<int>(d1 / 8);
                row = 7 - r_bot;
                col = static_cast<int>(d1 % 8);
            }
        } else {
            if (d1 >= 36 && d1 < 100) {
                const int idx = static_cast<int>(d1 - 36);
                row = 7 - (idx / 8);
                col = idx % 8;
            }
        }
        if (row < 0 || col < 0) return;

        // Dispatch 8x8 Grid Coordinate according to active GridMode!
        if (dev.grid_mode == GridMode::StepAndMatrix) {
            if (!is_on) return;
            if (row <= 1) {
                // Rows 0..1 -> 16-step sequencer toggle on active track/page
                const int step = app.seq_page * 16 + row * 8 + col;
                auto& pat = app.effective_pattern_for_edit(app.selected_ch, app.active_pattern);
                if (step < static_cast<int>(pat.num_steps)) {
                    if (pat.steps[step].active) pat.clear_step(static_cast<size_t>(step));
                    else pat.set_step(static_cast<size_t>(step), 0u, vel, midi_to_pitch_ratio(app.brush_midi));
                }
            } else if (row >= 2 && row <= 5) {
                // Rows 2..5 -> 8x4 Pattern Matrix (Col = Track 0..7, Row-2 = Pattern 0..3)
                const int pat_i = row - 2;
                if (col < app.num_channels) { app.selected_ch = col; app.tracker_ch = col; }
                if (pat_i < app.num_patterns) app.select_pattern(pat_i, !app.is_playing);
            } else if (row == 6) {
                if (col < app.num_channels) {
                    app.channels[col].track->set_mute(!app.channels[col].track->is_muted());
                }
            } else if (row == 7) {
                if (col < app.num_channels) { app.selected_ch = col; app.tracker_ch = col; }
            }
        } else if (dev.grid_mode == GridMode::ScaleKeyboard) {
            // Isomorphic 4th-tuned layout: +1 semitone/scale step right, +5 up!
            const int base = (app.tracker_octave + 1) * 12 + app.scale_root;
            const int midi = base + (7 - row) * 5 + col;
            play_live_midi_note(app, midi, vel, is_on, false);
        } else if (dev.grid_mode == GridMode::DrumSlices) {
            if (col < 4 && row >= 4) {
                // Bottom-left 4x4 MPC pad bank -> GM Drum 36..51 or Sample Slices 0..15!
                const int pad = (7 - row) * 4 + col;
                auto& ch_o = app.channels[app.selected_ch];
                if (is_on && ch_o.kind == ChannelKind::SampleSlot && ch_o.seq->clip() && ch_o.seq->clip()->slices().size() > 1) {
                    app.audition_slice(app.selected_ch, pad % static_cast<int>(ch_o.seq->clip()->slices().size()), vel);
                } else {
                    play_live_midi_note(app, 36 + pad, vel, is_on, true);
                }
            } else if (is_on && row == 0) {
                if (col < app.num_channels) { app.selected_ch = col; app.tracker_ch = col; }
            } else if (is_on && row == 1 && col < app.num_patterns) {
                app.select_pattern(col, !app.is_playing);
            }
        } else if (dev.grid_mode == GridMode::GestureGrids) {
            if (is_on) {
                // Top row selects Phrase Z01..Z08 directly; all lower pads conduct quantized Density Gate!
                if (row == 0) {
                    app.channels[app.selected_ch].seq->set_active_phrase_id(static_cast<uint8_t>(col + 1));
                    app.status_banner = "Gesture-Grids -> Armed Phrase Z0" + std::to_string(col + 1);
                } else {
                    // Vertical height subtly boosts target intensity (top = denser, bottom = sparser) + velocity!
                    const float row_bias = static_cast<float>(7 - row) / 6.0f;
                    trigger_conductor_tap(app, std::clamp(0.55f * vel + 0.45f * row_bias, 0.15f, 1.0f), col % 4);
                }
            }
        }
    }

    void handle_nanokontrol(ConnectedMidiDevice& dev, uint8_t type, uint8_t d1, uint8_t d2, GrooveApp& app) {
        if (type != 0xB0u) return;
        const float n = static_cast<float>(d2) / 127.0f;
        if (d1 <= 7) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackVol, static_cast<int>(d1)}, n);
        } else if (d1 >= 16 && d1 <= 23) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackCutoff, static_cast<int>(d1 - 16)}, n);
        } else if (d1 >= 32 && d1 <= 39 && d2 >= 64) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackSolo, static_cast<int>(d1 - 32)}, 1.0f, true);
        } else if (d1 >= 48 && d1 <= 55 && d2 >= 64) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackMute, static_cast<int>(d1 - 48)}, 1.0f, true);
        } else if (d1 >= 64 && d1 <= 71 && d2 >= 64) {
            const int tr = static_cast<int>(d1 - 64);
            if (tr < app.num_channels) { app.selected_ch = tr; app.tracker_ch = tr; }
        } else if (d1 == 41 && d2 >= 64) {
            app.set_playing(true);
        } else if (d1 == 42 && d2 >= 64) {
            app.set_playing(false);
        } else if (d1 == 45 && d2 >= 64) {
            app.rec_armed = !app.rec_armed;
        } else if (d1 == 43 && d2 >= 64) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::PatternPrev, 0}, 1.0f, true);
        } else if (d1 == 44 && d2 >= 64) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::PatternNext, 0}, 1.0f, true);
        }
        (void)dev;
    }

    void handle_midimix(ConnectedMidiDevice&, uint8_t type, uint8_t d1, uint8_t d2, GrooveApp& app) {
        static constexpr uint8_t kFaders[8] = {19, 23, 27, 31, 49, 53, 57, 61};
        static constexpr uint8_t kKnobTop[8] = {16, 20, 24, 28, 46, 50, 54, 58};
        static constexpr uint8_t kKnobMid[8] = {17, 21, 25, 29, 47, 51, 55, 59};
        static constexpr uint8_t kMuteNotes[8] = {1, 4, 7, 10, 13, 16, 19, 22};
        static constexpr uint8_t kArmNotes[8]  = {3, 6, 9, 12, 15, 18, 21, 24};
        if (type == 0xB0u) {
            const float n = static_cast<float>(d2) / 127.0f;
            if (d1 == 62) { apply_target_norm(app, MidiTarget{MidiTargetKind::MasterVol, 0}, n); return; }
            for (int i = 0; i < 8; ++i) {
                if (d1 == kFaders[i]) { apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackVol, i}, n); return; }
                if (d1 == kKnobTop[i]) { apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackCutoff, i}, n); return; }
                if (d1 == kKnobMid[i]) { apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackPan, i}, n); return; }
            }
        } else if (type == 0x90u && d2 > 0) {
            for (int i = 0; i < 8; ++i) {
                if (d1 == kMuteNotes[i]) { apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackMute, i}, 1.0f, true); return; }
                if (d1 == kArmNotes[i] && i < app.num_channels) { app.selected_ch = i; app.tracker_ch = i; return; }
            }
        }
    }

    void handle_launchcontrol_xl(ConnectedMidiDevice&, uint8_t type, uint8_t d1, uint8_t d2, GrooveApp& app) {
        if (type != 0xB0u) return;
        const float n = static_cast<float>(d2) / 127.0f;
        if (d1 >= 77 && d1 <= 84) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackVol, static_cast<int>(d1 - 77)}, n);
        } else if (d1 >= 13 && d1 <= 20) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackCutoff, static_cast<int>(d1 - 13)}, n);
        } else if (d1 >= 49 && d1 <= 56) {
            apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackPan, static_cast<int>(d1 - 49)}, n);
        }
    }

    void handle_mackie_mcu(ConnectedMidiDevice& dev, uint8_t type, int ch, uint8_t d1, uint8_t d2, GrooveApp& app) {
        if (type == 0xE0u) {
            const float n = static_cast<float>((static_cast<int>(d2) << 7) | static_cast<int>(d1)) / 16383.0f;
            if (ch < 8) apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackVol, ch}, n);
            else if (ch == 8) apply_target_norm(app, MidiTarget{MidiTargetKind::MasterVol, 0}, n);
        } else if (type == 0xB0u && d1 >= 16 && d1 <= 23) {
            const int tr = static_cast<int>(d1 - 16);
            const MidiTarget tgt{MidiTargetKind::FixedTrackPan, tr};
            const float nxt = decode_cc_delta_or_abs(dev, d1, d2, MidiEncoding::Rel1_65, get_target_norm(app, tgt));
            apply_target_norm(app, tgt, nxt);
        } else if (type == 0x90u && d2 > 0) {
            if (d1 >= 0x08 && d1 <= 0x0F) apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackSolo, static_cast<int>(d1 - 0x08)}, 1.0f, true);
            else if (d1 >= 0x10 && d1 <= 0x17) apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackMute, static_cast<int>(d1 - 0x10)}, 1.0f, true);
            else if (d1 >= 0x18 && d1 <= 0x1F) { const int tr = static_cast<int>(d1 - 0x18); if (tr < app.num_channels) { app.selected_ch = tr; app.tracker_ch = tr; } }
            else if (d1 == 0x5D) app.set_playing(false);
            else if (d1 == 0x5E) app.set_playing(!app.is_playing);
            else if (d1 == 0x5F) app.rec_armed = !app.rec_armed;
        }
    }

    void handle_keys_and_macros(ConnectedMidiDevice& dev, MidiProfileKind prof, uint8_t type, int ch, uint8_t d1, uint8_t d2, GrooveApp& app) {
        if (type == 0x90u || type == 0x80u) {
            const bool on = (type == 0x90u && d2 > 0);
            const float vel = std::clamp(static_cast<float>(d2) / 127.0f, 0.08f, 1.0f);
            // Drum Pads on Ch10 (index 9) -> Gesture-Grids when enabled, else direct GM Drum / Slice hit!
            if (ch == 9 && on && conductor_enabled) {
                trigger_conductor_tap(app, vel, static_cast<int>(d1) % 4);
                return;
            }
            play_live_midi_note(app, static_cast<int>(d1), vel, on, ch == 9);
            return;
        }
        if (type == 0xE0u) {
            const int v14 = (static_cast<int>(d2) << 7) | static_cast<int>(d1);
            const float bend = (static_cast<float>(v14) - 8192.0f) / 8192.0f;
            auto& ch_o = app.channels[app.selected_ch];
            if (ch_o.synth) ch_o.synth->sfz().set_pitch_bend(bend);
            return;
        }
        if (type != 0xB0u) return;

        // 8 Smart Macro Knob Banks by Manufacturer (works out of the box with zero setup!)
        static constexpr MidiTargetKind kMacro8[8] = {
            MidiTargetKind::SelOdeCutoff, MidiTargetKind::SelOdeDrive,
            MidiTargetKind::SelDarkMemory, MidiTargetKind::SelPurestDrive,
            MidiTargetKind::SelWasmP1, MidiTargetKind::SelWasmP2,
            MidiTargetKind::SelWasmP3, MidiTargetKind::SelWasmP4
        };
        auto apply_macro = [&](int idx) {
            const MidiTarget t{kMacro8[idx & 7], 0};
            const float nxt = decode_cc_delta_or_abs(dev, d1, d2, MidiEncoding::Auto, get_target_norm(app, t));
            apply_target_norm(app, t, nxt);
        };

        if (prof == MidiProfileKind::AkaiMpkMini) {
            if (d1 >= 70 && d1 <= 77) { apply_macro(static_cast<int>(d1 - 70)); return; }
            if (d1 >= 1 && d1 <= 8)   { apply_macro(static_cast<int>(d1 - 1));  return; }
        } else if (prof == MidiProfileKind::NovationLaunchkey) {
            if (d1 >= 21 && d1 <= 28) { apply_macro(static_cast<int>(d1 - 21)); return; }
            if (d1 >= 41 && d1 <= 48) { apply_target_norm(app, MidiTarget{MidiTargetKind::FixedTrackVol, static_cast<int>(d1 - 41)}, static_cast<float>(d2) / 127.0f); return; }
            if (d1 == 115 && d2 >= 64) { app.set_playing(!app.is_playing); return; }
            if (d1 == 116 && d2 >= 64) { app.set_playing(false); return; }
            if (d1 == 117 && d2 >= 64) { app.rec_armed = !app.rec_armed; return; }
        } else if (prof == MidiProfileKind::ArturiaKeys) {
            static constexpr uint8_t kArturiaCcs[8] = {74, 71, 76, 77, 93, 18, 19, 16};
            for (int i = 0; i < 8; ++i) {
                if (d1 == kArturiaCcs[i]) { apply_macro(i); return; }
            }
            if (d1 >= 112 && d1 <= 115) { apply_macro(4 + static_cast<int>(d1 - 112)); return; }
        }

        // Standard GM MIDI CCs (universal fallback on EVERY keyboard!)
        const float n = static_cast<float>(d2) / 127.0f;
        if (d1 == 74) apply_target_norm(app, MidiTarget{MidiTargetKind::SelOdeCutoff, 0}, n);
        else if (d1 == 71) apply_target_norm(app, MidiTarget{MidiTargetKind::SelOdeDrive, 0}, n);
        else if (d1 == 7)  apply_target_norm(app, MidiTarget{MidiTargetKind::SelTrackVol, 0}, n);
        else if (d1 == 10) apply_target_norm(app, MidiTarget{MidiTargetKind::SelTrackPan, 0}, n);
        else if (d1 == 1) {
            auto& ch_o = app.channels[app.selected_ch];
            if (ch_o.synth) ch_o.synth->sfz().set_cc(1, n);
        }
    }

    // Gesture-Grids Conductor smooth decay & bar-boundary soft-window Pattern Matcher
    void tick_conductor(GrooveApp& app, float dt) {
        if (!conductor_enabled) return;
        auto& ch = app.channels[app.selected_ch];
        if (!conductor_latch && conductor_energy > conductor_floor) {
            conductor_energy = std::max(conductor_floor, conductor_energy - conductor_decay_rate * dt);
            ch.seq->set_phrase_density(conductor_energy);
        }

        if (conductor_auto_match && app.is_playing) {
            const double bpm = std::max(40.0, static_cast<double>(app.bpm));
            const double sp_bar = (60.0 / bpm) * 4.0 * static_cast<double>(GrooveApp::kSampleRate);
            const int cur_bar = static_cast<int>(static_cast<double>(app.mixer.clock().sample_position()) / std::max(1.0, sp_bar));
            if (conductor_last_bar >= 0 && cur_bar != conductor_last_bar && conductor_taps_this_bar >= 2) {
                // Match rolling 16-step tap fingerprint against active Phrase Slots Z01..Z08 via Cosine Similarity!
                float best_sim = 0.25f;
                int best_slot = -1;
                float norm_tap = 0.0f;
                for (float v : conductor_tap_hist) norm_tap += v * v;
                norm_tap = std::sqrt(norm_tap);
                if (norm_tap > 1e-3f) {
                    for (int sl = 0; sl < static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases); ++sl) {
                        const auto& ph = ch.seq->phrase(static_cast<size_t>(sl));
                        if (!ph.has_any_active()) continue;
                        std::array<float, 16> ph_vec{};
                        const uint32_t nl = std::max(1u, ph.num_lines);
                        for (uint32_t li = 0; li < nl; ++li) {
                            const size_t b = static_cast<size_t>((li * 16u) / nl) & 15u;
                            for (size_t ci = 0; ci < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++ci) {
                                if (ph.lines[li].cols[ci].active) {
                                    ph_vec[b] = std::max(ph_vec[b], ph.lines[li].cols[ci].velocity);
                                }
                            }
                        }
                        float dot = 0.0f, norm_p = 0.0f;
                        for (size_t i = 0; i < 16; ++i) {
                            dot += conductor_tap_hist[i] * ph_vec[i];
                            norm_p += ph_vec[i] * ph_vec[i];
                        }
                        const float sim = (norm_p > 1e-4f) ? (dot / (norm_tap * std::sqrt(norm_p))) : 0.0f;
                        if (sim > best_sim) {
                            best_sim = sim;
                            best_slot = sl;
                        }
                    }
                    if (best_slot >= 0 && ch.seq->active_phrase_id() != static_cast<uint8_t>(best_slot + 1)) {
                        ch.seq->set_active_phrase_id(static_cast<uint8_t>(best_slot + 1));
                        last_action = "Gesture-Grids matched -> Z0" + std::to_string(best_slot + 1) +
                                      " (" + std::string(ch.seq->phrase(static_cast<size_t>(best_slot)).name) + ")";
                    }
                }
                // Decay histogram gently for the next bar
                for (float& v : conductor_tap_hist) v *= 0.35f;
                conductor_taps_this_bar = 0;
            }
            conductor_last_bar = cur_bar;
        }
    }

    void send_device_init_sysex(ConnectedMidiDevice& dev) {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq || !dev.has_output || dev.alsa_client < 0) return;
        auto send_syx = [&](const uint8_t* bytes, size_t len) {
            snd_seq_event_t ev;
            snd_seq_ev_clear(&ev);
            snd_seq_ev_set_source(&ev, m_local_port);
            snd_seq_ev_set_dest(&ev, dev.alsa_client, dev.out_port);
            snd_seq_ev_set_direct(&ev);
            snd_seq_ev_set_sysex(&ev, static_cast<unsigned int>(len), const_cast<uint8_t*>(bytes));
            snd_seq_event_output_direct(m_seq, &ev);
        };
        if (dev.active_profile() == MidiProfileKind::LaunchpadMk23) {
            // Novation Launchpad Mini MK3 / X / Pro MK3 Programmer Mode SysEx
            static constexpr uint8_t kLpMiniMk3Prog[] = {0xF0, 0x00, 0x20, 0x29, 0x02, 0x0D, 0x0E, 0x01, 0xF7};
            static constexpr uint8_t kLpXProg[]       = {0xF0, 0x00, 0x20, 0x29, 0x02, 0x0C, 0x0E, 0x01, 0xF7};
            send_syx(kLpMiniMk3Prog, sizeof(kLpMiniMk3Prog));
            send_syx(kLpXProg, sizeof(kLpXProg));
        }
#else
        (void)dev;
#endif
    }

    void send_led_note(ConnectedMidiDevice& dev, uint8_t note, uint8_t vel) {
        if (note >= 128 || dev.led_cache[note] == vel) return;
        dev.led_cache[note] = vel;
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq || !dev.has_output || dev.alsa_client < 0) return;
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, m_local_port);
        snd_seq_ev_set_dest(&ev, dev.alsa_client, dev.out_port);
        snd_seq_ev_set_direct(&ev);
        snd_seq_ev_set_noteon(&ev, 0, note, vel);
        snd_seq_event_output_direct(m_seq, &ev);
#endif
    }

    void sync_grid_leds(const GrooveApp& app) {
        for (auto& dev : devices) {
            if (!dev.enabled || !dev.has_output || !dev.is_grid_profile()) continue;
            const auto prof = dev.active_profile();
            const int live_step = app.is_playing ? static_cast<int>(app.live_step_index()) : -1;
            const auto& pat = app.effective_pattern_for_view(app.selected_ch, app.active_pattern);

            auto map_rc = [&](int r, int c) -> uint8_t {
                if (prof == MidiProfileKind::LaunchpadMk23) return static_cast<uint8_t>((7 - r + 1) * 10 + (c + 1));
                if (prof == MidiProfileKind::LaunchpadClassic) return static_cast<uint8_t>(r * 16 + c);
                if (prof == MidiProfileKind::AkaiApcMini) return static_cast<uint8_t>((7 - r) * 8 + c);
                return static_cast<uint8_t>(36 + (7 - r) * 8 + c);
            };
            auto color = [&](int role) -> uint8_t {
                // role: 0=off, 1=active step, 2=playhead, 3=selected, 4=muted
                if (prof == MidiProfileKind::LaunchpadClassic) {
                    static constexpr uint8_t kC[5] = {0x0C, 0x3C, 0x3F, 0x3E, 0x0F};
                    return kC[role];
                }
                if (prof == MidiProfileKind::AkaiApcMini) {
                    static constexpr uint8_t kC[5] = {0, 1, 5, 5, 3};
                    return kC[role];
                }
                // Launchpad MK2/MK3/X palette
                static constexpr uint8_t kC[5] = {0, 21, 5, 45, 9};
                return kC[role];
            };

            for (int r = 0; r < 8; ++r) {
                for (int c = 0; c < 8; ++c) {
                    int role = 0;
                    if (dev.grid_mode == GridMode::StepAndMatrix) {
                        if (r <= 1) {
                            const int st = app.seq_page * 16 + r * 8 + c;
                            if (st == live_step) role = 2;
                            else if (st < static_cast<int>(pat.num_steps) && pat.steps[st].active) role = 1;
                        } else if (r >= 2 && r <= 5) {
                            const int pi = r - 2;
                            if (pi == app.active_pattern && c == app.selected_ch) role = 3;
                            else if (pi < app.num_patterns && c < app.num_channels) {
                                const auto& mp = app.effective_pattern_for_view(c, pi);
                                bool any_act = false;
                                for (size_t si = 0; si < mp.num_steps; ++si) {
                                    if (mp.steps[si].active) { any_act = true; break; }
                                }
                                if (any_act) role = 1;
                            }
                        } else if (r == 6 && c < app.num_channels) {
                            role = app.channels[c].track->is_muted() ? 4 : 1;
                        } else if (r == 7 && c < app.num_channels) {
                            role = (c == app.selected_ch) ? 3 : 0;
                        }
                    } else if (dev.grid_mode == GridMode::ScaleKeyboard) {
                        const int deg = ((7 - r) * 5 + c) % 12;
                        role = (deg == 0) ? 3 : 1;
                    } else if (dev.grid_mode == GridMode::GestureGrids) {
                        if (r == 0) {
                            role = (app.channels[app.selected_ch].seq->active_phrase_id() == static_cast<uint8_t>(c + 1)) ? 3 : 1;
                        } else {
                            const float level = static_cast<float>(7 - r) / 6.0f;
                            role = (conductor_energy >= level) ? 2 : 0;
                        }
                    }
                    send_led_note(dev, map_rc(r, c), color(role));
                }
            }
        }
    }
};

} // namespace aethel_groove

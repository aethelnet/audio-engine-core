#pragma once
// ============================================================================
// AethelGroove — Bidirectional Arturia BeatStep & Hardware Prototype Lab
// ============================================================================
// Single Source of Truth: AethelGroove owns 100% of sequences, P-locks & FX.
// BeatStep (in RED CNTRL mode, Slot 2 Relative or Slot 1 Absolute) becomes a
// real-time bidirectional hardware window with live Red/Blue/Purple pad LEDs!
//
// Also functions as an interactive Hardware Ergonomics Lab allowing instant
// switching between:
//   [0] FULL DESK 16     (16 Pads + 16 Encoders + Big Dial -> Aethel Desk 16)
//   [1] AETHEL ONE       (1 Hero Dial + 4 Display-Coupled Softkeys + 4 Thumb)
//   [2] 3-KNOB + ARROWS  (3 Encoders + 8 Steps + Page/Bank Arrows)
//   [3] 4-KNOB POCKET    (4 Encoders + 8 Steps + Bank/Page -> Aethel Pocket 8)
// ============================================================================

#include "groove_state.hpp"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
#include <alsa/asoundlib.h>
#endif

namespace aethel_groove {

enum class HwLabProfile : int {
    FullDesk16 = 0,
    AethelOne1Dial = 1,
    ThreeKnobArrows = 2,
    FourKnobPocket = 3,
};

inline const char* hw_profile_name(HwLabProfile p) noexcept {
    switch (p) {
        case HwLabProfile::FullDesk16:      return "FULL DESK 16";
        case HwLabProfile::AethelOne1Dial:  return "AETHEL ONE (1-Dial)";
        case HwLabProfile::ThreeKnobArrows: return "3-KNOB + ARROWS";
        case HwLabProfile::FourKnobPocket:  return "4-KNOB POCKET";
    }
    return "FULL DESK 16";
}

class BeatStepHwLab {
public:
    // Arturia BeatStep LED colors (SysEx param 0x10)
    static constexpr uint8_t kLedOff    = 0x00;
    static constexpr uint8_t kLedRed    = 0x01;
    static constexpr uint8_t kLedBlue   = 0x10;
    static constexpr uint8_t kLedPurple = 0x11;

    HwLabProfile profile{HwLabProfile::FullDesk16};
    bool show_panel{false};
    bool relative_encoders{true}; // Auto-detects Relative #1 (64±d), also handles Absolute gracefully
    bool two_bus_encoder_page{false}; // Dedicated 2-Bus Mastering Encoder Page (auto on F4 Mixer, or tap STOP anywhere!)

    // Live UI telemetry for the Hardware Simulator HUD
    std::string device_name{"Not connected"};
    std::string last_action{"Plug in BeatStep (RED CNTRL mode)"};
    int last_dial_param_pct{50};
    std::string last_dial_label{"Ready"};

    // Aethel One (1-Dial) state: 0=SEQ, 1=SND, 2=FX, 3=TRK
    int one_mode{0};
    int one_prev_mode{0};
    int one_peek_pad{-1};       // Pad index currently held for momentary peek
    bool one_peek_turned{false};
    int one_snd_param{0};       // 0=Cutoff, 1=Drive, 2=DarkMem, 3=PurestDrv
    int one_fx_param{0};        // 0..3 WASM P1..P4

    // 3-Knob / 4-Knob Pocket state
    int pocket_step_page{0};    // 0 = Steps 1..8, 1 = Steps 9..16
    int pocket_knob_bank{0};    // 0 = Sound (Cut/Drv/Mem/PDrv), 1 = WASM FX (P1..P4), 2 = Mix/Mod

    // Hold-to-P-Lock tracking for all 16 pads
    std::array<bool, 16> pad_down{};
    std::array<bool, 16> pad_used_as_mod{};
    std::array<std::chrono::steady_clock::time_point, 16> pad_down_at{};

    // Track last Absolute CC values to derive smooth deltas even if BeatStep is on Slot 1!
    std::array<int, 128> last_abs_cc{};

    BeatStepHwLab() {
        last_abs_cc.fill(-1);
        m_last_led.fill(0xFF);
    }

    ~BeatStepHwLab() {
        disconnect();
    }

    [[nodiscard]] bool is_connected() const noexcept { return m_connected; }

    bool connect(bool configure_relative_ram = true) {
        disconnect();
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (snd_seq_open(&m_seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
            m_seq = nullptr;
            device_name = "ALSA Seq unavailable";
            return false;
        }
        snd_seq_set_client_name(m_seq, "AethelGroove HW Lab");
        m_local_port = snd_seq_create_simple_port(
            m_seq, "BeatStep I/O",
            SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ |
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (m_local_port < 0) {
            disconnect();
            return false;
        }

        // Scan ALSA clients for Arturia BeatStep
        snd_seq_client_info_t* cinfo = nullptr;
        snd_seq_port_info_t* pinfo = nullptr;
        snd_seq_client_info_alloca(&cinfo);
        snd_seq_port_info_alloca(&pinfo);
        snd_seq_client_info_set_client(cinfo, -1);

        int found_client = -1;
        int found_port = -1;
        std::string found_name;
        while (snd_seq_query_next_client(m_seq, cinfo) >= 0) {
            const int cid = snd_seq_client_info_get_client(cinfo);
            if (cid == snd_seq_client_id(m_seq)) continue;
            const char* cname = snd_seq_client_info_get_name(cinfo);
            if (!cname) continue;
            std::string nm(cname);
            std::string low = nm;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) {
                return static_cast<char>(std::tolower(ch));
            });
            if (low.find("beatstep") != std::string::npos) {
                snd_seq_port_info_set_client(pinfo, cid);
                snd_seq_port_info_set_port(pinfo, -1);
                if (snd_seq_query_next_port(m_seq, pinfo) >= 0) {
                    found_client = cid;
                    found_port = snd_seq_port_info_get_port(pinfo);
                    found_name = nm;
                    break;
                }
            }
        }

        if (found_client < 0) {
            disconnect();
            device_name = "BeatStep not found";
            return false;
        }

        m_remote_client = found_client;
        m_remote_port = found_port;

        // Enable kernel real-time nanosecond timestamping on our input port so incoming
        // 24-PPQN MIDI Clock (0xF8) pulses measure BeatStep BPM with sub-millisecond precision!
        m_ts_queue = snd_seq_alloc_queue(m_seq);
        if (m_ts_queue >= 0) {
            snd_seq_start_queue(m_seq, m_ts_queue, nullptr);
            snd_seq_drain_output(m_seq);
            snd_seq_port_info_t* lpinfo = nullptr;
            snd_seq_port_info_alloca(&lpinfo);
            if (snd_seq_get_port_info(m_seq, m_local_port, lpinfo) == 0) {
                snd_seq_port_info_set_timestamping(lpinfo, 1);
                snd_seq_port_info_set_timestamp_real(lpinfo, 1);
                snd_seq_port_info_set_timestamp_queue(lpinfo, m_ts_queue);
                snd_seq_set_port_info(m_seq, m_local_port, lpinfo);
            }
        }

        snd_seq_connect_from(m_seq, m_local_port, m_remote_client, m_remote_port);
        snd_seq_connect_to(m_seq, m_local_port, m_remote_client, m_remote_port);

        m_connected = true;
        device_name = found_name + " (" + std::to_string(found_client) + ":" + std::to_string(found_port) + ")";
        m_last_led.fill(0xFF); // Force fresh full LED sync

        if (configure_relative_ram) {
            configure_beatstep_ram(true);
        }
        last_action = "Connected! Full BeatStep Faceplate + Clock Sync active";
        return true;
#else
        (void)configure_relative_ram;
        device_name = "MIDI HW Lab (Sim Mode)";
        return false;
#endif
    }

    void disconnect() {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (m_seq) {
            if (m_connected) {
                // Cleanly turn off pad LEDs & stop external clock on disconnect
                if (m_tx_clock_running) send_realtime_byte(SND_SEQ_EVENT_STOP);
                for (int i = 0; i < 16; ++i) send_pad_led(i, kLedOff);
                snd_seq_drain_output(m_seq);
            }
            if (m_ts_queue >= 0) {
                snd_seq_free_queue(m_seq, m_ts_queue);
                m_ts_queue = -1;
            }
            snd_seq_close(m_seq);
            m_seq = nullptr;
        }
#endif
        m_connected = false;
        m_hw_seq_running = false;
        m_rx_clock_active = false;
        m_tx_clock_running = false;
        m_tx_clock_last_tick = -1;
        m_rx_clock_ts.clear();
        m_local_port = -1;
        m_remote_client = -1;
        m_remote_port = -1;
    }

    void enqueue_volatile_ram_overlay(bool use_relative) {
        const uint8_t enc_behav = use_relative ? 0x01 : 0x00;
        enqueue_arturia_write(0x41, 0x04, 0x00); // Slow/Linear encoder acceleration
        enqueue_arturia_write(0x06, 0x30, enc_behav);
        for (uint8_t i = 0; i < 16; ++i) {
            enqueue_arturia_write(0x06, static_cast<uint8_t>(0x20 + i), enc_behav);
        }
        // Strictly Momentary Gate (0x06 = 0x01, NEVER Toggle!) + dedicated Live Notes 100..115
        for (uint8_t i = 0; i < 16; ++i) {
            const uint8_t ctrl = static_cast<uint8_t>(0x70 + i);
            enqueue_arturia_write(0x01, ctrl, 0x09);                          // MIDI Note
            enqueue_arturia_write(0x02, ctrl, 0x41);                          // Global CNTRL Channel
            enqueue_arturia_write(0x03, ctrl, static_cast<uint8_t>(100 + i)); // Dedicated Live Pad Note 100..115
            enqueue_arturia_write(0x06, ctrl, 0x01);                          // Gate / Momentary (zero toggle!)
            enqueue_arturia_write(0x10, ctrl, kLedOff);                       // Clean unlit idle LED
        }
        // Program hidden SHIFT (0x5E -> CC 115) & CHAN (0x5F -> CC 116) system buttons as Switched CC
        // so tapping SHIFT alone = Page < and tapping CHAN alone = Page >, while Hold + Pad keeps native SHIFT/CHAN!
        auto enqueue_sys_cc = [&](uint8_t ctrl, uint8_t cc_num) {
            enqueue_arturia_write(0x01, ctrl, 0x08); // Switched CC
            enqueue_arturia_write(0x02, ctrl, 0x41); // Global CNTRL Channel
            enqueue_arturia_write(0x03, ctrl, cc_num);
            enqueue_arturia_write(0x04, ctrl, 0x00); // Off
            enqueue_arturia_write(0x05, ctrl, 0x7F); // On
            enqueue_arturia_write(0x06, ctrl, 0x01); // Gate
        };
        enqueue_sys_cc(0x5E, 115); // SHIFT -> CC 115 (Tap alone = Page <)
        enqueue_sys_cc(0x5F, 116); // CHAN  -> CC 116 (Tap alone = Page >)
    }

    // Program BeatStep working RAM via Arturia SysEx (non-blocking paced queue after single Slot recall!)
    void configure_beatstep_ram(bool use_relative) {
        relative_encoders = use_relative;
        last_abs_cc.fill(-1);
        m_dial_accum = 0;
        m_dial_dir = 0;
        m_dial_opp_streak = 0;
        if (!m_connected) return;

        // 1. Recall clean flashed Slot 2 (Relative) or Slot 1 (Vanilla) in 1 packet
        uint8_t recall_pkt[9] = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x05, static_cast<uint8_t>(use_relative ? 2 : 1), 0xF7};
        send_sysex_paced(recall_pkt, sizeof(recall_pkt), 120);

        m_tx_queue.clear();
        enqueue_volatile_ram_overlay(use_relative);

        m_last_led.fill(kLedOff);
        m_seq_step_on.fill(false);
        m_seq_step_midi.fill(kRootMidiNote);
        m_synced_ch = -1;
        m_synced_pat = -1;
        m_synced_page = -1;
        m_synced_slot_tag = -1;
        m_synced_len = -1;
        m_synced_aethel_root = -1;
        m_synced_hw_root = -1;
        m_synced_aethel_scale = -1;
        m_synced_hw_scale = -1;
        m_synced_dir = -1;
        m_synced_subdivision = -1;
        m_synced_hw_rate = -1;
        m_synced_hw_swing = -1;
        m_synced_hw_gate = -1;
        m_seq_synced_once = false;
        set_write_guard(std::chrono::steady_clock::now(), 1600);
        last_action = use_relative ? "BeatStep synced (Grid Zoom + Smart Dial + RECALL P1-16)" : "BeatStep synced (Absolute)";
    }

    // One-time Flash Setup for RECALL + Pad 1..16 -> AethelGroove Patterns P1..P16:
    //   - Slot 1 stays 100% standard VANILLA (Absolute CC + Notes 36..51) for any other DAW,
    //     with STOP Off-Value = 0 (Tag P1)!
    //   - Slots 2..16 store instant Relative #1 + Momentary Live Notes 100..115 + STOP Off-Value = 1..15 (Tags P2..P16)!
    void flash_recall_pattern_slots(GrooveApp& app) {
        if (!m_connected) return;
        m_tx_queue.clear();

        auto write_ctrl = [&](uint8_t ctrl, uint8_t mode, uint8_t ch, uint8_t cc_or_note, uint8_t lo, uint8_t hi, uint8_t behav) {
            send_arturia_param_paced(0x01, ctrl, mode, 5);
            send_arturia_param_paced(0x02, ctrl, ch, 5);
            send_arturia_param_paced(0x03, ctrl, cc_or_note, 5);
            send_arturia_param_paced(0x04, ctrl, lo, 5);
            send_arturia_param_paced(0x05, ctrl, hi, 5);
            send_arturia_param_paced(0x06, ctrl, behav, 5);
        };
        auto store_slot = [&](uint8_t slot_1_to_16) {
            uint8_t pkt[9] = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x06, slot_1_to_16, 0xF7};
            send_sysex_paced(pkt, sizeof(pkt), 170);
        };

        // 1. Flash Slot 1 = 100% Vanilla (Absolute encoders, Notes 36..51, STOP Off = 0 -> Tag P1!)
        send_arturia_param_paced(0x41, 0x04, 0x00, 6);
        write_ctrl(0x30, 0x01, 0x41, 14, 0, 127, 0x00); // Big Dial Absolute
        for (uint8_t i = 0; i < 16; ++i) {
            write_ctrl(static_cast<uint8_t>(0x20 + i), 0x01, 0x41, static_cast<uint8_t>(20 + i), 0, 127, 0x00);
        }
        for (uint8_t i = 0; i < 16; ++i) {
            const uint8_t ctrl = static_cast<uint8_t>(0x70 + i);
            send_arturia_param_paced(0x01, ctrl, 0x09, 5);
            send_arturia_param_paced(0x02, ctrl, 0x41, 5);
            send_arturia_param_paced(0x03, ctrl, static_cast<uint8_t>(36 + i), 5);
            send_arturia_param_paced(0x06, ctrl, 0x01, 5);
        }
        write_ctrl(0x58, 0x08, 0x41, 118, 0, 127, 0x01); // PLAY CC 118
        write_ctrl(0x59, 0x08, 0x41, 117, 0, 127, 0x01); // STOP CC 117 (Off=0 -> Tag P1 Vanilla!)
        store_slot(1);

        // 2. Configure Relative #1 + Momentary Live Notes 100..115 once, then flash Slots 2..16 with Tags 1..15!
        send_arturia_param_paced(0x06, 0x30, 0x01, 6);
        for (uint8_t i = 0; i < 16; ++i) {
            send_arturia_param_paced(0x06, static_cast<uint8_t>(0x20 + i), 0x01, 5);
        }
        for (uint8_t i = 0; i < 16; ++i) {
            send_arturia_param_paced(0x03, static_cast<uint8_t>(0x70 + i), static_cast<uint8_t>(100 + i), 5);
            send_arturia_param_paced(0x06, static_cast<uint8_t>(0x70 + i), 0x01, 5);
        }
        write_ctrl(0x5E, 0x08, 0x41, 115, 0, 127, 0x01); // SHIFT -> CC 115 (Tap = Page <)
        write_ctrl(0x5F, 0x08, 0x41, 116, 0, 127, 0x01); // CHAN  -> CC 116 (Tap = Page >)
        for (uint8_t s = 2; s <= 16; ++s) {
            send_arturia_param_paced(0x04, 0x59, static_cast<uint8_t>(s - 1), 12); // Tag = s-1 (P2..P16)
            store_slot(s);
        }

        // 3. Restore volatile working RAM cleanly for active AethelGroove pattern!
        m_last_led.fill(0xFF);
        m_seq_step_on.fill(false);
        m_seq_step_midi.fill(kRootMidiNote);
        m_synced_ch = -1;
        m_synced_pat = -1;
        m_synced_page = -1;
        m_synced_slot_tag = -1;
        m_seq_synced_once = false;
        set_write_guard(std::chrono::steady_clock::now(), 900);
        last_action = "Flashed P1-P16! Slot 1 = Vanilla | RECALL + Pad 1-16 -> Patterns P1-P16";
        app.status_banner = last_action;
    }

    // Call once per UI frame from main loop (zero locks, non-blocking!)
    void poll_and_sync(GrooveApp& app) {
        const auto now = std::chrono::steady_clock::now();

        // Auto-reconnect probe every 2.5 seconds if unplugged
        if (!m_connected) {
            if (!m_tried_initial || std::chrono::duration<double>(now - m_last_probe).count() > 2.5) {
                m_tried_initial = true;
                m_last_probe = now;
                connect(true);
            }
            return;
        }

#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        snd_seq_event_t* ev = nullptr;
        while (snd_seq_event_input(m_seq, &ev) > 0 && ev) {
            if (ev->type == SND_SEQ_EVENT_START) {
                m_hw_seq_running = true;
                m_rx_clock_active = true;
                m_rx_clock_last_at = now;
                m_rx_clock_ts.clear();
                app.mixer.clock().set_sample_position(0);
                if (!app.is_playing) app.set_playing(true);
                last_action = "BeatStep PLAY (Master Clock -> AethelGroove)";
            } else if (ev->type == SND_SEQ_EVENT_STOP) {
                m_hw_seq_running = false;
                m_rx_clock_active = false;
                m_rx_clock_ts.clear();
                if (app.is_playing) {
                    app.set_playing(false);
                    app.panic_stop_all_voices(false);
                }
                last_action = "BeatStep STOP";
            } else if (ev->type == SND_SEQ_EVENT_CLOCK) {
                const bool has_real_ts = ((ev->flags & SND_SEQ_TIME_STAMP_MASK) == SND_SEQ_TIME_STAMP_REAL);
                const double ts_sec = has_real_ts
                    ? (static_cast<double>(ev->time.time.tv_sec) + static_cast<double>(ev->time.time.tv_nsec) * 1e-9)
                    : std::chrono::duration<double>(now.time_since_epoch()).count();
                handle_rx_midi_clock(app, ts_sec, now);
            } else if (ev->type == SND_SEQ_EVENT_NOTEON) {
                const int midi_ch = static_cast<int>(ev->data.note.channel);
                const int note = ev->data.note.note;
                const int vel = ev->data.note.velocity;
                // Notes 100..115 are our dedicated RED CNTRL Live Pads (NEVER collide with BLUE SEQ notes 12..96!)
                int pad = -1;
                if (note >= 100 && note < 116) {
                    pad = note - 100;
                } else if (note >= 36 && note < 52 && !m_hw_seq_running && !m_tx_clock_running) {
                    // Fallback if user manually recalled Vanilla Slot 1 while SEQ is stopped
                    pad = note - 36;
                } else {
                    // Swallow BeatStep internal SEQ playback notes so AethelGroove stays 100% Single Audio Engine!
                    continue;
                }
                if (profile == HwLabProfile::FullDesk16) {
                    adopt_hw_channel_from_midi(app, midi_ch, now);
                }
                if (vel > 0) handle_pad_press(app, pad, vel / 127.0f, now);
                else handle_pad_release(app, pad, now);
            } else if (ev->type == SND_SEQ_EVENT_NOTEOFF) {
                const int note = ev->data.note.note;
                int pad = -1;
                if (note >= 100 && note < 116) {
                    pad = note - 100;
                } else if (note >= 36 && note < 52 && !m_hw_seq_running && !m_tx_clock_running) {
                    pad = note - 36;
                } else {
                    continue;
                }
                handle_pad_release(app, pad, now);
            } else if (ev->type == SND_SEQ_EVENT_CONTROLLER) {
                const int midi_ch = static_cast<int>(ev->data.control.channel);
                const int cc = ev->data.control.param;
                const int val = ev->data.control.value;
                if (profile == HwLabProfile::FullDesk16 && cc != 115 && cc != 116 && cc != 117 && cc != 118) {
                    adopt_hw_channel_from_midi(app, midi_ch, now);
                }
                handle_cc(app, cc, val, now);
            } else if (ev->type == SND_SEQ_EVENT_SYSEX) {
                const auto* bytes = static_cast<const uint8_t*>(ev->data.ext.ptr);
                const unsigned len = ev->data.ext.len;
                // 1. Arturia BeatStep SysEx parameter reply: F0 00 20 6B 7F 42 02 00 [param] [ctrl] [val] F7
                if (len >= 12 &&
                    bytes[0] == 0xF0 && bytes[1] == 0x00 && bytes[2] == 0x20 &&
                    bytes[3] == 0x6B && bytes[4] == 0x7F && bytes[5] == 0x42 &&
                    bytes[6] == 0x02 && bytes[7] == 0x00) {
                    handle_arturia_sysex_reply(app, bytes[8], bytes[9], bytes[10], now);
                }
                // 2. Also honor MMC Play (02) / Stop (01) just in case user recalled a factory slot!
                else if (len >= 6 && bytes[0] == 0xF0 && bytes[1] == 0x7F && bytes[3] == 0x06) {
                    if (bytes[4] == 0x02) { app.set_playing(!app.is_playing); last_action = app.is_playing ? "PLAY" : "PAUSE"; }
                    else if (bytes[4] == 0x01) { app.set_playing(false); app.panic_stop_all_voices(false); last_action = "STOP"; }
                }
            } else if (ev->type == SND_SEQ_EVENT_PORT_UNSUBSCRIBED || ev->type == SND_SEQ_EVENT_CLIENT_EXIT) {
                disconnect();
                return;
            }
        }
#endif

        // Auto-follow F4 MIXER tab for the dedicated 2-Bus Mastering Encoder Page
        // (and allow instant manual override anytime by tapping STOP on BeatStep!)
        if (app.view != m_last_view) {
            m_last_view = app.view;
            if (profile == HwLabProfile::FullDesk16) {
                two_bus_encoder_page = (app.view == Perspective::Mixer);
            }
        }

        // Hold STOP (>= 450 ms) in RED CNTRL mode = Audio Panic + Stop
        if (m_stop_btn_down && !m_stop_panic_fired) {
            const double held_ms = std::chrono::duration<double, std::milli>(now - m_stop_btn_at).count();
            if (held_ms >= 450.0) {
                m_stop_panic_fired = true;
                app.set_playing(false);
                app.panic_stop_all_voices(false);
                last_action = "STOP (Hold) -> Audio Panic / All Notes Off";
                app.status_banner = last_action;
            }
        }

        sync_midi_clock_tx(app, now);
        if (profile == HwLabProfile::FullDesk16) {
            tick_pending_page_tap(app, now);
            sync_seq_and_channel_bidirectional(app, now);
        }
        sync_leds(app);
        drain_tx_queue(now);
    }

    // Trigger simulated pad/dial events directly from the on-screen HW LAB HUD too!
    void sim_pad_click(GrooveApp& app, int pad) {
        const auto now = std::chrono::steady_clock::now();
        handle_pad_press(app, pad, 0.9f, now);
        handle_pad_release(app, pad, now + std::chrono::milliseconds(50));
    }

    void sim_dial_delta(GrooveApp& app, int delta) {
        apply_big_dial(app, delta);
    }

    void sim_enc_delta(GrooveApp& app, int enc_idx, int delta) {
        apply_encoder(app, enc_idx, delta);
    }

    // Compact dark Hardware Simulator HUD Strip (shows exact 4-Softkey Display Coupling!)
    void render_hw_lab_panel(GrooveApp& app) {
        if (!show_panel) return;
        const float sh = app.sm_btn_h();

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.11f, 0.13f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.94f, 0.96f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.28f, 0.32f, 0.38f, 1.0f));
        ImGui::BeginChild("##HwLabStrip", ImVec2(0.0f, app.sc(108.0f)), true);

        // Header row: Connection status + 4 Hardware Prototype Profile Switches!
        if (m_connected) {
            ImGui::TextColored(ImVec4(0.32f, 0.94f, 0.50f, 1.0f), "● %s", device_name.c_str());
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.25f, 1.0f), "○ %s", device_name.c_str());
        }
        ImGui::SameLine(0.0f, app.sc(10.0f));
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
            const bool active = (static_cast<int>(profile) == i);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.92f, 0.95f));
            }
            if (ImGui::Button(hw_profile_name(static_cast<HwLabProfile>(i)), ImVec2(0.0f, sh))) {
                profile = static_cast<HwLabProfile>(i);
                m_last_led.fill(0xFF);
                last_action = std::string("Profile -> ") + hw_profile_name(profile);
            }
            if (active) ImGui::PopStyleColor();
        }
        ImGui::SameLine(0.0f, app.sc(10.0f));
        if (ImGui::Button(m_connected ? "Sync Rel#1" : "Reconnect", ImVec2(0.0f, sh))) {
            if (m_connected) configure_beatstep_ram(true);
            else connect(true);
        }
        if (m_connected) {
            ImGui::SameLine(0.0f, app.sc(4.0f));
            if (ImGui::Button("Flash P1-16", ImVec2(0.0f, sh))) {
                flash_recall_pattern_slots(app);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("One-time flash (~3s): keeps Slot 1 100%% Vanilla for other DAWs\nand tags Slots 1-16 so RECALL + Pad 1-16 switches Patterns P1-P16!");
            }
        }
        if (profile == HwLabProfile::FullDesk16) {
            ImGui::SameLine(0.0f, app.sc(6.0f));
            if (two_bus_encoder_page) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.08f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(two_bus_encoder_page ? "ENC: 2-BUS" : "ENC: TRACK", ImVec2(0.0f, sh))) {
                two_bus_encoder_page = !two_bus_encoder_page;
                last_action = two_bus_encoder_page
                    ? "2-BUS Encoder Page ACTIVE (K1-16 Mastering | BigDial = Morph A..D)"
                    : "TRACK Encoder Page ACTIVE (K1-4 Sound | K5-8 WASM | K9-16 Mix)";
            }
            if (two_bus_encoder_page) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Auto-switches on F4 MIXER tab, or tap BeatStep STOP anytime to toggle 2-Bus Page!\n(Hold STOP > 0.5s = Audio Panic | PLAY = Play/Stop)");
            }
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        ImGui::TextColored(ImVec4(0.65f, 0.72f, 0.80f, 1.0f), "| %s", last_action.c_str());

        ImGui::Separator();

        // Body row: Profile-specific Live Hardware Screen Simulation!
        auto& ch = app.channels[app.selected_ch];
        const std::string ch_nm = app.channel_display_name(app.selected_ch, true, false, 16);

        if (profile == HwLabProfile::AethelOne1Dial) {
            // Live Aethel One 2.8" Display-Coupled 4-Softkey HUD + Hero Dial!
            const char* mode_lbls[4] = {"1:SEQ", "2:SND", "3:FX", "4:TRK"};
            const ImVec4 mode_cols[4] = {
                ImVec4(0.92f, 0.94f, 0.96f, 1.0f),
                ImVec4(0.32f, 0.85f, 0.96f, 1.0f),
                ImVec4(0.95f, 0.45f, 0.78f, 1.0f),
                ImVec4(0.96f, 0.82f, 0.30f, 1.0f),
            };
            ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.65f, 1.0f),
                               "AETHEL ONE HUD  [%s · Step %02d]  DIAL: %s (%d%%)",
                               ch_nm.c_str(), app.selected_step + 1, last_dial_label.c_str(), last_dial_param_pct);
            ImGui::SameLine(0.0f, app.sc(12.0f));
            if (ImGui::SmallButton("Dial -")) sim_dial_delta(app, -1);
            ImGui::SameLine(0.0f, app.sc(3.0f));
            if (ImGui::SmallButton("Dial +")) sim_dial_delta(app, +1);

            for (int m = 0; m < 4; ++m) {
                if (m > 0) ImGui::SameLine(0.0f, app.sc(5.0f));
                const bool is_cur = (one_mode == m);
                ImGui::PushStyleColor(ImGuiCol_Button, is_cur
                    ? ImVec4(mode_cols[m].x * 0.42f, mode_cols[m].y * 0.42f, mode_cols[m].z * 0.42f, 1.0f)
                    : ImVec4(0.16f, 0.18f, 0.22f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, mode_cols[m]);
                if (ImGui::Button(mode_lbls[m], ImVec2(app.sc(92.0f), app.sc(26.0f)))) {
                    sim_pad_click(app, m);
                }
                ImGui::PopStyleColor(2);
            }
            ImGui::SameLine(0.0f, app.sc(16.0f));
            const char* thumb_lbls[4] = {"9: <", "10: >", "11: ACT", "12: SHIFT"};
            for (int t = 0; t < 4; ++t) {
                if (t > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
                if (ImGui::Button(thumb_lbls[t], ImVec2(app.sc(74.0f), app.sc(26.0f)))) {
                    sim_pad_click(app, 8 + t);
                }
            }
        } else if (profile == HwLabProfile::ThreeKnobArrows || profile == HwLabProfile::FourKnobPocket) {
            const int n_knobs = (profile == HwLabProfile::ThreeKnobArrows) ? 3 : 4;
            const char* bank_nm = (pocket_knob_bank == 0) ? "SOUND" : (pocket_knob_bank == 1) ? "WASM FX" : "MIX";
            ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.65f, 1.0f),
                               "%d-KNOB LAB  [%s · Steps %d-%d · Bank: %s]   (Pads 1-8=Steps | Pad 9=Page | Pad 10=Bank | Pad 11=Mute | Pad 12=Hold P-Lock)",
                               n_knobs, ch_nm.c_str(), pocket_step_page * 8 + 1, pocket_step_page * 8 + 8, bank_nm);
            for (int k = 0; k < n_knobs; ++k) {
                if (k > 0) ImGui::SameLine(0.0f, app.sc(10.0f));
                char klbl[48];
                format_knob_label(app, pocket_knob_bank, k, klbl, sizeof(klbl));
                ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.80f, 1.0f), "[K%d] %s", k + 1, klbl);
            }
        } else {
            // FULL DESK 16 Native BeatStep Faceplate Telemetry
            auto& pat = ch.seq->pattern(app.active_pattern);
            const char* dnames[4] = {"FWD", "REV", "ALT", "RND"};
            const char* d_str = dnames[std::clamp(static_cast<int>(pat.direction), 0, 3)];
            const char* r_str = (pat.subdivision == audio_core::sequencer::StepSubdivision::Quarter) ? "1/4"
                              : (pat.subdivision == audio_core::sequencer::StepSubdivision::Eighth) ? "1/8"
                              : (pat.subdivision == audio_core::sequencer::StepSubdivision::ThirtySecond) ? "1/32"
                              : "1/16";
            const char* clk_str = m_rx_clock_active ? "CLK IN (BeatStep Master)"
                                : m_tx_clock_running ? "CLK OUT (EXT SYNC Master)"
                                : "CLK IDLE";
            const char* scl_str = (app.scale_type > 0) ? kScaleNames[app.scale_type] : "Chrom";
            const int n_pgs = app.active_track_num_pages(app.selected_ch);
            if (two_bus_encoder_page) {
                const int mz = std::clamp(static_cast<int>(std::lround(app.two_bus_morph * 3.0f)), 0, 3);
                ImGui::TextColored(ImVec4(0.98f, 0.66f, 0.28f, 1.0f),
                                   "2-BUS PAGE  [BigDial: Morph %.0f%% (%c:%s) | Console: %s %.0f%% | Comp: %s %.0f%% (%.1fdB) | Soft: %.0f%% | %s (SHIFT+STOP=A/B)]",
                                   app.two_bus_morph * 100.0f, 'A' + mz, app.two_bus_snaps[mz].name.c_str(),
                                   console_type_short_name(app.console_type), app.console_depth * 100.0f,
                                   comp_mode_short_name(app.master_chain->comp_mode()),
                                   app.master_chain->comp_amount() * 100.0f,
                                   app.master_chain->comp_gr_db(),
                                   app.master_chain->clip_softness() * 100.0f,
                                   app.master_chain->chain_bypass() ? "BYPASSED" : "ACTIVE");
                ImGui::TextColored(ImVec4(0.84f, 0.87f, 0.92f, 1.0f),
                                   "K1:Console K2:BassMono K3:Width K4:BaxB K5:BaxT K6:Tube K7:Sinew K8:Trafo  |  K9:SC-HPF K10:Comp K11:Spd K12:Mix K13:Drv K14:ClipSoft K15:Trim K16:Vol");
            } else {
                ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.65f, 1.0f),
                                   "BEATSTEP  [P%d · CH%d %s | %s %s | %s %s %ust (Pg %d/%d) | Swg %.0f%% | G%d%% | %s]",
                                   app.active_pattern + 1, app.selected_ch + 1, ch_nm.c_str(),
                                   kRootNames[app.scale_root], scl_str, d_str, r_str, pat.num_steps,
                                   app.seq_page + 1, n_pgs, app.swing * 100.0f,
                                   static_cast<int>(std::lround(pat.gate * 100.0f)), clk_str);
                ImGui::TextColored(ImVec4(0.80f, 0.84f, 0.90f, 1.0f),
                                   "BigDial: Cutoff (Hold Pad=Oct/Tune) | Tap STOP: 2-Bus Page | Tap SHIFT/CHAN: Page </> | RECALL+Pad: P1-P16");
            }
        }

        ImGui::EndChild();
        ImGui::PopStyleColor(3);
    }

private:
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
    snd_seq_t* m_seq{nullptr};
    int m_ts_queue{-1};
#endif
    int m_local_port{-1};
    int m_remote_client{-1};
    int m_remote_port{-1};
    bool m_connected{false};
    bool m_tried_initial{false};
    std::chrono::steady_clock::time_point m_last_probe{};
    std::array<uint8_t, 16> m_last_led{};

    // Bidirectional 24-PPQN MIDI Clock Sync (BeatStep Master <-> AethelGroove Master for EXT SYNC)
    bool m_rx_clock_active{false};
    std::chrono::steady_clock::time_point m_rx_clock_last_at{};
    std::deque<double> m_rx_clock_ts{};
    bool m_tx_clock_running{false};
    int64_t m_tx_clock_last_tick{-1};

    // Quadrature contact-bounce filter + virtual detent accumulator for smooth/aged BeatStep Big Dial!
    int m_dial_dir{0};
    int m_dial_opp_streak{0};
    int m_dial_accum{0};
    std::chrono::steady_clock::time_point m_dial_last_at{};

    // Same lightweight bounce filter + discrete detent accumulator for the 16 small encoders
    std::array<int, 16> m_enc_dir{};
    std::array<int, 16> m_enc_opp_streak{};
    std::array<int, 16> m_enc_detent{};
    std::array<std::chrono::steady_clock::time_point, 16> m_enc_last_at{};

    // STOP button tap-vs-hold tracker (Short tap = 2-Bus Page Toggle | Hold >= 450ms = Audio Panic)
    Perspective m_last_view{Perspective::FlRack};
    bool m_stop_btn_down{false};
    bool m_stop_panic_fired{false};
    std::chrono::steady_clock::time_point m_stop_btn_at{};
    uint8_t m_last_stop_led{0xFF};

    // Bidirectional BeatStep CHAN (Track Select) + BLUE SEQ (Step On/Off & Pitch) + RED CNTRL (Live Notes)
    struct SysexMsg {
        uint8_t data[12]{};
        uint8_t len{0};
    };
    std::deque<SysexMsg> m_tx_queue{};
    std::chrono::steady_clock::time_point m_last_tx_at{};
    std::chrono::steady_clock::time_point m_seq_write_guard_until{};
    std::array<bool, 16> m_seq_step_on{};
    std::array<int, 16> m_seq_step_midi{};
    std::array<bool, 16> m_seq_step_custom_pitch{};
    int m_hw_ctrl_ch{-1};
    int m_hw_seq_ch{-1};
    int m_synced_ch{-1};
    int m_synced_pat{-1};
    int m_synced_page{-1};
    int m_synced_slot_tag{-1};
    int m_synced_len{-1};
    int m_synced_aethel_root{-1};
    int m_synced_hw_root{-1};
    int m_synced_aethel_scale{-1};
    int m_synced_hw_scale{-1};
    int m_synced_dir{-1};
    int m_synced_subdivision{-1};
    int m_synced_hw_rate{-1};
    int m_synced_hw_swing{-1};
    int m_synced_hw_gate{-1};
    bool m_seq_synced_once{false};
    bool m_hw_seq_running{false};
    int m_poll_cursor{0};
    int m_live_held_pad{-1};
    int m_live_rec_on_step{-1};

    // Tap-alone SHIFT (0x5E -> CC 115) = Page < and CHAN (0x5F -> CC 116) = Page >
    bool m_shift_btn_down{false};
    bool m_chan_btn_down{false};
    bool m_mod_btn_used_combo{false};
    std::chrono::steady_clock::time_point m_shift_btn_at{};
    std::chrono::steady_clock::time_point m_chan_btn_at{};
    int m_pending_page_delta{0};
    std::chrono::steady_clock::time_point m_pending_page_at{};

    void cancel_pending_page_tap() noexcept {
        m_mod_btn_used_combo = true;
        m_pending_page_delta = 0;
    }

    void tick_pending_page_tap(GrooveApp& app, std::chrono::steady_clock::time_point now) {
        if (m_pending_page_delta == 0) return;
        if (now < m_pending_page_at) return;
        const int delta = m_pending_page_delta;
        m_pending_page_delta = 0;
        app.clamp_seq_page();
        const int n_pg = app.active_track_num_pages(app.selected_ch);
        if (n_pg > 1) {
            app.seq_page = (app.seq_page + delta + n_pg) % n_pg;
            const int trk_len = app.active_track_steps(app.selected_ch);
            app.selected_step = std::clamp(app.seq_page * 16 + (app.selected_step % 16), 0, trk_len - 1);
            app.tracker_row = app.selected_step;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%s -> Page %d/%d (Steps %d-%d)",
                          (delta < 0) ? "SHIFT <" : "CHAN >",
                          app.seq_page + 1, n_pg,
                          app.seq_page * 16 + 1, std::min(trk_len, (app.seq_page + 1) * 16));
            last_action = buf;
            app.status_banner = buf;
        } else {
            last_action = (delta < 0) ? "SHIFT Tap (Page 1/1 — Zoom 1/32 for 2 Pages)"
                                      : "CHAN Tap (Page 1/1 — Zoom 1/32 for 2 Pages)";
        }
    }

    // ------------------------------------------------------------------------
    // Native BeatStep Faceplate <-> AethelGroove Mapping Helpers
    // ------------------------------------------------------------------------
    // BeatStep SHIFT + Pad 1..8 (0x50 03): 0=CHROM, 1=MAJ, 2=MIN, 3=DOR, 4=MIX, 5=H MIN, 6=BLUES, 7=USER(PentMin)
    static int hw_scale_to_aethel(uint8_t hw) noexcept {
        switch (hw & 0x07u) {
            case 0: return 0;  // CHROM -> Off (Chrom)
            case 1: return 2;  // MAJ   -> Major
            case 2: return 1;  // MIN   -> Minor
            case 3: return 3;  // DOR   -> Dorian
            case 4: return 10; // MIX   -> Mixolydian
            case 5: return 7;  // H MIN -> Harm Min
            case 6: return 8;  // BLUES -> Blues
            case 7: return 5;  // USER  -> Pent Min
        }
        return 0;
    }

    static uint8_t aethel_scale_to_hw(int scale_type) noexcept {
        switch (scale_type) {
            case 0:  return 0; // Off (Chrom) -> CHROM
            case 2:  return 1; // Major       -> MAJ
            case 1:  return 2; // Minor       -> MIN
            case 3:  return 3; // Dorian      -> DOR
            case 10: return 4; // Mixolydian  -> MIX
            case 7:  return 5; // Harm Min    -> H MIN
            case 8:  return 6; // Blues       -> BLUES
            case 5:  return 7; // Pent Min    -> USER
            default: return 0; // Extra Aethel scales -> CHROM on BeatStep so encoders never fight!
        }
    }

    // BeatStep SHIFT + Pad 13..16 (0x50 05): 0=1/4, 1=1/8, 2=1/16, 3=1/32
    static audio_core::sequencer::StepSubdivision hw_rate_to_subdivision(uint8_t hw) noexcept {
        switch (hw & 0x03u) {
            case 0: return audio_core::sequencer::StepSubdivision::Quarter;
            case 1: return audio_core::sequencer::StepSubdivision::Eighth;
            case 2: return audio_core::sequencer::StepSubdivision::Sixteenth;
            case 3: return audio_core::sequencer::StepSubdivision::ThirtySecond;
        }
        return audio_core::sequencer::StepSubdivision::Sixteenth;
    }

    static uint8_t subdivision_to_hw_rate(audio_core::sequencer::StepSubdivision sub) noexcept {
        switch (sub) {
            case audio_core::sequencer::StepSubdivision::Quarter:      return 0;
            case audio_core::sequencer::StepSubdivision::Eighth:       return 1;
            case audio_core::sequencer::StepSubdivision::Sixteenth:    return 2;
            case audio_core::sequencer::StepSubdivision::ThirtySecond: return 3;
            default: return 2;
        }
    }

    // BeatStep Swing (0x50 07): 0x32 (50% straight) .. 0x4B (75% max) <-> AethelGroove swing [0.0 .. 0.75]
    static uint8_t aethel_swing_to_hw(float sw) noexcept {
        const float norm = std::clamp(sw, 0.0f, 0.75f) / 0.75f;
        return static_cast<uint8_t>(std::clamp(50 + static_cast<int>(std::lround(norm * 25.0f)), 50, 75));
    }

    static float hw_swing_to_aethel(uint8_t hw) noexcept {
        const int clamped = std::clamp(static_cast<int>(hw), 50, 75);
        return std::clamp((static_cast<float>(clamped - 50) / 25.0f) * 0.75f, 0.0f, 0.75f);
    }

    // BeatStep Gate (0x50 08): 0x05..0x63 (5%..99%) <-> Pattern::gate [0.05 .. 1.0] (>=98% = Full/Legato)
    static uint8_t aethel_gate_to_hw(float g) noexcept {
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(std::clamp(g, 0.05f, 1.0f) * 99.0f)), 5, 99));
    }

    static float hw_gate_to_aethel(uint8_t hw) noexcept {
        const int clamped = std::clamp(static_cast<int>(hw), 5, 99);
        return (clamped >= 98) ? 1.0f : std::clamp(static_cast<float>(clamped) / 99.0f, 0.05f, 0.98f);
    }

    // ------------------------------------------------------------------------
    // Bidirectional 24-PPQN MIDI Clock (BeatStep Master <-> EXT SYNC Master)
    // ------------------------------------------------------------------------
    void send_realtime_byte(int ev_type) {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq || !m_connected) return;
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        ev.type = static_cast<snd_seq_event_type_t>(ev_type);
        snd_seq_ev_set_source(&ev, m_local_port);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_event_output(m_seq, &ev);
#else
        (void)ev_type;
#endif
    }

    void handle_rx_midi_clock(GrooveApp& app, double ts_sec, std::chrono::steady_clock::time_point now) {
        m_rx_clock_active = true;
        m_rx_clock_last_at = now;
        if (!m_rx_clock_ts.empty()) {
            const double dt = ts_sec - m_rx_clock_ts.back();
            if (dt <= 0.002 || dt > 0.20) {
                m_rx_clock_ts.clear();
            }
        }
        m_rx_clock_ts.push_back(ts_sec);
        while (m_rx_clock_ts.size() > 25) m_rx_clock_ts.pop_front();

        if (m_rx_clock_ts.size() < 7) return;
        const size_t n = m_rx_clock_ts.size();
        const double fast_span = ts_sec - m_rx_clock_ts[n - 7];
        const double full_span = ts_sec - m_rx_clock_ts.front();
        if (fast_span <= 0.01 || full_span <= 0.01) return;

        const double fast_bpm = (60.0 * 6.0) / (24.0 * fast_span);
        const double full_bpm = (60.0 * static_cast<double>(n - 1)) / (24.0 * full_span);
        double est_bpm = full_bpm;
        if (std::abs(fast_bpm - full_bpm) > 2.2) {
            // BeatStep Big Dial / Tempo is actively moving -> respond within ~120 ms!
            while (m_rx_clock_ts.size() > 7) m_rx_clock_ts.pop_front();
            est_bpm = fast_bpm;
        }
        const float target_bpm = static_cast<float>(std::round(std::clamp(est_bpm, 40.0, 240.0) * 10.0) * 0.1);
        if (std::abs(target_bpm - app.bpm) >= 0.25f) {
            app.bpm = target_bpm;
            app.mixer.clock().set_bpm(app.bpm);
            char buf[48];
            std::snprintf(buf, sizeof(buf), "BeatStep Tempo -> %.1f BPM", app.bpm);
            last_action = buf;
        }
    }

    void sync_midi_clock_tx(GrooveApp& app, std::chrono::steady_clock::time_point now) {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_connected || !m_seq) return;
        // Release BeatStep-Master lock if incoming 0xF8 pulses stopped (> 350 ms idle)
        if (m_rx_clock_active && std::chrono::duration<double, std::milli>(now - m_rx_clock_last_at).count() > 350.0) {
            m_rx_clock_active = false;
            m_rx_clock_ts.clear();
        }
        // Never send clock back while BeatStep is Clock Master (prevents MIDI clock feedback loops!)
        if (m_rx_clock_active) {
            m_tx_clock_running = false;
            m_tx_clock_last_tick = -1;
            return;
        }

        if (app.is_playing) {
            const double spb = std::max(1.0, app.mixer.clock().samples_per_beat());
            const uint64_t pos = app.mixer.clock().sample_position();
            const int64_t cur_tick = static_cast<int64_t>(std::floor((static_cast<double>(pos) / spb) * 24.0));
            bool sent = false;
            if (!m_tx_clock_running) {
                send_realtime_byte(SND_SEQ_EVENT_START);
                send_realtime_byte(SND_SEQ_EVENT_CLOCK);
                m_tx_clock_running = true;
                m_tx_clock_last_tick = cur_tick;
                sent = true;
            } else {
                if (cur_tick < m_tx_clock_last_tick || (cur_tick - m_tx_clock_last_tick) > 6) {
                    m_tx_clock_last_tick = cur_tick - 1;
                }
                int burst = 0;
                while (m_tx_clock_last_tick < cur_tick && burst < 4) {
                    send_realtime_byte(SND_SEQ_EVENT_CLOCK);
                    ++m_tx_clock_last_tick;
                    ++burst;
                    sent = true;
                }
            }
            if (sent) flush_midi();
        } else if (m_tx_clock_running) {
            send_realtime_byte(SND_SEQ_EVENT_STOP);
            flush_midi();
            m_tx_clock_running = false;
            m_tx_clock_last_tick = -1;
        }
#else
        (void)app; (void)now;
#endif
    }

    void enqueue_arturia_write(uint8_t param, uint8_t ctrl, uint8_t val) {
        SysexMsg m{};
        const uint8_t raw[12] = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x02, 0x00, param, ctrl, val, 0xF7};
        std::memcpy(m.data, raw, 12);
        m.len = 12;
        m_tx_queue.push_back(m);
    }

    void enqueue_arturia_read(uint8_t param, uint8_t ctrl) {
        SysexMsg m{};
        const uint8_t raw[11] = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x01, 0x00, param, ctrl, 0xF7};
        std::memcpy(m.data, raw, 11);
        m.len = 11;
        m_tx_queue.push_back(m);
    }

    void drain_tx_queue(std::chrono::steady_clock::time_point now) {
        if (!m_connected || m_tx_queue.empty()) return;
        const double dt_ms = std::chrono::duration<double, std::milli>(now - m_last_tx_at).count();
        if (dt_ms < 6.0) return;
        // Strictly 1 paced SysEx packet per tick (>= 6 ms apart) so BeatStep USB MCU never drops a byte!
        const auto msg = m_tx_queue.front();
        m_tx_queue.pop_front();
        send_sysex_raw(msg.data, msg.len);
        flush_midi();
        m_last_tx_at = now;
        // Keep read-reply write guard alive for 220 ms AFTER every actual WRITE packet leaves USB!
        if (msg.len >= 7 && msg.data[6] == 0x02) {
            set_write_guard(now, 220);
        }
    }

    void set_write_guard(std::chrono::steady_clock::time_point now, int ms = 220) {
        const auto target = now + std::chrono::milliseconds(ms);
        if (target > m_seq_write_guard_until) m_seq_write_guard_until = target;
    }

    void select_track_from_hw(GrooveApp& app, int target_ch, bool mirror_ctrl_ch, bool mirror_seq_ch,
                              std::chrono::steady_clock::time_point now) {
        if (app.num_channels <= 0) return;
        const int clamped = std::clamp(target_ch, 0, app.num_channels - 1);
        if (clamped != app.selected_ch) {
            app.selected_ch = clamped;
            app.tracker_ch = clamped;
            last_action = "CHAN -> CH" + std::to_string(clamped + 1) + " " +
                          app.channel_display_name(clamped, true, false, 16);
        }
        m_synced_ch = clamped;
        const uint8_t ch_b = static_cast<uint8_t>(clamped);
        if (mirror_ctrl_ch && m_hw_ctrl_ch != clamped) {
            m_hw_ctrl_ch = clamped;
            enqueue_arturia_write(0x40, 0x06, ch_b);
            set_write_guard(now, 240);
        }
        if (mirror_seq_ch && m_hw_seq_ch != clamped) {
            m_hw_seq_ch = clamped;
            enqueue_arturia_write(0x50, 0x01, ch_b);
            set_write_guard(now, 240);
        }
        push_active_pattern_to_beatstep_seq(app, true, now);
    }

    void adopt_hw_channel_from_midi(GrooveApp& app, int midi_ch, std::chrono::steady_clock::time_point now) {
        if (midi_ch < 0 || midi_ch >= 16) return;
        if (now < m_seq_write_guard_until) return;
        if (m_hw_ctrl_ch == midi_ch) return;
        m_hw_ctrl_ch = midi_ch;
        select_track_from_hw(app, midi_ch, false, true, now);
    }

    void push_active_pattern_to_beatstep_seq(GrooveApp& app, bool force_all,
                                             std::chrono::steady_clock::time_point now) {
        if (!m_connected || app.num_channels <= 0) return;
        app.clamp_seq_page();
        auto& ch = app.channels[app.selected_ch];
        auto& pat = ch.seq->pattern(app.active_pattern);
        const int total_steps = std::clamp(static_cast<int>(pat.num_steps), 1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
        const int page_base = app.seq_page * 16;
        const int seq_len = std::clamp(total_steps - page_base, 1, 16);
        const int cur_oct_hw = std::clamp((app.tracker_octave + 1) * 12, 24, 84);
        const uint8_t hw_root = static_cast<uint8_t>(cur_oct_hw);
        const uint8_t hw_scale = aethel_scale_to_hw(app.scale_type);
        const int cur_dir = std::clamp(static_cast<int>(pat.direction), 0, 3);
        const int cur_sub = static_cast<int>(pat.subdivision);
        const uint8_t hw_rate = subdivision_to_hw_rate(pat.subdivision);
        const uint8_t hw_swing = aethel_swing_to_hw(app.swing);
        const uint8_t hw_gate = aethel_gate_to_hw(pat.gate);
        const int desired_tag = std::clamp(app.active_pattern, 0, 15);
        bool pushed = false;

        // Keep volatile RAM Pattern Slot Tag (0x04 0x59) aligned to active pattern so RECALL + Pad 1..16 is detected cleanly!
        if (force_all || !m_seq_synced_once || desired_tag != m_synced_slot_tag) {
            enqueue_arturia_write(0x04, 0x59, static_cast<uint8_t>(desired_tag));
            m_synced_slot_tag = desired_tag;
            pushed = true;
        }

        // Global & Per-Track Sequencer Faceplate Parameters (0x50 02..08)
        if (force_all || !m_seq_synced_once || app.tracker_octave != m_synced_aethel_root) {
            enqueue_arturia_write(0x50, 0x02, hw_root);
            m_synced_aethel_root = app.tracker_octave;
            m_synced_hw_root = hw_root;
            pushed = true;
        }
        if (force_all || !m_seq_synced_once || app.scale_type != m_synced_aethel_scale) {
            enqueue_arturia_write(0x50, 0x03, hw_scale);
            m_synced_aethel_scale = app.scale_type;
            m_synced_hw_scale = hw_scale;
            pushed = true;
        }
        if (force_all || !m_seq_synced_once || cur_dir != m_synced_dir) {
            enqueue_arturia_write(0x50, 0x04, static_cast<uint8_t>(cur_dir));
            m_synced_dir = cur_dir;
            pushed = true;
        }
        if (force_all || !m_seq_synced_once || cur_sub != m_synced_subdivision) {
            enqueue_arturia_write(0x50, 0x05, hw_rate);
            m_synced_subdivision = cur_sub;
            m_synced_hw_rate = hw_rate;
            pushed = true;
        }
        if (force_all || !m_seq_synced_once || seq_len != m_synced_len) {
            enqueue_arturia_write(0x50, 0x06, static_cast<uint8_t>(seq_len));
            m_synced_len = seq_len;
            pushed = true;
        }
        if (force_all || !m_seq_synced_once || static_cast<int>(hw_swing) != m_synced_hw_swing) {
            enqueue_arturia_write(0x50, 0x07, hw_swing);
            m_synced_hw_swing = hw_swing;
            pushed = true;
        }
        if (force_all || !m_seq_synced_once || static_cast<int>(hw_gate) != m_synced_hw_gate) {
            enqueue_arturia_write(0x50, 0x08, hw_gate);
            m_synced_hw_gate = hw_gate;
            pushed = true;
        }

        // 16 Steps of Active Page (page_base + 0..15) -> BeatStep BLUE SEQ 0x53 & 0x52!
        if (force_all || !m_seq_synced_once || app.selected_ch != m_synced_ch ||
            app.active_pattern != m_synced_pat || app.seq_page != m_synced_page) {
            m_seq_step_custom_pitch.fill(false);
        }
        for (int i = 0; i < 16; ++i) {
            const int s_idx = page_base + i;
            const bool active = (i < seq_len) && (s_idx < total_steps) && pat.steps[s_idx].active;
            const int midi = (active && i < seq_len && s_idx < total_steps)
                ? std::clamp(pitch_ratio_to_midi(pat.steps[s_idx].pitch_ratio), 12, 96)
                : (force_all || !m_seq_synced_once ? app.effective_brush_midi() : m_seq_step_midi[i]);

            if (force_all || !m_seq_synced_once || active != m_seq_step_on[i]) {
                m_seq_step_on[i] = active;
                enqueue_arturia_write(0x53, static_cast<uint8_t>(i), active ? 0x7F : 0x00);
                pushed = true;
            }
            if (force_all || !m_seq_synced_once || midi != m_seq_step_midi[i]) {
                m_seq_step_midi[i] = midi;
                enqueue_arturia_write(0x52, static_cast<uint8_t>(i), static_cast<uint8_t>(midi));
                pushed = true;
            }
        }
        m_synced_ch = app.selected_ch;
        m_synced_pat = app.active_pattern;
        m_synced_page = app.seq_page;
        m_seq_synced_once = true;
        if (pushed) {
            // Guard long enough for the paced 1-pkt/frame TX queue + BeatStep MCU apply to settle cleanly!
            const int guard_ms = 240 + static_cast<int>(m_tx_queue.size()) * 22;
            set_write_guard(now, std::min(guard_ms, 2200));
        }
    }

    void sync_seq_and_channel_bidirectional(GrooveApp& app, std::chrono::steady_clock::time_point now) {
        if (!m_connected || app.num_channels <= 0) return;
        app.clamp_seq_page();

        // 1. Detect GUI-driven track/pattern/page/step changes -> push differentially to BeatStep!
        const bool ch_changed = (app.selected_ch != m_synced_ch);
        const bool pat_changed = (app.active_pattern != m_synced_pat);
        const bool page_changed = (app.seq_page != m_synced_page);
        if (!m_seq_synced_once || ch_changed || pat_changed || page_changed) {
            const uint8_t ch_b = static_cast<uint8_t>(std::clamp(app.selected_ch, 0, 15));
            if (ch_changed || !m_seq_synced_once) {
                m_hw_ctrl_ch = app.selected_ch;
                m_hw_seq_ch = app.selected_ch;
                enqueue_arturia_write(0x40, 0x06, ch_b);
                enqueue_arturia_write(0x50, 0x01, ch_b);
            }
            push_active_pattern_to_beatstep_seq(app, true, now);
            return;
        }

        // Check if user edited any faceplate parameter / step / note in AethelGroove's GUI -> differential push!
        push_active_pattern_to_beatstep_seq(app, false, now);

        // 2. When TX queue is idle & past write guard, gently poll BeatStep RECALL + CHAN + SHIFT + BLUE SEQ registers!
        if (!m_tx_queue.empty() || now < m_seq_write_guard_until) return;

        // 55-slot interleaved poll table:
        //   - RECALL Slot Tag (04 59) + CHAN (40 06, 50 01) checked 4x per sweep (~220 ms response!)
        //   - Pad 1 Note sentinel (03 70) checked 1x per sweep to detect Vanilla Slot 1 re-recall on P1!
        //   - SHIFT Scale/Mode/Rate (50 03/04/05) checked 2x per sweep (~450 ms response!)
        //   - Root/Len/Swing/Gate (50 02/06/07/08) + all 16 Step ON/OFF (53) + 16 Pitches (52) swept cleanly!
        static constexpr std::array<std::pair<uint8_t, uint8_t>, 55> kPollTable = {{
            {0x04, 0x59}, {0x40, 0x06}, {0x50, 0x01}, {0x50, 0x03}, {0x50, 0x04}, {0x50, 0x05},
            {0x53, 0x00}, {0x53, 0x01}, {0x53, 0x02}, {0x53, 0x03}, {0x52, 0x00}, {0x52, 0x01}, {0x52, 0x02}, {0x52, 0x03},
            {0x04, 0x59}, {0x40, 0x06}, {0x50, 0x01}, {0x50, 0x02}, {0x50, 0x06}, {0x50, 0x07}, {0x50, 0x08},
            {0x53, 0x04}, {0x53, 0x05}, {0x53, 0x06}, {0x53, 0x07}, {0x52, 0x04}, {0x52, 0x05}, {0x52, 0x06}, {0x52, 0x07},
            {0x04, 0x59}, {0x40, 0x06}, {0x50, 0x01}, {0x50, 0x03}, {0x50, 0x04}, {0x50, 0x05},
            {0x53, 0x08}, {0x53, 0x09}, {0x53, 0x0A}, {0x53, 0x0B}, {0x52, 0x08}, {0x52, 0x09}, {0x52, 0x0A}, {0x52, 0x0B},
            {0x04, 0x59}, {0x03, 0x70}, {0x40, 0x06}, {0x50, 0x01},
            {0x53, 0x0C}, {0x53, 0x0D}, {0x53, 0x0E}, {0x53, 0x0F}, {0x52, 0x0C}, {0x52, 0x0D}, {0x52, 0x0E}, {0x52, 0x0F}
        }};
        const auto [param, ctrl] = kPollTable[static_cast<size_t>(m_poll_cursor % static_cast<int>(kPollTable.size()))];
        m_poll_cursor = (m_poll_cursor + 1) % static_cast<int>(kPollTable.size());
        enqueue_arturia_read(param, ctrl);
    }

    void handle_arturia_sysex_reply(GrooveApp& app, uint8_t param, uint8_t ctrl, uint8_t val,
                                    std::chrono::steady_clock::time_point now) {
        if (profile != HwLabProfile::FullDesk16) return;
        if (!m_seq_synced_once || now < m_seq_write_guard_until) return;

        // 1. RECALL + Pad 1..16 detected via STOP Off-Value Pattern Tag (0x04 0x59)!
        if (param == 0x04 && ctrl == 0x59) {
            if (val < 16 && static_cast<int>(val) != m_synced_slot_tag) {
                const int target_pat = static_cast<int>(val);
                // Auto-expand num_patterns if user recalled P9..P16!
                while (app.num_patterns <= target_pat && app.num_patterns < kMaxPatterns) {
                    const int np = app.num_patterns++;
                    app.pattern_meta[np] = PatternMeta{};
                    for (int c = 0; c < kMaxChannels; ++c) {
                        app.channels[c].seq->pattern(np).clear();
                        app.channels[c].seq->pattern(np).num_steps = static_cast<uint32_t>(app.num_steps);
                        app.channels[c].seq->pattern(np).swing = app.swing;
                        app.channels[c].ode_lpg->clear_auto_pattern(np);
                    }
                }
                m_synced_slot_tag = target_pat;
                app.select_pattern(target_pat, !app.is_playing);
                app.clamp_seq_page();
                // If Vanilla Slot 1 (P1) was recalled, restore our volatile Relative/Momentary RAM overlay
                // (Slot 1 stays 100% untouched Vanilla in BeatStep flash for other DAWs!)
                if (target_pat == 0) {
                    enqueue_volatile_ram_overlay(relative_encoders);
                }
                push_active_pattern_to_beatstep_seq(app, true, now);
                last_action = "RECALL -> Pattern P" + std::to_string(target_pat + 1) +
                              (app.is_playing ? " (Bar-Queued)" : "");
                app.status_banner = last_action;
            }
            return;
        }
        // Sentinel: if user pressed RECALL + Pad 1 while ALREADY on P1, Vanilla Slot 1 reset Pad 1 Note to 36 ->
        // transparently restore volatile RAM overlay + active pattern without touching flash!
        if (param == 0x03 && ctrl == 0x70) {
            if (val != 100) {
                enqueue_volatile_ram_overlay(relative_encoders);
                push_active_pattern_to_beatstep_seq(app, true, now);
                last_action = "RECALL P1 (Vanilla Slot 1 -> RAM overlay refreshed)";
            }
            return;
        }

        // Global CNTRL Channel (40 06) changed via CHAN + Pad in RED mode!
        if (param == 0x40 && ctrl == 0x06) {
            const int hw_ch = static_cast<int>(val & 0x0F);
            if (hw_ch != m_hw_ctrl_ch) {
                cancel_pending_page_tap();
                m_hw_ctrl_ch = hw_ch;
                select_track_from_hw(app, hw_ch, false, true, now);
            }
            return;
        }
        // Global & Per-Track SEQ Registers (0x50 01..08)
        if (param == 0x50) {
            auto& ch = app.channels[app.selected_ch];
            auto& pat = ch.seq->pattern(app.active_pattern);

            if (ctrl == 0x01) { // SEQ MIDI Channel (CHAN + Pad in BLUE mode)
                const int hw_ch = static_cast<int>(val & 0x0F);
                if (hw_ch != m_hw_seq_ch) {
                    cancel_pending_page_tap();
                    m_hw_seq_ch = hw_ch;
                    select_track_from_hw(app, hw_ch, true, false, now);
                }
            } else if (ctrl == 0x02) { // BLUE SEQ SHIFT + Main Dial (TRANSPOSE): Clean Octave Transpose (+/-12 st, keeps Scale intact!)
                const int hw_tr = static_cast<int>(val);
                if (m_synced_hw_root >= 0 && hw_tr != m_synced_hw_root) {
                    cancel_pending_page_tap();
                    const int dir = (hw_tr > m_synced_hw_root) ? 1 : -1;
                    const int next_oct = std::clamp(app.tracker_octave + dir, 1, 6);
                    if (next_oct != app.tracker_octave) {
                        const int oct_delta = (next_oct - app.tracker_octave) * 12;
                        app.tracker_octave = next_oct;
                        app.set_brush_midi(app.brush_midi + oct_delta);
                        if (!app.is_playing) {
                            app.audition_channel(app.selected_ch, app.effective_brush_midi(), 0.85f, false);
                        }
                    }
                    const int centered_hw = std::clamp((app.tracker_octave + 1) * 12, 24, 84);
                    m_synced_aethel_root = app.tracker_octave;
                    m_synced_hw_root = centered_hw;
                    enqueue_arturia_write(0x50, 0x02, static_cast<uint8_t>(centered_hw));
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "SHIFT+Dial -> Octave %d (Brush %s)",
                                  app.tracker_octave, midi_to_note_name(app.effective_brush_midi()).c_str());
                    last_action = buf;
                    app.status_banner = buf;
                } else {
                    m_synced_hw_root = hw_tr;
                }
            } else if (ctrl == 0x03) { // SHIFT + Pad 1..8: SCALE!
                const int hw_sc = static_cast<int>(val & 0x07u);
                if (hw_sc != m_synced_hw_scale) {
                    cancel_pending_page_tap();
                    m_synced_hw_scale = hw_sc;
                    const int new_sc = hw_scale_to_aethel(static_cast<uint8_t>(hw_sc));
                    app.scale_type = new_sc;
                    m_synced_aethel_scale = new_sc;
                    last_action = std::string("BeatStep Scale -> ") + kRootNames[app.scale_root] + " " + kScaleNames[new_sc];
                }
            } else if (ctrl == 0x04) { // SHIFT + Pad 9..12: PLAY MODE (FWD / REV / ALT / RND)!
                const int hw_dir = std::clamp(static_cast<int>(val & 0x03u), 0, 3);
                if (hw_dir != m_synced_dir) {
                    cancel_pending_page_tap();
                    m_synced_dir = hw_dir;
                    pat.direction = static_cast<audio_core::sequencer::PlayDirection>(hw_dir);
                    const char* dnames[4] = {"FWD", "REV", "ALT", "RND"};
                    last_action = std::string("BeatStep Mode CH") + std::to_string(app.selected_ch + 1) + " -> " + dnames[hw_dir];
                }
            } else if (ctrl == 0x05) { // SHIFT + Pad 13..16: BAR-PRESERVING GRID ZOOM (1/4, 1/8, 1/16, 1/32)!
                const int hw_rt = std::clamp(static_cast<int>(val & 0x03u), 0, 3);
                if (hw_rt != m_synced_hw_rate) {
                    cancel_pending_page_tap();
                    m_synced_hw_rate = hw_rt;
                    const auto new_sub = hw_rate_to_subdivision(static_cast<uint8_t>(hw_rt));
                    app.zoom_track_grid(app.selected_ch, new_sub);
                    m_synced_subdivision = static_cast<int>(pat.subdivision);
                    push_active_pattern_to_beatstep_seq(app, true, now);
                    last_action = app.status_banner;
                }
            } else if (ctrl == 0x06) { // Pattern Length within active 16-step page
                const int hw_len = std::clamp(static_cast<int>(val), 1, 16);
                if (hw_len != m_synced_len) {
                    cancel_pending_page_tap();
                    m_synced_len = hw_len;
                    const int new_total = std::clamp(app.seq_page * 16 + hw_len, 1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
                    pat.num_steps = static_cast<uint32_t>(new_total);
                    app.clamp_seq_page();
                    last_action = "BeatStep Length CH" + std::to_string(app.selected_ch + 1) + " -> " + std::to_string(new_total) + " steps";
                }
            } else if (ctrl == 0x07) { // Swing (50%..75% -> 0x32..0x4B)
                const int hw_sw = std::clamp(static_cast<int>(val), 50, 75);
                if (hw_sw != m_synced_hw_swing) {
                    cancel_pending_page_tap();
                    m_synced_hw_swing = hw_sw;
                    app.swing = hw_swing_to_aethel(static_cast<uint8_t>(hw_sw));
                    app.sync_swing_meta();
                    last_action = "BeatStep Swing -> " + std::to_string(hw_sw) + "%";
                }
            } else if (ctrl == 0x08) { // Gate (5%..99%)
                const int hw_gt = std::clamp(static_cast<int>(val), 5, 99);
                if (hw_gt != m_synced_hw_gate) {
                    cancel_pending_page_tap();
                    m_synced_hw_gate = hw_gt;
                    pat.gate = hw_gate_to_aethel(static_cast<uint8_t>(hw_gt));
                    last_action = "BeatStep Gate CH" + std::to_string(app.selected_ch + 1) + " -> " + std::to_string(hw_gt) + "%";
                }
            }
            return;
        }
        // BLUE SEQ Pad toggled Step ON/OFF (0x53 00..0F) on Active Page (page_base + ctrl)!
        if (param == 0x53 && ctrl < 16) {
            const int local_idx = static_cast<int>(ctrl);
            const int step_idx = app.seq_page * 16 + local_idx;
            auto& ch = app.channels[app.selected_ch];
            auto& pat = ch.seq->pattern(app.active_pattern);
            if (step_idx >= static_cast<int>(pat.num_steps)) return;
            const bool hw_on = (val >= 0x40);
            if (hw_on != m_seq_step_on[local_idx]) {
                m_seq_step_on[local_idx] = hw_on;
                app.push_undo("BeatStep SEQ Step");
                app.selected_step = step_idx;
                app.tracker_row = step_idx;
                if (hw_on) {
                    const int raw_note = m_seq_step_custom_pitch[local_idx]
                        ? std::clamp(m_seq_step_midi[local_idx], 12, 96)
                        : app.effective_brush_midi();
                    const int note = (app.scale_type > 0)
                        ? quantize_midi_to_scale(raw_note, app.scale_root, app.scale_type)
                        : raw_note;
                    m_seq_step_midi[local_idx] = note;
                    pat.set_step(static_cast<size_t>(step_idx), 0, 0.90f, midi_to_pitch_ratio(note));
                    if (!app.is_playing) app.audition_channel(app.selected_ch, note, 0.85f, false);
                    last_action = "BLUE SEQ Step " + std::to_string(step_idx + 1) + " ON (" + midi_to_note_name(note) + ")";
                } else {
                    m_seq_step_custom_pitch[local_idx] = false;
                    pat.clear_step(static_cast<size_t>(step_idx));
                    last_action = "BLUE SEQ Step " + std::to_string(step_idx + 1) + " OFF";
                }
            }
            return;
        }
        // BLUE SEQ Encoder adjusted Step Pitch / MIDI Note (0x52 00..0F) on Active Page!
        if (param == 0x52 && ctrl < 16) {
            const int local_idx = static_cast<int>(ctrl);
            const int step_idx = app.seq_page * 16 + local_idx;
            auto& ch = app.channels[app.selected_ch];
            auto& pat = ch.seq->pattern(app.active_pattern);
            if (step_idx >= static_cast<int>(pat.num_steps)) return;
            const int raw_midi = std::clamp(static_cast<int>(val), 12, 96);
            const int hw_midi = (app.scale_type > 0)
                ? quantize_midi_to_scale(raw_midi, app.scale_root, app.scale_type)
                : raw_midi;
            if (hw_midi != m_seq_step_midi[local_idx]) {
                m_seq_step_midi[local_idx] = hw_midi;
                m_seq_step_custom_pitch[local_idx] = true;
                app.set_brush_midi(hw_midi);
                app.selected_step = step_idx;
                app.tracker_row = step_idx;
                if (pat.steps[step_idx].active) {
                    pat.steps[step_idx].pitch_ratio = midi_to_pitch_ratio(hw_midi);
                }
                // Audition BEFORE tapping the step too when transport is stopped!
                if (!app.is_playing) app.audition_channel(app.selected_ch, hw_midi, 0.80f, false);
                last_action = "BLUE SEQ Step " + std::to_string(step_idx + 1) + " Note " + midi_to_note_name(hw_midi);
            }
            return;
        }
    }

    int pad_to_live_midi(const GrooveApp& app, int pad) const {
        const int oct_base = std::clamp((app.tracker_octave + 1) * 12, 12, 84);
        if (app.scale_type > 0) {
            // Walk musical scale degrees up from (scale_root in tracker_octave) across all 16 pads!
            int cur = std::clamp(oct_base + (app.scale_root % 12), 12, 96);
            for (int i = 0; i < pad; ++i) {
                cur = step_midi_in_scale(cur, 1, app.scale_root, app.scale_type);
            }
            return std::clamp(cur, 12, 96);
        }
        return std::clamp(oct_base + pad, 12, 96);
    }

    void trigger_red_live_pad_press(GrooveApp& app, int pad, float vel) {
        if (app.num_channels <= 0) return;
        const int active_ch = app.selected_ch;
        auto& ch = app.channels[active_ch];
        auto& pat = ch.seq->pattern(app.active_pattern);
        const float v = std::clamp(vel, 0.15f, 1.0f);

        const bool use_slice_pads =
            (ch.kind == ChannelKind::SampleSlot &&
             ch.seq->clip() && ch.seq->clip()->slices().size() > 1 &&
             (app.view == Perspective::SampleEditor || ch.sample_keys_as_slices));

        if (use_slice_pads) {
            const int n_sl = static_cast<int>(ch.seq->clip()->slices().size());
            const int max_bank = std::max(0, (n_sl - 1) / 16);
            app.sample_pad_bank = std::clamp(app.sample_pad_bank, 0, max_bank);
            const int sl_idx = (app.sample_pad_bank * 16) + pad;
            if (sl_idx < n_sl) {
                app.sample_sel_slice = sl_idx;
                app.audition_slice(active_ch, sl_idx, v);
                if (app.rec_armed) {
                    const int trk_len = std::max(1, static_cast<int>(pat.num_steps));
                    const int s = app.is_playing
                        ? static_cast<int>(app.live_step_index())
                        : std::clamp(app.selected_step, 0, trk_len - 1);
                    if (!app.is_playing) app.push_undo("BeatStep Slice Rec");
                    pat.set_step(static_cast<size_t>(s), static_cast<uint32_t>(sl_idx), v, 1.0f);
                    app.selected_step = app.is_playing ? s : (s + 1) % trk_len;
                    app.tracker_row = app.selected_step;
                    app.sync_page_to_step(app.selected_step);
                }
                char buf[64];
                std::snprintf(buf, sizeof(buf), "LIVE Slice %02d (vel %.0f%%)", sl_idx + 1, v * 100.0f);
                last_action = buf;
            }
            return;
        }

        // Native GM Drum-Kit SFZ Performance Mapping: BeatStep Pads 1..16 -> Populated Drum Keys (36 Kick, 38 Snare, 42 CHH...)!
        if (app.is_sfz_drum_kit(active_ch)) {
            auto inst = ch.synth->sfz().instrument();
            if (inst && !inst->drum_keys.empty()) {
                const int idx = pad % static_cast<int>(inst->drum_keys.size());
                const int midi = inst->drum_keys[static_cast<size_t>(idx)];
                const std::string dname = (static_cast<size_t>(idx) < inst->drum_key_names.size())
                    ? inst->drum_key_names[static_cast<size_t>(idx)] : midi_to_note_name(midi);
                m_live_held_pad = pad;
                app.set_brush_midi(midi);
                app.audition_channel(active_ch, midi, v, true);

                if (app.rec_armed) {
                    const int trk_len = std::max(1, static_cast<int>(pat.num_steps));
                    if (app.is_playing) {
                        const int live_s = static_cast<int>(app.live_step_index());
                        pat.set_step(static_cast<size_t>(live_s), 0, v, midi_to_pitch_ratio(midi));
                        m_live_rec_on_step = live_s;
                        app.selected_step = live_s;
                        app.tracker_row = live_s;
                    } else {
                        app.push_undo("BeatStep SFZ Drum Rec");
                        const int s = std::clamp(app.selected_step, 0, trk_len - 1);
                        pat.set_step(static_cast<size_t>(s), 0, v, midi_to_pitch_ratio(midi));
                        app.selected_step = (s + 1) % trk_len;
                        app.tracker_row = app.selected_step;
                        app.sync_page_to_step(app.selected_step);
                    }
                }
                char buf[72];
                std::snprintf(buf, sizeof(buf), "LIVE %d %s (vel %.0f%%)%s",
                              midi, dname.c_str(), v * 100.0f, app.rec_armed ? " [REC]" : "");
                last_action = buf;
                return;
            }
        }

        const int midi = pad_to_live_midi(app, pad);
        m_live_held_pad = pad;
        app.set_brush_midi(midi);
        app.audition_channel(active_ch, midi, v, true);

        if (app.rec_armed) {
            const int trk_len = std::max(1, static_cast<int>(pat.num_steps));
            if (app.is_playing) {
                const int live_s = static_cast<int>(app.live_step_index());
                pat.set_step(static_cast<size_t>(live_s), 0, v, midi_to_pitch_ratio(midi));
                m_live_rec_on_step = live_s;
                app.selected_step = live_s;
                app.tracker_row = live_s;
            } else {
                app.push_undo("BeatStep Note Rec");
                const int s = std::clamp(app.selected_step, 0, trk_len - 1);
                pat.set_step(static_cast<size_t>(s), 0, v, midi_to_pitch_ratio(midi));
                app.selected_step = (s + 1) % trk_len;
                app.tracker_row = app.selected_step;
                app.sync_page_to_step(app.selected_step);
            }
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "LIVE %s (vel %.0f%%)%s",
                      midi_to_note_name(midi).c_str(), v * 100.0f, app.rec_armed ? " [REC]" : "");
        last_action = buf;
    }

    void trigger_red_live_pad_release(GrooveApp& app, int pad) {
        if (pad != m_live_held_pad || app.num_channels <= 0) return;
        const int active_ch = app.selected_ch;
        auto& ch = app.channels[active_ch];
        const bool is_synth_drone = (ch.kind == ChannelKind::SynthVoice &&
                                     ch.synth && ch.synth->drone_hold.load(std::memory_order_relaxed));
        const bool is_drum_sfz = app.is_sfz_drum_kit(active_ch);
        const bool gated_voice = !is_synth_drone && !is_drum_sfz &&
                                 ((ch.kind == ChannelKind::SynthVoice) ||
                                  ch.seq->is_amp_env_enabled() ||
                                  ch.seq->is_loop_clip());
        if (gated_voice) {
            app.release_channel(active_ch);
            if (app.rec_armed && app.is_playing && m_live_rec_on_step >= 0) {
                auto& pat = ch.seq->pattern(app.active_pattern);
                const int live_s = static_cast<int>(app.live_step_index());
                if (live_s != m_live_rec_on_step && live_s < static_cast<int>(pat.num_steps) && !pat.steps[live_s].active) {
                    pat.set_note_off(static_cast<size_t>(live_s));
                }
            }
        }
        m_live_held_pad = -1;
        m_live_rec_on_step = -1;
    }

    void send_sysex_paced(const uint8_t* data, size_t len, int wait_ms) {
        send_sysex_raw(data, len);
        flush_midi();
        if (wait_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    }

    void send_arturia_param_paced(uint8_t param, uint8_t ctrl, uint8_t val, int wait_ms) {
        const uint8_t msg[12] = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x02, 0x00, param, ctrl, val, 0xF7};
        send_sysex_paced(msg, sizeof(msg), wait_ms);
    }

    // Filters single stray opposite-sign quadrature contact bounce ticks within 65 ms!
    int filter_encoder_bounce(int raw_delta, int& cur_dir, int& opp_streak,
                              std::chrono::steady_clock::time_point& last_at) {
        if (raw_delta == 0) return 0;
        const auto now = std::chrono::steady_clock::now();
        const double dt_ms = std::chrono::duration<double, std::milli>(now - last_at).count();
        const int sign = (raw_delta > 0) ? 1 : -1;

        // If idle for > 90 ms, accept new direction immediately
        if (cur_dir == 0 || dt_ms > 90.0) {
            cur_dir = sign;
            opp_streak = 0;
            last_at = now;
            return std::clamp(raw_delta, -3, 3);
        }
        if (sign == cur_dir) {
            opp_streak = 0;
            last_at = now;
            return std::clamp(raw_delta, -3, 3);
        }
        // Opposite sign arrived within 90 ms -> swallow 1st stray bounce tick; accept on 2nd consecutive!
        opp_streak++;
        if (opp_streak >= 2) {
            cur_dir = sign;
            opp_streak = 0;
            last_at = now;
            return sign;
        }
        return 0;
    }

    // Virtual detent clicker for discrete selectors (Tracks / Steps): 4 smooth ticks = 1 crisp detent!
    int consume_dial_detent(int clean_delta, int ticks_per_detent = 4) {
        if (clean_delta == 0) return 0;
        if ((clean_delta > 0 && m_dial_accum < 0) || (clean_delta < 0 && m_dial_accum > 0)) {
            m_dial_accum = 0;
        }
        m_dial_accum += clean_delta;
        if (m_dial_accum >= ticks_per_detent) {
            m_dial_accum -= ticks_per_detent;
            return 1;
        }
        if (m_dial_accum <= -ticks_per_detent) {
            m_dial_accum += ticks_per_detent;
            return -1;
        }
        return 0;
    }

    void send_sysex_raw(const uint8_t* data, size_t len) {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq || !m_connected) return;
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, m_local_port);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_ev_set_sysex(&ev, static_cast<unsigned int>(len), const_cast<uint8_t*>(data));
        snd_seq_event_output(m_seq, &ev);
#else
        (void)data; (void)len;
#endif
    }

    void flush_midi() {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (m_seq && m_connected) snd_seq_drain_output(m_seq);
#endif
    }

    void send_arturia_param(uint8_t param, uint8_t ctrl, uint8_t val) {
        const uint8_t msg[12] = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x02, 0x00, param, ctrl, val, 0xF7};
        send_sysex_raw(msg, sizeof(msg));
    }

    void send_ctrl_cfg(uint8_t ctrl, uint8_t mode, uint8_t ch, uint8_t cc_or_note, uint8_t lo, uint8_t hi, uint8_t behav) {
        send_arturia_param(0x01, ctrl, mode);
        send_arturia_param(0x02, ctrl, ch);
        send_arturia_param(0x03, ctrl, cc_or_note);
        send_arturia_param(0x04, ctrl, lo);
        send_arturia_param(0x05, ctrl, hi);
        send_arturia_param(0x06, ctrl, behav);
    }

    void send_pad_led(int pad, uint8_t color) {
        if (pad < 0 || pad >= 16) return;
        send_arturia_param(0x10, static_cast<uint8_t>(0x70 + pad), color);
    }

    // Decode Relative #1 (64±d) OR gracefully fall back to delta if Absolute CC is sent
    int decode_cc_delta(int cc, int val) {
        if (relative_encoders) {
            if (val != 64 && std::abs(val - 64) <= 16) {
                return val - 64;
            }
            // If BeatStep happens to be in Slot 1 Absolute, handle cleanly without huge jumps
            const int prev = last_abs_cc[cc];
            last_abs_cc[cc] = val;
            if (prev < 0) return 0;
            return std::clamp(val - prev, -8, 8);
        }
        const int prev = last_abs_cc[cc];
        last_abs_cc[cc] = val;
        if (prev < 0) return 0;
        return std::clamp(val - prev, -8, 8);
    }

    static bool step_has_plock(const audio_core::sequencer::StepTrigger& st) noexcept {
        if (!st.active) return false;
        return (st.ratchet_count > 1) || (st.filter_cutoff < 19500.0f) ||
               (std::abs(st.pitch_ratio - 1.0f) > 0.02f) || st.reverse || (st.probability < 100);
    }

    void format_knob_label(GrooveApp& app, int bank, int idx, char* out, size_t cap) {
        auto& ch = app.channels[app.selected_ch];
        if (bank == 0) {
            if (idx == 0) std::snprintf(out, cap, "Cut %.0fHz", ch.ode_lpg->cutoff_hz());
            else if (idx == 1) std::snprintf(out, cap, "Drv %.0f%%", ch.ode_lpg->drive() * 100.0f);
            else if (idx == 2) std::snprintf(out, cap, "Mem %.0f%%", ch.ode_lpg->memory_depth() * 100.0f);
            else std::snprintf(out, cap, "Sat %.0f%%", ch.ode_lpg->purest_drive() * 100.0f);
        } else if (bank == 1) {
            if (ch.wasm_fx && idx < ch.wasm_fx->num_params()) {
                std::snprintf(out, cap, "%s %.0f%%", ch.wasm_fx->param_label(idx).c_str(),
                              ch.wasm_fx->get_parameter(static_cast<uint32_t>(idx)) * 100.0f);
            } else {
                std::snprintf(out, cap, "WASM P%d (-)", idx + 1);
            }
        } else {
            if (idx == 0) std::snprintf(out, cap, "Vol %.0f%%", ch.track->gain() * 100.0f);
            else if (idx == 1) std::snprintf(out, cap, "Pan %+.0f", ch.track->pan() * 100.0f);
            else if (idx == 2) std::snprintf(out, cap, "BPM %.1f", app.bpm);
            else std::snprintf(out, cap, "Swg %.0f%%", app.swing * 100.0f);
        }
    }

    void adjust_sound_param(GrooveApp& app, int idx, int delta) {
        auto& ch = app.channels[app.selected_ch];
        const float step = 0.025f * static_cast<float>(delta);
        char buf[64];
        if (idx == 0) {
            const float cur = std::clamp(ch.ode_lpg->cutoff_hz(), 40.0f, 16000.0f);
            float norm = std::log(cur / 40.0f) / std::log(16000.0f / 40.0f);
            norm = std::clamp(norm + step, 0.0f, 1.0f);
            const float next = 40.0f * std::pow(16000.0f / 40.0f, norm);
            ch.ode_lpg->set_cutoff_hz(next);
            last_dial_param_pct = static_cast<int>(norm * 100.0f);
            std::snprintf(buf, sizeof(buf), "Cutoff %.0f Hz", next);
        } else if (idx == 1) {
            const float v = std::clamp(ch.ode_lpg->drive() + step, 0.0f, 1.0f);
            ch.ode_lpg->set_drive(v);
            last_dial_param_pct = static_cast<int>(v * 100.0f);
            std::snprintf(buf, sizeof(buf), "ODE Drive %.0f%%", v * 100.0f);
        } else if (idx == 2) {
            const float v = std::clamp(ch.ode_lpg->memory_depth() + step, 0.0f, 1.0f);
            ch.ode_lpg->set_memory_depth(v);
            last_dial_param_pct = static_cast<int>(v * 100.0f);
            std::snprintf(buf, sizeof(buf), "Dark Memory %.0f%%", v * 100.0f);
        } else {
            const float v = std::clamp(ch.ode_lpg->purest_drive() + step, 0.0f, 1.0f);
            ch.ode_lpg->set_purest_drive(v);
            last_dial_param_pct = static_cast<int>(v * 100.0f);
            std::snprintf(buf, sizeof(buf), "PurestDrive %.0f%%", v * 100.0f);
        }
        last_dial_label = buf;
        last_action = buf;
    }

    void adjust_wasm_param(GrooveApp& app, int p_idx, int delta) {
        auto& ch = app.channels[app.selected_ch];
        if (!ch.wasm_fx || p_idx >= ch.wasm_fx->num_params()) {
            last_dial_label = "No WASM FX";
            last_action = "Load a .wasm FX in Inspector";
            return;
        }
        const float cur = ch.wasm_fx->get_parameter(static_cast<uint32_t>(p_idx));
        const float next = std::clamp(cur + 0.025f * static_cast<float>(delta), 0.0f, 1.0f);
        ch.wasm_fx->set_parameter(static_cast<uint32_t>(p_idx), next);
        last_dial_param_pct = static_cast<int>(next * 100.0f);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%s: %s %.0f%%",
                      ch.wasm_fx->plugin_name().c_str(), ch.wasm_fx->param_label(p_idx).c_str(), next * 100.0f);
        last_dial_label = buf;
        last_action = buf;
    }

    void adjust_step_plock(GrooveApp& app, int step_idx, int param_idx, int delta) {
        auto& ch = app.channels[app.selected_ch];
        auto& pat = ch.seq->pattern(app.active_pattern);
        if (step_idx < 0 || step_idx >= app.num_steps) return;
        auto& st = pat.steps[step_idx];
        if (!st.active) pat.set_step(static_cast<size_t>(step_idx), 0, 0.90f, 1.0f);
        app.selected_step = step_idx;
        app.tracker_row = step_idx;

        char buf[64];
        if (param_idx == 0) {
            const int cur_m = pitch_ratio_to_midi(st.pitch_ratio);
            const int next_m = (app.scale_type > 0)
                ? step_midi_in_scale(cur_m, delta, app.scale_root, app.scale_type)
                : std::clamp(cur_m + delta, 12, 96);
            st.pitch_ratio = midi_to_pitch_ratio(next_m);
            last_dial_param_pct = std::clamp((next_m - 24) * 100 / 60, 0, 100);
            std::snprintf(buf, sizeof(buf), "Step %02d Pitch %s", step_idx + 1, midi_to_note_name(next_m).c_str());
        } else if (param_idx == 1) {
            const float cur = std::clamp(st.filter_cutoff, 80.0f, 20000.0f);
            float norm = std::log(cur / 80.0f) / std::log(20000.0f / 80.0f);
            norm = std::clamp(norm + 0.03f * static_cast<float>(delta), 0.0f, 1.0f);
            st.filter_cutoff = 80.0f * std::pow(20000.0f / 80.0f, norm);
            last_dial_param_pct = static_cast<int>(norm * 100.0f);
            std::snprintf(buf, sizeof(buf), "Step %02d Cut %.0fHz", step_idx + 1, st.filter_cutoff);
        } else if (param_idx == 2) {
            st.velocity = std::clamp(st.velocity + 0.035f * static_cast<float>(delta), 0.05f, 1.0f);
            last_dial_param_pct = static_cast<int>(st.velocity * 100.0f);
            std::snprintf(buf, sizeof(buf), "Step %02d Vel %.0f%%", step_idx + 1, st.velocity * 100.0f);
        } else {
            const int r = std::clamp(static_cast<int>(st.ratchet_count) + delta, 1, 8);
            st.ratchet_count = static_cast<uint8_t>(r);
            last_dial_param_pct = r * 12;
            std::snprintf(buf, sizeof(buf), "Step %02d Ratchet x%d", step_idx + 1, r);
        }
        last_dial_label = buf;
        last_action = buf;
    }

    void toggle_step(GrooveApp& app, int step_idx) {
        if (step_idx < 0 || step_idx >= app.num_steps) return;
        auto& ch = app.channels[app.selected_ch];
        auto& pat = ch.seq->pattern(app.active_pattern);
        app.push_undo("BeatStep Step");
        app.selected_step = step_idx;
        app.tracker_row = step_idx;
        if (pat.steps[step_idx].active) {
            pat.clear_step(static_cast<size_t>(step_idx));
            last_action = "Step " + std::to_string(step_idx + 1) + " OFF";
        } else {
            pat.set_step(static_cast<size_t>(step_idx), 0, 0.90f, 1.0f);
            if (!app.is_playing) app.audition_channel(app.selected_ch);
            last_action = "Step " + std::to_string(step_idx + 1) + " ON";
        }
    }

    int find_held_step_pad(int max_pads) const {
        for (int i = 0; i < max_pads; ++i) {
            if (pad_down[i]) return i;
        }
        return -1;
    }

    void handle_pad_press(GrooveApp& app, int pad, float vel, std::chrono::steady_clock::time_point now) {
        if (pad < 0 || pad >= 16) return;
        if (m_shift_btn_down || m_chan_btn_down) cancel_pending_page_tap();
        pad_down[pad] = true;
        pad_used_as_mod[pad] = false;
        pad_down_at[pad] = now;

        if (profile == HwLabProfile::FullDesk16) {
            // RED CNTRL mode = Pure Live Note / Slice Performance (with real velocity & live Rec!)
            trigger_red_live_pad_press(app, pad, vel);
            return;
        }

        if (profile == HwLabProfile::AethelOne1Dial) {
            if (pad >= 0 && pad < 4) {
                // Display-coupled softkeys [SEQ | SND | FX | TRK]:
                // Tap = Latch (or cycle sub-param if already in mode), Hold + Turn = Momentary Peek!
                one_prev_mode = one_mode;
                one_peek_pad = pad;
                one_peek_turned = false;
                if (one_mode == pad) {
                    if (pad == 1) one_snd_param = (one_snd_param + 1) % 4;
                    else if (pad == 2) one_fx_param = (one_fx_param + 1) % 4;
                } else {
                    one_mode = pad;
                }
                const char* mnames[4] = {"SEQ", "SND", "FX", "TRK"};
                last_action = std::string("Aethel One -> ") + mnames[one_mode];
            } else if (pad == 8) { // Pad 9: < Prev
                if (one_mode == 0) {
                    app.selected_step = (app.selected_step - 1 + app.num_steps) % app.num_steps;
                    app.tracker_row = app.selected_step;
                    last_action = "Step " + std::to_string(app.selected_step + 1);
                } else if (one_mode == 1) {
                    one_snd_param = (one_snd_param + 3) % 4;
                    last_action = "Sound Param " + std::to_string(one_snd_param + 1);
                } else if (one_mode == 2) {
                    one_fx_param = (one_fx_param + 3) % 4;
                    last_action = "WASM Param P" + std::to_string(one_fx_param + 1);
                } else {
                    app.selected_ch = (app.selected_ch - 1 + app.num_channels) % app.num_channels;
                    app.tracker_ch = app.selected_ch;
                    last_action = "Track " + app.channel_display_name(app.selected_ch, true, false, 16);
                }
            } else if (pad == 9) { // Pad 10: > Next
                if (one_mode == 0) {
                    app.selected_step = (app.selected_step + 1) % app.num_steps;
                    app.tracker_row = app.selected_step;
                    last_action = "Step " + std::to_string(app.selected_step + 1);
                } else if (one_mode == 1) {
                    one_snd_param = (one_snd_param + 1) % 4;
                    last_action = "Sound Param " + std::to_string(one_snd_param + 1);
                } else if (one_mode == 2) {
                    one_fx_param = (one_fx_param + 1) % 4;
                    last_action = "WASM Param P" + std::to_string(one_fx_param + 1);
                } else {
                    app.selected_ch = (app.selected_ch + 1) % app.num_channels;
                    app.tracker_ch = app.selected_ch;
                    last_action = "Track " + app.channel_display_name(app.selected_ch, true, false, 16);
                }
            } else if (pad == 10) { // Pad 11: ACT
                if (pad_down[11]) { // SHIFT + ACT = Play/Stop!
                    pad_used_as_mod[11] = true;
                    app.set_playing(!app.is_playing);
                    last_action = app.is_playing ? "PLAY" : "STOP";
                } else if (one_mode == 0) {
                    toggle_step(app, app.selected_step);
                } else if (one_mode == 1) {
                    app.audition_channel(app.selected_ch);
                    last_action = "Audition Track";
                } else if (one_mode == 2) {
                    auto& ch = app.channels[app.selected_ch];
                    if (ch.wasm_fx) {
                        ch.wasm_fx->set_bypassed(!ch.wasm_fx->is_bypassed());
                        last_action = ch.wasm_fx->is_bypassed() ? "WASM FX Bypassed" : "WASM FX Active";
                    }
                } else {
                    auto& ch = app.channels[app.selected_ch];
                    ch.track->set_mute(!ch.track->is_muted());
                    last_action = ch.track->is_muted() ? "Track MUTED" : "Track UNMUTED";
                }
            }
            return;
        }

        if (profile == HwLabProfile::ThreeKnobArrows || profile == HwLabProfile::FourKnobPocket) {
            if (pad == 8) { // Page 1-8 <-> 9-16
                pocket_step_page = 1 - pocket_step_page;
                last_action = pocket_step_page ? "Steps 9..16" : "Steps 1..8";
            } else if (pad == 9) { // Cycle Knob Bank: SOUND -> WASM FX -> MIX
                pocket_knob_bank = (pocket_knob_bank + 1) % 3;
                const char* bnm[3] = {"SOUND", "WASM FX", "MIX"};
                last_action = std::string("Knob Bank -> ") + bnm[pocket_knob_bank];
            } else if (pad == 10) { // Mute active track
                auto& ch = app.channels[app.selected_ch];
                ch.track->set_mute(!ch.track->is_muted());
                last_action = ch.track->is_muted() ? "Track MUTED" : "Track UNMUTED";
            }
        }
    }

    void handle_pad_release(GrooveApp& app, int pad, std::chrono::steady_clock::time_point now) {
        if (pad < 0 || pad >= 16) return;
        const bool was_mod = pad_used_as_mod[pad];
        const double held_ms = std::chrono::duration<double, std::milli>(now - pad_down_at[pad]).count();
        pad_down[pad] = false;
        pad_used_as_mod[pad] = false;

        if (profile == HwLabProfile::FullDesk16) {
            trigger_red_live_pad_release(app, pad);
        } else if (profile == HwLabProfile::AethelOne1Dial) {
            if (pad == one_peek_pad) {
                // Momentary Peek: if user held >220ms and turned the dial, spring right back!
                if (one_peek_turned && held_ms >= 220.0) {
                    one_mode = one_prev_mode;
                    last_action = "Peek released -> back";
                }
                one_peek_pad = -1;
                one_peek_turned = false;
            }
        } else if (profile == HwLabProfile::ThreeKnobArrows || profile == HwLabProfile::FourKnobPocket) {
            if (pad < 8 && !was_mod && held_ms < 500.0) {
                toggle_step(app, pocket_step_page * 8 + pad);
            }
        }
    }

    void handle_cc(GrooveApp& app, int cc, int val, std::chrono::steady_clock::time_point now) {
        // Hidden SHIFT (0x5E -> CC 115) = Tap alone Page <  |  CHAN (0x5F -> CC 116) = Tap alone Page >
        if (cc == 115) {
            if (val >= 64) {
                m_shift_btn_down = true;
                m_mod_btn_used_combo = false;
                m_shift_btn_at = now;
            } else if (m_shift_btn_down) {
                const double held_ms = std::chrono::duration<double, std::milli>(now - m_shift_btn_at).count();
                m_shift_btn_down = false;
                if (!m_mod_btn_used_combo && held_ms < 380.0 && profile == HwLabProfile::FullDesk16) {
                    // Priority-check SHIFT registers (Scale/Mode/Rate) before firing Page <
                    enqueue_arturia_read(0x50, 0x03);
                    enqueue_arturia_read(0x50, 0x04);
                    enqueue_arturia_read(0x50, 0x05);
                    m_pending_page_delta = -1;
                    m_pending_page_at = now + std::chrono::milliseconds(130);
                }
            }
            return;
        }
        if (cc == 116) {
            if (val >= 64) {
                m_chan_btn_down = true;
                m_mod_btn_used_combo = false;
                m_chan_btn_at = now;
            } else if (m_chan_btn_down) {
                const double held_ms = std::chrono::duration<double, std::milli>(now - m_chan_btn_at).count();
                m_chan_btn_down = false;
                if (!m_mod_btn_used_combo && held_ms < 380.0 && profile == HwLabProfile::FullDesk16) {
                    // Priority-check CHAN registers (40 06 / 50 01) before firing Page >
                    enqueue_arturia_read(0x40, 0x06);
                    enqueue_arturia_read(0x50, 0x01);
                    m_pending_page_delta = +1;
                    m_pending_page_at = now + std::chrono::milliseconds(130);
                }
            }
            return;
        }

        // Transport PLAY (CC 118) = Play/Stop | STOP (CC 117) = Tap: 2-Bus Page Toggle, Hold >=450ms: Audio Panic!
        if (cc == 118 && val >= 64) {
            if (app.is_playing) {
                app.set_playing(false);
                app.panic_stop_all_voices(false);
                last_action = "STOP (via PLAY)";
            } else {
                app.set_playing(true);
                last_action = "PLAY";
            }
            return;
        }
        if (cc == 117) {
            if (profile == HwLabProfile::FullDesk16) {
                if (val >= 64) {
                    if (m_shift_btn_down) {
                        // SHIFT + STOP (physical button combo!) = Instant 2-Bus A/B Bypass toggle!
                        cancel_pending_page_tap();
                        const bool next_byp = !(app.master_chain && app.master_chain->chain_bypass());
                        app.set_two_bus_bypass(next_byp);
                        last_action = next_byp ? "SHIFT+STOP -> 2-Bus A/B BYPASSED (Dry)" : "SHIFT+STOP -> 2-Bus A/B ACTIVE (Wet)";
                        app.status_banner = last_action;
                        return;
                    }
                    m_stop_btn_down = true;
                    m_stop_panic_fired = false;
                    m_stop_btn_at = now;
                } else if (m_stop_btn_down) {
                    m_stop_btn_down = false;
                    if (!m_stop_panic_fired) {
                        two_bus_encoder_page = !two_bus_encoder_page;
                        last_action = two_bus_encoder_page
                            ? "STOP Tap -> 2-BUS Page (K1-16 Mastering | BigDial = Morph A..D)"
                            : "STOP Tap -> TRACK Page (K1-4 Sound | K5-8 WASM | K9-16 Mix)";
                        app.status_banner = last_action;
                    }
                }
            } else if (val >= 64) {
                app.set_playing(false);
                app.panic_stop_all_voices(false);
                last_action = "STOP";
            }
            return;
        }

        const int raw_delta = decode_cc_delta(cc, val);
        if (raw_delta == 0) return;
        if (m_shift_btn_down || m_chan_btn_down) cancel_pending_page_tap();

        if (cc == 14) { // Big Main Dial (with quadrature bounce filter!)
            const int clean_d = filter_encoder_bounce(raw_delta, m_dial_dir, m_dial_opp_streak, m_dial_last_at);
            if (clean_d != 0) apply_big_dial(app, clean_d, false);
            return;
        }
        if (cc >= 20 && cc < 36) { // Small Encoders 1..16 (with quadrature bounce filter!)
            const int idx = cc - 20;
            const int clean_d = filter_encoder_bounce(raw_delta, m_enc_dir[idx], m_enc_opp_streak[idx], m_enc_last_at[idx]);
            if (clean_d != 0) apply_encoder(app, idx, clean_d);
        }
    }

    void apply_big_dial(GrooveApp& app, int delta, bool from_ui_click = true) {
        if (profile == HwLabProfile::AethelOne1Dial) {
            if (one_peek_pad >= 0) one_peek_turned = true;
            if (pad_down[11]) { // SHIFT + Big Dial = BPM!
                pad_used_as_mod[11] = true;
                app.bpm = std::clamp(app.bpm + static_cast<float>(delta) * 0.5f, 40.0f, 240.0f);
                app.mixer.clock().set_bpm(app.bpm);
                last_dial_param_pct = static_cast<int>((app.bpm - 40.0f) * 100.0f / 200.0f);
                char buf[32]; std::snprintf(buf, sizeof(buf), "BPM %.1f", app.bpm);
                last_dial_label = buf; last_action = buf;
                return;
            }
            if (one_mode == 0) {
                if (pad_down[0]) { // Hold SEQ + Dial = P-Lock Pitch on selected step (detented!)
                    const int det = from_ui_click ? (delta > 0 ? 1 : -1) : consume_dial_detent(delta, 3);
                    if (det != 0) adjust_step_plock(app, app.selected_step, 0, det);
                } else {
                    const int det = from_ui_click ? (delta > 0 ? 1 : -1) : consume_dial_detent(delta, 3);
                    if (det == 0) return;
                    const int s = (app.selected_step + det + app.num_steps) % app.num_steps;
                    app.selected_step = s;
                    app.tracker_row = s;
                    last_dial_param_pct = (s + 1) * 100 / std::max(1, app.num_steps);
                    last_dial_label = "Step " + std::to_string(s + 1);
                    last_action = last_dial_label;
                }
            } else if (one_mode == 1) {
                adjust_sound_param(app, one_snd_param, delta);
            } else if (one_mode == 2) {
                adjust_wasm_param(app, one_fx_param, delta);
            } else {
                if (pad_down[3]) { // Hold TRK + Dial = Track Volume!
                    auto& ch = app.channels[app.selected_ch];
                    const float g = std::clamp(ch.track->gain() + 0.025f * static_cast<float>(delta), 0.0f, 1.4f);
                    ch.track->set_gain(g);
                    last_dial_param_pct = static_cast<int>(g * 100.0f / 1.4f);
                    char buf[32]; std::snprintf(buf, sizeof(buf), "Track Vol %.0f%%", g * 100.0f);
                    last_dial_label = buf; last_action = buf;
                } else {
                    const int det = from_ui_click ? (delta > 0 ? 1 : -1) : consume_dial_detent(delta, 4);
                    if (det == 0) return;
                    app.selected_ch = (app.selected_ch + det + app.num_channels) % app.num_channels;
                    app.tracker_ch = app.selected_ch;
                    last_dial_param_pct = (app.selected_ch + 1) * 100 / std::max(1, app.num_channels);
                    last_dial_label = app.channel_display_name(app.selected_ch, true, false, 16);
                    last_action = "Track -> " + last_dial_label;
                }
            }
            return;
        }

        // FullDesk16: 3-Layer Smart Hero Big Dial (zero mode-menu guesswork!):
        //   1. Hold ANY RED Pad + Big Dial -> Live Octave (Synth) or Slice-Bank / Tune (Sample) with instant live audition!
        //   2. Mouse hovering a slider in AethelGroove -> "Speed-Dial" grabs that exact parameter!
        //   3. Default (free turn) -> Expressive Active Track ODE/LPG Filter Cutoff sweep!
        if (profile == HwLabProfile::FullDesk16) {
            // RED CNTRL: SHIFT + Big Dial = Scale-Locked Brush-Note Selector + Live Audition!
            if (m_shift_btn_down) {
                cancel_pending_page_tap();
                const int det = from_ui_click ? (delta > 0 ? 1 : -1) : consume_dial_detent(delta, 3);
                if (det == 0) return;
                const int cur_m = app.effective_brush_midi();
                const int next_m = (app.scale_type > 0)
                    ? step_midi_in_scale(cur_m, det, app.scale_root, app.scale_type)
                    : std::clamp(cur_m + det, 12, 96);
                app.set_brush_midi(next_m);
                app.audition_channel(app.selected_ch, next_m, 0.85f, false);
                last_dial_param_pct = std::clamp((next_m - 24) * 100 / 60, 0, 100);
                char buf[64];
                std::snprintf(buf, sizeof(buf), "SHIFT+Dial: Brush Note %s", midi_to_note_name(next_m).c_str());
                last_dial_label = buf;
                last_action = buf;
                app.status_banner = buf;
                return;
            }

            const int held_pad = find_held_step_pad(16);
            if (held_pad >= 0) {
                pad_used_as_mod[held_pad] = true;
                const int det = from_ui_click ? (delta > 0 ? 1 : -1) : consume_dial_detent(delta, 3);
                if (det == 0) return;

                auto& ch = app.channels[app.selected_ch];
                const bool use_slice_pads =
                    (ch.kind == ChannelKind::SampleSlot &&
                     ch.seq->clip() && ch.seq->clip()->slices().size() > 1 &&
                     (app.view == Perspective::SampleEditor || ch.sample_keys_as_slices));
                if (use_slice_pads && ch.seq->clip()->slices().size() > 16) {
                    const int n_sl = static_cast<int>(ch.seq->clip()->slices().size());
                    const int max_bank = std::max(0, (n_sl - 1) / 16);
                    app.sample_pad_bank = std::clamp(app.sample_pad_bank + det, 0, max_bank);
                    const int sl_idx = std::min(n_sl - 1, app.sample_pad_bank * 16 + held_pad);
                    app.sample_sel_slice = sl_idx;
                    app.audition_slice(app.selected_ch, sl_idx, 0.82f);
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "Slice Bank %c (Slice %02d)", 'A' + app.sample_pad_bank, sl_idx + 1);
                    last_dial_label = buf; last_action = buf; app.status_banner = buf;
                } else if (ch.kind == ChannelKind::SampleSlot && !use_slice_pads) {
                    const int next_st = std::clamp(ch.sample_tune_semitones + det, -24, 24);
                    app.sample_set_tune(app.selected_ch, next_st, ch.sample_tune_cents);
                    app.audition_channel(app.selected_ch, pad_to_live_midi(app, held_pad), 0.78f, true);
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "Sample Tune %+d st", next_st);
                    last_dial_label = buf; last_action = buf; app.status_banner = buf;
                } else {
                    const int next_oct = std::clamp(app.tracker_octave + det, 1, 6);
                    if (next_oct != app.tracker_octave) {
                        app.tracker_octave = next_oct;
                    }
                    const int new_midi = pad_to_live_midi(app, held_pad);
                    app.audition_channel(app.selected_ch, new_midi, 0.78f, true);
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "Pad Octave %d (%s)", app.tracker_octave, midi_to_note_name(new_midi).c_str());
                    last_dial_label = buf; last_action = buf; app.status_banner = buf;
                }
                return;
            }

            if (app.hover_dial.active && app.hover_dial.adjust) {
                const std::string res = app.hover_dial.adjust(app, delta);
                last_dial_label = "Hover: " + res;
                last_action = last_dial_label;
                return;
            }

            // On the dedicated 2-Bus Mastering Page, Big Dial smoothly morphs Snapshots A <-> B <-> C <-> D!
            if (two_bus_encoder_page) {
                const float next_m = std::clamp(app.two_bus_morph + 0.018f * static_cast<float>(delta), 0.0f, 1.0f);
                app.apply_two_bus_morph(next_m);
                const int mz = std::clamp(static_cast<int>(std::lround(next_m * 3.0f)), 0, 3);
                last_dial_param_pct = static_cast<int>(next_m * 100.0f);
                char buf[64];
                std::snprintf(buf, sizeof(buf), "2-Bus Morph %.0f%% [%c:%s]",
                              next_m * 100.0f, 'A' + mz, app.two_bus_snaps[mz].name.c_str());
                last_dial_label = buf;
                last_action = buf;
                return;
            }

            // Default Hero Performance Knob on Track Pages: Expressive Active Track Filter Cutoff (ODE / LPG)!
            auto& ch = app.channels[app.selected_ch];
            const float cur = std::clamp(ch.ode_lpg->cutoff_hz(), 40.0f, 16000.0f);
            float norm = std::log(cur / 40.0f) / std::log(16000.0f / 40.0f);
            norm = std::clamp(norm + 0.032f * static_cast<float>(delta), 0.0f, 1.0f);
            const float next = 40.0f * std::pow(16000.0f / 40.0f, norm);
            ch.ode_lpg->set_cutoff_hz(next);
            last_dial_param_pct = static_cast<int>(norm * 100.0f);
            char buf[48];
            std::snprintf(buf, sizeof(buf), "CH%d Cutoff %.0f Hz", app.selected_ch + 1, next);
            last_dial_label = buf;
            last_action = buf;
            return;
        }

        // Pocket: Big Dial switches Track CH 1..N (smoothly detented!) or BPM if Pad 12 held!
        if ((profile == HwLabProfile::ThreeKnobArrows || profile == HwLabProfile::FourKnobPocket) && pad_down[11]) {
            pad_used_as_mod[11] = true;
            app.bpm = std::clamp(app.bpm + static_cast<float>(delta) * 0.5f, 40.0f, 240.0f);
            app.mixer.clock().set_bpm(app.bpm);
            char buf[32]; std::snprintf(buf, sizeof(buf), "BPM %.1f", app.bpm);
            last_action = buf;
            return;
        }
        const int det = from_ui_click ? (delta > 0 ? 1 : -1) : consume_dial_detent(delta, 4);
        if (det == 0) return;
        app.selected_ch = (app.selected_ch + det + app.num_channels) % app.num_channels;
        app.tracker_ch = app.selected_ch;
        last_action = "Track -> " + app.channel_display_name(app.selected_ch, true, false, 18);
    }

    void apply_encoder(GrooveApp& app, int enc_idx, int delta) {
        if (profile == HwLabProfile::AethelOne1Dial) {
            // Intentionally disabled in 1-Dial Lab so you authentically test 1-knob ergonomics!
            return;
        }

        if (profile == HwLabProfile::ThreeKnobArrows || profile == HwLabProfile::FourKnobPocket) {
            const int max_k = (profile == HwLabProfile::ThreeKnobArrows) ? 3 : 4;
            if (enc_idx >= max_k) return; // Intentionally ignore extra knobs in Lab mode!
            const int held_pad = find_held_step_pad(8);
            if (held_pad >= 0) {
                pad_used_as_mod[held_pad] = true;
                adjust_step_plock(app, pocket_step_page * 8 + held_pad, enc_idx, delta);
                return;
            }
            if (pocket_knob_bank == 0) adjust_sound_param(app, enc_idx, delta);
            else if (pocket_knob_bank == 1) adjust_wasm_param(app, enc_idx, delta);
            else {
                auto& ch = app.channels[app.selected_ch];
                if (enc_idx == 0) {
                    const float g = std::clamp(ch.track->gain() + 0.03f * delta, 0.0f, 1.4f);
                    ch.track->set_gain(g);
                    char b[32]; std::snprintf(b, sizeof(b), "Vol %.0f%%", g * 100.0f); last_action = b;
                } else if (enc_idx == 1) {
                    const float p = std::clamp(ch.track->pan() + 0.04f * delta, -1.0f, 1.0f);
                    ch.track->set_pan(p);
                    char b[32]; std::snprintf(b, sizeof(b), "Pan %+.0f", p * 100.0f); last_action = b;
                } else if (enc_idx == 2) {
                    app.bpm = std::clamp(app.bpm + static_cast<float>(delta), 40.0f, 240.0f);
                    app.mixer.clock().set_bpm(app.bpm);
                    char b[32]; std::snprintf(b, sizeof(b), "BPM %.1f", app.bpm); last_action = b;
                } else {
                    app.swing = std::clamp(app.swing + 0.02f * delta, 0.0f, 0.75f);
                    app.sync_swing_meta();
                    char b[32]; std::snprintf(b, sizeof(b), "Swing %.0f%%", app.swing * 100.0f); last_action = b;
                }
            }
            return;
        }

        // FULL DESK 16: Dedicated 2-Bus Mastering Console Page (K1..K16) when active!
        if (two_bus_encoder_page && app.master_chain) {
            apply_two_bus_encoder(app, enc_idx, delta);
            return;
        }

        // FULL DESK 16: Track Page — Sound (K1-4), WASM FX (K5-8) & Mixer (K9-16) cleanly!
        if (enc_idx < 4) {
            adjust_sound_param(app, enc_idx, delta);
        } else if (enc_idx < 8) {
            adjust_wasm_param(app, enc_idx - 4, delta);
        } else {
            // Bottom row K9..K16 = Mixer Faders for CH 1..8!
            const int ch_i = enc_idx - 8;
            if (ch_i < app.num_channels && app.channels[ch_i].track) {
                const float g = std::clamp(app.channels[ch_i].track->gain() + 0.03f * delta, 0.0f, 1.4f);
                app.channels[ch_i].track->set_gain(g);
                char buf[48];
                std::snprintf(buf, sizeof(buf), "CH%d Gain %.0f%%", ch_i + 1, g * 100.0f);
                last_action = buf;
            }
        }
    }

    int consume_enc_detent(int idx, int delta, int threshold = 3) noexcept {
        if (idx < 0 || idx >= 16) return 0;
        m_enc_detent[idx] += delta;
        if (m_enc_detent[idx] >= threshold) { m_enc_detent[idx] = 0; return 1; }
        if (m_enc_detent[idx] <= -threshold) { m_enc_detent[idx] = 0; return -1; }
        return 0;
    }

    // Dedicated 2-Bus Mastering Console Encoder Page (100% Pure Continuous Parameters K1..K16 — ZERO toggles/selectors!)
    // Top Row (Summing, Tone & Color): K1 ConsoleDepth · K2 Sidepass · K3 Width · K4 BaxB · K5 BaxT · K6 Tube · K7 Sinew · K8 Interstage
    // Bot Row (Glue, Ceiling & Out):   K9 Comp SC-HPF · K10 CompAmt · K11 Speed/Paws · K12 Mix · K13 PreClipDrv · K14 ClipSoft · K15 Trim · K16 MasterVol
    void apply_two_bus_encoder(GrooveApp& app, int enc_idx, int delta) {
        auto& mc = *app.master_chain;
        char buf[80]{};
        switch (enc_idx) {
            case 0: { // K1: Continuous Console Summing Depth (0% Linear Bypass -> 100% Hot Analog Console)
                const float v = std::clamp(app.console_depth + 0.02f * delta, 0.0f, 1.0f);
                app.set_console_depth(v);
                if (v <= 0.001f) std::snprintf(buf, sizeof(buf), "2-Bus K1 Console OFF (Linear)");
                else std::snprintf(buf, sizeof(buf), "2-Bus K1 Console %.0f%% (%s)",
                                   v * 100.0f, console_type_short_name(app.console_type));
                break;
            }
            case 1: { // K2: Sidepass Bass-Mono
                const float v = std::clamp(mc.sidepass() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_sidepass(v);
                if (v <= 0.001f) std::snprintf(buf, sizeof(buf), "2-Bus K2 BassMono OFF");
                else std::snprintf(buf, sizeof(buf), "2-Bus K2 BassMono %.0f Hz",
                                   audio_core::dsp::Sidepass::approx_corner_hz(v, GrooveApp::kSampleRate));
                break;
            }
            case 2: { // K3: M/S Stereo Width (0..150%, default 100%)
                const float v = std::clamp(mc.stereo_width() + 0.02f * delta, 0.0f, 1.5f);
                mc.set_stereo_width(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K3 Width %.0f%%", v * 100.0f);
                break;
            }
            case 3: { // K4: Baxandall3 Bass (-6..+6 dB)
                const float v = std::clamp(mc.bax_bass_db() + 0.2f * delta, -6.0f, 6.0f);
                mc.set_bax_bass_db(std::abs(v) < 0.08f ? 0.0f : v);
                std::snprintf(buf, sizeof(buf), "2-Bus K4 Bax3 Bass %+.1f dB", mc.bax_bass_db());
                break;
            }
            case 4: { // K5: Baxandall3 Treble (-6..+6 dB)
                const float v = std::clamp(mc.bax_treble_db() + 0.2f * delta, -6.0f, 6.0f);
                mc.set_bax_treble_db(std::abs(v) < 0.08f ? 0.0f : v);
                std::snprintf(buf, sizeof(buf), "2-Bus K5 Bax3 Treble %+.1f dB", mc.bax_treble_db());
                break;
            }
            case 5: { // K6: Tube v1 Symmetrical Warmth
                const float v = std::clamp(mc.tube_drive() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_tube_drive(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K6 Tube v1 %.0f%%", v * 100.0f);
                break;
            }
            case 6: { // K7: Sinew Tape-Head Slew
                const float v = std::clamp(mc.sinew_amount() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_sinew_amount(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K7 Sinew %.0f%%", v * 100.0f);
                break;
            }
            case 7: { // K8: Interstage Transformer Blend
                const float v = std::clamp(mc.interstage_blend() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_interstage_blend(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K8 Interstage %.0f%%", v * 100.0f);
                break;
            }
            case 8: { // K9: Bus Compressor Sidechain-HPF (OFF / 20..250 Hz)
                const float v = std::clamp(mc.comp_sc_hpf() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_comp_sc_hpf(v);
                if (v <= 0.001f) std::snprintf(buf, sizeof(buf), "2-Bus K9 Comp SC-HPF OFF");
                else std::snprintf(buf, sizeof(buf), "2-Bus K9 Comp SC-HPF %.0f Hz", MasterChainInsert::comp_sc_hpf_hz(v));
                break;
            }
            case 9: { // K10: Comp Amount (0..100%)
                const float v = std::clamp(mc.comp_amount() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_comp_amount(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K10 %s %.0f%%", comp_mode_short_name(mc.comp_mode()), v * 100.0f);
                break;
            }
            case 10: { // K11: Comp Speed / PawsClaws
                const float v = std::clamp(mc.comp_speed() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_comp_speed(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K11 %s %.0f%%",
                              (mc.comp_mode() == TwoBusCompMode::Pressure5) ? "PawsClaws" : "Comp Speed",
                              v * 100.0f);
                break;
            }
            case 11: { // K12: Comp Parallel Mix
                const float v = std::clamp(mc.comp_mix() + 0.02f * delta, 0.0f, 1.0f);
                mc.set_comp_mix(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K12 Comp Mix %.0f%%", v * 100.0f);
                break;
            }
            case 12: { // K13: Pre-Clip Drive (0..+12 dB)
                const float v = std::clamp(mc.pre_clip_db() + 0.25f * delta, 0.0f, 12.0f);
                mc.set_pre_clip_db(v);
                std::snprintf(buf, sizeof(buf), "2-Bus K13 Pre-Clip Drive +%.1f dB", v);
                break;
            }
            case 13: { // K14: Continuous Clip Softness / Knee (0% ClipOnly2 <-> 100% ClipSoftly)
                const float v = std::clamp(mc.clip_softness() + 0.025f * delta, 0.0f, 1.0f);
                mc.set_clip_softness(v);
                if (v <= 0.001f) std::snprintf(buf, sizeof(buf), "2-Bus K14 Clip Knee 0%% (ClipOnly2)");
                else if (v >= 0.999f) std::snprintf(buf, sizeof(buf), "2-Bus K14 Clip Knee 100%% (ClipSoftly)");
                else std::snprintf(buf, sizeof(buf), "2-Bus K14 Clip Softness %.0f%%", v * 100.0f);
                break;
            }
            case 14: { // K15: Phase-Pure 2-Bus Output Trim (-12..+6 dB)
                const float v = std::clamp(mc.output_trim_db() + 0.25f * delta, -12.0f, 6.0f);
                mc.set_output_trim_db(std::abs(v) < 0.1f ? 0.0f : v);
                std::snprintf(buf, sizeof(buf), "2-Bus K15 Output Trim %+.1f dB", mc.output_trim_db());
                break;
            }
            case 15: { // K16: Master Output Volume (bottom-right!)
                const float g = std::clamp(app.mixer.master_volume() + 0.02f * delta, 0.0f, 1.4f);
                app.mixer.set_master_volume(g);
                std::snprintf(buf, sizeof(buf), "2-Bus K16 Master Vol %.0f%%", g * 100.0f);
                break;
            }
            default: return;
        }
        last_dial_label = buf;
        last_action = buf;
    }

    void sync_leds(GrooveApp& app) {
        if (!m_connected) return;
        std::array<uint8_t, 16> want{};
        want.fill(kLedOff);

        auto& ch = app.channels[app.selected_ch];
        auto& pat = ch.seq->pattern(app.active_pattern);
        const int live_step = app.is_playing ? static_cast<int>(app.live_step_index()) : -1;

        if (profile == HwLabProfile::FullDesk16) {
            // RED CNTRL mode = Strictly Momentary (zero toggled/permanently lit pads!).
            // Keep baseline LEDs OFF so BeatStep's own 0-latency Gate Red LED flashes strictly on press/release!
            // (BLUE SEQ LEDs are driven directly by BeatStep from our synced 0x53 step states!)
            want.fill(kLedOff);
        } else if (profile == HwLabProfile::AethelOne1Dial) {
            // Top-left 4 pads = Softkeys [SEQ | SND | FX | TRK]
            want[0] = (one_mode == 0) ? kLedBlue : kLedOff;
            want[1] = (one_mode == 1) ? kLedBlue : kLedOff;
            want[2] = (one_mode == 2) ? kLedPurple : kLedOff;
            want[3] = (one_mode == 3) ? kLedRed : kLedOff;
            // Bottom-left 4 pads = Thumb Keys [< | > | ACT | SHIFT]
            want[8]  = kLedBlue;
            want[9]  = kLedBlue;
            want[10] = (one_mode == 0 && pat.steps[app.selected_step].active) ? kLedPurple : kLedRed;
            want[11] = pad_down[11] ? kLedRed : kLedPurple;
        } else {
            // 3-Knob / 4-Knob Pocket: Pads 1-8 = 8-step page, Pads 9-12 = Nav/Bank/Mute/Shift
            const int base = pocket_step_page * 8;
            for (int i = 0; i < 8; ++i) {
                const int s = base + i;
                if (s >= app.num_steps) continue;
                if (s == live_step) want[i] = kLedRed;
                else if (step_has_plock(pat.steps[s])) want[i] = kLedPurple;
                else if (pat.steps[s].active) want[i] = kLedBlue;
            }
            want[8]  = pocket_step_page ? kLedPurple : kLedBlue;
            want[9]  = (pocket_knob_bank == 0) ? kLedBlue : (pocket_knob_bank == 1) ? kLedPurple : kLedRed;
            want[10] = ch.track->is_muted() ? kLedRed : kLedOff;
            want[11] = pad_down[11] ? kLedRed : kLedBlue;
        }

        for (int i = 0; i < 16; ++i) {
            if (want[i] != m_last_led[i]) {
                enqueue_arturia_write(0x10, static_cast<uint8_t>(0x70 + i), want[i]);
                m_last_led[i] = want[i];
            }
        }
        // Light BeatStep STOP LED (0x59) when the dedicated 2-Bus Encoder Page is active!
        const uint8_t want_stop_led = (profile == HwLabProfile::FullDesk16 && two_bus_encoder_page) ? kLedRed : kLedOff;
        if (want_stop_led != m_last_stop_led) {
            enqueue_arturia_write(0x10, 0x59, want_stop_led);
            m_last_stop_led = want_stop_led;
        }
    }
};

} // namespace aethel_groove

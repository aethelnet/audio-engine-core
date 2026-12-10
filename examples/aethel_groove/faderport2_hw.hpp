#pragma once
// ============================================================================
// AethelGroove — Native Bidirectional PreSonus FaderPort V2 (FP2) Controller
// ============================================================================
// Full "Zero Wasted Real Estate" Native Mode Integration:
//   - 100mm 14-Bit Motorized Touch Fader (Track Vol / Cutoff Flip / Master /
//     2-Bus Snapshot Morph / Hovered-Param Link & Lock + Live Auto-Ride!)
//   - Capacitive Fader Touch (0x68): yields motor instantly when touched!
//   - Live Cubic-Bezier Automation Recording (TOUCH / LATCH / WRITE / READ / OFF)
//   - ALL 25 Physical Buttons + Push-Encoder + Shift Layer + Footswitch (0x66)
//   - Full 7-Bit RGB LED Feedback (0x91 R / 0x92 G / 0x93 B) synced directly
//     to AethelGroove's CAD Track Accent Colors!
//
// Boot FP2 in Studio One / Native Mode: Hold NEXT while powering on -> press SOLO.
// ============================================================================

#include "groove_state.hpp"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>

#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
#include <alsa/asoundlib.h>
#endif

namespace aethel_groove {

class FaderPort2Controller {
public:
    // PreSonus FaderPort V2 (2018 / FP2) Native Mode MIDI Note IDs
    static constexpr uint8_t kBtnArm     = 0x00;
    static constexpr uint8_t kBtnBypass  = 0x03;
    static constexpr uint8_t kBtnLink    = 0x05;
    static constexpr uint8_t kBtnShiftAlt= 0x06; // Multi-fader Shift fallback
    static constexpr uint8_t kBtnSolo    = 0x08;
    static constexpr uint8_t kBtnMute    = 0x10;
    static constexpr uint8_t kBtnEncPush = 0x20;
    static constexpr uint8_t kBtnPan     = 0x2A;
    static constexpr uint8_t kBtnPrev    = 0x2E;
    static constexpr uint8_t kBtnNext    = 0x2F;
    static constexpr uint8_t kBtnChannel = 0x36;
    static constexpr uint8_t kBtnScroll  = 0x38;
    static constexpr uint8_t kBtnMaster  = 0x3A;
    static constexpr uint8_t kBtnClick   = 0x3B;
    static constexpr uint8_t kBtnSection = 0x3C;
    static constexpr uint8_t kBtnMarker  = 0x3D;
    static constexpr uint8_t kBtnShift   = 0x46;
    static constexpr uint8_t kBtnRead    = 0x4A;
    static constexpr uint8_t kBtnWrite   = 0x4B;
    static constexpr uint8_t kBtnTouch   = 0x4D;
    static constexpr uint8_t kBtnLoop    = 0x56;
    static constexpr uint8_t kBtnRew     = 0x5B;
    static constexpr uint8_t kBtnFF      = 0x5C;
    static constexpr uint8_t kBtnStop    = 0x5D;
    static constexpr uint8_t kBtnPlay    = 0x5E;
    static constexpr uint8_t kBtnRec     = 0x5F;
    static constexpr uint8_t kBtnFootSw  = 0x66;
    static constexpr uint8_t kBtnTouchFdr= 0x68;

    static constexpr uint8_t kCcEncoder    = 0x10; // CC 16 (Main Push-Encoder)
    static constexpr uint8_t kCcEncoderAlt = 0x3C; // CC 60 (Session Nav fallback)

    enum class EncMode : int {
        Pan = 0,
        Channel,
        Link,
        Scroll,
        Zoom,
        Master,
        Click,
        Section,
        Marker
    };

    enum class AutoMode : int {
        Off = 0,
        Read,
        Touch,
        Latch,
        Write
    };

    bool show_panel{false};
    bool invert_encoder{false}; // 1-click direction flip if firmware uses inverted bit-6 sign
    bool fader_flip_cutoff{false};   // SHIFT + PAN: Motorfader rides ODE/LPG Cutoff!
    bool master_fader_morph{false};  // In MASTER mode: toggle Motorfader between Master Vol & 2-Bus Morph!
    bool link_locked{false};         // SHIFT + LINK: Locks hovered UI slider onto FaderPort!

    EncMode enc_mode{EncMode::Channel};
    AutoMode auto_mode{AutoMode::Read};

    std::string device_name{"Not connected"};
    std::string last_action{"Plug in PreSonus FaderPort V2 (Native Mode)"};
    std::string last_raw_midi{"--"};

    FaderPort2Controller() {
        m_last_led_state.fill(0xFF);
        for (auto& rgb : m_last_rgb) rgb = {255, 255, 255};
    }

    ~FaderPort2Controller() {
        disconnect();
    }

    [[nodiscard]] bool is_connected() const noexcept { return m_connected; }
    [[nodiscard]] bool is_fader_touched() const noexcept { return m_fader_touched; }
    [[nodiscard]] float fader_norm() const noexcept { return m_cur_fader_norm; }

    static const char* enc_mode_name(EncMode m) noexcept {
        switch (m) {
            case EncMode::Pan:     return "PAN";
            case EncMode::Channel: return "CHANNEL";
            case EncMode::Link:    return "LINK";
            case EncMode::Scroll:  return "SCROLL";
            case EncMode::Zoom:    return "ZOOM";
            case EncMode::Master:  return "MASTER";
            case EncMode::Click:   return "CLICK/BPM";
            case EncMode::Section: return "SECTION";
            case EncMode::Marker:  return "MARKER/VIEW";
        }
        return "CHANNEL";
    }

    static const char* auto_mode_name(AutoMode m) noexcept {
        switch (m) {
            case AutoMode::Off:   return "OFF";
            case AutoMode::Read:  return "READ";
            case AutoMode::Touch: return "TOUCH";
            case AutoMode::Latch: return "LATCH";
            case AutoMode::Write: return "WRITE";
        }
        return "READ";
    }

    bool connect() {
        disconnect();
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (snd_seq_open(&m_seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
            m_seq = nullptr;
            device_name = "ALSA Seq unavailable";
            return false;
        }
        snd_seq_set_client_name(m_seq, "AethelGroove FaderPort2");
        m_local_port = snd_seq_create_simple_port(
            m_seq, "FaderPort2 I/O",
            SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ |
            SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (m_local_port < 0) {
            disconnect();
            return false;
        }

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
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (low.find("faderport") != std::string::npos ||
                low.find("presonus fp") != std::string::npos ||
                low.find("fp2") != std::string::npos) {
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
            device_name = "FaderPort V2 not found";
            return false;
        }

        if (snd_seq_connect_from(m_seq, m_local_port, found_client, found_port) < 0 ||
            snd_seq_connect_to(m_seq, m_local_port, found_client, found_port) < 0) {
            disconnect();
            device_name = "FP2 connect failed";
            return false;
        }

        m_remote_client = found_client;
        m_remote_port = found_port;
        m_connected = true;
        device_name = found_name + " (" + std::to_string(found_client) + ":" + std::to_string(found_port) + ")";
        last_action = "Connected! 100mm Motorfader + 25 Buttons + RGB Live";

        m_last_led_state.fill(0xFF);
        for (auto& rgb : m_last_rgb) rgb = {255, 255, 255};
        m_last_tx_pb = INT32_MIN;
        m_fader_touched = false;
        m_shift_down = false;
        m_latch_engaged = false;
        return true;
#else
        device_name = "Linux ALSA Seq required";
        return false;
#endif
    }

    void disconnect() {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (m_seq && m_connected) {
            // Turn off all FP2 LEDs cleanly on disconnect
            static constexpr uint8_t kAllLeds[] = {
                kBtnArm, kBtnBypass, kBtnLink, kBtnSolo, kBtnMute, kBtnPan,
                kBtnPrev, kBtnNext, kBtnChannel, kBtnScroll, kBtnMaster,
                kBtnClick, kBtnSection, kBtnMarker, kBtnShift, kBtnRead,
                kBtnWrite, kBtnTouch, kBtnLoop, kBtnRew, kBtnFF,
                kBtnStop, kBtnPlay, kBtnRec
            };
            for (uint8_t id : kAllLeds) {
                send_note_raw(0, id, 0);
            }
            snd_seq_drain_output(m_seq);
        }
        if (m_seq) {
            snd_seq_close(m_seq);
            m_seq = nullptr;
        }
#endif
        m_local_port = -1;
        m_remote_client = -1;
        m_remote_port = -1;
        m_connected = false;
    }

    void poll_and_sync(GrooveApp& app) {
        const auto now = std::chrono::steady_clock::now();

        if (!m_connected) {
            const double dt = std::chrono::duration<double>(now - m_last_probe).count();
            if (!m_tried_initial || dt >= 2.5) {
                m_tried_initial = true;
                m_last_probe = now;
                if (connect()) {
                    show_panel = true;
                }
            }
            return;
        }

        // Capture live hovered target whenever mouse hovers a slider (for LINK / LOCK!)
        if (app.hover_dial.active && app.hover_dial.adjust) {
            m_last_hover = app.hover_dial;
            if (!link_locked) {
                m_locked_target = app.hover_dial;
            }
        }

        // Reset latch engagement when transport stops
        if (!app.is_playing) {
            m_latch_engaged = false;
        }

#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        snd_seq_event_t* ev = nullptr;
        while (snd_seq_event_input(m_seq, &ev) > 0 && ev) {
            if (ev->type == SND_SEQ_EVENT_PITCHBEND) {
                const int raw_pb = ev->data.control.value; // ALSA signed [-8192 .. +8191]
                const float norm = std::clamp((static_cast<float>(raw_pb) + 8192.0f) / 16383.0f, 0.0f, 1.0f);
                char rbuf[48];
                std::snprintf(rbuf, sizeof(rbuf), "PB %+d (%.1f%%)", raw_pb, norm * 100.0f);
                last_raw_midi = rbuf;
                handle_fader_move(app, norm, now);
            } else if (ev->type == SND_SEQ_EVENT_NOTEON || ev->type == SND_SEQ_EVENT_NOTEOFF) {
                const uint8_t note = ev->data.note.note;
                const uint8_t vel = (ev->type == SND_SEQ_EVENT_NOTEOFF) ? 0 : ev->data.note.velocity;
                const bool pressed = (vel > 0);
                char rbuf[48];
                std::snprintf(rbuf, sizeof(rbuf), "NOTE 0x%02X (%u) %s", note, note, pressed ? "DN" : "UP");
                last_raw_midi = rbuf;
                handle_button(app, note, pressed, now);
            } else if (ev->type == SND_SEQ_EVENT_CONTROLLER) {
                const uint8_t cc = static_cast<uint8_t>(ev->data.control.param);
                const int val = ev->data.control.value;
                char rbuf[48];
                std::snprintf(rbuf, sizeof(rbuf), "CC %u (0x%02X) = %d", cc, cc, val);
                last_raw_midi = rbuf;
                if (cc == kCcEncoder || cc == kCcEncoderAlt) {
                    int delta = decode_encoder_delta(val);
                    if (invert_encoder) delta = -delta;
                    if (delta != 0) handle_encoder_turn(app, delta);
                }
            }
        }
#endif

        // Continuous automation writing when WRITE or LATCH is armed while playing!
        if (app.is_playing && (auto_mode == AutoMode::Write || (auto_mode == AutoMode::Latch && m_latch_engaged))) {
            record_fader_automation(app, m_cur_fader_norm);
        }

        // Sync 100mm Motorfader + All 24 LEDs & RGB Track Accent Colors!
        sync_motor_fader(app, now);
        sync_leds(app);
    }

    // Compact CAD-Styled Hardware Telemetry Strip (only shown when toggled or FP2 connected)
    void render_panel(GrooveApp& app) {
        if (!show_panel) return;
        const float h = app.sc(64.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.11f, 0.13f, 0.16f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.24f, 0.30f, 0.38f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.94f, 0.96f, 1.0f));
        ImGui::BeginChild("##FaderPort2Panel", ImVec2(0.0f, h), true);

        const float sh = app.sm_btn_h();
        ImGui::TextColored(m_connected ? ImVec4(0.22f, 0.88f, 0.62f, 1.0f) : ImVec4(0.92f, 0.56f, 0.24f, 1.0f),
                           "%s FP2", m_connected ? "●" : "○");
        ImGui::SameLine(0.0f, app.sc(6.0f));
        ImGui::TextDisabled("%s", device_name.c_str());

        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::TextColored(ImVec4(0.45f, 0.82f, 0.98f, 1.0f),
                           "FADER: %s (%.0f%%)%s",
                           active_fader_role_label(app).c_str(),
                           m_cur_fader_norm * 100.0f,
                           m_fader_touched ? " [TOUCH]" : "");

        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::TextColored(ImVec4(0.96f, 0.76f, 0.32f, 1.0f),
                           "ENC: %s | AUTO: %s",
                           enc_mode_name(enc_mode), auto_mode_name(auto_mode));

        ImGui::SameLine(0.0f, app.sc(10.0f));
        if (ImGui::Button(invert_encoder ? "Enc: INV" : "Enc: STD", ImVec2(0.0f, sh))) {
            invert_encoder = !invert_encoder;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Flip FaderPort rotary encoder direction if CW/CCW is inverted");

        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("Reconnect##fp2re", ImVec2(0.0f, sh))) {
            connect();
        }
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("Hide##fp2hide", ImVec2(0.0f, sh))) {
            show_panel = false;
        }

        // Row 2: Action Telemetry + Raw MIDI Debugger + Shortcut Cheat-Sheet
        ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.65f, 1.0f), "%s%s",
                           shift_active() ? "[SHIFT] " : "", last_action.c_str());
        ImGui::SameLine(0.0f, app.sc(12.0f));
        ImGui::TextDisabled("| MIDI: %s | Shift+Master/Click/Sec/Mrk=F1..F4 · <<+>>=RTZ · Shift+Prev/Next=Undo/Redo · Shift+Ch=Save",
                            last_raw_midi.c_str());

        ImGui::EndChild();
        ImGui::PopStyleColor(3);
    }

private:
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
    snd_seq_t* m_seq{nullptr};
#endif
    int m_local_port{-1};
    int m_remote_client{-1};
    int m_remote_port{-1};
    bool m_connected{false};
    bool m_tried_initial{false};
    std::chrono::steady_clock::time_point m_last_probe{};

    bool m_shift_down{false};
    bool m_shift_latched{false};
    bool m_shift_used_combo{false};
    std::chrono::steady_clock::time_point m_shift_down_at{};
    bool m_rew_down{false};
    bool m_ff_down{false};
    bool m_rtz_fired{false};
    std::chrono::steady_clock::time_point m_last_rew_tap{};
    bool m_fader_touched{false};
    bool m_latch_engaged{false};
    float m_cur_fader_norm{0.75f};
    float m_link_fader_anchor{0.5f};
    int32_t m_last_tx_pb{INT32_MIN};
    std::chrono::steady_clock::time_point m_fader_motor_guard_until{};
    std::chrono::steady_clock::time_point m_last_motor_tx{};
    std::deque<std::chrono::steady_clock::time_point> m_tap_times{};

    HoverDialTarget m_last_hover{};
    HoverDialTarget m_locked_target{};

    std::array<uint8_t, 128> m_last_led_state{};
    std::array<std::array<uint8_t, 3>, 128> m_last_rgb{};

    // Pro Console Fader Taper: 0.75 = exact 0 dB (1.0x unity), 1.0 = +3.5 dB (1.5x)
    static float norm_to_gain(float norm, float max_gain = 1.5f) noexcept {
        const float n = std::clamp(norm, 0.0f, 1.0f);
        if (n <= 0.002f) return 0.0f;
        if (n <= 0.75f) {
            return std::pow(n / 0.75f, 1.65f);
        }
        return 1.0f + ((n - 0.75f) / 0.25f) * (max_gain - 1.0f);
    }

    static float gain_to_norm(float gain, float max_gain = 1.5f) noexcept {
        const float g = std::clamp(gain, 0.0f, max_gain);
        if (g <= 1e-4f) return 0.0f;
        if (g <= 1.0f) {
            return 0.75f * std::pow(g, 1.0f / 1.65f);
        }
        return 0.75f + ((g - 1.0f) / std::max(0.01f, max_gain - 1.0f)) * 0.25f;
    }

    static float norm_to_cutoff(float norm) noexcept {
        return 40.0f * std::pow(16000.0f / 40.0f, std::clamp(norm, 0.0f, 1.0f));
    }

    static float cutoff_to_norm(float fc) noexcept {
        const float c = std::clamp(fc, 40.0f, 16000.0f);
        return std::clamp(std::log(c / 40.0f) / std::log(16000.0f / 40.0f), 0.0f, 1.0f);
    }

    static int decode_encoder_delta(int val) noexcept {
        // PreSonus FP2 Native / MCU relative sign-magnitude:
        // 0x01..0x3F (1..63) = CW (+steps), 0x41..0x7F (65..127) = CCW (-(val & 0x3F))
        if (val <= 0 || val == 64) return 0;
        if (val < 64) return std::min(val, 8);
        return -std::min(val & 0x3F, 8);
    }

    std::string active_fader_role_label(const GrooveApp& app) const {
        if (enc_mode == EncMode::Master) {
            return master_fader_morph ? "2-BUS MORPH" : "MASTER VOL";
        }
        if (enc_mode == EncMode::Link && (link_locked || m_last_hover.active)) {
            const auto& tgt = link_locked ? m_locked_target : m_last_hover;
            return (link_locked ? "LOCK: " : "LINK: ") + tgt.label;
        }
        if (fader_flip_cutoff) {
            return "CH" + std::to_string(app.selected_ch + 1) + " CUTOFF";
        }
        return "CH" + std::to_string(app.selected_ch + 1) + " VOL";
    }

    void send_note_raw(uint8_t ch, uint8_t note, uint8_t vel) noexcept {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq || !m_connected) return;
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, m_local_port);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_ev_set_noteon(&ev, ch, note, vel);
        snd_seq_event_output_direct(m_seq, &ev);
#else
        (void)ch; (void)note; (void)vel;
#endif
    }

    void set_led(uint8_t id, uint8_t state) noexcept {
        // state: 0x00 = Off, 0x7F = On, 0x01 = Flash
        if (id >= 128) return;
        if (m_last_led_state[id] == state) return;
        m_last_led_state[id] = state;
        send_note_raw(0, id, state);
    }

    void set_rgb_led(uint8_t id, uint8_t state, uint8_t r7, uint8_t g7, uint8_t b7) noexcept {
        if (id >= 128) return;
        r7 = std::min<uint8_t>(r7, 127);
        g7 = std::min<uint8_t>(g7, 127);
        b7 = std::min<uint8_t>(b7, 127);
        if (m_last_rgb[id][0] != r7 || m_last_rgb[id][1] != g7 || m_last_rgb[id][2] != b7) {
            m_last_rgb[id] = {r7, g7, b7};
            send_note_raw(1, id, r7);
            send_note_raw(2, id, g7);
            send_note_raw(3, id, b7);
        }
        set_led(id, state);
    }

    void send_fader_pb(int32_t pb) noexcept {
#if defined(__linux__) && defined(AETHEL_HAS_ALSA_SEQ)
        if (!m_seq || !m_connected) return;
        pb = std::clamp<int32_t>(pb, -8192, 8191);
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, m_local_port);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_ev_set_pitchbend(&ev, 0, pb);
        snd_seq_event_output_direct(m_seq, &ev);
        m_last_tx_pb = pb;
#else
        (void)pb;
#endif
    }

    void record_fader_automation(GrooveApp& app, float norm) {
        if (app.num_channels <= 0) return;
        auto& ch = app.channels[app.selected_ch];
        const int pat = std::clamp(app.active_pattern, 0, kNumAutoPatterns - 1);
        const int ap = fader_flip_cutoff ? static_cast<int>(AutoParam::OdeCutoff)
                                         : static_cast<int>(AutoParam::TrackVol);
        auto& lane = ch.ode_lpg->auto_lane(pat, ap);
        auto& m = lane.mseg;

        // If lane isn't yet initialized to 12 smooth nodes, seed flat from current value
        const float y_val = fader_flip_cutoff
            ? std::clamp(norm, 0.0f, 1.0f)
            : std::clamp(norm_to_gain(norm, 1.0f), 0.0f, 1.0f);

        if (!lane.enabled.load(std::memory_order_relaxed) || m.num_pts.load(std::memory_order_relaxed) < kMaxMsegPoints) {
            for (int i = 0; i < kMaxMsegPoints; ++i) {
                const float x = static_cast<float>(i) / static_cast<float>(kMaxMsegPoints - 1);
                m.px[i].store(x, std::memory_order_relaxed);
                m.py[i].store(y_val, std::memory_order_relaxed);
                m.in_dx[i].store(0.0f, std::memory_order_relaxed);
                m.in_dy[i].store(0.0f, std::memory_order_relaxed);
                m.out_dx[i].store(0.0f, std::memory_order_relaxed);
                m.out_dy[i].store(0.0f, std::memory_order_relaxed);
                m.node_type[i].store(static_cast<int>(BezierNodeType::Smooth), std::memory_order_relaxed);
            }
            m.num_pts.store(kMaxMsegPoints, std::memory_order_release);
            lane.enabled.store(true, std::memory_order_release);
        }

        const float phase = std::clamp(ch.ode_lpg->auto_playhead_phase(), 0.0f, 1.0f);
        const int slot = std::clamp(static_cast<int>(std::lround(phase * static_cast<float>(kMaxMsegPoints - 1))),
                                    0, kMaxMsegPoints - 1);
        m.py[slot].store(y_val, std::memory_order_relaxed);
        m.auto_smooth_node(slot, BezierNodeType::Smooth);
        if (slot > 0) m.clamp_node_handles(slot - 1);
        if (slot + 1 < kMaxMsegPoints) m.clamp_node_handles(slot + 1);
    }

    void handle_fader_move(GrooveApp& app, float norm, std::chrono::steady_clock::time_point now) {
        m_cur_fader_norm = norm;
        m_fader_motor_guard_until = now + std::chrono::milliseconds(110);
        if (app.num_channels <= 0) return;

        if (enc_mode == EncMode::Master) {
            if (master_fader_morph && app.master_chain) {
                app.apply_two_bus_morph(norm);
                const int mz = std::clamp(static_cast<int>(std::lround(norm * 3.0f)), 0, 3);
                char buf[72];
                std::snprintf(buf, sizeof(buf), "2-Bus Morph %.0f%% (%c:%s)",
                              norm * 100.0f, 'A' + mz, app.two_bus_snaps[mz].name.c_str());
                last_action = buf;
            } else {
                const float g = norm_to_gain(norm, 1.4f);
                app.mixer.set_master_volume(g);
                char buf[48];
                std::snprintf(buf, sizeof(buf), "Master Vol %.0f%%", g * 100.0f);
                last_action = buf;
            }
            return;
        }

        if (enc_mode == EncMode::Link) {
            auto& tgt = link_locked ? m_locked_target : m_last_hover;
            if (tgt.active && tgt.adjust) {
                const float diff = norm - m_link_fader_anchor;
                const int steps = static_cast<int>(std::trunc(diff * 40.0f));
                if (steps != 0) {
                    m_link_fader_anchor += static_cast<float>(steps) / 40.0f;
                    const std::string res = tgt.adjust(app, steps);
                    last_action = (link_locked ? "LOCK " : "LINK ") + res;
                }
                return;
            }
        }

        auto& ch = app.channels[app.selected_ch];
        if (fader_flip_cutoff) {
            const float fc = norm_to_cutoff(norm);
            ch.ode_lpg->set_cutoff_hz(fc);
            if (ch.ode_lpg->mode() == 0) ch.ode_lpg->set_mode(1); // Auto-enable LP if OFF!
            char buf[56];
            std::snprintf(buf, sizeof(buf), "CH%d Cutoff %.0f Hz", app.selected_ch + 1, fc);
            last_action = buf;
        } else {
            const float g = norm_to_gain(norm, 1.5f);
            ch.track->set_gain(g);
            char buf[56];
            std::snprintf(buf, sizeof(buf), "CH%d Vol %.0f%%", app.selected_ch + 1, g * 100.0f);
            last_action = buf;
        }

        if (app.is_playing) {
            if (auto_mode == AutoMode::Write || auto_mode == AutoMode::Touch) {
                record_fader_automation(app, norm);
            } else if (auto_mode == AutoMode::Latch) {
                m_latch_engaged = true;
                record_fader_automation(app, norm);
            }
        }
    }

    [[nodiscard]] bool shift_active() const noexcept {
        return m_shift_down || m_shift_latched;
    }

    void handle_button(GrooveApp& app, uint8_t note, bool pressed, std::chrono::steady_clock::time_point now) {
        // Capacitive Fader Touch Sensor (0x68)
        if (note == kBtnTouchFdr) {
            m_fader_touched = pressed;
            if (!pressed) {
                m_fader_motor_guard_until = now + std::chrono::milliseconds(100);
            } else {
                m_link_fader_anchor = m_cur_fader_norm;
                if (app.is_playing && auto_mode == AutoMode::Latch) {
                    m_latch_engaged = true;
                }
            }
            return;
        }

        // Smart Shift Modifier (0x46 / 0x06):
        //   - Hold SHIFT + button = Momentary Shift (clears on release)
        //   - Quick tap SHIFT alone (< 340ms) = One-Handed Shift Latch (flashes LED, auto-clears after 1 combo!)
        if (note == kBtnShift || note == kBtnShiftAlt) {
            if (pressed) {
                if (m_shift_latched) {
                    m_shift_latched = false;
                    m_shift_down = false;
                    last_action = "SHIFT OFF";
                } else {
                    m_shift_down = true;
                    m_shift_used_combo = false;
                    m_shift_down_at = now;
                    last_action = "SHIFT (Hold or Tap for 1-Hand Layer: F1..F4, Undo/Redo, Save, Lock, Flip, Zoom)";
                }
            } else {
                const double held_ms = std::chrono::duration<double, std::milli>(now - m_shift_down_at).count();
                m_shift_down = false;
                if (!m_shift_used_combo && held_ms < 340.0) {
                    m_shift_latched = true;
                    last_action = "SHIFT LATCHED (Press any button for Shift function, or Shift to cancel)";
                }
            }
            return;
        }

        // Track Rewind / Fast-Forward held state (for LED feedback + simultaneous << + >> = RTZ!)
        if (note == kBtnRew) {
            m_rew_down = pressed;
            if (!pressed) { m_rtz_fired = false; return; }
        } else if (note == kBtnFF) {
            m_ff_down = pressed;
            if (!pressed) { m_rtz_fired = false; return; }
        }

        // Simultaneous << + >> = Official PreSonus Return-to-Zero (Bar 1, Pattern 1, Step 1!)
        if (pressed && m_rew_down && m_ff_down && !m_rtz_fired) {
            m_rtz_fired = true;
            app.mixer.clock().set_sample_position(0);
            app.song_play_idx = 0;
            app.select_pattern(0, true);
            app.selected_step = 0;
            app.tracker_row = 0;
            app.sync_page_to_step(0);
            last_action = "RTZ (<< + >>) -> Pattern 1 / Bar 1 / Step 1";
            app.status_banner = last_action;
            return;
        }

        // Footswitch (0x66): Hands-Free Play / Stop!
        if (note == kBtnFootSw) {
            if (pressed) {
                app.set_playing(!app.is_playing);
                last_action = app.is_playing ? "Footswitch -> PLAY" : "Footswitch -> STOP";
            }
            return;
        }

        if (!pressed) return; // All other buttons act crisply on press!
        if (app.num_channels <= 0) return;
        auto& ch = app.channels[app.selected_ch];

        const bool sh = shift_active();
        if (sh) {
            m_shift_used_combo = true;
            m_shift_latched = false; // Auto-consume one-handed Shift Latch after executing action!
        }

        switch (note) {
            case kBtnSolo:
                if (sh) {
                    // Silkscreen: Clear! Clears all active Solos if any are active; otherwise toggles CUE -> Phones!
                    bool any_solo = false;
                    for (int c = 0; c < app.num_channels; ++c) {
                        if (app.channels[c].track && app.channels[c].track->is_solo()) { any_solo = true; break; }
                    }
                    if (any_solo) {
                        for (int c = 0; c < app.num_channels; ++c) {
                            if (app.channels[c].track) app.channels[c].track->set_solo(false);
                        }
                        last_action = "SOLO CLEAR (All Solos Off)";
                    } else {
                        const bool nxt = !ch.track->is_cue();
                        ch.track->set_cue(nxt);
                        last_action = "CH" + std::to_string(app.selected_ch + 1) + (nxt ? " CUE -> PHONES ON" : " CUE OFF");
                    }
                    app.status_banner = last_action;
                } else {
                    const bool nxt = !ch.track->is_solo();
                    ch.track->set_solo(nxt);
                    last_action = "CH" + std::to_string(app.selected_ch + 1) + (nxt ? " SOLO ON" : " SOLO OFF");
                }
                break;

            case kBtnMute:
                if (sh) {
                    // Silkscreen: Clear! Unmutes all tracks
                    for (int c = 0; c < app.num_channels; ++c) app.channels[c].track->set_mute(false);
                    last_action = "MUTE CLEAR (All Tracks Unmuted)";
                    app.status_banner = last_action;
                } else {
                    const bool nxt = !ch.track->is_muted();
                    ch.track->set_mute(nxt);
                    last_action = "CH" + std::to_string(app.selected_ch + 1) + (nxt ? " MUTED" : " UNMUTED");
                }
                break;

            case kBtnArm:
                if (sh) {
                    // Silkscreen: All! Toggles Drone Hold (Synth/SFZ) or Auto-Beatmatch Loops (Sample)
                    if (ch.kind == ChannelKind::SynthVoice) {
                        app.toggle_synth_drone(app.selected_ch);
                        last_action = "Toggled Drone Hold";
                    } else {
                        app.auto_beatmatch_loops = !app.auto_beatmatch_loops;
                        last_action = app.auto_beatmatch_loops ? "Auto-Beatmatch Loops: ON" : "Auto-Beatmatch Loops: OFF";
                        app.status_banner = last_action;
                    }
                } else {
                    app.rec_armed = !app.rec_armed;
                    last_action = app.rec_armed ? "REC ARMED" : "REC DISARMED";
                }
                break;

            case kBtnBypass:
                if (sh) {
                    // Silkscreen: All! Global 2-Bus Mastering Chain A/B Bypass!
                    if (app.master_chain) {
                        const bool byp = !app.master_chain->chain_bypass();
                        app.master_chain->set_chain_bypass(byp);
                        last_action = byp ? "BYPASS ALL -> 2-BUS MASTERING BYPASSED (A/B)" : "2-BUS MASTERING ACTIVE";
                        app.status_banner = last_action;
                    }
                } else {
                    if (ch.wasm_fx) {
                        const bool byp = !ch.wasm_fx->is_bypassed();
                        ch.wasm_fx->set_bypassed(byp);
                        last_action = "CH" + std::to_string(app.selected_ch + 1) + (byp ? " WASM FX BYPASSED" : " WASM FX ACTIVE");
                    } else {
                        const int cur_m = ch.ode_lpg->mode();
                        ch.ode_lpg->set_mode(cur_m == 0 ? 1 : 0);
                        last_action = "CH" + std::to_string(app.selected_ch + 1) + (cur_m == 0 ? " ODE FILTER ON" : " ODE FILTER BYPASSED");
                    }
                    app.status_banner = last_action;
                }
                break;

            case kBtnTouch:
                if (sh) {
                    // Silkscreen: Latch!
                    auto_mode = AutoMode::Latch;
                    last_action = "AUTO: LATCH (holds written fader curve)";
                } else {
                    auto_mode = AutoMode::Touch;
                    last_action = "AUTO: TOUCH (writes while touching fader)";
                }
                app.status_banner = last_action;
                break;

            case kBtnWrite:
                if (sh) {
                    // Silkscreen: Trim! Clears/resets current track automation lane cleanly
                    const int pat = std::clamp(app.active_pattern, 0, kNumAutoPatterns - 1);
                    const int ap = fader_flip_cutoff ? static_cast<int>(AutoParam::OdeCutoff)
                                                     : static_cast<int>(AutoParam::TrackVol);
                    ch.ode_lpg->auto_lane(pat, ap).clear(ap == static_cast<int>(AutoParam::TrackVol) ? 1.0f : 0.5f);
                    last_action = std::string("TRIM/CLEAR Auto Lane (") + (fader_flip_cutoff ? "Cutoff" : "Vol") + ")";
                    app.status_banner = last_action;
                } else {
                    auto_mode = AutoMode::Write;
                    last_action = "AUTO: WRITE (continuous fader record!)";
                    app.status_banner = last_action;
                }
                break;

            case kBtnRead:
                if (sh) {
                    // Silkscreen: Off!
                    auto_mode = AutoMode::Off;
                    const int pat = std::clamp(app.active_pattern, 0, kNumAutoPatterns - 1);
                    const int ap = fader_flip_cutoff ? static_cast<int>(AutoParam::OdeCutoff)
                                                     : static_cast<int>(AutoParam::TrackVol);
                    ch.ode_lpg->auto_lane(pat, ap).enabled.store(false, std::memory_order_release);
                    last_action = "AUTO: OFF";
                } else {
                    auto_mode = AutoMode::Read;
                    last_action = "AUTO: READ (Motorfader rides automation!)";
                }
                app.status_banner = last_action;
                break;

            case kBtnLink:
                if (sh) {
                    // Silkscreen: Lock!
                    if (link_locked) {
                        link_locked = false;
                        last_action = "LINK UNLOCKED";
                    } else if (m_last_hover.active && m_last_hover.adjust) {
                        m_locked_target = m_last_hover;
                        link_locked = true;
                        enc_mode = EncMode::Link;
                        m_link_fader_anchor = m_cur_fader_norm;
                        last_action = "LOCKED -> " + m_locked_target.label;
                    } else {
                        last_action = "Hover any UI slider first, then SHIFT+LINK";
                    }
                    app.status_banner = last_action;
                } else {
                    enc_mode = EncMode::Link;
                    m_link_fader_anchor = m_cur_fader_norm;
                    last_action = "MODE: LINK (hover any slider -> turn Encoder or Fader!)";
                }
                break;

            case kBtnPan:
                if (sh) {
                    // Silkscreen: Flip! Motorfader flips between Track Volume & ODE/LPG Cutoff!
                    fader_flip_cutoff = !fader_flip_cutoff;
                    if (enc_mode == EncMode::Master) enc_mode = EncMode::Pan;
                    m_last_tx_pb = INT32_MIN;
                    last_action = fader_flip_cutoff ? "FADER FLIP -> ODE/LPG CUTOFF" : "FADER FLIP -> TRACK VOLUME";
                    app.status_banner = last_action;
                } else {
                    enc_mode = EncMode::Pan;
                    last_action = "MODE: PAN (Encoder=Pan, Push=Center, Shift+Pan=Cutoff Flip)";
                }
                break;

            case kBtnChannel:
                if (sh) {
                    // SHIFT + CHANNEL -> Instant Hardware Kit Save!
                    const std::string kp = GrooveApp::default_kit_path();
                    if (app.save_kit(kp)) {
                        app.save_autosave(true);
                        last_action = "SAVED KIT -> default_kit.txt";
                        app.status_banner = "Saved kit [FP2 Shift+Channel] -> " + kp;
                    } else {
                        last_action = "Save failed";
                    }
                } else {
                    enc_mode = EncMode::Channel;
                    fader_flip_cutoff = false;
                    m_last_tx_pb = INT32_MIN;
                    last_action = "MODE: CHANNEL (Encoder=Track, Fader=Track Vol)";
                }
                break;

            case kBtnScroll:
                if (sh) {
                    // Silkscreen: Zoom!
                    enc_mode = EncMode::Zoom;
                    last_action = "MODE: ZOOM (Encoder=Wave Zoom / Track Steps 4-64)";
                } else {
                    enc_mode = EncMode::Scroll;
                    last_action = "MODE: SCROLL (Encoder=Step/Wave Scroll, Push=Toggle Step)";
                }
                break;

            case kBtnMaster:
                if (sh) {
                    // Silkscreen: F1! Matches AethelGroove F1 (FL Rack <-> Renoise Tracker)!
                    if (app.view == Perspective::FlRack) {
                        app.view = Perspective::RenoiseTracker;
                    } else if (app.view == Perspective::RenoiseTracker) {
                        app.view = Perspective::FlRack;
                    } else {
                        app.view = app.last_seq_view;
                    }
                    app.last_seq_view = app.view;
                    last_action = (app.view == Perspective::FlRack) ? "F1 -> FL RACK" : "F1 -> RENOISE TRACKER";
                } else {
                    if (enc_mode == EncMode::Master) {
                        master_fader_morph = !master_fader_morph;
                    }
                    enc_mode = EncMode::Master;
                    m_last_tx_pb = INT32_MIN;
                    last_action = master_fader_morph
                        ? "MODE: MASTER (Fader=2-Bus Snapshot Morph A..D!)"
                        : "MODE: MASTER (Fader=Master Vol | Encoder=2-Bus Morph | Press again for Morph Fader)";
                    app.status_banner = last_action;
                }
                break;

            case kBtnClick:
                if (sh) {
                    // Silkscreen: F2! Matches AethelGroove F2 (Sample/SFZ Editor <-> Synth Editor)!
                    if (app.view == Perspective::SampleEditor) {
                        app.view = Perspective::SynthEditor;
                    } else if (app.view == Perspective::SynthEditor) {
                        app.view = Perspective::SampleEditor;
                    } else {
                        app.view = app.last_inst_view;
                    }
                    app.last_inst_view = app.view;
                    last_action = (app.view == Perspective::SampleEditor) ? "F2 -> SAMPLE / SFZ EDITOR" : "F2 -> SYNTH EDITOR";
                } else {
                    enc_mode = EncMode::Click;
                    last_action = "MODE: CLICK/BPM (Encoder=BPM, Push=Tap Tempo)";
                }
                break;

            case kBtnSection:
                if (sh) {
                    // Silkscreen: F3! Matches AethelGroove F3 (Modulation & Automation)!
                    app.view = Perspective::Modulation;
                    last_action = "F3 -> MODULATION & AUTOMATION";
                } else {
                    enc_mode = EncMode::Section;
                    last_action = app.is_sfz_channel(app.selected_ch) && app.view == Perspective::SampleEditor
                        ? "MODE: SECTION (Encoder=SFZ Region, Push=Audition)"
                        : "MODE: SECTION (Encoder=Pattern P1..P16, Push=Switch)";
                }
                break;

            case kBtnMarker:
                if (sh) {
                    // Silkscreen: F4! Matches AethelGroove F4 (CAD Mixer & 2-Bus Mastering)!
                    app.view = Perspective::Mixer;
                    last_action = "F4 -> CAD MIXER & 2-BUS";
                } else {
                    enc_mode = EncMode::Marker;
                    last_action = "MODE: MARKER/VIEW (Encoder=Switch Tab, Push=Browser)";
                }
                break;

            case kBtnPrev:
                if (sh) {
                    // Silkscreen: Undo!
                    last_action = app.undo() ? "UNDO [Shift+Prev]" : "Nothing to Undo";
                    app.status_banner = last_action;
                } else {
                    step_prev_next(app, -1);
                }
                break;

            case kBtnNext:
                if (sh) {
                    // Silkscreen: Redo!
                    last_action = app.redo() ? "REDO [Shift+Next]" : "Nothing to Redo";
                    app.status_banner = last_action;
                } else {
                    step_prev_next(app, +1);
                }
                break;

            case kBtnEncPush:
                handle_encoder_push(app, now);
                break;

            case kBtnLoop:
                if (sh) {
                    if (app.is_sfz_channel(app.selected_ch)) {
                        app.sfz_auto_follow = !app.sfz_auto_follow;
                        last_action = app.sfz_auto_follow ? "SFZ Auto-Follow: ON" : "SFZ Auto-Follow: OFF";
                    } else if (ch.kind == ChannelKind::SampleSlot) {
                        const auto lm = ch.seq->loop_mode();
                        const auto nxt = (lm == audio_core::sequencer::LoopMode::Off)
                            ? audio_core::sequencer::LoopMode::Forward
                            : audio_core::sequencer::LoopMode::Off;
                        ch.seq->set_loop_mode(nxt);
                        last_action = (nxt == audio_core::sequencer::LoopMode::Forward) ? "Sample Loop: ON" : "Sample Loop: OFF";
                    }
                    app.status_banner = last_action;
                } else {
                    app.song_mode = !app.song_mode;
                    last_action = app.song_mode ? "SONG CHAIN MODE" : "PATTERN LOOP MODE";
                    app.status_banner = last_action;
                }
                break;

            case kBtnRew: {
                const double since_last = std::chrono::duration<double>(now - m_last_rew_tap).count();
                m_last_rew_tap = now;
                if (sh) {
                    // SHIFT + << -> Hard Rewind to Bar 1 / Step 1!
                    app.mixer.clock().set_sample_position(0);
                    app.selected_step = 0;
                    app.tracker_row = 0;
                    app.sync_page_to_step(0);
                    last_action = "REWIND -> Bar 1 / Step 1";
                } else if (app.is_playing && since_last > 0.75 && app.live_step_index() >= 2) {
                    // 1st tap mid-bar while playing -> Snap cleanly back to Step 1 / Bar 1 (2nd tap < 750ms goes Prev Pattern!)
                    app.mixer.clock().set_sample_position(0);
                    app.selected_step = 0;
                    app.tracker_row = 0;
                    app.sync_page_to_step(0);
                    last_action = "<< Bar 1 (tap again -> Prev Pattern)";
                } else if (app.song_mode && !app.song_chain.empty()) {
                    const int n_song = static_cast<int>(app.song_chain.size());
                    app.song_play_idx = (app.song_play_idx - 1 + n_song) % n_song;
                    app.select_pattern(app.song_chain[static_cast<size_t>(app.song_play_idx)], !app.is_playing);
                    last_action = "<< Song Slot " + std::to_string(app.song_play_idx + 1) + " (P" + std::to_string(app.active_pattern + 1) + ")";
                } else {
                    const int np = (app.active_pattern - 1 + app.num_patterns) % std::max(1, app.num_patterns);
                    app.select_pattern(np, !app.is_playing);
                    last_action = "<< Pattern P" + std::to_string(np + 1);
                }
                app.status_banner = last_action;
                break;
            }

            case kBtnFF:
                if (sh) {
                    auto& pat = ch.seq->pattern(app.active_pattern);
                    const bool is32 = (pat.subdivision == audio_core::sequencer::StepSubdivision::ThirtySecond);
                    pat.subdivision = is32 ? audio_core::sequencer::StepSubdivision::Sixteenth
                                           : audio_core::sequencer::StepSubdivision::ThirtySecond;
                    pat.num_steps = is32 ? 16 : 32;
                    last_action = is32 ? "Grid -> 1/16 (16 steps)" : "Grid -> 1/32 (32 steps)";
                } else if (app.song_mode && !app.song_chain.empty()) {
                    const int n_song = static_cast<int>(app.song_chain.size());
                    app.song_play_idx = (app.song_play_idx + 1) % n_song;
                    app.select_pattern(app.song_chain[static_cast<size_t>(app.song_play_idx)], !app.is_playing);
                    last_action = ">> Song Slot " + std::to_string(app.song_play_idx + 1) + " (P" + std::to_string(app.active_pattern + 1) + ")";
                } else {
                    const int np = (app.active_pattern + 1) % std::max(1, app.num_patterns);
                    app.select_pattern(np, !app.is_playing);
                    last_action = ">> Pattern P" + std::to_string(np + 1);
                }
                app.status_banner = last_action;
                break;

            case kBtnStop:
                if (sh || !app.is_playing) {
                    app.panic_stop_all_voices(true);
                    last_action = "AUDIO PANIC (All Voices Stopped)";
                } else {
                    app.set_playing(false);
                    last_action = "STOP";
                }
                break;

            case kBtnPlay:
                if (sh) {
                    app.mixer.clock().set_sample_position(0);
                    app.set_playing(true);
                    last_action = "RESTART -> Bar 1 PLAY";
                } else {
                    app.set_playing(!app.is_playing);
                    last_action = app.is_playing ? "PLAY" : "PAUSE";
                }
                break;

            case kBtnRec:
                if (sh) {
                    // Always-available Track CUE -> Headphone Pre-Fader Listen!
                    const bool nxt = !ch.track->is_cue();
                    ch.track->set_cue(nxt);
                    last_action = "CH" + std::to_string(app.selected_ch + 1) + (nxt ? " CUE -> PHONES ON" : " CUE OFF");
                    app.status_banner = last_action;
                } else {
                    app.rec_armed = !app.rec_armed;
                    last_action = app.rec_armed ? "REC ARMED" : "REC OFF";
                }
                break;

            default:
                break;
        }
    }

    void step_prev_next(GrooveApp& app, int dir) {
        if (enc_mode == EncMode::Section) {
            if (app.is_sfz_channel(app.selected_ch) && app.view == Perspective::SampleEditor) {
                auto inst = app.channels[app.selected_ch].synth->sfz().instrument();
                if (inst && !inst->regions.empty()) {
                    const int n = static_cast<int>(inst->regions.size());
                    app.sfz_auto_follow = false;
                    app.sfz_sel_region = (app.sfz_sel_region + dir + n) % n;
                    app.channels[app.selected_ch].synth->sfz().request_audition_region(app.sfz_sel_region, 0.90f);
                    last_action = "SFZ Region " + std::to_string(app.sfz_sel_region + 1) + "/" + std::to_string(n);
                }
            } else {
                const int np = (app.active_pattern + dir + app.num_patterns) % std::max(1, app.num_patterns);
                app.select_pattern(np, !app.is_playing);
                last_action = "Pattern -> P" + std::to_string(np + 1);
            }
            return;
        }
        if (enc_mode == EncMode::Marker) {
            const int v = (static_cast<int>(app.view) + dir + 6) % 6;
            app.view = static_cast<Perspective>(v);
            static constexpr const char* kViewNames[6] = {"FL Rack", "Tracker", "Sample/SFZ", "Synth", "Mod/Auto", "Mixer"};
            last_action = std::string("View -> ") + kViewNames[v];
            return;
        }
        if (enc_mode == EncMode::Scroll) {
            const int n_pg = app.active_track_num_pages(app.selected_ch);
            if (n_pg > 1) {
                app.seq_page = (app.seq_page + dir + n_pg) % n_pg;
                const int trk_len = app.active_track_steps(app.selected_ch);
                app.selected_step = std::clamp(app.seq_page * 16 + (app.selected_step % 16), 0, trk_len - 1);
                app.tracker_row = app.selected_step;
                last_action = "Page " + std::to_string(app.seq_page + 1) + "/" + std::to_string(n_pg);
                return;
            }
        }
        // Default: Track Prev / Next -> Motorfader glides immediately!
        app.selected_ch = (app.selected_ch + dir + app.num_channels) % app.num_channels;
        app.tracker_ch = app.selected_ch;
        m_last_tx_pb = INT32_MIN;
        last_action = "Track -> " + app.channel_display_name(app.selected_ch, true, false, 18);
    }

    void handle_encoder_turn(GrooveApp& app, int delta) {
        if (app.num_channels <= 0 || delta == 0) return;
        auto& ch = app.channels[app.selected_ch];

        switch (enc_mode) {
            case EncMode::Pan: {
                const float p = std::clamp(ch.track->pan() + 0.04f * static_cast<float>(delta), -1.0f, 1.0f);
                ch.track->set_pan(p);
                char buf[48];
                std::snprintf(buf, sizeof(buf), "CH%d Pan %+.0f%%", app.selected_ch + 1, p * 100.0f);
                last_action = buf;
                break;
            }
            case EncMode::Channel: {
                const int dir = (delta > 0) ? 1 : -1;
                app.selected_ch = (app.selected_ch + dir + app.num_channels) % app.num_channels;
                app.tracker_ch = app.selected_ch;
                m_last_tx_pb = INT32_MIN;
                last_action = "Track -> " + app.channel_display_name(app.selected_ch, true, false, 18);
                break;
            }
            case EncMode::Link: {
                auto& tgt = link_locked ? m_locked_target : m_last_hover;
                if (tgt.active && tgt.adjust) {
                    const std::string res = tgt.adjust(app, delta);
                    last_action = (link_locked ? "LOCK " : "LINK ") + res;
                } else {
                    // Fallback if nothing hovered yet: adjust ODE/LPG Cutoff!
                    const float cur = std::clamp(ch.ode_lpg->cutoff_hz(), 40.0f, 16000.0f);
                    const float norm = std::clamp(cutoff_to_norm(cur) + 0.025f * static_cast<float>(delta), 0.0f, 1.0f);
                    const float nxt = norm_to_cutoff(norm);
                    ch.ode_lpg->set_cutoff_hz(nxt);
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "Cutoff %.0f Hz", nxt);
                    last_action = buf;
                }
                break;
            }
            case EncMode::Scroll: {
                if (app.view == Perspective::SampleEditor && app.sample_zoom > 1.01f) {
                    const float vis = 1.0f / app.sample_zoom;
                    app.sample_scroll = std::clamp(app.sample_scroll + 0.08f * vis * static_cast<float>(delta), 0.0f, std::max(0.0f, 1.0f - vis));
                    last_action = "Waveform Scroll";
                } else {
                    const int trk_len = std::max(1, app.active_track_steps(app.selected_ch));
                    app.selected_step = (app.selected_step + (delta > 0 ? 1 : -1) + trk_len) % trk_len;
                    app.tracker_row = app.selected_step;
                    app.sync_page_to_step(app.selected_step);
                    last_action = "Step " + std::to_string(app.selected_step + 1) + "/" + std::to_string(trk_len);
                }
                break;
            }
            case EncMode::Zoom: {
                if (app.view == Perspective::SampleEditor) {
                    const float fac = (delta > 0) ? 1.25f : (1.0f / 1.25f);
                    app.sample_zoom = std::clamp(app.sample_zoom * fac, 1.0f, 64.0f);
                    char buf[40];
                    std::snprintf(buf, sizeof(buf), "Wave Zoom %.1fx", app.sample_zoom);
                    last_action = buf;
                } else {
                    auto& pat = ch.seq->pattern(app.active_pattern);
                    const int cur_n = static_cast<int>(pat.num_steps);
                    const int nxt_n = (delta > 0) ? std::min(64, cur_n + 4) : std::max(4, cur_n - 4);
                    pat.num_steps = static_cast<uint32_t>(nxt_n);
                    last_action = "Track Steps -> " + std::to_string(nxt_n);
                }
                break;
            }
            case EncMode::Master: {
                const float nxt = std::clamp(app.two_bus_morph + 0.025f * static_cast<float>(delta), 0.0f, 1.0f);
                app.apply_two_bus_morph(nxt);
                const int mz = std::clamp(static_cast<int>(std::lround(nxt * 3.0f)), 0, 3);
                char buf[64];
                std::snprintf(buf, sizeof(buf), "2-Bus Morph %.0f%% (%c:%s)",
                              nxt * 100.0f, 'A' + mz, app.two_bus_snaps[mz].name.c_str());
                last_action = buf;
                break;
            }
            case EncMode::Click: {
                const float step = m_shift_down ? 0.1f : 1.0f;
                const float nxt = std::clamp(app.bpm + step * static_cast<float>(delta), 40.0f, 240.0f);
                app.bpm = nxt;
                app.mixer.clock().set_bpm(app.bpm);
                char buf[40];
                std::snprintf(buf, sizeof(buf), "BPM -> %.1f", nxt);
                last_action = buf;
                break;
            }
            case EncMode::Section: {
                step_prev_next(app, (delta > 0) ? 1 : -1);
                break;
            }
            case EncMode::Marker: {
                step_prev_next(app, (delta > 0) ? 1 : -1);
                break;
            }
        }
    }

    void handle_encoder_push(GrooveApp& app, std::chrono::steady_clock::time_point now) {
        if (app.num_channels <= 0) return;
        auto& ch = app.channels[app.selected_ch];

        switch (enc_mode) {
            case EncMode::Pan:
                ch.track->set_pan(0.0f);
                last_action = "CH" + std::to_string(app.selected_ch + 1) + " Pan -> CENTER (0%)";
                break;

            case EncMode::Channel:
                app.audition_channel(app.selected_ch, app.brush_midi, 0.90f, false);
                last_action = "Audition CH" + std::to_string(app.selected_ch + 1);
                break;

            case EncMode::Link:
                app.audition_channel(app.selected_ch, app.brush_midi, 0.90f, false);
                last_action = "Audition";
                break;

            case EncMode::Scroll:
            case EncMode::Zoom: {
                auto& pat = ch.seq->pattern(app.active_pattern);
                const int s = std::clamp(app.selected_step, 0, std::max(0, static_cast<int>(pat.num_steps) - 1));
                app.push_undo("FP2 Toggle Step");
                if (pat.steps[s].active) {
                    pat.clear_step(static_cast<size_t>(s));
                    last_action = "Cleared Step " + std::to_string(s + 1);
                } else {
                    pat.set_step(static_cast<size_t>(s), 0, 0.90f, midi_to_pitch_ratio(app.brush_midi));
                    last_action = "Added Step " + std::to_string(s + 1);
                }
                break;
            }

            case EncMode::Master: {
                const int cur_z = std::clamp(static_cast<int>(std::lround(app.two_bus_morph * 3.0f)), 0, 3);
                const int nxt_z = (cur_z + 1) % GrooveApp::kNumTwoBusSnapshots;
                app.recall_two_bus_snapshot(nxt_z);
                last_action = std::string("2-Bus Snap ") + static_cast<char>('A' + nxt_z) + " (" + app.two_bus_snaps[nxt_z].name + ")";
                break;
            }

            case EncMode::Click: {
                // Tap Tempo!
                if (!m_tap_times.empty()) {
                    const double gap = std::chrono::duration<double>(now - m_tap_times.back()).count();
                    if (gap > 2.0) m_tap_times.clear();
                }
                m_tap_times.push_back(now);
                while (m_tap_times.size() > 6) m_tap_times.pop_front();
                if (m_tap_times.size() >= 2) {
                    const double span = std::chrono::duration<double>(m_tap_times.back() - m_tap_times.front()).count();
                    const double avg_beat = span / static_cast<double>(m_tap_times.size() - 1);
                    if (avg_beat > 0.20 && avg_beat < 1.60) {
                        const float tap_bpm = std::clamp(static_cast<float>(60.0 / avg_beat), 40.0f, 240.0f);
                        app.bpm = std::round(tap_bpm * 2.0f) * 0.5f;
                        app.mixer.clock().set_bpm(app.bpm);
                        char buf[48];
                        std::snprintf(buf, sizeof(buf), "TAP TEMPO -> %.1f BPM", app.bpm);
                        last_action = buf;
                        app.status_banner = last_action;
                    }
                } else {
                    last_action = "Tap Tempo (tap again...)";
                }
                break;
            }

            case EncMode::Section: {
                if (app.is_sfz_channel(app.selected_ch) && app.view == Perspective::SampleEditor) {
                    ch.synth->sfz().request_audition_region(app.sfz_sel_region, 0.92f);
                    last_action = "Audition SFZ Region " + std::to_string(app.sfz_sel_region + 1);
                } else {
                    app.select_pattern(app.active_pattern, true);
                    last_action = "Pattern P" + std::to_string(app.active_pattern + 1);
                }
                break;
            }

            case EncMode::Marker:
                app.show_browser = !app.show_browser;
                if (app.show_browser) app.show_matrix = false;
                last_action = app.show_browser ? "Opened Sample/SFZ Browser" : "Closed Browser";
                break;
        }
    }

    void sync_motor_fader(const GrooveApp& app, std::chrono::steady_clock::time_point now) {
        if (m_fader_touched || now < m_fader_motor_guard_until || app.num_channels <= 0) return;
        // Rate-limit motor updates to ~60 Hz max (16ms) for silky glide without MIDI flooding
        if (std::chrono::duration<double, std::milli>(now - m_last_motor_tx).count() < 16.0) return;

        float tgt_norm = m_cur_fader_norm;
        if (enc_mode == EncMode::Master) {
            tgt_norm = master_fader_morph
                ? std::clamp(app.two_bus_morph, 0.0f, 1.0f)
                : gain_to_norm(app.mixer.master_volume(), 1.4f);
        } else if (enc_mode == EncMode::Link && (link_locked || m_last_hover.active)) {
            return; // Keep user's current fader throw while in relative Link mode
        } else {
            const auto& ch = app.channels[app.selected_ch];
            const int ap = fader_flip_cutoff ? static_cast<int>(AutoParam::OdeCutoff)
                                             : static_cast<int>(AutoParam::TrackVol);
            const bool ride_auto = (auto_mode != AutoMode::Off) &&
                                   app.is_playing &&
                                   ch.ode_lpg->is_auto_param_live(ap);
            if (fader_flip_cutoff) {
                tgt_norm = ride_auto
                    ? std::clamp(ch.ode_lpg->live_auto_param_val(ap), 0.0f, 1.0f)
                    : cutoff_to_norm(ch.ode_lpg->cutoff_hz());
            } else {
                tgt_norm = ride_auto
                    ? gain_to_norm(ch.ode_lpg->live_auto_param_val(ap), 1.5f)
                    : gain_to_norm(ch.track->gain(), 1.5f);
            }
        }

        const int32_t pb = std::clamp<int32_t>(static_cast<int32_t>(std::lround(tgt_norm * 16383.0f)) - 8192, -8192, 8191);
        if (m_last_tx_pb == INT32_MIN || std::abs(pb - m_last_tx_pb) >= 24) {
            m_cur_fader_norm = tgt_norm;
            m_last_motor_tx = now;
            send_fader_pb(pb);
        }
    }

    void sync_leds(const GrooveApp& app) {
        if (app.num_channels <= 0) return;
        const auto& ch = app.channels[app.selected_ch];

        // Convert active track's CAD Accent RGB [0..1] -> 7-bit RGB [0..127]!
        const uint8_t tr = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(ch.accent_rgb[0] * 127.0f)), 8, 127));
        const uint8_t tg = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(ch.accent_rgb[1] * 127.0f)), 8, 127));
        const uint8_t tb = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(ch.accent_rgb[2] * 127.0f)), 8, 127));

        // Row 1: SOLO (flashes if CUE active!), MUTE, ARM, SHIFT (flashes when latched!)
        const uint8_t solo_st = ch.track->is_cue() ? 0x01 : (ch.track->is_solo() ? 0x7F : 0x00);
        set_led(kBtnSolo, solo_st);
        set_led(kBtnMute, ch.track->is_muted() ? 0x7F : 0x00);
        set_led(kBtnArm, app.rec_armed ? 0x7F : 0x00);
        set_led(kBtnShift, m_shift_latched ? 0x01 : (m_shift_down ? 0x7F : 0x00));

        // Row 2 (RGB): BYPASS, TOUCH, WRITE, READ
        const bool two_bus_byp = (app.master_chain && app.master_chain->chain_bypass());
        const bool trk_byp = ch.wasm_fx ? ch.wasm_fx->is_bypassed() : (ch.ode_lpg->mode() == 0);
        if (two_bus_byp) {
            set_rgb_led(kBtnBypass, 0x01, 127, 45, 0); // Flashing bright orange = 2-Bus A/B bypassed!
        } else if (trk_byp) {
            set_rgb_led(kBtnBypass, 0x7F, 127, 72, 0); // Amber = track FX bypassed
        } else {
            set_rgb_led(kBtnBypass, 0x7F, 12, 95, 84); // Teal = FX active!
        }

        set_rgb_led(kBtnTouch,
                    (auto_mode == AutoMode::Touch || auto_mode == AutoMode::Latch) ? 0x7F : 0x00,
                    (auto_mode == AutoMode::Latch) ? 120 : 127,
                    (auto_mode == AutoMode::Latch) ? 20 : 75,
                    (auto_mode == AutoMode::Latch) ? 105 : 8);
        set_rgb_led(kBtnWrite, (auto_mode == AutoMode::Write) ? 0x7F : 0x00, 127, 14, 10);
        set_rgb_led(kBtnRead, (auto_mode == AutoMode::Read) ? 0x7F : 0x00, 16, 120, 48);

        // Row 3: PREV / NEXT softly lit when available
        set_led(kBtnPrev, 0x7F);
        set_led(kBtnNext, 0x7F);

        // Rows 4 & 5 (ALL 8 Mode RGB Buttons -> Active mode glows in Track CAD Color!)
        set_rgb_led(kBtnLink,
                    (enc_mode == EncMode::Link) ? (link_locked ? 0x01 : 0x7F) : (link_locked ? 0x01 : 0x00),
                    link_locked ? 127 : tr, link_locked ? 90 : tg, link_locked ? 0 : tb);
        set_rgb_led(kBtnPan,
                    (enc_mode == EncMode::Pan || fader_flip_cutoff) ? (fader_flip_cutoff ? 0x01 : 0x7F) : 0x00,
                    fader_flip_cutoff ? 127 : tr, fader_flip_cutoff ? 48 : tg, fader_flip_cutoff ? 12 : tb);
        set_rgb_led(kBtnChannel, (enc_mode == EncMode::Channel) ? 0x7F : 0x00, tr, tg, tb);
        set_rgb_led(kBtnScroll,
                    (enc_mode == EncMode::Scroll || enc_mode == EncMode::Zoom) ? 0x7F : 0x00,
                    (enc_mode == EncMode::Zoom) ? 110 : tr,
                    (enc_mode == EncMode::Zoom) ? 40 : tg,
                    (enc_mode == EncMode::Zoom) ? 127 : tb);

        // Row 5 (MASTER/CLICK/SECTION/MARKER -> When SHIFT is active, lights up active F1..F4 View Tab!)
        if (shift_active()) {
            const bool is_f1 = (app.view == Perspective::FlRack || app.view == Perspective::RenoiseTracker);
            const bool is_f2 = (app.view == Perspective::SampleEditor || app.view == Perspective::SynthEditor);
            const bool is_f3 = (app.view == Perspective::Modulation);
            const bool is_f4 = (app.view == Perspective::Mixer);
            set_rgb_led(kBtnMaster,  is_f1 ? 0x7F : 0x00, 30, 100, 127); // F1 Seq = Cobalt
            set_rgb_led(kBtnClick,   is_f2 ? 0x7F : 0x00, 16, 120, 105); // F2 Inst = Teal
            set_rgb_led(kBtnSection, is_f3 ? 0x7F : 0x00, 127, 72, 16);  // F3 Mod = Ochre
            set_rgb_led(kBtnMarker,  is_f4 ? 0x7F : 0x00, 110, 42, 127); // F4 Mixer = Iris
        } else {
            set_rgb_led(kBtnMaster,
                        (enc_mode == EncMode::Master) ? 0x7F : 0x00,
                        master_fader_morph ? 25 : 127, master_fader_morph ? 95 : 86, master_fader_morph ? 127 : 12);
            set_rgb_led(kBtnClick, (enc_mode == EncMode::Click) ? 0x7F : 0x00, 20, 110, 127);
            set_rgb_led(kBtnSection, (enc_mode == EncMode::Section) ? 0x7F : 0x00, tr, tg, tb);
            set_rgb_led(kBtnMarker, (enc_mode == EncMode::Marker) ? 0x7F : 0x00, 95, 50, 127);
        }

        // Row 6: Full Hardware Transport LEDs (<< and >> light up crisply when pressed!)
        set_led(kBtnLoop, app.song_mode ? 0x01 : 0x7F);
        set_led(kBtnRew, m_rew_down ? 0x7F : 0x00);
        set_led(kBtnFF, m_ff_down ? 0x7F : 0x00);
        set_led(kBtnStop, app.is_playing ? 0x00 : 0x7F);
        set_led(kBtnPlay, app.is_playing ? 0x7F : 0x00);
        set_led(kBtnRec, app.rec_armed ? (app.is_playing ? 0x01 : 0x7F) : 0x00);
    }
};

} // namespace aethel_groove

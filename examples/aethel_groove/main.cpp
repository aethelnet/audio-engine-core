#include "fl_rack_view.hpp"
#include "groove_state.hpp"
#include "mixer_view.hpp"
#include "mod_tab_view.hpp"
#include "pattern_matrix_view.hpp"
#include "sound_and_browser.hpp"
#include "tracker_view.hpp"

#include "audio_core/ui/theme.hpp"
#include "backends/desktop/desktop_backend.hpp"
#if defined(AUDIO_CORE_HAS_PIPEWIRE)
#include "backends/pipewire/pipewire_backend.hpp"
#endif

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <string>

namespace {

aethel_groove::GrooveApp* g_drop_app = nullptr;

void on_files_dropped(GLFWwindow* /*window*/, int count, const char** paths) {
    if (!g_drop_app || count <= 0 || !paths) return;
    int target_ch = g_drop_app->selected_ch;
    for (int i = 0; i < count; ++i) {
        if (!paths[i]) continue;
        std::string p(paths[i]);
        if (target_ch >= aethel_groove::kNumChannels) target_ch = 0;
        g_drop_app->load_sample_into_channel(target_ch, p);
        ++target_ch;
    }
}

// Global Computer MIDI Keyboard (Active in BOTH FL Rack AND Renoise Tracker!)
// Key-Down = Note-On (with real sustain), Key-Up = Note-Off (real ADSR release)
// - Tracker Mode: enters note at cursor row & advances by edit_step
// - FL Rack Mode:
//     * REC armed + playing -> live records quantized Note-On & OFF into pattern
//     * Alt + Key -> sets pitch of currently selected FL step
//     * Otherwise -> live jam over beat!
void handle_global_piano_keyboard(aethel_groove::GrooveApp& app) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || io.KeyCtrl || io.KeyShift) return;

    if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) {
        app.tracker_octave = std::clamp(app.tracker_octave - 1, 1, 5);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) {
        app.tracker_octave = std::clamp(app.tracker_octave + 1, 1, 5);
    }

    struct KeyNote { ImGuiKey key; int semitone_offset; };
    static constexpr KeyNote kPianoKeys[] = {
        {ImGuiKey_Z,  0}, {ImGuiKey_S,  1}, {ImGuiKey_X,  2}, {ImGuiKey_D,  3},
        {ImGuiKey_C,  4}, {ImGuiKey_V,  5}, {ImGuiKey_G,  6}, {ImGuiKey_B,  7},
        {ImGuiKey_H,  8}, {ImGuiKey_N,  9}, {ImGuiKey_J, 10}, {ImGuiKey_M, 11},
        {ImGuiKey_Q, 12}, {ImGuiKey_2, 13}, {ImGuiKey_W, 14}, {ImGuiKey_3, 15},
        {ImGuiKey_E, 16}, {ImGuiKey_R, 17}, {ImGuiKey_5, 18}, {ImGuiKey_T, 19},
        {ImGuiKey_6, 20}, {ImGuiKey_Y, 21}, {ImGuiKey_7, 22}, {ImGuiKey_U, 23},
    };
    static constexpr int kKeyCount = static_cast<int>(sizeof(kPianoKeys) / sizeof(kPianoKeys[0]));

    const int active_ch = (app.view == aethel_groove::Perspective::RenoiseTracker)
        ? app.tracker_ch : app.selected_ch;
    auto& ch = app.channels[active_ch];
    auto& pat = ch.seq->pattern(app.active_pattern);

    // 1. Key-Down -> Note-On (quantized to active Scale Lock if enabled!)
    for (int k = 0; k < kKeyCount; ++k) {
        if (ImGui::IsKeyPressed(kPianoKeys[k].key, false)) {
            const int raw_midi = std::clamp((app.tracker_octave + 1) * 12 + kPianoKeys[k].semitone_offset, 12, 96);
            const int midi = aethel_groove::quantize_midi_to_scale(raw_midi, app.scale_root, app.scale_type);
            app.held_key_index = k;
            app.held_key_midi = midi;
            app.audition_channel(active_ch, midi, 0.90f, true);

            if (app.view == aethel_groove::Perspective::RenoiseTracker) {
                const int r = app.tracker_row;
                auto& st = pat.steps[r];
                const uint8_t prev_rat = st.active ? st.ratchet_count : 1;
                const float prev_cut = st.active ? st.filter_cutoff : 20000.0f;
                pat.set_step(static_cast<size_t>(r), 0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi),
                             100, false, 0.0f, 0.0f, 0.0f, 0,
                             prev_cut, 0.707f, audio_core::dsp::FilterType::Lowpass,
                             0.0f, 0.0f, 0.0f, 0.0f, prev_rat, 0.82f);
                app.selected_ch = active_ch;
                app.selected_step = r;
                app.tracker_row = (r + app.tracker_edit_step) % app.num_steps;
            } else if (io.KeyAlt) {
                // Alt + Key in FL Rack -> directly pitch-lock the selected step!
                const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
                if (!pat.steps[s].active) {
                    pat.set_step(static_cast<size_t>(s), 0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                } else {
                    pat.steps[s].pitch_ratio = aethel_groove::midi_to_pitch_ratio(midi);
                }
            } else if (app.rec_armed && app.is_playing) {
                // Live quantized step recording in FL Rack!
                const int live_s = static_cast<int>(ch.seq->current_step_index() % static_cast<uint32_t>(app.num_steps));
                pat.set_step(static_cast<size_t>(live_s), 0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                app.rec_note_on_step = live_s;
                app.selected_step = live_s;
                app.tracker_row = live_s;
            }
            break;
        }
    }

    // 2. Key-Up -> Real Note-Off (ADSR Release + live REC OFF placement!)
    if (app.held_key_index >= 0 && app.held_key_index < kKeyCount) {
        if (ImGui::IsKeyReleased(kPianoKeys[app.held_key_index].key)) {
            app.release_channel(active_ch);
            if (app.view == aethel_groove::Perspective::FlRack && app.rec_armed && app.is_playing) {
                const int live_s = static_cast<int>(ch.seq->current_step_index() % static_cast<uint32_t>(app.num_steps));
                if (live_s != app.rec_note_on_step && !pat.steps[live_s].active) {
                    pat.set_note_off(static_cast<size_t>(live_s));
                }
            }
            app.held_key_index = -1;
            app.held_key_midi = -1;
            app.rec_note_on_step = -1;
        }
    }
}

} // namespace

int main() {
    if (!glfwInit()) {
        std::cerr << "[Aethel Groove] Failed to initialize GLFW.\n";
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);

    GLFWwindow* window = glfwCreateWindow(
        1480, 900, "AETHEL GROOVE // FL Channel Rack <-> Renoise Tracker", nullptr, nullptr);
    if (!window) {
        std::cerr << "[Aethel Groove] Failed to create GLFW window.\n";
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    audio_core::ui::apply_architect_desk_theme();

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    aethel_groove::GrooveApp app;
    app.init();
    g_drop_app = &app;
    glfwSetDropCallback(window, on_files_dropped);

    bool pw_online = false;
#if defined(AUDIO_CORE_HAS_PIPEWIRE)
    audio_core::PipeWireBackend pw(app.mixer);
    if (pw.init("Aethel Groove", aethel_groove::GrooveApp::kSampleRate) && pw.start()) {
        pw_online = true;
        app.audio_driver_label = "PipeWire RT";
        app.list_output_sinks = [&pw]() {
            pw.refresh_discovery();
            std::vector<std::pair<std::string, std::string>> out;
            for (const auto& s : pw.get_available_sinks()) {
                out.emplace_back(s.node_name, s.display_name.empty() ? s.node_name : s.display_name);
            }
            return out;
        };
        app.get_active_sink_display = [&pw]() {
            std::string d = pw.active_master_sink_display_name();
            return d.empty() ? std::string("Connecting...") : d;
        };
        app.set_output_sink = [&pw, &app](const std::string& node_name) {
            bool ok = pw.connect_master_to_sink(node_name);
            if (ok) app.status_banner = "Audio Output -> " + pw.active_master_sink_display_name();
            return ok;
        };
        std::cout << "[Aethel Groove] Audio active: Native PipeWire 0.3 stream running!" << std::endl;
    }
#endif

    std::unique_ptr<audio_core::DesktopBackend> desktop_backend;
    audio_core::AudioBuffer desktop_buf(2, 2048);
    if (!pw_online) {
        desktop_backend = std::make_unique<audio_core::DesktopBackend>();
        desktop_backend->set_callback([&app, &desktop_buf](audio_core::Sample* out, uint32_t frames, uint32_t chs) {
            const uint32_t safe_frames = std::min(frames, desktop_buf.num_frames());
            auto view = desktop_buf.view();
            app.mixer.render(view);
            for (uint32_t f = 0; f < safe_frames; ++f) {
                for (uint32_t ch = 0; ch < chs; ++ch) {
                    out[f * chs + ch] = (ch < 2) ? view.channel(ch)[f] : 0.0f;
                }
            }
        });
        if (desktop_backend->init(aethel_groove::GrooveApp::kSampleRate, 2, aethel_groove::GrooveApp::kBlockFrames) &&
            desktop_backend->start()) {
            app.audio_driver_label = "Desktop ALSA/PA";
            std::cout << "[Aethel Groove] Audio active: DesktopBackend fallback running!" << std::endl;
        } else {
            app.audio_driver_label = "No Audio Device";
        }
    }

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        // Advance bar-quantized Song Sequence Chain when Song Mode is ON
        app.tick_song_sequencer();

        // Global shortcuts (SPACE = Play/Stop, TAB = FL <-> Tracker, F9 = Live REC, Z..M/Q..U = Piano)
        if (!io.WantTextInput) {
            if (ImGui::IsKeyPressed(ImGuiKey_Space)) app.set_playing(!app.is_playing);
            if (ImGui::IsKeyPressed(ImGuiKey_Tab)) {
                if (app.view == aethel_groove::Perspective::Modulation ||
                    app.view == aethel_groove::Perspective::Mixer) {
                    app.view = app.last_seq_view;
                } else {
                    app.view = (app.view == aethel_groove::Perspective::FlRack)
                        ? aethel_groove::Perspective::RenoiseTracker
                        : aethel_groove::Perspective::FlRack;
                    app.last_seq_view = app.view;
                }
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F9)) app.rec_armed = !app.rec_armed;
        }
        handle_global_piano_keyboard(app);

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        const ImGuiWindowFlags root_flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus;

        ImGui::Begin("##AethelGrooveRoot", nullptr, root_flags);

        // ====================================================================
        // TOP BAR
        // ====================================================================
        const bool was_playing = app.is_playing;
        if (was_playing) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.64f, 0.34f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(was_playing ? "STOP [SPACE]" : "PLAY [SPACE]", ImVec2(110.0f, 30.0f))) {
            app.set_playing(!was_playing);
        }
        if (was_playing) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 4.0f);
        const bool was_rec = app.rec_armed;
        if (was_rec) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.18f, 0.20f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("REC [F9]", ImVec2(72.0f, 30.0f))) {
            app.rec_armed = !was_rec;
        }
        if (was_rec) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Live Keyboard Record (Z..M / Q..U) into FL Rack including OFF on Key-Up");

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetNextItemWidth(92.0f);
        if (ImGui::SliderFloat("BPM", &app.bpm, 60.0f, 200.0f, "%.1f")) {
            app.mixer.clock().set_bpm(app.bpm);
        }

        ImGui::SameLine(0.0f, 8.0f);
        ImGui::SetNextItemWidth(72.0f);
        float swing_pct = app.swing * 100.0f;
        if (ImGui::SliderFloat("Swg", &swing_pct, 0.0f, 75.0f, "%.0f%%")) {
            app.swing = swing_pct * 0.01f;
            app.sync_pattern_meta();
        }

        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button(app.num_steps == 16 ? "16 ST" : "32 ST", ImVec2(50.0f, 30.0f))) {
            app.num_steps = (app.num_steps == 16) ? 32 : 16;
            app.selected_step = std::min(app.selected_step, app.num_steps - 1);
            app.tracker_row = std::min(app.tracker_row, app.num_steps - 1);
            app.sync_pattern_meta();
        }

        // Compact Scale Lock (Tonleiter) Selector Pill -> CAD Popup
        ImGui::SameLine(0.0f, 8.0f);
        const bool scale_on = (app.scale_type > 0);
        if (scale_on) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char scl_lbl[32];
        if (scale_on) {
            std::snprintf(scl_lbl, sizeof(scl_lbl), "Scale: %s %s",
                          aethel_groove::kRootNames[app.scale_root],
                          aethel_groove::kScaleNames[app.scale_type]);
        } else {
            std::snprintf(scl_lbl, sizeof(scl_lbl), "Scale: Off");
        }
        if (ImGui::Button(scl_lbl, ImVec2(118.0f, 30.0f))) ImGui::OpenPopup("##ScalePopup");
        if (scale_on) ImGui::PopStyleColor(2);
        if (ImGui::BeginPopup("##ScalePopup")) {
            ImGui::TextDisabled("TONLEITER / SCALE LOCK");
            ImGui::Separator();
            ImGui::TextDisabled("Root Note:");
            for (int r = 0; r < 12; ++r) {
                if (r % 6 != 0) ImGui::SameLine(0.0f, 3.0f);
                const bool is_r = (app.scale_root == r);
                if (is_r) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                if (ImGui::Button(aethel_groove::kRootNames[r], ImVec2(32.0f, 22.0f))) {
                    app.scale_root = r;
                    if (app.scale_type == 0) app.scale_type = 1; // auto-activate Minor when clicking root!
                }
                if (is_r) ImGui::PopStyleColor(2);
            }
            ImGui::Separator();
            ImGui::TextDisabled("Scale:");
            for (int t = 0; t < aethel_groove::kNumScaleTypes; ++t) {
                if (ImGui::Selectable(aethel_groove::kScaleNames[t], app.scale_type == t)) {
                    app.scale_type = t;
                }
            }
            if (app.scale_type > 0) {
                ImGui::Separator();
                if (ImGui::Button("Fit Active Track / Selection to Scale", ImVec2(-1.0f, 24.0f))) {
                    app.quantize_selection_to_scale();
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }

        // HERO 4-TAB NAVIGATION: FL RACK | TRACKER [TAB] | MODULATOR | MIXER
        ImGui::SameLine(0.0f, 10.0f);
        const bool is_fl  = (app.view == aethel_groove::Perspective::FlRack);
        const bool is_trk = (app.view == aethel_groove::Perspective::RenoiseTracker);
        const bool is_mod = (app.view == aethel_groove::Perspective::Modulation);
        const bool is_mix = (app.view == aethel_groove::Perspective::Mixer);

        auto tab_btn = [&](const char* label, float w, bool active, aethel_groove::Perspective target, bool is_seq) {
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(label, ImVec2(w, 30.0f))) {
                if (!is_seq && (app.view == aethel_groove::Perspective::FlRack ||
                                app.view == aethel_groove::Perspective::RenoiseTracker)) {
                    app.last_seq_view = app.view;
                }
                app.view = target;
                if (is_seq) app.last_seq_view = target;
            }
            if (active) ImGui::PopStyleColor(2);
        };

        tab_btn("FL RACK",       74.0f, is_fl,  aethel_groove::Perspective::FlRack,         true);
        ImGui::SameLine(0.0f, 2.0f);
        tab_btn("TRACKER [TAB]", 104.0f, is_trk, aethel_groove::Perspective::RenoiseTracker, true);
        ImGui::SameLine(0.0f, 2.0f);
        tab_btn("MODULATOR",     84.0f, is_mod, aethel_groove::Perspective::Modulation,     false);
        ImGui::SameLine(0.0f, 2.0f);
        tab_btn("MIXER",         62.0f, is_mix, aethel_groove::Perspective::Mixer,          false);

        if (is_fl) {
            ImGui::SameLine(0.0f, 6.0f);
            const bool was_graph = app.show_graph_editor;
            if (was_graph) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button("Graph", ImVec2(50.0f, 30.0f))) app.show_graph_editor = !was_graph;
            if (was_graph) ImGui::PopStyleColor(2);
        }

        // Left Dock Switcher (Single Slot: Matrix OR Samples -> zero clutter!)
        ImGui::SameLine(0.0f, 10.0f);
        const bool was_mx = app.show_matrix;
        const int live_p = static_cast<int>(app.channels[0].seq->current_pattern_index());
        const bool has_qp = app.channels[0].seq->has_queued_pattern();
        char mx_lbl[28];
        if (has_qp) {
            std::snprintf(mx_lbl, sizeof(mx_lbl), "Matrix P%d>P%u",
                          live_p + 1, app.channels[0].seq->queued_pattern_index() + 1);
        } else {
            std::snprintf(mx_lbl, sizeof(mx_lbl), "Matrix [P%d]", live_p + 1);
        }
        if (was_mx) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(mx_lbl, ImVec2(92.0f, 30.0f))) {
            app.show_matrix = !was_mx;
            if (app.show_matrix) app.show_browser = false;
        }
        if (was_mx) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 3.0f);
        const bool was_browser = app.show_browser;
        if (was_browser) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Samples", ImVec2(64.0f, 30.0f))) {
            app.show_browser = !was_browser;
            if (app.show_browser) app.show_matrix = false;
        }
        if (was_browser) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 3.0f);
        const bool was_insp = app.show_inspector;
        if (was_insp) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Inspector", ImVec2(72.0f, 30.0f))) app.show_inspector = !was_insp;
        if (was_insp) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::Button("Save", ImVec2(46.0f, 30.0f))) {
            if (app.save_kit(aethel_groove::GrooveApp::default_kit_path())) {
                app.status_banner = "Saved kit -> " + aethel_groove::GrooveApp::default_kit_path();
            }
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::Button("Load", ImVec2(46.0f, 30.0f))) {
            if (app.load_kit(aethel_groove::GrooveApp::default_kit_path())) {
                app.status_banner = "Reloaded saved kit.";
            }
        }

        ImGui::Separator();

        // ====================================================================
        // MAIN FULL-HEIGHT WORKSPACE + LEFT DOCK (MATRIX/SAMPLES) + RIGHT INSPECTOR
        // ====================================================================
        const float work_h = std::max(260.0f, ImGui::GetContentRegionAvail().y - 24.0f);
        ImGui::BeginChild("##MainWorkspaceRow", ImVec2(0.0f, work_h), false);

        if (app.show_matrix) {
            aethel_groove::render_pattern_matrix(app);
            ImGui::SameLine();
        } else if (app.show_browser) {
            aethel_groove::render_sample_browser(app);
            ImGui::SameLine();
        }

        const float main_w = app.show_inspector
            ? std::max(420.0f, ImGui::GetContentRegionAvail().x - 328.0f)
            : 0.0f;
        ImGui::BeginChild("##PrimaryStage", ImVec2(main_w, 0.0f), false);
        if (app.view == aethel_groove::Perspective::FlRack) {
            aethel_groove::render_fl_rack_view(app);
        } else if (app.view == aethel_groove::Perspective::RenoiseTracker) {
            aethel_groove::render_tracker_view(app);
        } else if (app.view == aethel_groove::Perspective::Modulation) {
            aethel_groove::render_modulation_tab(app);
        } else {
            aethel_groove::render_mixer_view(app);
        }
        ImGui::EndChild();

        if (app.show_inspector) {
            ImGui::SameLine();
            aethel_groove::render_right_inspector(app);
        }

        ImGui::EndChild();

        ImGui::TextDisabled("Oct %d ([/])  |  %s", app.tracker_octave, app.status_banner.c_str());

        ImGui::End();

        ImGui::Render();
        int fb_w = 0, fb_h = 0;
        glfwGetFramebufferSize(window, &fb_w, &fb_h);
        glViewport(0, 0, fb_w, fb_h);
        glClearColor(0.94f, 0.95f, 0.96f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    app.set_playing(false);
    if (desktop_backend) desktop_backend->stop();
#if defined(AUDIO_CORE_HAS_PIPEWIRE)
    if (pw_online) pw.stop();
#endif

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    std::cout << "[Aethel Groove] Terminated cleanly." << std::endl;
    return 0;
}

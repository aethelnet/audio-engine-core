#pragma once

#include "groove_state.hpp"
#include "pattern_matrix_view.hpp"
#include "imgui.h"

#include <cmath>
#include <cstdio>

namespace aethel_groove {

// Compute whether step `s` sits inside an active Note-On -> OFF sustain span
inline bool is_step_sustained(const audio_core::sequencer::Pattern& pat, int s) noexcept {
    if (pat.steps[s].active || pat.steps[s].note_off) return false;
    int prev_note = -1;
    for (int i = s - 1; i >= 0; --i) {
        if (pat.steps[i].note_off) return false;
        if (pat.steps[i].active) { prev_note = i; break; }
    }
    if (prev_note < 0) return false;
    // Highlight sustain bridge whenever an explicit OFF terminates this span later in the pattern
    for (int j = s + 1; j < static_cast<int>(pat.num_steps); ++j) {
        if (pat.steps[j].note_off) return true;
        if (pat.steps[j].active) return false;
    }
    return false;
}

inline void render_fl_graph_editor(GrooveApp& app, float left_col_w, float avail_w,
                                   float step_w, float spacing, float group_gap, uint32_t live_step, int view_steps) {
    auto& ch = app.channels[app.selected_ch];
    auto& pat = ch.seq->pattern(app.active_pattern);
    const int steps = std::max(1, view_steps);

    ImGui::Separator();

    // Graph Editor Mode Tabs (aligned to Renoise FX commands — ergonomic scaled buttons!)
    const char* lane_names[8] = {
        "VEL", "PITCH", "CUT (0F)", "RATCHET", "PROB (0Y)", "DELAY", "REV (0B)", "SLICE (0S)"
    };
    const float sh = app.sm_btn_h();
    ImGui::TextDisabled("GRAPH %s:", app.channel_display_name(app.selected_ch, true, false, 18).c_str());
    for (int l = 0; l < 8; ++l) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool active_l = (static_cast<int>(app.graph_lane) == l);
        if (active_l) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(lane_names[l], ImVec2(0.0f, sh))) {
            app.graph_lane = static_cast<GraphLane>(l);
        }
        if (active_l) ImGui::PopStyleColor(2);
    }

    // Draw pixel-aligned interactive bar canvas directly under the steps
    const float graph_h = app.sc(92.0f);
    ImGui::Dummy(ImVec2(left_col_w, graph_h));
    ImGui::SameLine();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##FlGraphCanvas", ImVec2(avail_w, graph_h));

    // Background frame
    dl->AddRectFilled(origin, ImVec2(origin.x + avail_w, origin.y + graph_h), IM_COL32(238, 241, 246, 255), 2.0f);
    dl->AddRect(origin, ImVec2(origin.x + avail_w, origin.y + graph_h), IM_COL32(195, 202, 214, 255), 2.0f);

    // Center line for bipolar lanes (Delay / Pitch)
    if (app.graph_lane == GraphLane::Delay || app.graph_lane == GraphLane::Pitch) {
        dl->AddLine(ImVec2(origin.x, origin.y + graph_h * 0.5f),
                    ImVec2(origin.x + avail_w, origin.y + graph_h * 0.5f),
                    IM_COL32(160, 168, 182, 160), 1.0f);
    }

    const bool mouse_paint = ImGui::IsItemHovered() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool mouse_reset = ImGui::IsItemHovered() && ImGui::IsMouseDown(ImGuiMouseButton_Right);
    if (ImGui::IsItemHovered() && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        app.push_undo("FL Graph Paint");
    }
    const ImVec2 mp = ImGui::GetMousePos();

    const int max_slice = (ch.seq->clip() && ch.seq->clip()->slices().size() > 1)
        ? static_cast<int>(ch.seq->clip()->slices().size()) - 1
        : 7;

    const int grp = std::max(2, app.steps_per_beat);
    for (int s = 0; s < steps; ++s) {
        const float gx = static_cast<float>(s / grp) * group_gap;
        const float x0 = origin.x + static_cast<float>(s) * (step_w + spacing) + gx;
        const float x1 = x0 + step_w;
        auto& st = pat.steps[s];

        // Paint on Click & Drag directly over step column
        if ((mouse_paint || mouse_reset) && mp.x >= x0 - 2.0f && mp.x <= x1 + 2.0f) {
            const float norm_y = std::clamp(1.0f - (mp.y - origin.y) / graph_h, 0.0f, 1.0f);
            app.selected_step = s;
            app.tracker_row = s;

            if (mouse_reset) {
                switch (app.graph_lane) {
                    case GraphLane::Velocity:    st.velocity = 0.90f; break;
                    case GraphLane::Pitch:       st.pitch_ratio = 1.0f; break;
                    case GraphLane::Cutoff:      st.filter_cutoff = 20000.0f; break;
                    case GraphLane::Ratchet:     st.ratchet_count = 1; break;
                    case GraphLane::Probability: st.probability = 100; break;
                    case GraphLane::Delay:       st.micro_timing = 0.0f; break;
                    case GraphLane::Reverse:     st.reverse = false; break;
                    case GraphLane::Slice:       st.slice_id = 0; break;
                }
            } else {
                if (!st.active && !st.note_off && app.graph_lane != GraphLane::Reverse) {
                    pat.set_step(static_cast<size_t>(s), 0, 0.90f, 1.0f);
                }
                if (st.active) {
                    switch (app.graph_lane) {
                        case GraphLane::Velocity:
                            st.velocity = std::clamp(0.05f + norm_y * 0.95f, 0.05f, 1.0f);
                            break;
                        case GraphLane::Pitch: {
                            const int raw_m = 24 + static_cast<int>(std::lround(norm_y * 48.0f)); // C-1 .. C-5
                            const int midi = quantize_midi_to_scale(raw_m, app.scale_root, app.scale_type);
                            st.pitch_ratio = midi_to_pitch_ratio(midi);
                            break;
                        }
                        case GraphLane::Cutoff:
                            st.filter_cutoff = 80.0f * std::pow(250.0f, norm_y); // 80 Hz .. 20 kHz log
                            break;
                        case GraphLane::Ratchet:
                            st.ratchet_count = static_cast<uint8_t>(std::clamp(1 + static_cast<int>(norm_y * 7.99f), 1, 8));
                            break;
                        case GraphLane::Probability:
                            st.probability = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(norm_y * 100.0f)), 0, 100));
                            break;
                        case GraphLane::Delay:
                            st.micro_timing = std::clamp((norm_y - 0.5f) * 1.0f, -0.5f, 0.5f);
                            break;
                        case GraphLane::Reverse:
                            st.reverse = (norm_y >= 0.45f);
                            break;
                        case GraphLane::Slice:
                            st.slice_id = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(norm_y * static_cast<float>(max_slice))), 0, max_slice));
                            break;
                    }
                }
            }
        }

        // Compute normalized display value [0..1]
        float norm = 0.0f;
        char val_txt[10] = "";
        if (st.active) {
            switch (app.graph_lane) {
                case GraphLane::Velocity:
                    norm = st.velocity;
                    std::snprintf(val_txt, sizeof(val_txt), "%02X", static_cast<int>(std::lround(st.velocity * 127.0f)));
                    break;
                case GraphLane::Pitch: {
                    const int m = pitch_ratio_to_midi(st.pitch_ratio);
                    norm = std::clamp(static_cast<float>(m - 24) / 48.0f, 0.0f, 1.0f);
                    std::snprintf(val_txt, sizeof(val_txt), "%s", midi_to_note_name(m).c_str());
                    break;
                }
                case GraphLane::Cutoff:
                    norm = std::clamp(std::log(std::max(80.0f, st.filter_cutoff) / 80.0f) / std::log(250.0f), 0.0f, 1.0f);
                    if (st.filter_cutoff < 19000.0f) {
                        std::snprintf(val_txt, sizeof(val_txt), "%02X", std::clamp(static_cast<int>(st.filter_cutoff / 100.0f), 0, 255));
                    }
                    break;
                case GraphLane::Ratchet:
                    norm = static_cast<float>(st.ratchet_count) / 8.0f;
                    if (st.ratchet_count > 1) std::snprintf(val_txt, sizeof(val_txt), "x%u", static_cast<unsigned>(st.ratchet_count));
                    break;
                case GraphLane::Probability:
                    norm = static_cast<float>(st.probability) / 100.0f;
                    if (st.probability < 100) std::snprintf(val_txt, sizeof(val_txt), "%u", static_cast<unsigned>(st.probability));
                    break;
                case GraphLane::Delay:
                    norm = std::clamp(st.micro_timing + 0.5f, 0.0f, 1.0f);
                    if (std::abs(st.micro_timing) > 0.02f) std::snprintf(val_txt, sizeof(val_txt), "%+.0f", st.micro_timing * 100.0f);
                    break;
                case GraphLane::Reverse:
                    norm = st.reverse ? 1.0f : 0.12f;
                    if (st.reverse) std::snprintf(val_txt, sizeof(val_txt), "0B");
                    break;
                case GraphLane::Slice:
                    norm = (max_slice > 0) ? std::clamp(static_cast<float>(st.slice_id + 1) / static_cast<float>(max_slice + 1), 0.1f, 1.0f) : 0.5f;
                    std::snprintf(val_txt, sizeof(val_txt), "S%u", static_cast<unsigned>(st.slice_id));
                    break;
            }
        }

        const bool is_live = (static_cast<uint32_t>(s) == live_step);
        const ImU32 slot_bg = ((s / 4) % 2 == 1) ? IM_COL32(226, 231, 239, 255) : IM_COL32(244, 246, 250, 255);
        dl->AddRectFilled(ImVec2(x0, origin.y + 1.0f), ImVec2(x1, origin.y + graph_h - 1.0f), slot_bg, 1.5f);

        if (st.active) {
            const ImU32 bar_col = is_live
                ? IM_COL32(235, 130, 10, 235)
                : ImGui::ColorConvertFloat4ToU32(ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.82f));
            if (app.graph_lane == GraphLane::Delay) {
                const float mid_y = origin.y + graph_h * 0.5f;
                const float val_y = origin.y + (1.0f - norm) * (graph_h - 4.0f) + 2.0f;
                dl->AddRectFilled(ImVec2(x0 + 1.0f, std::min(mid_y, val_y)),
                                  ImVec2(x1 - 1.0f, std::max(mid_y, val_y)), bar_col, 1.5f);
            } else {
                const float bar_top = origin.y + (1.0f - norm) * (graph_h - 6.0f) + 3.0f;
                dl->AddRectFilled(ImVec2(x0 + 1.0f, bar_top), ImVec2(x1 - 1.0f, origin.y + graph_h - 2.0f), bar_col, 1.5f);
            }
            if (val_txt[0] != '\0' && step_w >= 22.0f) {
                dl->AddText(ImVec2(x0 + 2.0f, origin.y + 3.0f), IM_COL32(26, 30, 40, 220), val_txt);
            }
        } else if (st.note_off) {
            dl->AddText(ImVec2(x0 + 2.0f, origin.y + graph_h * 0.4f), IM_COL32(190, 60, 40, 220), "OFF");
        }
    }
}

inline void render_fl_rack_view(GrooveApp& app) {
    ImGuiIO& io = ImGui::GetIO();
    handle_selection_shortcuts(app, app.selected_ch, app.selected_step);
    if (!io.WantTextInput && app.selection.active &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        app.clear_selection();
    }

    // FL Rack Keyboard Navigation & Slot Editing (Arrows move slot; ESC arms keyboard note/slice entry!)
    if (!io.WantTextInput && !io.KeyCtrl && !io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            app.selected_step = (app.selected_step - 1 + app.num_steps) % app.num_steps;
            app.tracker_row = app.selected_step;
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            app.selected_step = (app.selected_step + 1) % app.num_steps;
            app.tracker_row = app.selected_step;
        } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
            app.selected_ch = (app.selected_ch - 1 + app.num_channels) % app.num_channels;
            app.tracker_ch = app.selected_ch;
        } else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
            app.selected_ch = (app.selected_ch + 1) % app.num_channels;
            app.tracker_ch = app.selected_ch;
        } else if (app.rec_armed && (ImGui::IsKeyPressed(ImGuiKey_A) || ImGui::IsKeyPressed(ImGuiKey_CapsLock) || ImGui::IsKeyPressed(ImGuiKey_Backslash))) {
            app.push_undo("FL Insert OFF");
            const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
            app.channels[app.selected_ch].seq->pattern(app.active_pattern).set_note_off(static_cast<size_t>(s));
            app.release_channel(app.selected_ch);
            app.selected_step = (s + 1) % app.num_steps;
            app.tracker_row = app.selected_step;
        } else if (app.rec_armed && !app.selection.active &&
                   (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            app.push_undo("FL Clear Step");
            const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
            app.channels[app.selected_ch].seq->pattern(app.active_pattern).clear_step(static_cast<size_t>(s));
        }
    }

    const bool fl_edit_armed = app.rec_armed;
    if (fl_edit_armed) {
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.86f, 0.18f, 0.20f, 0.92f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.2f);
    }
    ImGui::BeginChild("##FlRackContainer", ImVec2(0, 0), true);

    const uint32_t live_step = app.is_playing ? app.live_step_index() : 9999u;

    const float pad_h = app.sc(36.0f);
    const float aud_w = app.sc(30.0f);
    const float ms_w = app.sc(24.0f);
    const float name_w = app.sc(132.0f);
    const float gain_w = app.sc(50.0f);
    const float left_col_w = app.sc(7.0f) + app.sc(3.0f) + aud_w + app.sc(4.0f) + ms_w + app.sc(3.0f) + ms_w + app.sc(3.0f) + ms_w + app.sc(5.0f) + name_w + app.sc(5.0f) + gain_w;

    // Unified 1-Line Sequencer Toolbar ([FL | TRK] + [Time Sig / Steps] + [EDIT ESC] + [Select] + [Shift <>])
    {
        render_sequencer_mode_and_meter_bar(app, "##FlMeterPopup");
        ImGui::SameLine(0.0f, app.sc(8.0f));
        if (fl_edit_armed) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.18f, 0.20f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(fl_edit_armed ? "EDIT [ESC]: ON" : "JAM [ESC]", ImVec2(0.0f, app.sm_btn_h()))) {
            app.rec_armed = !fl_edit_armed;
        }
        if (fl_edit_armed) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("ESC: Toggle Keyboard Step Entry!\nON: Click any slot & type Z..M/Q..U to enter notes/slices (auto-advances!)\nOFF: Jam freely without editing (or hold Alt+Key for quick pitch-lock)");
        }
        ImGui::SameLine(0.0f, app.sc(5.0f));
        const bool was_sel_mode = app.fl_select_mode;
        if (was_sel_mode) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(was_sel_mode ? "Select: ON" : "Select", ImVec2(0.0f, app.sm_btn_h()))) {
            app.fl_select_mode = !was_sel_mode;
        }
        if (was_sel_mode) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Drag across steps to select a range (or hold Ctrl+Drag anytime, or drag the step numbers below)");
        }
        ImGui::SameLine(0.0f, app.sc(5.0f));
        if (ImGui::Button("Shift <>", ImVec2(0.0f, app.sm_btn_h()))) {
            ImGui::OpenPopup("##FlShiftPopup");
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pattern / Track Cyclic Shifter (+/-1, +/-1/4 Bar, +/-1/2 Bar, +/-16 steps)");
        render_pattern_shifter_popup(app, app.selected_ch, "##FlShiftPopup");

        // Active Track Sequencer Mode / Rate / Length / Gate Pill (1:1 synced with BeatStep SHIFT + Pads!)
        {
            auto& sel_pat = app.channels[app.selected_ch].seq->pattern(app.active_pattern);
            auto dir_tag = [](audio_core::sequencer::PlayDirection d) -> const char* {
                switch (d) {
                    case audio_core::sequencer::PlayDirection::Forward:     return "FWD";
                    case audio_core::sequencer::PlayDirection::Reverse:     return "REV";
                    case audio_core::sequencer::PlayDirection::Alternating: return "ALT";
                    case audio_core::sequencer::PlayDirection::Random:      return "RND";
                }
                return "FWD";
            };
            auto rate_tag = [](audio_core::sequencer::StepSubdivision sub) -> const char* {
                switch (sub) {
                    case audio_core::sequencer::StepSubdivision::Quarter:          return "1/4";
                    case audio_core::sequencer::StepSubdivision::Eighth:           return "1/8";
                    case audio_core::sequencer::StepSubdivision::Sixteenth:        return "1/16";
                    case audio_core::sequencer::StepSubdivision::ThirtySecond:     return "1/32";
                    case audio_core::sequencer::StepSubdivision::EighthTriplet:    return "1/8T";
                    case audio_core::sequencer::StepSubdivision::SixteenthTriplet: return "1/16T";
                }
                return "1/16";
            };
            const bool custom_seq = (sel_pat.direction != audio_core::sequencer::PlayDirection::Forward) ||
                                    (sel_pat.subdivision != audio_core::sequencer::StepSubdivision::Sixteenth) ||
                                    (static_cast<int>(sel_pat.num_steps) != app.num_steps) ||
                                    (sel_pat.gate < 0.985f);
            ImGui::SameLine(0.0f, app.sc(5.0f));
            if (custom_seq) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.44f, 0.78f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            char seq_pill[64];
            if (sel_pat.gate < 0.985f) {
                std::snprintf(seq_pill, sizeof(seq_pill), "CH%d: %s · %s · %ust · G%d%%",
                              app.selected_ch + 1, dir_tag(sel_pat.direction), rate_tag(sel_pat.subdivision),
                              sel_pat.num_steps, static_cast<int>(std::lround(sel_pat.gate * 100.0f)));
            } else {
                std::snprintf(seq_pill, sizeof(seq_pill), "CH%d: %s · %s · %ust",
                              app.selected_ch + 1, dir_tag(sel_pat.direction), rate_tag(sel_pat.subdivision),
                              sel_pat.num_steps);
            }
            if (ImGui::Button(seq_pill, ImVec2(0.0f, app.sm_btn_h()))) {
                ImGui::OpenPopup("##FlTrackSeqPopup");
            }
            if (custom_seq) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Active Track Play Mode, Rate, Length & Gate\n(Synced 1:1 with Arturia BeatStep SHIFT + Pads!)");
            }
            // Brush Note Pill: shows & lets you pick/audition the note that new step taps will paint!
            {
                const int bm = app.effective_brush_midi();
                ImGui::SameLine(0.0f, app.sc(5.0f));
                char brush_lbl[28];
                std::snprintf(brush_lbl, sizeof(brush_lbl), "Note: %s", midi_to_note_name(bm).c_str());
                if (bm != kRootMidiNote) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.42f, 0.10f, 0.22f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.68f, 0.26f, 0.04f, 1.0f));
                }
                if (ImGui::Button(brush_lbl, ImVec2(0.0f, app.sm_btn_h()))) {
                    app.audition_channel(app.selected_ch, bm, 0.88f, false);
                }
                if (bm != kRootMidiNote) ImGui::PopStyleColor(2);
                if (ImGui::IsItemHovered()) {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        app.set_brush_midi(kRootMidiNote);
                        app.audition_channel(app.selected_ch, app.effective_brush_midi(), 0.88f, false);
                    }
                    const float wheel = ImGui::GetIO().MouseWheel;
                    if (wheel != 0.0f) {
                        const int next_m = (app.scale_type > 0)
                            ? step_midi_in_scale(bm, wheel > 0.0f ? 1 : -1, app.scale_root, app.scale_type)
                            : std::clamp(bm + (wheel > 0.0f ? 1 : -1), 12, 96);
                        app.set_brush_midi(next_m);
                        app.audition_channel(app.selected_ch, next_m, 0.85f, false);
                    }
                    app.set_hover_dial("Brush Note", [](GrooveApp& a, int d) {
                        const int cur = a.effective_brush_midi();
                        const int next_m = (a.scale_type > 0)
                            ? step_midi_in_scale(cur, d > 0 ? 1 : -1, a.scale_root, a.scale_type)
                            : std::clamp(cur + (d > 0 ? 1 : -1), 12, 96);
                        a.set_brush_midi(next_m);
                        a.audition_channel(a.selected_ch, next_m, 0.85f, false);
                        return std::string("Brush ") + midi_to_note_name(next_m);
                    });
                    ImGui::SetTooltip("Brush Note (%s): next tapped steps use this pitch!\n"
                                      "Click: Audition | Scroll or Hover+BigDial: Change Note | Double-Click: Reset C-3\n"
                                      "(Also updates automatically whenever you play a Pad, Keyboard, or drag a step!)",
                                      midi_to_note_name(bm).c_str());
                }
            }
            if (ImGui::BeginPopup("##FlTrackSeqPopup")) {
                ImGui::TextDisabled("TRACK CH%d SEQUENCER (BEATSTEP SYNCED)", app.selected_ch + 1);
                ImGui::Separator();
                ImGui::TextDisabled("Play Mode (SHIFT + Pads 9-12):");
                const char* dnames[4] = {"FWD", "REV", "ALT", "RND"};
                for (int d = 0; d < 4; ++d) {
                    if (d > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
                    const bool is_d = (static_cast<int>(sel_pat.direction) == d);
                    if (is_d) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                    }
                    if (ImGui::Button(dnames[d], ImVec2(app.sc(48.0f), app.sm_btn_h()))) {
                        sel_pat.direction = static_cast<audio_core::sequencer::PlayDirection>(d);
                    }
                    if (is_d) ImGui::PopStyleColor(2);
                }
                ImGui::Spacing();
                ImGui::TextDisabled("Grid Zoom (SHIFT + Pads 13-16 — Bar Length Preserved!):");
                const audio_core::sequencer::StepSubdivision rates[4] = {
                    audio_core::sequencer::StepSubdivision::Quarter,
                    audio_core::sequencer::StepSubdivision::Eighth,
                    audio_core::sequencer::StepSubdivision::Sixteenth,
                    audio_core::sequencer::StepSubdivision::ThirtySecond
                };
                const char* rnames[4] = {"1/4", "1/8", "1/16", "1/32"};
                for (int r = 0; r < 4; ++r) {
                    if (r > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
                    const bool is_r = (sel_pat.subdivision == rates[r]);
                    if (is_r) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                    }
                    if (ImGui::Button(rnames[r], ImVec2(app.sc(48.0f), app.sm_btn_h()))) {
                        app.zoom_track_grid(app.selected_ch, rates[r]);
                    }
                    if (is_r) ImGui::PopStyleColor(2);
                }
                ImGui::Spacing();
                int tlen = static_cast<int>(sel_pat.num_steps);
                ImGui::SetNextItemWidth(app.sc(204.0f));
                if (ImGui::SliderInt("Track Steps", &tlen, 1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps))) {
                    sel_pat.num_steps = static_cast<uint32_t>(std::clamp(tlen, 1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps)));
                    app.clamp_seq_page();
                }
                int gate_pct = static_cast<int>(std::lround(sel_pat.gate * 100.0f));
                ImGui::SetNextItemWidth(app.sc(204.0f));
                if (ImGui::SliderInt("Gate %", &gate_pct, 5, 100, gate_pct >= 99 ? "Full (Legato)" : "%d%%")) {
                    sel_pat.gate = (gate_pct >= 99) ? 1.0f : (static_cast<float>(gate_pct) * 0.01f);
                }
                ImGui::EndPopup();
            }

            // 16-Step Hardware Page Selector [Pg 1 | Pg 2 | ...] whenever active track > 16 steps (e.g. 1/32 Zoom = 32 steps!)
            app.clamp_seq_page();
            const int n_pages = app.active_track_num_pages(app.selected_ch);
            if (n_pages > 1) {
                const int live_pg = app.is_playing ? static_cast<int>(live_step / 16u) : -1;
                ImGui::SameLine(0.0f, app.sc(8.0f));
                for (int pg = 0; pg < n_pages; ++pg) {
                    if (pg > 0) ImGui::SameLine(0.0f, app.sc(2.0f));
                    const bool is_cur_pg = (app.seq_page == pg);
                    const bool is_live_pg = (live_pg == pg);
                    if (is_cur_pg) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                    } else if (is_live_pg) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.50f, 0.10f, 0.88f));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                    }
                    char pglbl[16];
                    std::snprintf(pglbl, sizeof(pglbl), is_live_pg ? "P%d*" : "P%d", pg + 1);
                    if (ImGui::Button(pglbl, ImVec2(app.sc(34.0f), app.sm_btn_h()))) {
                        app.seq_page = pg;
                        app.selected_step = std::clamp(pg * 16 + (app.selected_step % 16), 0, static_cast<int>(sel_pat.num_steps) - 1);
                        app.tracker_row = app.selected_step;
                    }
                    if (is_cur_pg || is_live_pg) ImGui::PopStyleColor(2);
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("BeatStep 16-Step Page %d (Steps %d-%d)\nShortcut: Alt+Left / Alt+Right",
                                          pg + 1, pg * 16 + 1, std::min(static_cast<int>(sel_pat.num_steps), (pg + 1) * 16));
                    }
                }
            }
        }
    }
    ImGui::Separator();

    // Pixel-aligned Step Ruler directly over the step pads
    ImGui::Dummy(ImVec2(left_col_w, app.sc(18.0f)));
    ImGui::SameLine(0.0f, app.sc(8.0f));

    const float avail_w = std::max(app.sc(260.0f), ImGui::GetContentRegionAvail().x);
    const float spacing = app.sc(3.0f);
    const int steps = std::clamp(std::max(app.num_steps, app.active_track_steps(app.selected_ch)),
                                 1, static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps));
    const int grp = std::max(2, app.steps_per_beat);
    const int groups = (steps + grp - 1) / grp;
    const float group_gap = app.sc(7.0f);
    const float step_w = std::max(app.sc(14.0f), (avail_w - spacing * (steps - 1) - group_gap * std::max(0, groups - 1)) / static_cast<float>(steps));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 hdr_origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##FlStepRuler", ImVec2(avail_w, 18.0f));

    static bool s_ruler_drag = false;
    static int s_ruler_anchor = 0;
    auto ruler_step_at_x = [&](float mx) -> int {
        int best = 0;
        float best_d = 1e9f;
        for (int s = 0; s < steps; ++s) {
            const float gx = static_cast<float>(s / grp) * group_gap;
            const float cx = hdr_origin.x + static_cast<float>(s) * (step_w + spacing) + gx + step_w * 0.5f;
            const float d = std::abs(mx - cx);
            if (d < best_d) { best_d = d; best = s; }
        }
        return best;
    };
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        s_ruler_drag = true;
        s_ruler_anchor = ruler_step_at_x(ImGui::GetMousePos().x);
        const int c0 = io.KeyShift ? 0 : app.selected_ch;
        const int c1 = io.KeyShift ? (app.num_channels - 1) : app.selected_ch;
        app.selection.set_from_anchor(c0, s_ruler_anchor, c1, s_ruler_anchor);
    }
    if (s_ruler_drag) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const int cur_s = ruler_step_at_x(ImGui::GetMousePos().x);
            const int c0 = io.KeyShift ? 0 : app.selected_ch;
            const int c1 = io.KeyShift ? (app.num_channels - 1) : app.selected_ch;
            app.selection.set_from_anchor(c0, s_ruler_anchor, c1, cur_s);
        } else {
            s_ruler_drag = false;
        }
    }

    const int pg_start = app.seq_page * 16;
    const bool show_pg_window = (steps > 16);
    for (int s = 0; s < steps; ++s) {
        const float gx = static_cast<float>(s / grp) * group_gap;
        const float x = hdr_origin.x + static_cast<float>(s) * (step_w + spacing) + gx;
        const bool is_live = (static_cast<uint32_t>(s) == live_step);
        const bool in_sel_col = app.selection.active && s >= app.selection.row_start && s <= app.selection.row_end;
        const bool in_hw_page = show_pg_window && (s >= pg_start && s < pg_start + 16);
        if (in_sel_col) {
            dl->AddRectFilled(ImVec2(x, hdr_origin.y), ImVec2(x + step_w, hdr_origin.y + 16.0f),
                              IM_COL32(31, 97, 217, 45), 2.0f);
        }
        if (in_hw_page) {
            dl->AddRectFilled(ImVec2(x, hdr_origin.y + 14.5f), ImVec2(x + step_w, hdr_origin.y + 17.5f),
                              IM_COL32(31, 97, 217, 210), 1.0f);
        }
        char num[16];
        std::snprintf(num, sizeof(num), "%02d", s + 1);
        const ImU32 col = is_live ? IM_COL32(217, 119, 6, 255)
                        : in_sel_col ? IM_COL32(31, 97, 217, 255)
                        : ((s % grp == 0) ? IM_COL32(26, 30, 40, 255) : IM_COL32(120, 130, 145, 220));
        dl->AddText(ImVec2(x + 2.0f, hdr_origin.y), col, num);
    }

    render_selection_toolbar(app, app.selected_ch, app.selected_step);
    ImGui::Separator();

    // Tap-&-Vertical-Drag pitch editing + Ctrl/Select-Mode rectangular drag selection
    static int s_drag_ch = -1;
    static int s_drag_step = -1;
    static int s_drag_start_midi = kRootMidiNote;
    static float s_drag_start_y = 0.0f;
    static bool s_drag_moved = false;
    static bool s_fl_sel_drag = false;
    static int s_fl_sel_ac = 0;
    static int s_fl_sel_as = 0;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        s_fl_sel_drag = false;
    }

    const float channels_h = app.show_graph_editor
        ? std::max(app.sc(140.0f), ImGui::GetContentRegionAvail().y - app.sc(138.0f))
        : 0.0f;
    static int s_fl_edit_ch = -1;
    bool open_fl_ch_edit = false;
    ImGui::BeginChild("##FlChannelsScroll", ImVec2(0.0f, channels_h), false, ImGuiWindowFlags_HorizontalScrollbar);
    for (int c = 0; c < app.num_channels; ++c) {
        auto& ch = app.channels[c];
        auto& pat = ch.seq->pattern(app.active_pattern);
        const bool is_sel_ch = (app.selected_ch == c);

        ImGui::PushID(c);
        ImGui::BeginGroup();

        const ImVec2 row_pos = ImGui::GetCursorScreenPos();
        const ImU32 accent = ImGui::ColorConvertFloat4ToU32(
            ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 1.0f));
        dl->AddRectFilled(row_pos, ImVec2(row_pos.x + app.sc(5.0f), row_pos.y + pad_h), accent, 1.5f);
        ImGui::InvisibleButton("##fl_col_bar", ImVec2(app.sc(7.0f), pad_h));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            s_fl_edit_ch = c;
            open_fl_ch_edit = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: Rename & Color-Code Track");
        ImGui::SameLine(0.0f, app.sc(3.0f));

        if (ImGui::Button(">", ImVec2(aud_w, pad_h))) {
            app.selected_ch = c;
            app.tracker_ch = c;
            app.audition_channel(c);
        }
        ImGui::SameLine(0.0f, app.sc(4.0f));

        const bool muted = ch.track->is_muted();
        if (muted) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.22f, 0.22f, 0.85f));
        if (muted) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("M", ImVec2(ms_w, pad_h))) ch.track->set_mute(!muted);
        if (muted) ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, app.sc(3.0f));

        const bool solo = ch.track->is_solo();
        if (solo) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.55f, 0.08f, 0.90f));
        if (solo) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("S", ImVec2(ms_w, pad_h))) ch.track->set_solo(!solo);
        if (solo) ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, app.sc(3.0f));

        const bool cued = ch.track->is_cue();
        if (cued) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.72f, 0.92f));
        if (cued) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("C", ImVec2(ms_w, pad_h))) ch.track->set_cue(!cued);
        if (cued) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Cue / PFL Headphone Monitor (Mute M + Cue C to rehearse privately on Cue Out!)");
        }
        ImGui::SameLine(0.0f, app.sc(5.0f));

        const std::string btn_text = app.channel_display_name(c, true, true, 19);

        if (is_sel_ch) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.18f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.90f));
        }
        if (ImGui::Button(btn_text.c_str(), ImVec2(name_w, pad_h))) {
            app.selected_ch = c;
            app.tracker_ch = c;
            if (ch.kind == ChannelKind::SampleSlot && ch.wav_filename.empty()) {
                app.show_browser = true;
                app.show_matrix = false;
            }
        }
        if (is_sel_ch) ImGui::PopStyleColor(2);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            s_fl_edit_ch = c;
            open_fl_ch_edit = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nLeft-Click: Select Track | Right-Click: Rename & Color",
                              app.channel_display_name(c, true, true).c_str());
        }
        ImGui::SameLine(0.0f, app.sc(5.0f));

        float g = ch.track->gain();
        ImGui::SetNextItemWidth(gain_w);
        if (ImGui::SliderFloat("##gain", &g, 0.0f, 1.4f, "")) ch.track->set_gain(g);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Channel Gain: %.0f%%", g * 100.0f);
            const int target_ch = c;
            app.set_hover_dial("CH" + std::to_string(c + 1) + " Gain", [target_ch](GrooveApp& a, int d) -> std::string {
                auto& ch_ref = a.channels[target_ch];
                if (!ch_ref.track) return "Gain";
                const float ng = std::clamp(ch_ref.track->gain() + 0.03f * static_cast<float>(d), 0.0f, 1.4f);
                ch_ref.track->set_gain(ng);
                char b[40]; std::snprintf(b, sizeof(b), "CH%d Gain %.0f%%", target_ch + 1, ng * 100.0f); return b;
            });
        }

        ImGui::SameLine(0.0f, app.sc(8.0f));

        const uint32_t ch_live_step = app.is_playing ? app.live_step_index_for_channel(c) : 9999u;
        const int ch_loop_steps = static_cast<int>(pat.num_steps);

        for (int s = 0; s < steps; ++s) {
            if (s > 0) {
                const float gap = (s % grp == 0) ? (spacing + group_gap) : spacing;
                ImGui::SameLine(0.0f, gap);
            }

            auto& st = pat.steps[s];
            const bool past_loop = (s >= ch_loop_steps);
            const bool is_live = (!past_loop && static_cast<uint32_t>(s) == ch_live_step);
            const bool is_sel = (app.selected_ch == c && app.selected_step == s);
            const bool alt_group = ((s / grp) % 2 == 1);
            const bool sustained = !past_loop && is_step_sustained(pat, s);

            ImVec4 bg;
            if (st.active) {
                const float br = (0.55f + 0.45f * st.velocity) * (past_loop ? 0.55f : 1.0f);
                bg = ImVec4(ch.accent_rgb[0] * br, ch.accent_rgb[1] * br, ch.accent_rgb[2] * br, past_loop ? 0.50f : 0.95f);
            } else if (st.note_off) {
                bg = ImVec4(0.86f, 0.72f, 0.68f, past_loop ? 0.50f : 1.0f);
            } else if (sustained) {
                bg = ImVec4(
                    0.78f + ch.accent_rgb[0] * 0.18f,
                    0.80f + ch.accent_rgb[1] * 0.16f,
                    0.84f + ch.accent_rgb[2] * 0.14f, 1.0f);
            } else if (past_loop) {
                bg = ImVec4(0.76f, 0.79f, 0.83f, 0.75f);
            } else {
                bg = alt_group ? ImVec4(0.84f, 0.87f, 0.91f, 1.0f) : ImVec4(0.92f, 0.94f, 0.96f, 1.0f);
            }

            if (is_live) {
                bg.x = std::min(1.0f, bg.x + 0.22f);
                bg.y = std::min(1.0f, bg.y + 0.14f);
                bg.z = std::max(0.0f, bg.z - 0.10f);
            }

            ImGui::PushID(s);
            ImGui::PushStyleColor(ImGuiCol_Button, bg);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(
                std::min(1.0f, bg.x + 0.07f), std::min(1.0f, bg.y + 0.07f), std::min(1.0f, bg.z + 0.07f), 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text,
                st.active ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                : (st.note_off ? ImVec4(0.65f, 0.14f, 0.12f, 1.0f) : ImVec4(0.38f, 0.42f, 0.48f, 1.0f)));
            if (is_sel) {
                ImGui::PushStyleColor(ImGuiCol_Border,
                    fl_edit_armed ? ImVec4(0.86f, 0.18f, 0.20f, 1.0f) : ImVec4(0.10f, 0.12f, 0.16f, 1.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, fl_edit_armed ? 2.6f : 2.0f);
            }

            char cell_lbl[12] = "";
            if (st.active) {
                if (st.ratchet_count > 1) std::snprintf(cell_lbl, sizeof(cell_lbl), "x%u", static_cast<unsigned>(st.ratchet_count));
                else if (st.reverse) std::snprintf(cell_lbl, sizeof(cell_lbl), "<<");
                else if (ch.kind == ChannelKind::SampleSlot && ch.seq->clip() && ch.seq->clip()->slices().size() > 1 && pitch_ratio_to_midi(st.pitch_ratio) == kRootMidiNote) {
                    std::snprintf(cell_lbl, sizeof(cell_lbl), "S%02u", static_cast<unsigned>(st.slice_id + 1));
                } else {
                    std::snprintf(cell_lbl, sizeof(cell_lbl), "%s", midi_to_note_name(pitch_ratio_to_midi(st.pitch_ratio)).c_str());
                }
            } else if (st.note_off) {
                std::snprintf(cell_lbl, sizeof(cell_lbl), "OFF");
            }

            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImGui::Button(cell_lbl, ImVec2(step_w, pad_h));

            const bool use_sel_drag = (app.fl_select_mode || io.KeyCtrl);
            if (use_sel_drag) {
                if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    s_fl_sel_drag = true;
                    s_fl_sel_ac = c;
                    s_fl_sel_as = s;
                    app.selection.set_from_anchor(c, s, c, s);
                    app.selected_ch = c; app.selected_step = s;
                    app.tracker_ch = c;  app.tracker_row = s;
                }
                if (s_fl_sel_drag && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                    app.selection.set_from_anchor(s_fl_sel_ac, s_fl_sel_as, c, s);
                }
            } else {
                // Tap & Vertical Drag gesture (touch/mouse ready, Scale-Locked!)
                if (ImGui::IsItemActivated()) {
                    s_drag_ch = c;
                    s_drag_step = s;
                    s_drag_start_midi = st.active ? pitch_ratio_to_midi(st.pitch_ratio)
                                                  : app.effective_brush_midi();
                    s_drag_start_y = ImGui::GetMousePos().y;
                    s_drag_moved = false;
                }
                if (ImGui::IsItemActive() && s_drag_ch == c && s_drag_step == s) {
                    const float dy = s_drag_start_y - ImGui::GetMousePos().y;
                    if (std::abs(dy) > 10.0f) {
                        s_drag_moved = true;
                        if (!st.active) {
                            pat.set_step(static_cast<size_t>(s), 0, 0.90f, midi_to_pitch_ratio(s_drag_start_midi));
                        }
                        const int deg_delta = static_cast<int>(dy / 9.0f);
                        const int new_midi = step_midi_in_scale(s_drag_start_midi, deg_delta, app.scale_root, app.scale_type);
                        if (new_midi != pitch_ratio_to_midi(st.pitch_ratio)) {
                            st.pitch_ratio = midi_to_pitch_ratio(new_midi);
                            app.set_brush_midi(new_midi);
                            app.selected_ch = c;
                            app.selected_step = s;
                            app.audition_channel(c, new_midi, st.velocity);
                        }
                    }
                }
                if (ImGui::IsItemDeactivated()) {
                    if (s_drag_ch == c && s_drag_step == s && !s_drag_moved && ImGui::IsItemHovered()) {
                        app.push_undo("Toggle Step");
                        app.selected_ch = c;
                        app.selected_step = s;
                        app.tracker_ch = c;
                        app.tracker_row = s;
                        app.sync_page_to_step(s);
                        if (io.KeyShift) {
                            if (st.note_off) pat.clear_step(static_cast<size_t>(s));
                            else pat.set_note_off(static_cast<size_t>(s));
                        } else {
                            app.selection.clear();
                            if (!st.active) {
                                const int init_m = app.effective_brush_midi();
                                pat.set_step(static_cast<size_t>(s), 0, 0.90f, midi_to_pitch_ratio(init_m));
                                if (!app.is_playing) app.audition_channel(c, init_m, 0.88f);
                            } else {
                                pat.clear_step(static_cast<size_t>(s));
                            }
                        }
                    }
                    s_drag_ch = -1;
                    s_drag_step = -1;
                }
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                app.push_undo("Clear Step");
                app.selected_ch = c;
                app.selected_step = s;
                app.tracker_ch = c;
                app.tracker_row = s;
                pat.clear_step(static_cast<size_t>(s));
            }

            // CAD Range Selection highlight border on FL Rack pads
            if (app.selection.contains(c, s)) {
                dl->AddRectFilled(p0, ImVec2(p0.x + step_w, p0.y + pad_h), IM_COL32(31, 97, 217, 46), 2.0f);
                dl->AddRect(p0, ImVec2(p0.x + step_w, p0.y + pad_h), IM_COL32(31, 97, 217, 235), 2.0f, 0, 2.0f);
            }

            // Sustain bridge stripe (FL <-> Renoise OFF visualization!)
            if (sustained) {
                const ImU32 bridge_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.55f));
                dl->AddRectFilled(ImVec2(p0.x - spacing, p0.y + pad_h * 0.36f),
                                  ImVec2(p0.x + step_w + spacing, p0.y + pad_h * 0.64f), bridge_col);
            }
            if (is_live) {
                dl->AddRectFilled(p0, ImVec2(p0.x + step_w, p0.y + 4.0f), IM_COL32(235, 130, 10, 255));
            }
            if (st.active) {
                const float vw = std::max(2.0f, step_w * st.velocity);
                dl->AddRectFilled(ImVec2(p0.x, p0.y + pad_h - 4.0f), ImVec2(p0.x + vw, p0.y + pad_h), IM_COL32(255, 255, 255, 185));
                // P-Lock indicator dot (Cutoff / Prob / Micro-timing / Reverse)
                const bool has_fx = (st.filter_cutoff < 19000.0f || st.probability < 100 ||
                                     std::abs(st.micro_timing) > 0.02f || st.reverse || st.ratchet_count > 1);
                if (has_fx) {
                    dl->AddCircleFilled(ImVec2(p0.x + step_w - 5.0f, p0.y + 6.0f), 3.0f, IM_COL32(255, 220, 70, 255));
                }
            }

            // Hover tooltip showing exact Renoise FX commands for this step
            if (ImGui::IsItemHovered() && (st.active || st.note_off)) {
                if (st.note_off) {
                    ImGui::SetTooltip("Step %02d: === OFF (Note Release)\nShift+Click to remove", s + 1);
                } else {
                    const std::string note = midi_to_note_name(pitch_ratio_to_midi(st.pitch_ratio));
                    ImGui::SetTooltip("Step %02d: %s | Vel %02X | R%u | 0F%02X | 0Y%02u%s\nDrag Up/Down: Pitch | Shift+Click: OFF",
                                      s + 1, note.c_str(),
                                      static_cast<int>(std::lround(st.velocity * 127.0f)),
                                      static_cast<unsigned>(st.ratchet_count),
                                      std::clamp(static_cast<int>(st.filter_cutoff / 100.0f), 0, 255),
                                      static_cast<unsigned>(st.probability),
                                      st.reverse ? " | 0B00 (REV)" : "");
                }
            }

            if (is_sel) {
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }
            ImGui::PopStyleColor(3);
            ImGui::PopID();
        }

        ImGui::EndGroup();
        ImGui::PopID();
        ImGui::Spacing();
    }

    // Dynamic Track Bar (+ Synth / + Sample / - Last)
    ImGui::Spacing();
    if (app.num_channels < kMaxChannels) {
        if (ImGui::Button("+ Synth Track", ImVec2(0.0f, app.btn_h()))) app.add_track(ChannelKind::SynthVoice);
        ImGui::SameLine(0.0f, app.sc(6.0f));
        if (ImGui::Button("+ Sample Track", ImVec2(0.0f, app.btn_h()))) app.add_track(ChannelKind::SampleSlot);
    }
    if (app.num_channels > 1) {
        ImGui::SameLine(0.0f, app.sc(10.0f));
        if (ImGui::Button("- Remove Last", ImVec2(0.0f, app.btn_h()))) app.remove_last_track();
    }
    ImGui::SameLine(0.0f, app.sc(10.0f));
    ImGui::TextDisabled("%d / %d Tracks", app.num_channels, kMaxChannels);
    ImGui::EndChild();

    if (open_fl_ch_edit) {
        ImGui::OpenPopup("##FlChCustomize");
    }
    render_channel_customize_popup(app, s_fl_edit_ch, "##FlChCustomize");

    // Collapsible FL Graph Editor directly aligned under the 16/32 steps
    if (app.show_graph_editor) {
        render_fl_graph_editor(app, left_col_w, avail_w, step_w, spacing, group_gap, live_step, steps);
    }

    ImGui::EndChild();
    if (fl_edit_armed) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
}

} // namespace aethel_groove

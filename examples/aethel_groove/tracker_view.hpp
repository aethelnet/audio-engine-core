#pragma once

#include "groove_state.hpp"
#include "pattern_matrix_view.hpp"
#include "imgui.h"

#include <cmath>
#include <cstdio>

namespace aethel_groove {

inline void handle_tracker_navigation(GrooveApp& app) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;

    handle_selection_shortcuts(app, app.tracker_ch, app.tracker_row);
    if (io.KeyCtrl || io.KeyAlt) return;

    const int steps = app.num_steps;
    auto& ch = app.channels[app.tracker_ch];
    auto& pat = ch.seq->pattern(app.active_pattern);
    auto& st = pat.steps[app.tracker_row];

    auto move_cursor = [&](int next_ch, int next_row) {
        if (io.KeyShift) {
            if (!app.selection.active) {
                app.selection.set_from_anchor(app.tracker_ch, app.tracker_row, next_ch, next_row);
            } else {
                app.selection.set_from_anchor(app.selection.anchor_ch, app.selection.anchor_row, next_ch, next_row);
            }
        } else {
            app.selection.clear();
        }
        app.tracker_ch = next_ch;
        app.tracker_row = next_row;
        app.selected_ch = next_ch;
        app.selected_step = next_row;
    };

    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
        move_cursor(app.tracker_ch, (app.tracker_row - 1 + steps) % steps);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
        move_cursor(app.tracker_ch, (app.tracker_row + 1) % steps);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        move_cursor((app.tracker_ch - 1 + app.num_channels) % app.num_channels, app.tracker_row);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        move_cursor((app.tracker_ch + 1) % app.num_channels, app.tracker_row);
        return;
    }
    const int beat_jump = std::max(2, app.steps_per_beat);
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) {
        move_cursor(app.tracker_ch, (app.tracker_row - beat_jump + steps) % steps);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) {
        move_cursor(app.tracker_ch, (app.tracker_row + beat_jump) % steps);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Home)) {
        move_cursor(app.tracker_ch, 0);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_End)) {
        move_cursor(app.tracker_ch, steps - 1);
        return;
    }

    // Clear selection (if active) or current row on Delete / Backspace (requires Edit Mode [ESC]!)
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
        if (app.selection.active) {
            app.clear_selection();
        } else if (app.rec_armed) {
            app.push_undo("Clear Row");
            pat.clear_step(static_cast<size_t>(app.tracker_row));
            app.tracker_row = (app.tracker_row + app.tracker_edit_step) % steps;
            app.selected_step = app.tracker_row;
        } else {
            app.status_banner = "Jam Mode: press ESC to arm Edit Mode before deleting rows";
        }
        return;
    }

    // Explicit Note-Off (=== OFF): A (classic Renoise!), CapsLock, Backslash (\), or Shift+O
    if (ImGui::IsKeyPressed(ImGuiKey_A) ||
        ImGui::IsKeyPressed(ImGuiKey_CapsLock) ||
        ImGui::IsKeyPressed(ImGuiKey_Backslash) ||
        (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_O))) {
        app.release_channel(app.tracker_ch);
        if (app.rec_armed) {
            app.push_undo("Insert OFF");
            pat.set_note_off(static_cast<size_t>(app.tracker_row));
            app.tracker_row = (app.tracker_row + app.tracker_edit_step) % steps;
            app.selected_step = app.tracker_row;
        } else {
            app.status_banner = "Jam Mode: press ESC to arm Edit Mode before inserting OFF";
        }
        return;
    }

    // Audition current row on Enter (respects Slice ID on sliced sample channels!)
    if (ImGui::IsKeyPressed(ImGuiKey_Enter)) {
        app.audition_step(app.tracker_ch, app.active_pattern, app.tracker_row);
        return;
    }

    // Shift+1..8 sets Ratchet (R1..R8), Shift+R toggles Reverse (0B00)
    if (io.KeyShift) {
        const ImGuiKey num_keys[8] = {
            ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4,
            ImGuiKey_5, ImGuiKey_6, ImGuiKey_7, ImGuiKey_8
        };
        for (int k = 0; k < 8; ++k) {
            if (ImGui::IsKeyPressed(num_keys[k])) {
                if (!st.active) {
                    pat.set_step(static_cast<size_t>(app.tracker_row), 0, 0.9f, 1.0f);
                }
                st.ratchet_count = static_cast<uint8_t>(k + 1);
                return;
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_R) && st.active) {
            st.reverse = !st.reverse;
            return;
        }
        // Shift+Z cycles Renoise Phrase Trigger (Z01..Z08 -> Z00 bypass -> inherit)
        if (ImGui::IsKeyPressed(ImGuiKey_Z)) {
            if (!st.active) {
                pat.set_step(static_cast<size_t>(app.tracker_row), 0, 0.9f, 1.0f);
            }
            if (st.phrase_id == 0) st.phrase_id = 1;
            else if (st.phrase_id < static_cast<uint8_t>(audio_core::sequencer::StepSequencer::kMaxPhrases)) st.phrase_id++;
            else if (st.phrase_id == static_cast<uint8_t>(audio_core::sequencer::StepSequencer::kMaxPhrases)) st.phrase_id = 255;
            else st.phrase_id = 0;
            return;
        }
    }
}

inline void render_tracker_view(GrooveApp& app) {
    handle_tracker_navigation(app);

    // Authentic Renoise Red Border around Tracker when Edit Mode [ESC] is ARMED!
    const bool edit_armed = app.rec_armed;
    if (edit_armed) {
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.86f, 0.18f, 0.20f, 0.95f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.5f);
    }
    ImGui::BeginChild("##TrackerContainer", ImVec2(0, 0), true);

    const float sh = app.sm_btn_h();
    render_sequencer_mode_and_meter_bar(app, "##TrkMeterPopup");
    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (edit_armed) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.86f, 0.18f, 0.20f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(edit_armed ? "EDIT [ESC]: ON" : "JAM [ESC]", ImVec2(0.0f, sh))) {
        app.rec_armed = !edit_armed;
    }
    if (edit_armed) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Renoise Edit Mode (ESC): ON = keyboard writes notes/slices | OFF = jam & preview safely");
    }
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::Text("Oct:%d", app.tracker_octave);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("-##oct", ImVec2(app.sc(26.0f), sh))) app.tracker_octave = std::clamp(app.tracker_octave - 1, 1, 5);
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("+##oct", ImVec2(app.sc(26.0f), sh))) app.tracker_octave = std::clamp(app.tracker_octave + 1, 1, 5);

    ImGui::SameLine(0.0f, app.sc(12.0f));
    ImGui::Text("Step:%d", app.tracker_edit_step);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("-##es", ImVec2(app.sc(26.0f), sh))) app.tracker_edit_step = std::clamp(app.tracker_edit_step - 1, 0, 4);
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("+##es", ImVec2(app.sc(26.0f), sh))) app.tracker_edit_step = std::clamp(app.tracker_edit_step + 1, 0, 4);

    ImGui::SameLine(0.0f, app.sc(12.0f));
    if (ImGui::Button("Insert OFF [A]", ImVec2(0.0f, sh))) {
        app.channels[app.tracker_ch].seq->pattern(app.active_pattern).set_note_off(static_cast<size_t>(app.tracker_row));
        app.tracker_row = (app.tracker_row + app.tracker_edit_step) % app.num_steps;
        app.selected_step = app.tracker_row;
    }

    // Quick Renoise Phrase trigger button right in Tracker toolbar!
    ImGui::SameLine(0.0f, app.sc(8.0f));
    {
        auto& tch = app.channels[app.tracker_ch];
        const uint8_t act_pid = tch.seq->active_phrase_id();
        if (act_pid > 0) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.32f, 0.78f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char zlbl[24];
        if (act_pid > 0) std::snprintf(zlbl, sizeof(zlbl), "Phr: Z%02u##trk_z", static_cast<unsigned>(act_pid));
        else std::snprintf(zlbl, sizeof(zlbl), "Phr: OFF##trk_z");
        if (ImGui::Button(zlbl, ImVec2(0.0f, sh))) {
            tch.seq->set_active_phrase_id(static_cast<uint8_t>((act_pid + 1u) % (audio_core::sequencer::StepSequencer::kMaxPhrases + 1u)));
        }
        if (act_pid > 0) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Channel Phrase (Renoise Sequencer-im-Sequencer)\nClick: cycle OFF/Z01..Z08 | Right-Click: open Phrase Editor\nShift+Z on any row: set per-step Z01..Z08 / Z00 override!");
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            if (act_pid > 0) app.phrase_edit_slot = static_cast<int>(act_pid - 1u);
            app.view = Perspective::PhraseEditor;
            app.last_inst_view = Perspective::PhraseEditor;
        }
    }

    ImGui::SameLine(0.0f, app.sc(8.0f));
    const bool was_ts = app.tracker_select_mode;
    if (was_ts) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(was_ts ? "Select: ON" : "Select", ImVec2(0.0f, sh))) {
        app.tracker_select_mode = !was_ts;
    }
    if (was_ts) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Drag across cells to select & Copy/Paste (or use Shift+Click, Shift+Drag, Ctrl+Drag, or drag ROW numbers!)");
    }

    ImGui::SameLine(0.0f, app.sc(5.0f));
    if (ImGui::Button("Shift <>", ImVec2(0.0f, sh))) {
        ImGui::OpenPopup("##TrkShiftPopup");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pattern / Track Cyclic Shifter (+/-1, +/-1/4 Bar, +/-1/2 Bar, +/-16 steps)");
    render_pattern_shifter_popup(app, app.tracker_ch, "##TrkShiftPopup");

    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::Checkbox("Auto-Scroll", &app.tracker_auto_scroll);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::TextDisabled("Shift+Drag / ROW-Drag: Select | Ctrl+C/V/D");

    render_selection_toolbar(app, app.tracker_ch, app.tracker_row);
    ImGui::Separator();

    const uint32_t live_row = app.is_playing ? app.live_step_index() : 9999u;

    // Tap-&-Vertical-Drag pitch editing + Ctrl/Shift rectangular drag selection
    static int s_tdrag_r = -1;
    static int s_tdrag_c = -1;
    static int s_tdrag_midi = kRootMidiNote;
    static float s_tdrag_y = 0.0f;
    static bool s_tsel_dragging = false;
    static bool s_trow_dragging = false;
    static int s_tsel_anchor_c = 0;
    static int s_tsel_anchor_r = 0;

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        s_tsel_dragging = false;
        s_trow_dragging = false;
    }

    const ImGuiIO& io = ImGui::GetIO();

    const ImGuiTableFlags flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingFixedFit;

    static int s_trk_edit_ch = -1;
    bool open_trk_ch_edit = false;
    ImFont* mono = static_cast<ImFont*>(app.mono_font);
    if (mono) ImGui::PushFont(mono);
    if (ImGui::BeginTable("##RenoiseGrid", app.num_channels + 1, flags, ImVec2(0, 0))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("ROW", ImGuiTableColumnFlags_WidthFixed, app.sc(50.0f));
        const float col_w = std::max(app.sc(142.0f), (ImGui::GetContentRegionAvail().x - app.sc(60.0f)) / static_cast<float>(std::min(app.num_channels, 8)));
        for (int c = 0; c < app.num_channels; ++c) {
            const std::string col_hdr = app.channel_display_name(c, true, false, 16);
            ImGui::TableSetupColumn(col_hdr.c_str(), ImGuiTableColumnFlags_WidthFixed, col_w);
        }
        // Custom CAD color-coded Tracker headers (Right-click any track header to Rename & Color!)
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::TableSetColumnIndex(0);
        ImGui::TableHeader("ROW");
        for (int c = 0; c < app.num_channels; ++c) {
            ImGui::TableSetColumnIndex(c + 1);
            const auto& ch = app.channels[c];
            ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                ImGui::ColorConvertFloat4ToU32(ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.16f)));
            const std::string col_hdr = app.channel_display_name(c, true, false, 16);
            ImGui::PushID(3000 + c);
            ImGui::TableHeader(col_hdr.c_str());
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_trk_edit_ch = c;
                open_trk_ch_edit = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s\nRight-Click: Rename & Color-Code Track",
                                  app.channel_display_name(c, true, true).c_str());
            }
            ImGui::PopID();
        }

        const int grp = std::max(2, app.steps_per_beat);
        for (int r = 0; r < app.num_steps; ++r) {
            ImGui::TableNextRow(ImGuiTableRowFlags_None, app.sc(26.0f));

            const bool is_live = (static_cast<uint32_t>(r) == live_row);
            const bool is_beat = (r % grp == 0);

            if (is_live) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(250, 210, 130, 165));
                if (app.tracker_auto_scroll) ImGui::SetScrollHereY(0.5f);
            } else if (is_beat) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(230, 236, 246, 175));
            }

            ImGui::TableSetColumnIndex(0);
            char row_lbl[16];
            std::snprintf(row_lbl, sizeof(row_lbl), is_live ? "%02X >" : "%02X", r);
            if (is_live) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.35f, 0.02f, 1.0f));
            else if (is_beat) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.12f, 0.38f, 0.85f, 1.0f));
            else ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.49f, 0.56f, 0.90f));
            ImGui::PushID(9000 + r);
            ImGui::Selectable(row_lbl, false, ImGuiSelectableFlags_None, ImVec2(0, app.sc(22.0f)));
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                s_trow_dragging = true;
                s_tsel_anchor_r = r;
                const int c0 = io.KeyShift ? 0 : app.tracker_ch;
                const int c1 = io.KeyShift ? (app.num_channels - 1) : app.tracker_ch;
                app.selection.set_from_anchor(c0, r, c1, r);
            }
            if (s_trow_dragging && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                const int c0 = io.KeyShift ? 0 : app.tracker_ch;
                const int c1 = io.KeyShift ? (app.num_channels - 1) : app.tracker_ch;
                app.selection.set_from_anchor(c0, s_tsel_anchor_r, c1, r);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drag row numbers to select segment (Shift+Drag = all tracks)");
            ImGui::PopID();
            ImGui::PopStyleColor();

            for (int c = 0; c < app.num_channels; ++c) {
                ImGui::TableSetColumnIndex(c + 1);
                auto& ch = app.channels[c];
                auto& pat = ch.seq->pattern(app.active_pattern);
                auto& st = pat.steps[r];
                const bool is_cursor = (app.tracker_row == r && app.tracker_ch == c);
                const bool has_slices = (ch.kind == ChannelKind::SampleSlot && ch.seq->clip() && ch.seq->clip()->slices().size() > 1);

                char cell[64];
                if (st.note_off && !st.active) {
                    std::snprintf(cell, sizeof(cell), "=== .. .. OFF");
                } else if (st.active) {
                    const std::string note = midi_to_note_name(pitch_ratio_to_midi(st.pitch_ratio));
                    const int vel_hex = std::clamp(static_cast<int>(std::lround(st.velocity * 127.0f)), 0, 127);
                    char fx_str[16] = "....";
                    if (st.phrase_id == 255u) {
                        std::snprintf(fx_str, sizeof(fx_str), "0Z00");
                    } else if (st.phrase_id > 0 && st.phrase_id <= audio_core::sequencer::StepSequencer::kMaxPhrases) {
                        std::snprintf(fx_str, sizeof(fx_str), "0Z%02u", static_cast<unsigned>(st.phrase_id));
                    } else if (st.reverse) {
                        std::snprintf(fx_str, sizeof(fx_str), "0B00");
                    } else if (st.filter_cutoff < 19000.0f) {
                        const int cut_hex = std::clamp(static_cast<int>(std::lround(st.filter_cutoff / 100.0f)), 0, 255);
                        std::snprintf(fx_str, sizeof(fx_str), "0F%02X", cut_hex);
                    } else if (st.probability < 100) {
                        std::snprintf(fx_str, sizeof(fx_str), "0Y%02X", static_cast<unsigned>(st.probability));
                    } else if (std::abs(st.micro_timing) > 0.02f) {
                        const int d_hex = std::clamp(static_cast<int>(std::lround((st.micro_timing + 0.5f) * 255.0f)), 0, 255);
                        std::snprintf(fx_str, sizeof(fx_str), "0D%02X", d_hex);
                    } else if (has_slices || st.slice_id > 0) {
                        std::snprintf(fx_str, sizeof(fx_str), "0S%02u", static_cast<unsigned>(st.slice_id + 1u));
                    }
                    char rat_str[8] = "..";
                    if (st.ratchet_count > 1) {
                        std::snprintf(rat_str, sizeof(rat_str), "R%u", static_cast<unsigned>(st.ratchet_count));
                    }
                    std::snprintf(cell, sizeof(cell), "%s %02X %s %s", note.c_str(), vel_hex, rat_str, fx_str);
                } else {
                    std::snprintf(cell, sizeof(cell), "--- .. .. ....");
                }

                const bool in_sel = app.selection.contains(c, r);
                if (is_cursor) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                        edit_armed ? IM_COL32(204, 46, 48, 225) : IM_COL32(31, 97, 217, 230));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                } else {
                    if (in_sel) {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, IM_COL32(31, 97, 217, 52));
                    }
                    if (st.note_off) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.18f, 0.16f, 1.0f));
                    } else if (st.active) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(
                            ch.accent_rgb[0] * 0.85f, ch.accent_rgb[1] * 0.85f, ch.accent_rgb[2] * 0.85f, 1.0f));
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.59f, 0.65f, 0.75f));
                    }
                }

                ImGui::PushID(r * 16 + c);
                const bool use_sel_drag = (app.tracker_select_mode || io.KeyCtrl || io.KeyShift);
                if (ImGui::Selectable(cell, is_cursor, ImGuiSelectableFlags_None, ImVec2(0, app.sc(22.0f)))) {
                    if (io.KeyShift && !s_tsel_dragging) {
                        const int ac = app.selection.active ? app.selection.anchor_ch : app.tracker_ch;
                        const int ar = app.selection.active ? app.selection.anchor_row : app.tracker_row;
                        app.selection.set_from_anchor(ac, ar, c, r);
                    } else if (!use_sel_drag) {
                        app.selection.clear();
                    }
                    app.tracker_row = r;
                    app.tracker_ch = c;
                    app.selected_ch = c;
                    app.selected_step = r;
                }

                // Shift+Drag, Ctrl+Drag, or Select-Mode Drag -> rectangular multi-track selection!
                if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && use_sel_drag) {
                    s_tsel_dragging = true;
                    if (io.KeyShift && !app.tracker_select_mode && !io.KeyCtrl) {
                        s_tsel_anchor_c = app.selection.active ? app.selection.anchor_ch : app.tracker_ch;
                        s_tsel_anchor_r = app.selection.active ? app.selection.anchor_row : app.tracker_row;
                        app.selection.set_from_anchor(s_tsel_anchor_c, s_tsel_anchor_r, c, r);
                    } else {
                        s_tsel_anchor_c = c;
                        s_tsel_anchor_r = r;
                        app.selection.set_from_anchor(c, r, c, r);
                    }
                    app.tracker_ch = c; app.tracker_row = r;
                    app.selected_ch = c; app.selected_step = r;
                }
                if (s_tsel_dragging && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                    app.selection.set_from_anchor(s_tsel_anchor_c, s_tsel_anchor_r, c, r);
                }

                // Touch-friendly Tap & Vertical Drag to dial pitch right on the tracker cell (Scale-Locked!)
                if (!use_sel_drag && ImGui::IsItemActivated()) {
                    s_tdrag_r = r;
                    s_tdrag_c = c;
                    s_tdrag_midi = st.active ? pitch_ratio_to_midi(st.pitch_ratio)
                                             : quantize_midi_to_scale((app.tracker_octave + 1) * 12, app.scale_root, app.scale_type);
                    s_tdrag_y = ImGui::GetMousePos().y;
                }
                if (!s_tsel_dragging && ImGui::IsItemActive() && s_tdrag_r == r && s_tdrag_c == c) {
                    const float dy = s_tdrag_y - ImGui::GetMousePos().y;
                    if (std::abs(dy) > 10.0f) {
                        if (!st.active) {
                            pat.set_step(static_cast<size_t>(r), 0, 0.90f, midi_to_pitch_ratio(s_tdrag_midi));
                        }
                        const int deg_delta = static_cast<int>(dy / 9.0f);
                        const int new_midi = step_midi_in_scale(s_tdrag_midi, deg_delta, app.scale_root, app.scale_type);
                        if (new_midi != pitch_ratio_to_midi(st.pitch_ratio)) {
                            st.pitch_ratio = midi_to_pitch_ratio(new_midi);
                            app.audition_channel(c, new_midi, st.velocity);
                        }
                    }
                }
                if (ImGui::IsItemDeactivated()) {
                    s_tdrag_r = -1;
                    s_tdrag_c = -1;
                }

                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    if (!st.active) pat.set_step(static_cast<size_t>(r), 0, 0.9f, 1.0f);
                    else pat.clear_step(static_cast<size_t>(r));
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    app.tracker_row = r;
                    app.tracker_ch = c;
                    app.selected_ch = c;
                    app.selected_step = r;
                    if (ImGui::GetIO().KeyShift) pat.set_note_off(static_cast<size_t>(r));
                    else pat.clear_step(static_cast<size_t>(r));
                }
                ImGui::PopID();
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndTable();
    }
    if (mono) ImGui::PopFont();

    if (open_trk_ch_edit) {
        ImGui::OpenPopup("##TrkChCustomize");
    }
    render_channel_customize_popup(app, s_trk_edit_ch, "##TrkChCustomize");

    ImGui::EndChild();
    if (edit_armed) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
}

} // namespace aethel_groove

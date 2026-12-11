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
    const int cur_ncols = static_cast<int>(ch.seq->note_cols());
    app.tracker_note_col = std::clamp(app.tracker_note_col, 0, cur_ncols - 1);
    auto& pat = app.effective_pattern_for_edit(app.tracker_ch, app.active_pattern);
    auto& st = pat.steps[app.tracker_row];

    auto move_cursor = [&](int next_ch, int next_row, int next_col = -1) {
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
        const int target_ncols = static_cast<int>(app.channels[next_ch].seq->note_cols());
        if (next_col >= 0) app.tracker_note_col = std::clamp(next_col, 0, target_ncols - 1);
        else app.tracker_note_col = std::clamp(app.tracker_note_col, 0, target_ncols - 1);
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
        if (!io.KeyShift && app.tracker_note_col > 0) {
            app.tracker_note_col--;
        } else {
            const int prev_ch = (app.tracker_ch - 1 + app.num_channels) % app.num_channels;
            const int prev_cols = static_cast<int>(app.channels[prev_ch].seq->note_cols());
            move_cursor(prev_ch, app.tracker_row, io.KeyShift ? 0 : (prev_cols - 1));
        }
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        if (!io.KeyShift && app.tracker_note_col + 1 < cur_ncols) {
            app.tracker_note_col++;
        } else {
            const int next_ch = (app.tracker_ch + 1) % app.num_channels;
            move_cursor(next_ch, app.tracker_row, 0);
        }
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

    // Clear selection (if active) or current note column on Delete / Backspace (Shift+Del clears whole row!)
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
        if (app.selection.active) {
            app.clear_selection();
        } else if (app.rec_armed) {
            app.push_undo(io.KeyShift ? "Clear Row (All Cols)" : "Clear Note");
            if (io.KeyShift) pat.clear_step(static_cast<size_t>(app.tracker_row));
            else pat.clear_note_col(static_cast<size_t>(app.tracker_row), static_cast<size_t>(app.tracker_note_col));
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
            pat.set_note_off_col(static_cast<size_t>(app.tracker_row), static_cast<size_t>(app.tracker_note_col));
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

    // Refined calm red border around Tracker when Edit Mode [ESC] is ARMED!
    const bool edit_armed = app.rec_armed;
    if (edit_armed) {
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.82f, 0.22f, 0.24f, 0.78f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.5f);
    }
    ImGui::BeginChild("##TrackerContainer", ImVec2(0, 0), true);

    const float sh = app.sm_btn_h();
    render_sequencer_mode_and_meter_bar(app, "##TrkMeterPopup");
    ImGui::SameLine(0.0f, app.sc(10.0f));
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
    {
        const int cur_cols = static_cast<int>(app.channels[app.tracker_ch].seq->note_cols());
        ImGui::Text("Poly:%d", cur_cols);
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("-##pcol", ImVec2(app.sc(24.0f), sh))) {
            app.set_track_note_cols(app.tracker_ch, cur_cols - 1);
        }
        ImGui::SameLine(0.0f, app.sc(2.0f));
        if (ImGui::Button("+##pcol", ImVec2(app.sc(24.0f), sh))) {
            app.set_track_note_cols(app.tracker_ch, cur_cols + 1);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Track Polyphony (1..4 Note Columns)\nHold multiple keys simultaneously in Edit Mode to record chords automatically!");
        }
    }

    // Live Pattern Alias Pill when active track is aliased (1-click Unlink / Make Unique!)
    {
        const int asrc = app.channels[app.tracker_ch].seq->pattern_alias_source(static_cast<size_t>(app.active_pattern));
        if (asrc >= 0) {
            ImGui::SameLine(0.0f, app.sc(8.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.28f, 0.74f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            char al_btn[36];
            std::snprintf(al_btn, sizeof(al_btn), "Alias =P%d · Unlink", asrc + 1);
            if (ImGui::Button(al_btn, ImVec2(0.0f, sh))) {
                app.make_channel_pattern_unique(app.tracker_ch, app.active_pattern);
            }
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("CH%d in P%d is a live Alias of P%d.\nEdits update all linked aliases. Click to Make Unique.",
                                  app.tracker_ch + 1, app.active_pattern + 1, asrc + 1);
            }
        }
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    if (ImGui::Button("OFF [A]", ImVec2(0.0f, sh))) {
        app.push_undo("Insert OFF");
        app.effective_pattern_for_edit(app.tracker_ch, app.active_pattern)
            .set_note_off_col(static_cast<size_t>(app.tracker_row), static_cast<size_t>(app.tracker_note_col));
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

    // Tap-&-Vertical-Drag pitch editing (per Note Column!) + Ctrl/Shift rectangular drag selection
    static int s_tdrag_r = -1;
    static int s_tdrag_c = -1;
    static int s_tdrag_nc = 0;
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
        const float base_col_w = std::max(app.sc(142.0f), (ImGui::GetContentRegionAvail().x - app.sc(60.0f)) / static_cast<float>(std::min(app.num_channels, 8)));
        const float poly_sub_w = app.sc(68.0f);
        for (int c = 0; c < app.num_channels; ++c) {
            const int ncols = static_cast<int>(app.channels[c].seq->note_cols());
            const float cw = base_col_w + static_cast<float>(std::max(0, ncols - 1)) * poly_sub_w;
            const std::string col_hdr = app.channel_display_name(c, true, false, 16);
            ImGui::TableSetupColumn(col_hdr.c_str(), ImGuiTableColumnFlags_WidthFixed, cw);
        }
        // Custom CAD color-coded Tracker headers (Alias badge, Polyphony badge, Right-click Rename/Color/Poly!)
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::TableSetColumnIndex(0);
        ImGui::TableHeader("ROW");
        for (int c = 0; c < app.num_channels; ++c) {
            ImGui::TableSetColumnIndex(c + 1);
            const auto& ch = app.channels[c];
            const int ncols = static_cast<int>(ch.seq->note_cols());
            const int asrc = ch.seq->pattern_alias_source(static_cast<size_t>(app.active_pattern));
            ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                ImGui::ColorConvertFloat4ToU32(ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2],
                                                     asrc >= 0 ? 0.24f : 0.16f)));
            std::string col_hdr = app.channel_display_name(c, true, false, 14);
            if (ncols > 1) col_hdr += " [" + std::to_string(ncols) + "v]";
            if (asrc >= 0) col_hdr += " =P" + std::to_string(asrc + 1);
            ImGui::PushID(3000 + c);
            ImGui::TableHeader(col_hdr.c_str());
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_trk_edit_ch = c;
                open_trk_ch_edit = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s (%d note col%s%s)\nRight-Click: Rename, Color & Polyphony Columns",
                                  app.channel_display_name(c, true, true).c_str(),
                                  ncols, ncols == 1 ? "" : "s",
                                  asrc >= 0 ? (", Alias of P" + std::to_string(asrc + 1)).c_str() : "");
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
                auto& pat = app.effective_pattern_for_edit(c, app.active_pattern);
                auto& st = pat.steps[r];
                const int ncols = static_cast<int>(ch.seq->note_cols());
                const bool is_trk_cursor = (app.tracker_row == r && app.tracker_ch == c);
                const bool has_slices = (ch.kind == ChannelKind::SampleSlot && ch.seq->clip() && ch.seq->clip()->slices().size() > 1);
                const bool in_sel = app.selection.contains(c, r);
                const bool use_sel_drag = (app.tracker_select_mode || io.KeyCtrl || io.KeyShift);

                auto format_fx = [&](char* fx_str, size_t fx_sz, char* rat_str, size_t rat_sz) {
                    std::snprintf(fx_str, fx_sz, "....");
                    std::snprintf(rat_str, rat_sz, "..");
                    if (!st.active) return;
                    if (st.phrase_id == 255u) {
                        std::snprintf(fx_str, fx_sz, "0Z00");
                    } else if (st.phrase_id > 0 && st.phrase_id <= audio_core::sequencer::StepSequencer::kMaxPhrases) {
                        std::snprintf(fx_str, fx_sz, "0Z%02u", static_cast<unsigned>(st.phrase_id));
                    } else if (st.reverse) {
                        std::snprintf(fx_str, fx_sz, "0B00");
                    } else if (st.filter_cutoff < 19000.0f) {
                        const int cut_hex = std::clamp(static_cast<int>(std::lround(st.filter_cutoff / 100.0f)), 0, 255);
                        std::snprintf(fx_str, fx_sz, "0F%02X", cut_hex);
                    } else if (st.probability < 100) {
                        std::snprintf(fx_str, fx_sz, "0Y%02X", static_cast<unsigned>(st.probability));
                    } else if (std::abs(st.micro_timing) > 0.02f) {
                        const int d_hex = std::clamp(static_cast<int>(std::lround((st.micro_timing + 0.5f) * 255.0f)), 0, 255);
                        std::snprintf(fx_str, fx_sz, "0D%02X", d_hex);
                    } else if (has_slices || st.slice_id > 0) {
                        std::snprintf(fx_str, fx_sz, "0S%02u", static_cast<unsigned>(st.slice_id + 1u));
                    }
                    if (st.ratchet_count > 1) {
                        std::snprintf(rat_str, rat_sz, "R%u", static_cast<unsigned>(st.ratchet_count));
                    }
                };

                if (in_sel && !is_trk_cursor) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, IM_COL32(31, 97, 217, 52));
                }

                if (ncols <= 1) {
                    // Classic single-column Renoise cell
                    char cell[64];
                    if (st.note_off && !st.active) {
                        std::snprintf(cell, sizeof(cell), "=== .. .. OFF");
                    } else if (st.active) {
                        const std::string note = midi_to_note_name(pitch_ratio_to_midi(st.pitch_ratio));
                        const int vel_hex = std::clamp(static_cast<int>(std::lround(st.velocity * 127.0f)), 0, 127);
                        char fx_str[16], rat_str[8];
                        format_fx(fx_str, sizeof(fx_str), rat_str, sizeof(rat_str));
                        std::snprintf(cell, sizeof(cell), "%s %02X %s %s", note.c_str(), vel_hex, rat_str, fx_str);
                    } else {
                        std::snprintf(cell, sizeof(cell), "--- .. .. ....");
                    }

                    if (is_trk_cursor) {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                            edit_armed ? IM_COL32(204, 46, 48, 225) : IM_COL32(31, 97, 217, 230));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                    } else if (st.note_off) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.18f, 0.16f, 1.0f));
                    } else if (st.active) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(
                            ch.accent_rgb[0] * 0.85f, ch.accent_rgb[1] * 0.85f, ch.accent_rgb[2] * 0.85f, 1.0f));
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.59f, 0.65f, 0.75f));
                    }

                    ImGui::PushID(r * 64 + c * 4);
                    if (ImGui::Selectable(cell, is_trk_cursor, ImGuiSelectableFlags_None, ImVec2(0, app.sc(22.0f)))) {
                        if (io.KeyShift && !s_tsel_dragging) {
                            const int ac = app.selection.active ? app.selection.anchor_ch : app.tracker_ch;
                            const int ar = app.selection.active ? app.selection.anchor_row : app.tracker_row;
                            app.selection.set_from_anchor(ac, ar, c, r);
                        } else if (!use_sel_drag) {
                            app.selection.clear();
                        }
                        app.tracker_row = r;
                        app.tracker_ch = c;
                        app.tracker_note_col = 0;
                        app.selected_ch = c;
                        app.selected_step = r;
                    }
                    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && use_sel_drag) {
                        s_tsel_dragging = true;
                        if (io.KeyShift && !app.tracker_select_mode && !io.KeyCtrl) {
                            s_tsel_anchor_c = app.selection.active ? app.selection.anchor_ch : app.tracker_ch;
                            s_tsel_anchor_r = app.selection.active ? app.selection.anchor_row : app.tracker_row;
                            app.selection.set_from_anchor(s_tsel_anchor_c, s_tsel_anchor_r, c, r);
                        } else {
                            s_tsel_anchor_c = c; s_tsel_anchor_r = r;
                            app.selection.set_from_anchor(c, r, c, r);
                        }
                        app.tracker_ch = c; app.tracker_row = r; app.tracker_note_col = 0;
                        app.selected_ch = c; app.selected_step = r;
                    }
                    if (s_tsel_dragging && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                        app.selection.set_from_anchor(s_tsel_anchor_c, s_tsel_anchor_r, c, r);
                    }
                    if (!use_sel_drag && ImGui::IsItemActivated()) {
                        s_tdrag_r = r; s_tdrag_c = c; s_tdrag_nc = 0;
                        s_tdrag_midi = st.active ? pitch_ratio_to_midi(st.pitch_ratio)
                                                 : quantize_midi_to_scale((app.tracker_octave + 1) * 12, app.scale_root, app.scale_type);
                        s_tdrag_y = ImGui::GetMousePos().y;
                    }
                    if (!s_tsel_dragging && ImGui::IsItemActive() && s_tdrag_r == r && s_tdrag_c == c && s_tdrag_nc == 0) {
                        const float dy = s_tdrag_y - ImGui::GetMousePos().y;
                        if (std::abs(dy) > 10.0f) {
                            if (!st.active) pat.set_step(static_cast<size_t>(r), 0, 0.90f, midi_to_pitch_ratio(s_tdrag_midi));
                            const int deg_delta = static_cast<int>(dy / 9.0f);
                            const int new_midi = step_midi_in_scale(s_tdrag_midi, deg_delta, app.scale_root, app.scale_type);
                            if (new_midi != pitch_ratio_to_midi(st.pitch_ratio)) {
                                st.pitch_ratio = midi_to_pitch_ratio(new_midi);
                                app.audition_channel(c, new_midi, st.velocity);
                            }
                        }
                    }
                    if (ImGui::IsItemDeactivated()) { s_tdrag_r = -1; s_tdrag_c = -1; }
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        if (!st.active) pat.set_step(static_cast<size_t>(r), 0, 0.9f, 1.0f);
                        else pat.clear_step(static_cast<size_t>(r));
                    }
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                        app.tracker_row = r; app.tracker_ch = c; app.tracker_note_col = 0;
                        app.selected_ch = c; app.selected_step = r;
                        if (ImGui::GetIO().KeyShift) pat.set_note_off(static_cast<size_t>(r));
                        else pat.clear_step(static_cast<size_t>(r));
                    }
                    ImGui::PopID();
                    ImGui::PopStyleColor();
                } else {
                    // Polyphonic Renoise Multi-Note Columns (2..4 side-by-side Note Columns + shared FX tag!)
                    const float sub_w = app.sc(64.0f);
                    ImDrawList* tdl = ImGui::GetWindowDrawList();
                    for (int nc = 0; nc < ncols; ++nc) {
                        if (nc > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
                        const bool c_act = st.col_active(static_cast<size_t>(nc));
                        const bool c_off = st.col_note_off(static_cast<size_t>(nc));
                        const bool is_sub_cur = (is_trk_cursor && app.tracker_note_col == nc);

                        char sub_lbl[24];
                        if (c_off) {
                            std::snprintf(sub_lbl, sizeof(sub_lbl), "=== ..");
                        } else if (c_act) {
                            const std::string nt = midi_to_note_name(pitch_ratio_to_midi(st.col_pitch_ratio(static_cast<size_t>(nc))));
                            const int vh = std::clamp(static_cast<int>(std::lround(st.col_velocity(static_cast<size_t>(nc)) * 127.0f)), 0, 127);
                            std::snprintf(sub_lbl, sizeof(sub_lbl), "%s %02X", nt.c_str(), vh);
                        } else {
                            std::snprintf(sub_lbl, sizeof(sub_lbl), "--- ..");
                        }

                        const ImVec2 sp0 = ImGui::GetCursorScreenPos();
                        if (is_sub_cur) {
                            tdl->AddRectFilled(sp0, ImVec2(sp0.x + sub_w, sp0.y + app.sc(22.0f)),
                                edit_armed ? IM_COL32(204, 46, 48, 225) : IM_COL32(31, 97, 217, 230), 2.0f);
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                        } else if (c_off) {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.18f, 0.16f, 1.0f));
                        } else if (c_act) {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(
                                ch.accent_rgb[0] * 0.85f, ch.accent_rgb[1] * 0.85f, ch.accent_rgb[2] * 0.85f, 1.0f));
                        } else {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.59f, 0.65f, 0.72f));
                        }
                        if (nc > 0) {
                            tdl->AddLine(ImVec2(sp0.x - 2.0f, sp0.y + 2.0f), ImVec2(sp0.x - 2.0f, sp0.y + app.sc(20.0f)),
                                         IM_COL32(198, 206, 218, 175), 1.0f);
                        }

                        ImGui::PushID(r * 64 + c * 4 + nc);
                        if (ImGui::Selectable(sub_lbl, false, ImGuiSelectableFlags_None, ImVec2(sub_w, app.sc(22.0f)))) {
                            if (io.KeyShift && !s_tsel_dragging) {
                                const int ac = app.selection.active ? app.selection.anchor_ch : app.tracker_ch;
                                const int ar = app.selection.active ? app.selection.anchor_row : app.tracker_row;
                                app.selection.set_from_anchor(ac, ar, c, r);
                            } else if (!use_sel_drag) {
                                app.selection.clear();
                            }
                            app.tracker_row = r;
                            app.tracker_ch = c;
                            app.tracker_note_col = nc;
                            app.selected_ch = c;
                            app.selected_step = r;
                        }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && use_sel_drag) {
                            s_tsel_dragging = true;
                            s_tsel_anchor_c = c; s_tsel_anchor_r = r;
                            app.selection.set_from_anchor(c, r, c, r);
                            app.tracker_ch = c; app.tracker_row = r; app.tracker_note_col = nc;
                            app.selected_ch = c; app.selected_step = r;
                        }
                        if (s_tsel_dragging && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                            app.selection.set_from_anchor(s_tsel_anchor_c, s_tsel_anchor_r, c, r);
                        }
                        if (!use_sel_drag && ImGui::IsItemActivated()) {
                            s_tdrag_r = r; s_tdrag_c = c; s_tdrag_nc = nc;
                            s_tdrag_midi = c_act ? pitch_ratio_to_midi(st.col_pitch_ratio(static_cast<size_t>(nc)))
                                                 : quantize_midi_to_scale((app.tracker_octave + 1) * 12, app.scale_root, app.scale_type);
                            s_tdrag_y = ImGui::GetMousePos().y;
                        }
                        if (!s_tsel_dragging && ImGui::IsItemActive() && s_tdrag_r == r && s_tdrag_c == c && s_tdrag_nc == nc) {
                            const float dy = s_tdrag_y - ImGui::GetMousePos().y;
                            if (std::abs(dy) > 10.0f) {
                                const int deg_delta = static_cast<int>(dy / 9.0f);
                                const int new_midi = step_midi_in_scale(s_tdrag_midi, deg_delta, app.scale_root, app.scale_type);
                                if (!c_act || new_midi != pitch_ratio_to_midi(st.col_pitch_ratio(static_cast<size_t>(nc)))) {
                                    pat.set_note_col(static_cast<size_t>(r), static_cast<size_t>(nc), 0, 0.90f, midi_to_pitch_ratio(new_midi));
                                    app.audition_channel(c, new_midi, 0.90f);
                                }
                            }
                        }
                        if (ImGui::IsItemDeactivated()) { s_tdrag_r = -1; s_tdrag_c = -1; }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                            if (!c_act) pat.set_note_col(static_cast<size_t>(r), static_cast<size_t>(nc), 0, 0.9f, 1.0f);
                            else pat.clear_note_col(static_cast<size_t>(r), static_cast<size_t>(nc));
                        }
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                            app.tracker_row = r; app.tracker_ch = c; app.tracker_note_col = nc;
                            app.selected_ch = c; app.selected_step = r;
                            if (ImGui::GetIO().KeyShift) pat.set_note_off_col(static_cast<size_t>(r), static_cast<size_t>(nc));
                            else pat.clear_note_col(static_cast<size_t>(r), static_cast<size_t>(nc));
                        }
                        ImGui::PopID();
                        ImGui::PopStyleColor();
                    }

                    // Shared Track FX column (Ratchet / Zxx / Filter / Reverse) at the right edge
                    ImGui::SameLine(0.0f, app.sc(4.0f));
                    char fx_str[16], rat_str[8];
                    format_fx(fx_str, sizeof(fx_str), rat_str, sizeof(rat_str));
                    ImGui::TextDisabled("%s %s", rat_str, fx_str);
                }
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

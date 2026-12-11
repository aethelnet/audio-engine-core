#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace aethel_groove {

// ============================================================================
// Shared F2 INSTRUMENT Sub-Tab Switcher: [ SAMPLE | LOOP DECK | SYNTH | PHRASES ]
// Rendered identically across all 4 Instrument views + channel selector pills.
// ============================================================================
inline void render_instrument_subtab_bar(GrooveApp& app, Perspective current) {
    const float sh = app.sm_btn_h();
    auto& sel_ch = app.channels[app.selected_ch];
    const bool ld_on = sel_ch.seq && sel_ch.seq->is_loop_deck_enabled();
    const uint8_t act_pid = sel_ch.seq ? sel_ch.seq->active_phrase_id() : 0u;

    auto tab_pill = [&](const char* lbl, Perspective target, ImVec4 active_col, const char* tip) {
        const bool is_cur = (current == target);
        if (is_cur) {
            ImGui::PushStyleColor(ImGuiCol_Button, active_col);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(lbl, ImVec2(0.0f, sh))) {
            app.view = target;
            app.last_inst_view = target;
        }
        if (is_cur) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };

    const ImVec4 calm_active(0.16f, 0.20f, 0.27f, 0.96f);
    tab_pill("Sample", Perspective::SampleEditor, calm_active,
             "Sample Editor: Waveform, Region, Slicing, SFZ Workbench & WSOLA");
    ImGui::SameLine(0.0f, app.sc(3.0f));

    char ld_lbl[32];
    std::snprintf(ld_lbl, sizeof(ld_lbl), ld_on ? "Loop Deck · On" : "Loop Deck");
    tab_pill(ld_lbl, Perspective::LoopDeck, ld_on ? ImVec4(0.08f, 0.50f, 0.45f, 0.95f) : calm_active,
             "Dedicated Long-Sample & Loop Deck: Playhead-Follow, Non-Destructive Slice Re-Arranger & Phase Slip-Shift");
    ImGui::SameLine(0.0f, app.sc(3.0f));

    tab_pill("Synth", Perspective::SynthEditor, calm_active,
             "PolyBLEP / WASM3 / SFZ Instrument Synthesizer");
    ImGui::SameLine(0.0f, app.sc(3.0f));

    char ph_lbl[32];
    if (act_pid > 0) std::snprintf(ph_lbl, sizeof(ph_lbl), "Phrases · Z%02u", static_cast<unsigned>(act_pid));
    else std::snprintf(ph_lbl, sizeof(ph_lbl), "Phrases");
    tab_pill(ph_lbl, Perspective::PhraseEditor, (act_pid > 0) ? ImVec4(0.42f, 0.28f, 0.68f, 0.95f) : calm_active,
             "Renoise-Style Phrases (Sequencer im Sequencer): Own LPB, Length, Polyrhythms, Key-Tracking & Slice Chops");
}

inline void render_instrument_channel_pills(GrooveApp& app) {
    const float sh = app.sm_btn_h();
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::TextDisabled("//");
    for (int c = 0; c < app.num_channels; ++c) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool sel = (app.selected_ch == c);
        const auto& cc = app.channels[c];
        const bool ld = cc.seq && cc.seq->is_loop_deck_enabled();
        const uint8_t pid = cc.seq ? cc.seq->active_phrase_id() : 0u;

        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(cc.accent_rgb[0], cc.accent_rgb[1], cc.accent_rgb[2], 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (ld) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.16f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.06f, 0.44f, 0.38f, 1.0f));
        } else if (pid > 0) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.32f, 0.78f, 0.15f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.38f, 0.22f, 0.68f, 1.0f));
        }

        const std::string tag = app.channel_display_name(c, true, false, 11);
        char clbl[40];
        if (ld) std::snprintf(clbl, sizeof(clbl), "%s [LD]##ip%d", tag.c_str(), c);
        else if (pid > 0) std::snprintf(clbl, sizeof(clbl), "%s [Z%u]##ip%d", tag.c_str(), static_cast<unsigned>(pid), c);
        else std::snprintf(clbl, sizeof(clbl), "%s##ip%d", tag.c_str(), c);

        if (ImGui::Button(clbl, ImVec2(0.0f, sh))) {
            app.selected_ch = c;
            app.tracker_ch = c;
        }
        if (sel || ld || pid > 0) ImGui::PopStyleColor(2);
    }
}

// ============================================================================
// RENOISE-STYLE PHRASE EDITOR ("Sequencer im Sequencer")
// Own Length (1..64), Own Speed/LPB (1..16), 4 Columns, Transposed/Direct/Slices/Arp,
// Per-Line Velocity, Prob%, Ratchet, Reverse, Delay & Cutoff P-Lock.
// ============================================================================
inline void render_phrase_editor_view(GrooveApp& app) {
    using namespace audio_core::sequencer;

    ImGui::BeginChild("##CadPhraseEditorRoot", ImVec2(0, 0), true);
    auto& ch = app.channels[app.selected_ch];
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();

    // Header bar
    render_instrument_subtab_bar(app, Perspective::PhraseEditor);
    render_instrument_channel_pills(app);
    ImGui::Separator();

    // Phrase Bank Slot Bar: [ OFF | Z01 .. Z08 ] + Audition / Stop
    app.phrase_edit_slot = std::clamp(app.phrase_edit_slot, 0, static_cast<int>(StepSequencer::kMaxPhrases) - 1);
    const uint8_t armed_pid = ch.seq->active_phrase_id();
    auto& ph = ch.seq->phrase(static_cast<size_t>(app.phrase_edit_slot));

    ImGui::TextDisabled("CHANNEL PHRASE:");
    ImGui::SameLine(0.0f, app.sc(6.0f));

    // OFF (Direct) button
    {
        const bool is_off = (armed_pid == 0);
        if (is_off) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("OFF (Direct)", ImVec2(0.0f, sh))) {
            ch.seq->set_active_phrase_id(0);
            app.status_banner = "Channel Phrase OFF (direct notes; individual steps can still use Z01..Z08)";
        }
        if (is_off) ImGui::PopStyleColor(2);
    }

    for (int i = 0; i < static_cast<int>(StepSequencer::kMaxPhrases); ++i) {
        ImGui::SameLine(0.0f, app.sc(3.0f));
        const uint8_t pid = static_cast<uint8_t>(i + 1);
        const bool is_edit = (app.phrase_edit_slot == i);
        const bool is_armed = (armed_pid == pid);
        const bool has_data = ch.seq->phrase(static_cast<size_t>(i)).has_any_active();

        if (is_armed) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.32f, 0.78f, 0.96f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (is_edit) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.88f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (has_data) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.32f, 0.78f, 0.14f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.32f, 0.20f, 0.58f, 1.0f));
        }

        char plbl[24];
        std::snprintf(plbl, sizeof(plbl), is_armed ? "Z%02d*" : (has_data ? "Z%02d·" : "Z%02d"), i + 1);
        if (ImGui::Button(plbl, ImVec2(app.sc(44.0f), sh))) {
            app.phrase_edit_slot = i;
            ch.seq->set_active_phrase_id(pid);
            app.phrase_cursor_row = std::clamp(app.phrase_cursor_row, 0, static_cast<int>(ch.seq->phrase(static_cast<size_t>(i)).num_lines) - 1);
        }
        if (is_armed || is_edit || has_data) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Phrase Z%02d: %s\nClick: Edit & Arm on this channel\nRight-Click: Edit without arming",
                              i + 1, ch.seq->phrase(static_cast<size_t>(i)).name);
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            app.phrase_edit_slot = i;
        }
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    const bool ph_playing = ch.seq->is_phrase_playing();
    if (ph_playing) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.30f, 0.20f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.62f, 0.35f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(ph_playing ? "Stop Phrase [ESC]" : "Play Phrase (C-3)", ImVec2(0.0f, sh))) {
        if (ph_playing) {
            app.release_channel(app.selected_ch);
        } else {
            const uint8_t target_pid = static_cast<uint8_t>(app.phrase_edit_slot + 1);
            if (ch.seq->active_phrase_id() != target_pid) ch.seq->set_active_phrase_id(target_pid);
            app.audition_channel(app.selected_ch, kRootMidiNote, 0.92f, true);
        }
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Triggers this phrase live at C-3 (or press Z..M / Q..U on your keyboard to transpose it live!)");
    }

    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (ch.seq->is_loop_deck_enabled()) {
        ImGui::TextColored(ImVec4(0.82f, 0.45f, 0.06f, 1.0f), "Loop Deck is ON (turn off Loop Deck to play Phrases)");
    } else {
        ImGui::TextDisabled("Live Jam: Z..M / Q..U transposes Z%02d", app.phrase_edit_slot + 1);
    }

    // ------------------------------------------------------------------------
    // PHRASE ENGINE CONTROLS (Mode, Length, Independent LPB, Cols, Loop, Swing, Gate)
    // ------------------------------------------------------------------------
    ImGui::Spacing();
    ImGui::SetNextItemWidth(app.sc(132.0f));
    ImGui::InputText("##ph_name", ph.name, sizeof(ph.name));

    ImGui::SameLine(0.0f, app.sc(6.0f));
    const char* mode_names[7] = {
        "Transposed (Key)", "Direct (Fixed)", "Slices (0Sxx)",
        "Arp Up", "Arp Down", "Arp Up/Down", "Arp Random"
    };
    int mode_idx = std::clamp(static_cast<int>(ph.mode), 0, 6);
    ImGui::SetNextItemWidth(app.sc(132.0f));
    if (ImGui::Combo("##ph_mode", &mode_idx, mode_names, 7)) {
        ph.mode = static_cast<PhraseMode>(mode_idx);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Transposed: shifts phrase with trigger key (C-3 = 0)\nDirect: fixed pitch\nSlices: plays sample slices 0S01..0S32\nArp: arpeggiates active notes in phrase");
    }

    ImGui::SameLine(0.0f, app.sc(8.0f));
    int nl = static_cast<int>(ph.num_lines);
    ImGui::SetNextItemWidth(app.sc(74.0f));
    if (ImGui::DragInt("##ph_len", &nl, 0.25f, 1, static_cast<int>(RtPhrase::kMaxLines), "Len %d")) {
        ph.num_lines = static_cast<uint32_t>(std::clamp(nl, 1, static_cast<int>(RtPhrase::kMaxLines)));
    }
    const int quick_lens[6] = {5, 7, 8, 12, 16, 32};
    for (int ql : quick_lens) {
        ImGui::SameLine(0.0f, app.sc(2.0f));
        const bool active_l = (static_cast<int>(ph.num_lines) == ql);
        if (active_l) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char qlbl[16];
        std::snprintf(qlbl, sizeof(qlbl), "%d##pl%d", ql, ql);
        if (ImGui::Button(qlbl, ImVec2(app.sc(24.0f), sh))) {
            ph.num_lines = static_cast<uint32_t>(ql);
        }
        if (active_l) ImGui::PopStyleColor(2);
    }

    ImGui::SameLine(0.0f, app.sc(8.0f));
    int lpb = static_cast<int>(ph.lpb);
    ImGui::SetNextItemWidth(app.sc(76.0f));
    if (ImGui::DragInt("##ph_lpb", &lpb, 0.2f, 1, 16, "LPB %d")) {
        ph.lpb = static_cast<uint8_t>(std::clamp(lpb, 1, 16));
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Lines Per Beat (independent of main pattern speed!)\n2=8ths | 3=Triplets | 4=16ths | 6=16th-Triplets | 8=32nd Drill");
    }
    const int quick_lpbs[5] = {2, 3, 4, 6, 8};
    for (int qlpb : quick_lpbs) {
        ImGui::SameLine(0.0f, app.sc(2.0f));
        const bool active_lpb = (static_cast<int>(ph.lpb) == qlpb);
        if (active_lpb) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char blbl[16];
        std::snprintf(blbl, sizeof(blbl), "%d##lpb%d", qlpb, qlpb);
        if (ImGui::Button(blbl, ImVec2(app.sc(22.0f), sh))) {
            ph.lpb = static_cast<uint8_t>(qlpb);
        }
        if (active_lpb) ImGui::PopStyleColor(2);
    }

    // Second parameter row: Loop, Cols, Swing, Gate + 1-Click Generators
    ImGui::Checkbox("Loop", &ph.loop);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    int ncols = std::clamp(static_cast<int>(ph.num_cols), 1, static_cast<int>(PhraseSlotLine::kMaxCols));
    ImGui::SetNextItemWidth(app.sc(66.0f));
    if (ImGui::DragInt("##ph_cols", &ncols, 0.1f, 1, 4, "Cols %d")) {
        ph.num_cols = static_cast<uint8_t>(std::clamp(ncols, 1, 4));
    }
    ImGui::SameLine(0.0f, app.sc(8.0f));
    float sw_pct = ph.swing * 100.0f;
    ImGui::SetNextItemWidth(app.sc(96.0f));
    if (ImGui::SliderFloat("##ph_sw", &sw_pct, 0.0f, 100.0f, "Sw %.0f%%")) {
        ph.swing = std::clamp(sw_pct * 0.01f, 0.0f, 1.0f);
    }
    ImGui::SameLine(0.0f, app.sc(6.0f));
    float gt_pct = ph.gate * 100.0f;
    ImGui::SetNextItemWidth(app.sc(98.0f));
    if (ImGui::SliderFloat("##ph_gt", &gt_pct, 5.0f, 100.0f, "Gate %.0f%%")) {
        ph.gate = std::clamp(gt_pct * 0.01f, 0.05f, 1.0f);
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    ImGui::TextDisabled("Gen:");
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Acid 303", ImVec2(0.0f, sh))) ph.load_preset_acid_303();
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Poly 7/16", ImVec2(0.0f, sh))) ph.load_preset_polyrhythm_7();
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Min9 Arp", ImVec2(0.0f, sh))) ph.load_preset_chord_arp();
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Break Chop", ImVec2(0.0f, sh))) {
        const uint16_t nsl = (ch.seq->clip() && !ch.seq->clip()->slices().empty())
            ? static_cast<uint16_t>(ch.seq->clip()->slices().size())
            : static_cast<uint16_t>(ch.seq->loop_deck().num_slices);
        ph.load_preset_breakbeat(std::max<uint16_t>(4, nsl));
    }
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Dub Skank", ImVec2(0.0f, sh))) ph.load_preset_dub_skank();
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Drill 8LPB", ImVec2(0.0f, sh))) ph.load_preset_drill_roll();
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Clear##ph_clr", ImVec2(0.0f, sh))) ph.clear();

    ImGui::Separator();

    // ------------------------------------------------------------------------
    // KEYBOARD NAVIGATION INSIDE PHRASE GRID
    // ------------------------------------------------------------------------
    const int n_lines = std::clamp(static_cast<int>(ph.num_lines), 1, static_cast<int>(RtPhrase::kMaxLines));
    const int vis_cols = std::clamp(static_cast<int>(ph.num_cols), 1, static_cast<int>(PhraseSlotLine::kMaxCols));
    app.phrase_cursor_row = std::clamp(app.phrase_cursor_row, 0, n_lines - 1);
    app.phrase_cursor_col = std::clamp(app.phrase_cursor_col, 0, vis_cols - 1);

    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && !io.KeyCtrl && !io.KeyAlt) {
        auto& cur_cell = ph.lines[static_cast<size_t>(app.phrase_cursor_row)].cols[static_cast<size_t>(app.phrase_cursor_col)];
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
            if (io.KeyShift && cur_cell.active) {
                if (ph.mode == PhraseMode::Slices || cur_cell.is_slice) {
                    cur_cell.slice_id = static_cast<uint16_t>(std::min<int>(31, static_cast<int>(cur_cell.slice_id) + 1));
                } else {
                    cur_cell.note_offset = static_cast<int8_t>(std::clamp<int>(cur_cell.note_offset + 1, -36, 36));
                }
            } else {
                app.phrase_cursor_row = (app.phrase_cursor_row - 1 + n_lines) % n_lines;
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
            if (io.KeyShift && cur_cell.active) {
                if (ph.mode == PhraseMode::Slices || cur_cell.is_slice) {
                    cur_cell.slice_id = static_cast<uint16_t>(std::max<int>(0, static_cast<int>(cur_cell.slice_id) - 1));
                } else {
                    cur_cell.note_offset = static_cast<int8_t>(std::clamp<int>(cur_cell.note_offset - 1, -36, 36));
                }
            } else {
                app.phrase_cursor_row = (app.phrase_cursor_row + 1) % n_lines;
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            app.phrase_cursor_col = (app.phrase_cursor_col - 1 + vis_cols) % vis_cols;
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            app.phrase_cursor_col = (app.phrase_cursor_col + 1) % vis_cols;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
            cur_cell = PhraseSlotNote{};
            app.phrase_cursor_row = (app.phrase_cursor_row + 1) % n_lines;
        } else if (ImGui::IsKeyPressed(ImGuiKey_A) || ImGui::IsKeyPressed(ImGuiKey_Backslash)) {
            ph.set_off(static_cast<uint32_t>(app.phrase_cursor_row), static_cast<size_t>(app.phrase_cursor_col));
            app.phrase_cursor_row = (app.phrase_cursor_row + 1) % n_lines;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            app.release_channel(app.selected_ch);
        } else if (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_R) && cur_cell.active) {
            cur_cell.reverse = !cur_cell.reverse;
        } else if (io.KeyShift) {
            const ImGuiKey nk[8] = {ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4, ImGuiKey_5, ImGuiKey_6, ImGuiKey_7, ImGuiKey_8};
            for (int k = 0; k < 8; ++k) {
                if (ImGui::IsKeyPressed(nk[k])) {
                    if (!cur_cell.active) ph.set_note(static_cast<uint32_t>(app.phrase_cursor_row), static_cast<size_t>(app.phrase_cursor_col), 0);
                    cur_cell.ratchet = static_cast<uint8_t>(k + 1);
                    break;
                }
            }
        }
    }

    // ------------------------------------------------------------------------
    // MAIN TRACKER-STYLE PHRASE GRID + SELECTED CELL INSPECTOR
    // ------------------------------------------------------------------------
    const float cell_insp_h = app.sc(64.0f);
    const float grid_h = std::max(app.sc(160.0f), ImGui::GetContentRegionAvail().y - cell_insp_h - app.sc(8.0f));
    const int32_t live_line = ch.seq->phrase_live_line();
    const bool is_this_live = (ch.seq->is_phrase_playing() &&
                               (armed_pid == static_cast<uint8_t>(app.phrase_edit_slot + 1) || live_line >= 0));

    ImFont* mono = static_cast<ImFont*>(app.mono_font);
    if (mono) ImGui::PushFont(mono);

    const ImGuiTableFlags tflags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                   ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchSame;
    if (ImGui::BeginTable("##PhraseGrid", vis_cols + 1, tflags, ImVec2(0.0f, grid_h))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("LN", ImGuiTableColumnFlags_WidthFixed, app.sc(46.0f));
        for (int c = 0; c < vis_cols; ++c) {
            char chdr[32];
            std::snprintf(chdr, sizeof(chdr), "COL %d  (Note/Sl  Vel  Rat  FX)", c + 1);
            ImGui::TableSetupColumn(chdr);
        }
        ImGui::TableHeadersRow();

        const int beat_grp = std::max(1, static_cast<int>(ph.lpb));
        for (int r = 0; r < n_lines; ++r) {
            ImGui::TableNextRow(ImGuiTableRowFlags_None, app.sc(24.0f));
            const bool is_live = (is_this_live && live_line == r);
            const bool is_beat = (r % beat_grp == 0);
            if (is_live) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(250, 210, 130, 175));
            } else if (is_beat) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(232, 236, 248, 175));
            }

            ImGui::TableSetColumnIndex(0);
            char rlbl[16];
            std::snprintf(rlbl, sizeof(rlbl), is_live ? "%02X >" : "%02X", r);
            if (is_live) ImGui::TextColored(ImVec4(0.78f, 0.36f, 0.02f, 1.0f), "%s", rlbl);
            else if (is_beat) ImGui::TextColored(ImVec4(0.42f, 0.26f, 0.72f, 1.0f), "%s", rlbl);
            else ImGui::TextDisabled("%s", rlbl);

            for (int c = 0; c < vis_cols; ++c) {
                ImGui::TableSetColumnIndex(c + 1);
                auto& cell = ph.lines[static_cast<size_t>(r)].cols[static_cast<size_t>(c)];
                const bool is_cur = (app.phrase_cursor_row == r && app.phrase_cursor_col == c);

                char txt[64];
                if (cell.note_off && !cell.active) {
                    std::snprintf(txt, sizeof(txt), "===  ..  ..  OFF");
                } else if (cell.active) {
                    const int vhex = std::clamp(static_cast<int>(std::lround(cell.velocity * 127.0f)), 0, 127);
                    char nstr[16];
                    if (ph.mode == PhraseMode::Slices || cell.is_slice) {
                        std::snprintf(nstr, sizeof(nstr), "S%02u", static_cast<unsigned>(cell.slice_id + 1u));
                    } else {
                        const std::string nm = midi_to_note_name(kRootMidiNote + cell.note_offset);
                        std::snprintf(nstr, sizeof(nstr), "%s(%+d)", nm.c_str(), static_cast<int>(cell.note_offset));
                    }
                    char rstr[8] = "..";
                    if (cell.ratchet > 1) std::snprintf(rstr, sizeof(rstr), "R%u", static_cast<unsigned>(cell.ratchet));
                    char fx[16] = "....";
                    if (cell.reverse) std::snprintf(fx, sizeof(fx), "REV ");
                    else if (cell.cutoff < 19000.0f) std::snprintf(fx, sizeof(fx), "F%03d", static_cast<int>(cell.cutoff / 100.0f));
                    else if (cell.probability < 100) std::snprintf(fx, sizeof(fx), "P%02u%%", static_cast<unsigned>(cell.probability));
                    else if (cell.delay > 0.02f) std::snprintf(fx, sizeof(fx), "D%02d", static_cast<int>(cell.delay * 99.0f));
                    std::snprintf(txt, sizeof(txt), "%-7s %02X  %s  %s", nstr, vhex, rstr, fx);
                } else {
                    std::snprintf(txt, sizeof(txt), "---     ..  ..  ....");
                }

                if (is_cur) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, IM_COL32(104, 68, 190, 225));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                } else if (cell.note_off) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.18f, 0.16f, 1.0f));
                } else if (cell.active) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.18f, 0.24f, 0.36f, 1.0f));
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.59f, 0.66f, 0.72f));
                }

                ImGui::PushID(r * 8 + c);
                if (ImGui::Selectable(txt, is_cur, ImGuiSelectableFlags_None, ImVec2(0.0f, app.sc(20.0f)))) {
                    app.phrase_cursor_row = r;
                    app.phrase_cursor_col = c;
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    if (!cell.active) {
                        if (ph.mode == PhraseMode::Slices) ph.set_slice(static_cast<uint32_t>(r), static_cast<size_t>(c), static_cast<uint16_t>(r % 8));
                        else ph.set_note(static_cast<uint32_t>(r), static_cast<size_t>(c), 0);
                    } else {
                        cell = PhraseSlotNote{};
                    }
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    app.phrase_cursor_row = r;
                    app.phrase_cursor_col = c;
                    cell = PhraseSlotNote{};
                }
                ImGui::PopID();
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndTable();
    }
    if (mono) ImGui::PopFont();

    // ------------------------------------------------------------------------
    // BOTTOM CELL EDITOR STRIP (Fast direct tweaks for active Phrase cursor cell)
    // ------------------------------------------------------------------------
    auto& sel_c = ph.lines[static_cast<size_t>(app.phrase_cursor_row)].cols[static_cast<size_t>(app.phrase_cursor_col)];
    ImGui::BeginChild("##PhraseCellStrip", ImVec2(0.0f, cell_insp_h), true);
    ImGui::Text("Line %02X · Col %d:", app.phrase_cursor_row, app.phrase_cursor_col + 1);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (ImGui::Button(sel_c.active ? "Active: ON" : "Set Note/Slice", ImVec2(0.0f, bh))) {
        if (!sel_c.active) {
            if (ph.mode == PhraseMode::Slices) ph.set_slice(static_cast<uint32_t>(app.phrase_cursor_row), static_cast<size_t>(app.phrase_cursor_col), 0);
            else ph.set_note(static_cast<uint32_t>(app.phrase_cursor_row), static_cast<size_t>(app.phrase_cursor_col), 0);
        } else {
            sel_c = PhraseSlotNote{};
        }
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("OFF", ImVec2(0.0f, bh))) {
        ph.set_off(static_cast<uint32_t>(app.phrase_cursor_row), static_cast<size_t>(app.phrase_cursor_col));
    }

    if (sel_c.active) {
        ImGui::SameLine(0.0f, app.sc(8.0f));
        if (ph.mode == PhraseMode::Slices || sel_c.is_slice) {
            int sid = static_cast<int>(sel_c.slice_id) + 1;
            ImGui::SetNextItemWidth(app.sc(76.0f));
            if (ImGui::DragInt("##pcs", &sid, 0.2f, 1, 32, "Slice %d")) {
                sel_c.is_slice = true;
                sel_c.slice_id = static_cast<uint16_t>(std::clamp(sid - 1, 0, 31));
            }
        } else {
            int off = static_cast<int>(sel_c.note_offset);
            ImGui::SetNextItemWidth(app.sc(88.0f));
            if (ImGui::DragInt("##pco", &off, 0.25f, -36, 36, "Semi %+d")) {
                sel_c.note_offset = static_cast<int8_t>(std::clamp(off, -36, 36));
            }
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        int v_pct = static_cast<int>(std::lround(sel_c.velocity * 100.0f));
        ImGui::SetNextItemWidth(app.sc(72.0f));
        if (ImGui::DragInt("##pcv", &v_pct, 1.0f, 5, 100, "Vel %d%%")) {
            sel_c.velocity = std::clamp(static_cast<float>(v_pct) * 0.01f, 0.05f, 1.0f);
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        int prb = static_cast<int>(sel_c.probability);
        ImGui::SetNextItemWidth(app.sc(76.0f));
        if (ImGui::DragInt("##pcp", &prb, 1.0f, 0, 100, "Prob %d%%")) {
            sel_c.probability = static_cast<uint8_t>(std::clamp(prb, 0, 100));
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        int rat = static_cast<int>(sel_c.ratchet);
        ImGui::SetNextItemWidth(app.sc(64.0f));
        if (ImGui::DragInt("##pcr", &rat, 0.15f, 1, 8, "Rat %d")) {
            sel_c.ratchet = static_cast<uint8_t>(std::clamp(rat, 1, 8));
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        float dly_pct = sel_c.delay * 100.0f;
        ImGui::SetNextItemWidth(app.sc(72.0f));
        if (ImGui::DragFloat("##pcd", &dly_pct, 1.0f, 0.0f, 90.0f, "Dly %.0f%%")) {
            sel_c.delay = std::clamp(dly_pct * 0.01f, 0.0f, 0.90f);
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        ImGui::Checkbox("Rev##pcrev", &sel_c.reverse);
    } else {
        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::TextDisabled("Double-click a line (or press keyboard keys in Edit Mode) to program notes/slices · Right-click clears.");
    }
    ImGui::EndChild();

    ImGui::EndChild();
}

} // namespace aethel_groove

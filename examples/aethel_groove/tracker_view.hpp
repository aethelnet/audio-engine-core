#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <cmath>
#include <cstdio>

namespace aethel_groove {

inline void handle_tracker_navigation(GrooveApp& app) {
    if (ImGui::GetIO().WantTextInput) return;

    const int steps = app.num_steps;
    auto& ch = app.channels[app.tracker_ch];
    auto& pat = ch.seq->pattern(app.active_pattern);
    auto& st = pat.steps[app.tracker_row];

    // Shift+Up/Down transposes note on current row semitone-by-semitone
    if (ImGui::GetIO().KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && st.active) {
            const int m = std::clamp(pitch_ratio_to_midi(st.pitch_ratio) + 1, 12, 96);
            st.pitch_ratio = midi_to_pitch_ratio(m);
            app.audition_channel(app.tracker_ch, m, st.velocity);
            return;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && st.active) {
            const int m = std::clamp(pitch_ratio_to_midi(st.pitch_ratio) - 1, 12, 96);
            st.pitch_ratio = midi_to_pitch_ratio(m);
            app.audition_channel(app.tracker_ch, m, st.velocity);
            return;
        }
    }

    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
        app.tracker_row = (app.tracker_row - 1 + steps) % steps;
        app.selected_step = app.tracker_row;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
        app.tracker_row = (app.tracker_row + 1) % steps;
        app.selected_step = app.tracker_row;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        app.tracker_ch = (app.tracker_ch - 1 + kNumChannels) % kNumChannels;
        app.selected_ch = app.tracker_ch;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        app.tracker_ch = (app.tracker_ch + 1) % kNumChannels;
        app.selected_ch = app.tracker_ch;
    }

    // Clear row on Delete / Backspace
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
        pat.clear_step(static_cast<size_t>(app.tracker_row));
        app.tracker_row = (app.tracker_row + app.tracker_edit_step) % steps;
        app.selected_step = app.tracker_row;
        return;
    }

    // Explicit Note-Off (=== OFF): A (classic Renoise!), CapsLock, Backslash (\), or Shift+O
    if (ImGui::IsKeyPressed(ImGuiKey_A) ||
        ImGui::IsKeyPressed(ImGuiKey_CapsLock) ||
        ImGui::IsKeyPressed(ImGuiKey_Backslash) ||
        (ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_O))) {
        pat.set_note_off(static_cast<size_t>(app.tracker_row));
        app.release_channel(app.tracker_ch);
        app.tracker_row = (app.tracker_row + app.tracker_edit_step) % steps;
        app.selected_step = app.tracker_row;
        return;
    }

    // Audition current row on Enter
    if (ImGui::IsKeyPressed(ImGuiKey_Enter)) {
        if (st.note_off) {
            app.release_channel(app.tracker_ch);
        } else {
            const int note = st.active ? pitch_ratio_to_midi(st.pitch_ratio) : kRootMidiNote;
            app.audition_channel(app.tracker_ch, note, st.active ? st.velocity : 0.9f);
        }
        return;
    }

    // Shift+1..8 sets Ratchet (R1..R8), Shift+R toggles Reverse (0B00)
    if (ImGui::GetIO().KeyShift) {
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
    }
}

inline void render_tracker_view(GrooveApp& app) {
    handle_tracker_navigation(app);

    ImGui::BeginChild("##TrackerContainer", ImVec2(0, 0), true);

    ImGui::TextDisabled("RENOISE TRACKER");
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::Text("Oct:%d", app.tracker_octave);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("-##oct")) app.tracker_octave = std::clamp(app.tracker_octave - 1, 1, 5);
    ImGui::SameLine(0.0f, 2.0f);
    if (ImGui::SmallButton("+##oct")) app.tracker_octave = std::clamp(app.tracker_octave + 1, 1, 5);

    ImGui::SameLine(0.0f, 12.0f);
    ImGui::Text("Step:%d", app.tracker_edit_step);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("-##es")) app.tracker_edit_step = std::clamp(app.tracker_edit_step - 1, 0, 4);
    ImGui::SameLine(0.0f, 2.0f);
    if (ImGui::SmallButton("+##es")) app.tracker_edit_step = std::clamp(app.tracker_edit_step + 1, 0, 4);

    ImGui::SameLine(0.0f, 12.0f);
    if (ImGui::SmallButton("Insert OFF [A/Caps]")) {
        app.channels[app.tracker_ch].seq->pattern(app.active_pattern).set_note_off(static_cast<size_t>(app.tracker_row));
        app.tracker_row = (app.tracker_row + app.tracker_edit_step) % app.num_steps;
        app.selected_step = app.tracker_row;
    }

    ImGui::SameLine(0.0f, 12.0f);
    ImGui::Checkbox("Auto-Scroll", &app.tracker_auto_scroll);
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::TextDisabled("Z..M/Q..U Notes | Drag Cell Up/Dn: Pitch | Shift+1..8 R0x | Shift+R 0B00 | Del Clear");
    ImGui::Separator();

    const uint32_t live_row = app.is_playing
        ? app.channels[0].seq->current_step_index() % static_cast<uint32_t>(app.num_steps)
        : 9999u;

    // Tap-&-Vertical-Drag pitch editing on tracker cells (touch/mouse ready!)
    static int s_tdrag_r = -1;
    static int s_tdrag_c = -1;
    static int s_tdrag_midi = kRootMidiNote;
    static float s_tdrag_y = 0.0f;

    const ImGuiTableFlags flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchSame;

    if (ImGui::BeginTable("##RenoiseGrid", kNumChannels + 1, flags, ImVec2(0, 0))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("ROW", ImGuiTableColumnFlags_WidthFixed, 44.0f);
        for (int c = 0; c < kNumChannels; ++c) {
            const auto& ch = app.channels[c];
            std::string col_hdr = (ch.kind == ChannelKind::SampleSlot)
                ? (ch.wav_filename.empty() ? ("S" + std::to_string(c + 1) + " [WAV]") : ("S" + std::to_string(c + 1) + " " + ch.wav_filename))
                : ("CH" + std::to_string(c + 1) + " " + waveform_label(ch.synth_waveform));
            if (col_hdr.size() > 16) col_hdr = col_hdr.substr(0, 15) + "~";
            ImGui::TableSetupColumn(col_hdr.c_str());
        }
        ImGui::TableHeadersRow();

        for (int r = 0; r < app.num_steps; ++r) {
            ImGui::TableNextRow(ImGuiTableRowFlags_None, 22.0f);

            const bool is_live = (static_cast<uint32_t>(r) == live_row);
            const bool is_beat = (r % 4 == 0);

            if (is_live) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(250, 210, 130, 165));
                if (app.tracker_auto_scroll) ImGui::SetScrollHereY(0.5f);
            } else if (is_beat) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, IM_COL32(230, 236, 246, 175));
            }

            ImGui::TableSetColumnIndex(0);
            if (is_live) ImGui::TextColored(ImVec4(0.75f, 0.35f, 0.02f, 1.0f), "%02X >", r);
            else if (is_beat) ImGui::TextColored(ImVec4(0.12f, 0.38f, 0.85f, 1.0f), "%02X", r);
            else ImGui::TextDisabled("%02X", r);

            for (int c = 0; c < kNumChannels; ++c) {
                ImGui::TableSetColumnIndex(c + 1);
                auto& ch = app.channels[c];
                auto& pat = ch.seq->pattern(app.active_pattern);
                auto& st = pat.steps[r];
                const bool is_cursor = (app.tracker_row == r && app.tracker_ch == c);

                char cell[64];
                if (st.note_off && !st.active) {
                    std::snprintf(cell, sizeof(cell), "=== .. .. OFF");
                } else if (st.active) {
                    const std::string note = midi_to_note_name(pitch_ratio_to_midi(st.pitch_ratio));
                    const int vel_hex = std::clamp(static_cast<int>(std::lround(st.velocity * 127.0f)), 0, 127);
                    char fx_str[16] = "....";
                    if (st.reverse) {
                        std::snprintf(fx_str, sizeof(fx_str), "0B00");
                    } else if (st.filter_cutoff < 19000.0f) {
                        const int cut_hex = std::clamp(static_cast<int>(std::lround(st.filter_cutoff / 100.0f)), 0, 255);
                        std::snprintf(fx_str, sizeof(fx_str), "0F%02X", cut_hex);
                    } else if (st.probability < 100) {
                        std::snprintf(fx_str, sizeof(fx_str), "0Y%02X", static_cast<unsigned>(st.probability));
                    } else if (std::abs(st.micro_timing) > 0.02f) {
                        const int d_hex = std::clamp(static_cast<int>(std::lround((st.micro_timing + 0.5f) * 255.0f)), 0, 255);
                        std::snprintf(fx_str, sizeof(fx_str), "0D%02X", d_hex);
                    } else if (st.slice_id > 0) {
                        std::snprintf(fx_str, sizeof(fx_str), "0S%02X", static_cast<unsigned>(st.slice_id));
                    }
                    char rat_str[8] = "..";
                    if (st.ratchet_count > 1) {
                        std::snprintf(rat_str, sizeof(rat_str), "R%u", static_cast<unsigned>(st.ratchet_count));
                    }
                    std::snprintf(cell, sizeof(cell), "%s %02X %s %s", note.c_str(), vel_hex, rat_str, fx_str);
                } else {
                    std::snprintf(cell, sizeof(cell), "--- .. .. ....");
                }

                if (is_cursor) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, IM_COL32(31, 97, 217, 230));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                } else if (st.note_off) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.76f, 0.18f, 0.16f, 1.0f));
                } else if (st.active) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(
                        ch.accent_rgb[0] * 0.85f, ch.accent_rgb[1] * 0.85f, ch.accent_rgb[2] * 0.85f, 1.0f));
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.59f, 0.65f, 0.75f));
                }

                ImGui::PushID(r * 16 + c);
                if (ImGui::Selectable(cell, is_cursor, ImGuiSelectableFlags_None, ImVec2(0, 18.0f))) {
                    app.tracker_row = r;
                    app.tracker_ch = c;
                    app.selected_ch = c;
                    app.selected_step = r;
                }

                // Touch-friendly Tap & Vertical Drag to dial pitch right on the tracker cell
                if (ImGui::IsItemActivated()) {
                    s_tdrag_r = r;
                    s_tdrag_c = c;
                    s_tdrag_midi = st.active ? pitch_ratio_to_midi(st.pitch_ratio) : ((app.tracker_octave + 1) * 12);
                    s_tdrag_y = ImGui::GetMousePos().y;
                }
                if (ImGui::IsItemActive() && s_tdrag_r == r && s_tdrag_c == c) {
                    const float dy = s_tdrag_y - ImGui::GetMousePos().y;
                    if (std::abs(dy) > 10.0f) {
                        if (!st.active) {
                            pat.set_step(static_cast<size_t>(r), 0, 0.90f, midi_to_pitch_ratio(s_tdrag_midi));
                        }
                        const int new_midi = std::clamp(s_tdrag_midi + static_cast<int>(dy / 9.0f), 12, 96);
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

    ImGui::EndChild();
}

} // namespace aethel_groove

#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <cstdio>
#include <string>

namespace aethel_groove {

// ============================================================================
// RENOISE PATTERN MATRIX + SONG SEQUENCE CHAIN (Architectural CAD-Light Look)
// Replaces cluttered P1..P8 top-bar buttons with a tactile 8x6 block matrix:
// - Each row = Pattern P1..P8 with miniature density tiles for CH1..CH6
// - Click P-button -> bar-quantized switch (Shift+Click = immediate)
// - Click tile -> jump to Pattern + Channel | Right-Click tile -> Copy/Paste/Clear block
// - Song Chain -> chain patterns cleanly in order (P1 -> P1 -> P2 -> P3)
// ============================================================================
inline void render_pattern_matrix(GrooveApp& app) {
    ImGui::BeginChild("##CadPatternMatrix", ImVec2(246.0f, 0.0f), true);

    ImGui::Text("PATTERN MATRIX");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 16.0f);
    if (ImGui::SmallButton("X##close_mx")) app.show_matrix = false;
    ImGui::Separator();

    const int live_pat = static_cast<int>(app.channels[0].seq->current_pattern_index());
    const bool has_q = app.channels[0].seq->has_queued_pattern();
    const int queued_pat = has_q ? static_cast<int>(app.channels[0].seq->queued_pattern_index()) : -1;

    // Column headers: PAT | 1 2 3 4 5 6
    const float pat_btn_w = 34.0f;
    const float tile_gap = 3.0f;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float tile_w = std::max(22.0f, (avail_w - pat_btn_w - 8.0f - static_cast<float>(kNumChannels - 1) * tile_gap) / static_cast<float>(kNumChannels));

    ImGui::TextDisabled("PAT");
    for (int c = 0; c < kNumChannels; ++c) {
        ImGui::SameLine(pat_btn_w + 10.0f + static_cast<float>(c) * (tile_w + tile_gap));
        if (app.selected_ch == c) {
            ImGui::TextColored(ImVec4(0.12f, 0.38f, 0.85f, 1.0f), "C%d", c + 1);
        } else {
            ImGui::TextDisabled("C%d", c + 1);
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool shift_held = ImGui::GetIO().KeyShift;

    static int s_ctx_pat = -1;
    static int s_ctx_ch = -1;

    // 8 Pattern Rows x 6 Channel Activity Blocks
    for (int p = 0; p < kNumPatterns; ++p) {
        ImGui::PushID(p);
        const bool is_live = (live_pat == p);
        const bool is_q = (queued_pat == p);
        const bool is_edit = (app.active_pattern == p);

        if (is_live) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (is_q) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (is_edit) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.88f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }

        char plbl[12];
        std::snprintf(plbl, sizeof(plbl), "P%d", p + 1);
        if (ImGui::Button(plbl, ImVec2(pat_btn_w, 26.0f))) {
            app.select_pattern(p, shift_held);
        }
        if (is_live || is_q || is_edit) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("P%d: Click = Switch (Bar-Synced)\nShift+Click = Immediate Switch", p + 1);
        }

        // Miniature Renoise Block Tiles for CH1..CH6
        for (int c = 0; c < kNumChannels; ++c) {
            ImGui::SameLine(0.0f, (c == 0) ? 6.0f : tile_gap);
            ImGui::PushID(c);
            const auto& ch = app.channels[c];
            const auto& pat = ch.seq->pattern(p);

            int active_cnt = 0;
            for (int s = 0; s < app.num_steps; ++s) {
                if (pat.steps[s].active) ++active_cnt;
            }

            const ImVec2 tp0 = ImGui::GetCursorScreenPos();
            const ImVec2 tp1(tp0.x + tile_w, tp0.y + 26.0f);
            ImGui::InvisibleButton("##tile", ImVec2(tile_w, 26.0f));
            const bool thov = ImGui::IsItemHovered();
            const bool is_cur_tile = (is_edit && app.selected_ch == c);

            // Tile background (light CAD paper vs tinted active block)
            ImU32 bg_col = IM_COL32(244, 246, 250, 255);
            if (active_cnt > 0) {
                bg_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], is_live ? 0.30f : 0.18f));
            }
            if (thov) {
                bg_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.36f));
            }
            const ImU32 brd_col = is_cur_tile ? IM_COL32(31, 97, 217, 240)
                                : is_live     ? IM_COL32(150, 166, 194, 230)
                                              : IM_COL32(204, 210, 220, 255);

            dl->AddRectFilled(tp0, tp1, bg_col, 2.0f);
            dl->AddRect(tp0, tp1, brd_col, 2.0f, 0, is_cur_tile ? 1.6f : 1.0f);

            // Miniature CAD step-activity barcode inside each block!
            if (active_cnt > 0) {
                const ImU32 bar_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.90f));
                const int rows_draw = std::min(app.num_steps, 16);
                const float dy = 20.0f / static_cast<float>(rows_draw);
                for (int s = 0; s < rows_draw; ++s) {
                    const bool has_s = pat.steps[s].active ||
                                       (app.num_steps == 32 && pat.steps[s + 16].active);
                    if (has_s) {
                        const float y = tp0.y + 3.0f + static_cast<float>(s) * dy;
                        dl->AddLine(ImVec2(tp0.x + 3.0f, y), ImVec2(tp1.x - 3.0f, y), bar_col, 1.3f);
                    }
                }
            }

            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                app.select_pattern(p, shift_held);
                app.selected_ch = c;
                app.tracker_ch = c;
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_ctx_pat = p;
                s_ctx_ch = c;
                ImGui::OpenPopup("##MatrixTileCtx");
            }
            if (thov) {
                ImGui::SetTooltip("P%d : CH%d (%d notes)\nClick: Focus | Right-click: Copy/Paste/Clear",
                                  p + 1, c + 1, active_cnt);
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }

    if (ImGui::BeginPopup("##MatrixTileCtx")) {
        if (s_ctx_pat >= 0 && s_ctx_ch >= 0) {
            ImGui::TextDisabled("Block P%d : CH%d", s_ctx_pat + 1, s_ctx_ch + 1);
            ImGui::Separator();
            if (ImGui::MenuItem("Copy Channel Block")) {
                app.copy_channel_block(s_ctx_pat, s_ctx_ch);
            }
            if (ImGui::MenuItem("Paste Channel Block", nullptr, false, app.matrix_block_has_data)) {
                app.paste_channel_block(s_ctx_pat, s_ctx_ch);
            }
            if (ImGui::MenuItem("Clear Channel Block")) {
                app.clear_channel_block(s_ctx_pat, s_ctx_ch);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Clone Entire Pattern -> Next Empty")) {
                const int dst = app.clone_pattern_to_next_empty(s_ctx_pat);
                app.select_pattern(dst, !app.is_playing);
            }
            if (ImGui::MenuItem("Clear Entire Pattern")) {
                app.clear_pattern_all(s_ctx_pat);
            }
        }
        ImGui::EndPopup();
    }

    // Quick Actions for Active Pattern
    ImGui::Spacing();
    if (ImGui::Button("Clone Pat", ImVec2(110.0f, 24.0f))) {
        const int dst = app.clone_pattern_to_next_empty(app.active_pattern);
        app.select_pattern(dst, !app.is_playing);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Clear Pat", ImVec2(-1.0f, 24.0f))) {
        app.clear_pattern_all(app.active_pattern);
    }

    ImGui::Separator();

    // ========================================================================
    // SONG SEQUENCE CHAIN (Renoise Pattern Sequencer Order)
    // ========================================================================
    ImGui::TextDisabled("SONG SEQUENCE");
    const bool was_song = app.song_mode;
    if (was_song) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.64f, 0.34f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(was_song ? "SONG: ON" : "SONG: OFF", ImVec2(92.0f, 24.0f))) {
        app.song_mode = !was_song;
        if (app.song_mode && !app.song_chain.empty()) {
            app.song_play_idx = std::clamp(app.song_play_idx, 0, static_cast<int>(app.song_chain.size()) - 1);
            app.select_pattern(app.song_chain[app.song_play_idx], !app.is_playing);
        }
    }
    if (was_song) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("+ Add Cur", ImVec2(-1.0f, 24.0f))) {
        if (app.song_chain.size() < 32) {
            app.song_chain.push_back(app.active_pattern);
        }
    }

    ImGui::BeginChild("##SongChainList", ImVec2(0.0f, 0.0f), false);
    for (int i = 0; i < static_cast<int>(app.song_chain.size()); ++i) {
        ImGui::PushID(i);
        const bool is_cur_seq = (app.song_mode && app.song_play_idx == i);
        if (is_cur_seq) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.36f, 0.09f, 1.0f));
        }
        char row_lbl[32];
        std::snprintf(row_lbl, sizeof(row_lbl), "%02d  ->  P%d%s", i + 1, app.song_chain[i] + 1, is_cur_seq ? "  <" : "");
        if (ImGui::Selectable(row_lbl, is_cur_seq, ImGuiSelectableFlags_None, ImVec2(142.0f, 18.0f))) {
            app.song_play_idx = i;
            app.select_pattern(app.song_chain[i], shift_held);
        }
        if (is_cur_seq) ImGui::PopStyleColor();

        ImGui::SameLine();
        if (ImGui::SmallButton("-##sp")) {
            app.song_chain[i] = (app.song_chain[i] + kNumPatterns - 1) % kNumPatterns;
        }
        ImGui::SameLine(0.0f, 2.0f);
        if (ImGui::SmallButton("+##sp")) {
            app.song_chain[i] = (app.song_chain[i] + 1) % kNumPatterns;
        }
        if (app.song_chain.size() > 1) {
            ImGui::SameLine(0.0f, 3.0f);
            if (ImGui::SmallButton("x##sp")) {
                app.song_chain.erase(app.song_chain.begin() + i);
                if (app.song_play_idx >= static_cast<int>(app.song_chain.size())) {
                    app.song_play_idx = static_cast<int>(app.song_chain.size()) - 1;
                }
                ImGui::PopID();
                break;
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::EndChild();
}

// ============================================================================
// SHARED CAD SELECTION TOOLBAR & GLOBAL CLIPBOARD SHORTCUTS (Tracker & FL Rack)
// Only visible when a selection is active or clipboard has data -> zero bloat!
// ============================================================================
inline void handle_selection_shortcuts(GrooveApp& app, int cur_ch, int cur_row) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && app.selection.active) {
        app.selection.clear();
        return;
    }

    // Alt+Up / Alt+Down -> Transpose selection (or current cell) in active Scale!
    if (io.KeyAlt && !io.KeyCtrl) {
        const bool by_oct = io.KeyShift;
        auto do_transpose = [&](int dir) {
            if (app.selection.active) {
                app.transpose_selection(dir, by_oct);
            } else {
                auto& st = app.channels[cur_ch].seq->pattern(app.active_pattern).steps[cur_row];
                if (st.active) {
                    const int cur_m = pitch_ratio_to_midi(st.pitch_ratio);
                    const int next_m = by_oct
                        ? std::clamp(cur_m + dir * 12, 12, 96)
                        : step_midi_in_scale(cur_m, dir, app.scale_root, app.scale_type);
                    st.pitch_ratio = midi_to_pitch_ratio(next_m);
                    app.audition_channel(cur_ch, next_m, st.velocity);
                }
            }
        };
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))   { do_transpose(+1); return; }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { do_transpose(-1); return; }
    }

    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_C)) {
            if (!app.selection.active) app.selection.set_from_anchor(cur_ch, cur_row, cur_ch, cur_row);
            app.copy_selection();
        } else if (ImGui::IsKeyPressed(ImGuiKey_X)) {
            if (!app.selection.active) app.selection.set_from_anchor(cur_ch, cur_row, cur_ch, cur_row);
            app.cut_selection();
        } else if (ImGui::IsKeyPressed(ImGuiKey_V)) {
            app.paste_selection_at(cur_ch, cur_row);
        } else if (ImGui::IsKeyPressed(ImGuiKey_D)) {
            if (!app.selection.active) app.selection.set_from_anchor(cur_ch, cur_row, cur_ch, cur_row);
            app.duplicate_selection();
        } else if (ImGui::IsKeyPressed(ImGuiKey_A)) {
            const bool full_col = app.selection.active &&
                                  app.selection.ch_start == cur_ch && app.selection.ch_end == cur_ch &&
                                  app.selection.row_start == 0 && app.selection.row_end == app.num_steps - 1;
            if (full_col) {
                app.selection.set_from_anchor(0, 0, kNumChannels - 1, app.num_steps - 1);
            } else {
                app.selection.set_from_anchor(cur_ch, 0, cur_ch, app.num_steps - 1);
            }
        }
    }
}

inline void render_selection_toolbar(GrooveApp& app, int cur_ch, int cur_row) {
    if (!app.selection.active) return;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.38f, 0.85f, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.12f, 0.38f, 0.85f, 0.55f));
    ImGui::BeginChild("##CadSelBar", ImVec2(0.0f, 30.0f), true, ImGuiWindowFlags_NoScrollbar);

    ImGui::TextColored(ImVec4(0.12f, 0.38f, 0.85f, 1.0f), "SEL %dch x %dst",
                       app.selection.width_ch(), app.selection.height_rows());
    ImGui::SameLine(0.0f, 10.0f);
    if (ImGui::SmallButton("Copy [Ctrl+C]")) app.copy_selection();
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Cut [Ctrl+X]")) app.cut_selection();
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Paste [Ctrl+V]")) app.paste_selection_at(cur_ch, cur_row);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("Dup [Ctrl+D]")) app.duplicate_selection();
    ImGui::SameLine(0.0f, 10.0f);
    if (ImGui::SmallButton("-1"))   app.transpose_selection(-1, false);
    ImGui::SameLine(0.0f, 2.0f);
    if (ImGui::SmallButton("+1"))   app.transpose_selection(+1, false);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("-Oct")) app.transpose_selection(-1, true);
    ImGui::SameLine(0.0f, 2.0f);
    if (ImGui::SmallButton("+Oct")) app.transpose_selection(+1, true);
    if (app.scale_type > 0) {
        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::SmallButton("Fit Scale")) app.quantize_selection_to_scale();
    }
    ImGui::SameLine(0.0f, 10.0f);
    if (ImGui::SmallButton("Clear [Del]")) app.clear_selection();
    ImGui::SameLine(0.0f, 6.0f);
    if (ImGui::SmallButton("Esc")) app.selection.clear();

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
}

} // namespace aethel_groove

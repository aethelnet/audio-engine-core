#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace aethel_groove {

// ============================================================================
// SHARED ARCHITECTURAL CAD-LIGHT RENAME & COLOR-CODING POPUPS
// Reusable across FL Rack, Tracker, Mixer, Right Inspector & Pattern Matrix!
// ============================================================================
inline void render_channel_customize_popup(GrooveApp& app, int ch_idx, const char* popup_id) {
    if (!ImGui::BeginPopup(popup_id)) return;
    if (ch_idx < 0 || ch_idx >= app.num_channels) {
        ImGui::EndPopup();
        return;
    }

    auto& ch = app.channels[ch_idx];
    static char s_name_buf[36] = "";
    if (ImGui::IsWindowAppearing()) {
        std::snprintf(s_name_buf, sizeof(s_name_buf), "%s", ch.custom_name.c_str());
    }

    const float sh = app.sm_btn_h();
    ImGui::TextDisabled("TRACK %s%d  //  RENAME & COLOR",
                        (ch.kind == ChannelKind::SampleSlot) ? "S" : "CH", ch_idx + 1);
    ImGui::Separator();

    ImGui::TextDisabled("Name:");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(app.sc(175.0f));
    const bool enter_pressed = ImGui::InputTextWithHint(
        "##ChNameEdit", "Auto (WAV / Synth)", s_name_buf, sizeof(s_name_buf),
        ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited() || enter_pressed) {
        ch.custom_name = GrooveApp::sanitize_single_line(s_name_buf);
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Reset##ch_nm", ImVec2(0.0f, sh))) {
        ch.custom_name.clear();
        s_name_buf[0] = '\0';
    }
    if (enter_pressed) {
        ImGui::CloseCurrentPopup();
    }

    ImGui::Spacing();
    ImGui::TextDisabled("CAD Color:");
    const float sw_w = app.sc(30.0f);
    const float sw_h = app.sc(22.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < kNumCadColors; ++i) {
        if (i % 6 != 0) ImGui::SameLine(0.0f, app.sc(4.0f));
        const auto& col = kCadPalette[i];
        const bool is_cur = (std::abs(ch.accent_rgb[0] - col.r) < 0.03f &&
                             std::abs(ch.accent_rgb[1] - col.g) < 0.03f &&
                             std::abs(ch.accent_rgb[2] - col.b) < 0.03f);
        ImGui::PushID(800 + i);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(col.r, col.g, col.b, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(
            std::min(1.0f, col.r + 0.10f), std::min(1.0f, col.g + 0.10f), std::min(1.0f, col.b + 0.10f), 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(col.r, col.g, col.b, 1.0f));
        if (ImGui::Button("##sw", ImVec2(sw_w, sw_h))) {
            ch.accent_rgb[0] = col.r;
            ch.accent_rgb[1] = col.g;
            ch.accent_rgb[2] = col.b;
        }
        ImGui::PopStyleColor(3);
        if (is_cur) {
            dl->AddRect(p0, ImVec2(p0.x + sw_w, p0.y + sw_h), IM_COL32(18, 22, 28, 255), 3.0f, 0, 2.2f);
            dl->AddCircleFilled(ImVec2(p0.x + sw_w * 0.5f, p0.y + sw_h * 0.5f), app.sc(3.5f), IM_COL32(255, 255, 255, 240));
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", col.name);
        ImGui::PopID();
    }

    ImGui::Spacing();
    ImGui::ColorEdit3("Custom RGB", ch.accent_rgb, ImGuiColorEditFlags_NoInputs);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (ImGui::Button("Default Color", ImVec2(0.0f, sh))) {
        GrooveApp::default_channel_rgb(ch_idx, ch.accent_rgb);
    }

    ImGui::Separator();
    ImGui::TextDisabled("Polyphony (Note Columns):");
    const int cur_cols = ch.seq ? static_cast<int>(ch.seq->note_cols()) : 1;
    for (int nc = 1; nc <= static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols); ++nc) {
        if (nc > 1) ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool is_nc = (cur_cols == nc);
        if (is_nc) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.20f, 0.27f, 0.96f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char nlbl[16];
        std::snprintf(nlbl, sizeof(nlbl), "%d%s##poly_c", nc, (nc > 1) ? "v" : "");
        if (ImGui::Button(nlbl, ImVec2(app.sc(42.0f), sh))) {
            app.set_track_note_cols(ch_idx, nc);
        }
        if (is_nc) ImGui::PopStyleColor(2);
    }

    ImGui::EndPopup();
}

inline void render_pattern_customize_popup(GrooveApp& app, int pat_idx, const char* popup_id) {
    if (!ImGui::BeginPopup(popup_id)) return;
    if (pat_idx < 0 || pat_idx >= app.num_patterns) {
        ImGui::EndPopup();
        return;
    }

    auto& pm = app.pattern_meta[pat_idx];
    static char s_pname_buf[36] = "";
    static char s_psec_buf[36] = "";
    if (ImGui::IsWindowAppearing()) {
        std::snprintf(s_pname_buf, sizeof(s_pname_buf), "%s", pm.name.c_str());
        std::snprintf(s_psec_buf, sizeof(s_psec_buf), "%s", pm.section.c_str());
    }

    const float sh = app.sm_btn_h();
    ImGui::TextDisabled("PATTERN P%d  //  NAME, SECTION & COLOR", pat_idx + 1);
    ImGui::Separator();

    ImGui::TextDisabled("Pattern Name:");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(app.sc(185.0f));
    const bool nm_enter = ImGui::InputTextWithHint(
        "##PatNameEdit", "e.g. Drop A, Acid Fill...", s_pname_buf, sizeof(s_pname_buf),
        ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited() || nm_enter) {
        pm.name = GrooveApp::sanitize_single_line(s_pname_buf);
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Clear##pnm", ImVec2(0.0f, sh))) {
        pm.name.clear();
        s_pname_buf[0] = '\0';
    }

    ImGui::Spacing();
    ImGui::TextDisabled("Section Header (above P%d):", pat_idx + 1);
    ImGui::SetNextItemWidth(app.sc(185.0f));
    const bool sec_enter = ImGui::InputTextWithHint(
        "##PatSecEdit", "e.g. INTRO, BUILD, DROP...", s_psec_buf, sizeof(s_psec_buf),
        ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited() || sec_enter) {
        pm.section = GrooveApp::sanitize_single_line(s_psec_buf);
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("None##psec", ImVec2(0.0f, sh))) {
        pm.section.clear();
        s_psec_buf[0] = '\0';
    }

    // 1-Click Song Section Preset Pills
    static constexpr const char* kSecPresets[6] = {"INTRO", "VERSE", "BUILD", "DROP", "BREAK", "OUTRO"};
    for (int i = 0; i < 6; ++i) {
        if (i % 3 != 0) ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool is_cur = (pm.section == kSecPresets[i]);
        if (is_cur) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(kSecPresets[i], ImVec2(app.sc(74.0f), sh))) {
            pm.section = is_cur ? "" : kSecPresets[i];
            std::snprintf(s_psec_buf, sizeof(s_psec_buf), "%s", pm.section.c_str());
        }
        if (is_cur) ImGui::PopStyleColor(2);
    }

    if (nm_enter || sec_enter) {
        ImGui::CloseCurrentPopup();
    }

    ImGui::Spacing();
    ImGui::TextDisabled("Pattern Color:");
    const float sw_w = app.sc(30.0f);
    const float sw_h = app.sc(22.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < kNumCadColors; ++i) {
        if (i % 6 != 0) ImGui::SameLine(0.0f, app.sc(4.0f));
        const auto& col = kCadPalette[i];
        const bool is_cur = (pm.color_idx == i);
        ImGui::PushID(900 + i);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(col.r, col.g, col.b, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(
            std::min(1.0f, col.r + 0.10f), std::min(1.0f, col.g + 0.10f), std::min(1.0f, col.b + 0.10f), 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(col.r, col.g, col.b, 1.0f));
        if (ImGui::Button("##psw", ImVec2(sw_w, sw_h))) {
            pm.color_idx = is_cur ? -1 : i;
        }
        ImGui::PopStyleColor(3);
        if (is_cur) {
            dl->AddRect(p0, ImVec2(p0.x + sw_w, p0.y + sw_h), IM_COL32(18, 22, 28, 255), 3.0f, 0, 2.2f);
            dl->AddCircleFilled(ImVec2(p0.x + sw_w * 0.5f, p0.y + sw_h * 0.5f), app.sc(3.5f), IM_COL32(255, 255, 255, 240));
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", col.name);
        ImGui::PopID();
    }
    if (pm.color_idx >= 0) {
        if (ImGui::Button("Clear Color", ImVec2(0.0f, sh))) pm.color_idx = -1;
    }

    ImGui::Separator();
    if (ImGui::Button("Clone -> New", ImVec2(0.0f, sh))) {
        const int dst = app.clone_pattern_to_next_empty(pat_idx);
        app.select_pattern(dst, !app.is_playing);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Clear##pclr", ImVec2(0.0f, sh))) {
        app.clear_pattern_all(pat_idx);
        ImGui::CloseCurrentPopup();
    }
    if (app.num_patterns > 1) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("Delete##pdel", ImVec2(0.0f, sh))) {
            app.delete_pattern(pat_idx);
            ImGui::CloseCurrentPopup();
        }
    }

    ImGui::EndPopup();
}

// ============================================================================
// RENOISE PATTERN MATRIX + SONG SEQUENCE CHAIN (Architectural CAD-Light Look)
// - Dynamic Patterns P1..P32 with custom Names, Color-Coding & Section Headers
// - Miniature track-colored density tiles + Vermilion Automation pips
// - Click P-button -> bar-quantized switch (Shift+Click = immediate)
// - Right-click P-button / Section -> Rename, Color-Code & Section Header
// - Song Chain -> chain patterns cleanly in order with color pips & names
// ============================================================================
inline void render_pattern_matrix(GrooveApp& app) {
    const float vp_w = ImGui::GetMainViewport()->Size.x;
    const float mx_w = std::clamp(app.sc(288.0f), 236.0f, vp_w * 0.26f);
    ImGui::BeginChild("##CadPatternMatrix", ImVec2(mx_w, 0.0f), true);

    const bool mx_hovered_window = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (mx_hovered_window && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        app.matrix_has_focus = true;
    } else if (!mx_hovered_window && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        app.matrix_has_focus = false;
    }

    ImGui::Text("PATTERNS (%d/%d)", app.num_patterns, kMaxPatterns);
    {
        const float hdr_right = ImGui::GetContentRegionAvail().x;
        const float mode_w = app.sc(62.0f);
        const float close_w = app.sc(24.0f);
        ImGui::SameLine(std::max(app.sc(128.0f), hdr_right - mode_w - close_w - app.sc(4.0f)));
        if (app.matrix_drag_alias_mode) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.28f, 0.68f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(app.matrix_drag_alias_mode ? "Drag:Alias" : "Drag:Copy", ImVec2(mode_w, app.sm_btn_h()))) {
            app.matrix_drag_alias_mode = !app.matrix_drag_alias_mode;
        }
        if (app.matrix_drag_alias_mode) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Vertical Drag-Fill Mode: Copy (independent) vs Alias (live linked)\nTip: Hold Alt while dragging to toggle temporarily!");
        }
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("X##close_mx", ImVec2(close_w, app.sm_btn_h()))) {
            app.show_matrix = false;
            app.matrix_has_focus = false;
            app.save_ui_prefs();
        }
    }
    ImGui::Separator();

    // Matrix-Focused Keyboard Shortcuts: Ctrl+C / Ctrl+X / Ctrl+V / Ctrl+Shift+V (Alias) / Delete
    {
        ImGuiIO& mio = ImGui::GetIO();
        if (app.matrix_has_focus && !mio.WantTextInput && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            if (mio.KeyCtrl && !mio.KeyAlt) {
                if (ImGui::IsKeyPressed(ImGuiKey_C)) {
                    app.copy_matrix_selection();
                } else if (ImGui::IsKeyPressed(ImGuiKey_X)) {
                    app.cut_matrix_selection();
                } else if (ImGui::IsKeyPressed(ImGuiKey_V)) {
                    const int dp = app.matrix_sel.active ? app.matrix_sel.pat_start : app.active_pattern;
                    const int dc = app.matrix_sel.active ? app.matrix_sel.ch_start : app.selected_ch;
                    app.paste_matrix_at(dp, dc, mio.KeyShift);
                }
            } else if (!mio.KeyCtrl && !mio.KeyAlt &&
                       (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
                if (app.matrix_sel.active) {
                    app.clear_matrix_range(app.matrix_sel.pat_start, app.matrix_sel.pat_end,
                                           app.matrix_sel.ch_start, app.matrix_sel.ch_end);
                } else {
                    app.clear_channel_block(app.active_pattern, app.selected_ch);
                }
            }
        }
    }

    const int live_pat = app.live_pattern_index();
    const bool has_q = app.has_queued_pattern_any();
    const int queued_pat = has_q ? static_cast<int>(app.queued_pattern_any()) : -1;

    const bool has_pat_names = app.any_pattern_has_name();
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float pat_btn_w = has_pat_names
        ? std::clamp(app.sc(96.0f), 78.0f, avail_w * 0.44f)
        : app.sc(42.0f);
    const float pat_row_h = app.sc(28.0f);
    const float tile_gap = 2.0f;
    const int n_ch = std::max(1, app.num_channels);
    const float tile_w = std::max(9.0f, (avail_w - pat_btn_w - 8.0f - static_cast<float>(n_ch - 1) * tile_gap) / static_cast<float>(n_ch));

    // Column headers: PAT | 1 .. N (colored pips show track colors!)
    ImGui::TextDisabled(has_pat_names ? "PATTERN" : "PAT");
    for (int c = 0; c < n_ch; ++c) {
        ImGui::SameLine(pat_btn_w + 10.0f + static_cast<float>(c) * (tile_w + tile_gap));
        const auto& ch = app.channels[c];
        if (app.selected_ch == c) {
            ImGui::TextColored(ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 1.0f),
                               (n_ch > 8 || has_pat_names) ? "%d" : "C%d", c + 1);
        } else {
            ImGui::TextDisabled((n_ch > 8 || has_pat_names) ? "%d" : "C%d", c + 1);
        }
    }

    const bool shift_held = ImGui::GetIO().KeyShift;
    const bool alt_held = ImGui::GetIO().KeyAlt;

    static int s_ctx_pat = -1;
    static int s_ctx_ch = -1;
    static int s_edit_pat = -1;
    bool open_pat_custom = false;

    // Interactive Drag-Select & Drag-Down Copy/Alias State
    enum class MxDragKind { None = 0, Pending, SelectRect, FillVertical };
    static MxDragKind s_mx_drag = MxDragKind::None;
    static int s_mx_src_p0 = 0, s_mx_src_p1 = 0;
    static int s_mx_src_c0 = 0, s_mx_src_c1 = 0;
    static int s_mx_dst_p = 0;
    static int s_mx_anchor_p = 0, s_mx_anchor_c = 0;
    static ImVec2 s_mx_start_pos(0.0f, 0.0f);

    // Scrollable Pattern Matrix Rows (1 .. 32 dynamic patterns) so Song Sequence stays pinned below!
    bool open_tile_ctx = false;
    const float matrix_scroll_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.56f, 150.0f, 410.0f);
    ImGui::BeginChild("##PatMatrixScroll", ImVec2(0.0f, matrix_scroll_h), false);
    ImDrawList* mdl = ImGui::GetWindowDrawList();
    const float row_avail_w = ImGui::GetContentRegionAvail().x;
    const float row_tile_w = std::max(9.0f, (row_avail_w - pat_btn_w - 8.0f - static_cast<float>(n_ch - 1) * tile_gap) / static_cast<float>(n_ch));
    const bool eff_drag_alias = (app.matrix_drag_alias_mode != alt_held);
    ImVec2 last_row_p0(0.0f, 0.0f);
    float last_row_y1 = 0.0f;

    for (int p = 0; p < app.num_patterns; ++p) {
        const auto& pm = app.pattern_meta[p];
        const bool has_pcol = (pm.color_idx >= 0 && pm.color_idx < kNumCadColors);
        const ImVec4 pcol = has_pcol
            ? ImVec4(kCadPalette[pm.color_idx].r, kCadPalette[pm.color_idx].g, kCadPalette[pm.color_idx].b, 1.0f)
            : ImVec4(0.32f, 0.38f, 0.48f, 1.0f);

        ImGui::PushID(p);

        // --- RENOISE-STYLE ARCHITECTURAL SECTION HEADER BANNER ---
        if (!pm.section.empty()) {
            if (p > 0) ImGui::Dummy(ImVec2(0.0f, app.sc(3.0f)));
            const float sec_h = app.sc(20.0f);
            const ImVec2 sp0 = ImGui::GetCursorScreenPos();
            const ImVec2 sp1(sp0.x + row_avail_w, sp0.y + sec_h);
            ImGui::InvisibleButton("##SecBanner", ImVec2(row_avail_w, sec_h));
            const bool shov = ImGui::IsItemHovered();

            const ImU32 sbg = ImGui::ColorConvertFloat4ToU32(ImVec4(pcol.x, pcol.y, pcol.z, shov ? 0.24f : 0.14f));
            const ImU32 sbar = ImGui::ColorConvertFloat4ToU32(ImVec4(pcol.x, pcol.y, pcol.z, 0.95f));
            const ImU32 stxt = ImGui::ColorConvertFloat4ToU32(ImVec4(pcol.x * 0.72f, pcol.y * 0.72f, pcol.z * 0.72f, 1.0f));
            mdl->AddRectFilled(sp0, sp1, sbg, 2.0f);
            mdl->AddRectFilled(sp0, ImVec2(sp0.x + app.sc(4.0f), sp1.y), sbar, 1.5f);

            std::string sec_up = pm.section;
            std::transform(sec_up.begin(), sec_up.end(), sec_up.begin(), [](unsigned char ch) {
                return static_cast<char>(std::toupper(ch));
            });
            char sec_lbl[48];
            std::snprintf(sec_lbl, sizeof(sec_lbl), "> %s", sec_up.c_str());
            const ImVec2 tsz = ImGui::CalcTextSize(sec_lbl);
            mdl->AddText(ImVec2(sp0.x + app.sc(8.0f), sp0.y + (sec_h - tsz.y) * 0.5f), stxt, sec_lbl);

            const float line_x0 = sp0.x + app.sc(14.0f) + tsz.x;
            if (line_x0 < sp1.x - app.sc(8.0f)) {
                mdl->AddLine(ImVec2(line_x0, sp0.y + sec_h * 0.5f),
                             ImVec2(sp1.x - app.sc(4.0f), sp0.y + sec_h * 0.5f),
                             ImGui::ColorConvertFloat4ToU32(ImVec4(pcol.x, pcol.y, pcol.z, 0.35f)), 1.0f);
            }

            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                app.select_pattern(p, shift_held);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_edit_pat = p;
                open_pat_custom = true;
            }
            if (shov) {
                ImGui::SetTooltip("Section: %s (starts at P%d)\nLeft-Click: Jump | Right-Click: Edit Section / Color",
                                  pm.section.c_str(), p + 1);
            }
        }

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
        } else if (has_pcol) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pcol.x, pcol.y, pcol.z, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.12f, 0.15f, 0.20f, 1.0f));
        }

        const ImVec2 pb0 = ImGui::GetCursorScreenPos();
        if (has_pat_names) ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.10f, 0.50f));
        const std::string plbl = has_pat_names
            ? app.pattern_display_name(p, true, 12)
            : ("P" + std::to_string(p + 1));
        if (ImGui::Button(plbl.c_str(), ImVec2(pat_btn_w, pat_row_h))) {
            app.select_pattern(p, shift_held);
        }
        if (has_pat_names) ImGui::PopStyleVar();
        if (is_live || is_q || is_edit || has_pcol) ImGui::PopStyleColor(2);

        // Crisp left CAD color strip on color-coded patterns (remains visible even while live/selected!)
        if (has_pcol) {
            const float stripe_w = app.sc(4.0f);
            mdl->AddRectFilled(
                ImVec2(pb0.x + 1.0f, pb0.y + 1.0f),
                ImVec2(pb0.x + 1.0f + stripe_w, pb0.y + pat_row_h - 1.0f),
                ImGui::ColorConvertFloat4ToU32(pcol), 1.5f);
            if (is_live || is_q || is_edit) {
                mdl->AddLine(
                    ImVec2(pb0.x + 1.0f + stripe_w, pb0.y + 2.0f),
                    ImVec2(pb0.x + 1.0f + stripe_w, pb0.y + pat_row_h - 2.0f),
                    IM_COL32(255, 255, 255, 190), 1.0f);
            }
        }

        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            s_edit_pat = p;
            open_pat_custom = true;
        }
        if (ImGui::IsItemHovered()) {
            const std::string full_p = app.pattern_display_name(p, false);
            if (!pm.section.empty()) {
                ImGui::SetTooltip("%s  [%s]\nLeft-Click: Switch (Bar-Synced) | Shift+Click: Immediate\nRight-Click: Rename / Color / Section",
                                  full_p.c_str(), pm.section.c_str());
            } else {
                ImGui::SetTooltip("%s\nLeft-Click: Switch (Bar-Synced) | Shift+Click: Immediate\nRight-Click: Rename / Color / Section",
                                  full_p.c_str());
            }
        }

        // Miniature Renoise Block Tiles for CH1..CHN (with Pattern Aliases, Multi-Select & Drag-Down Copy/Alias!)
        for (int c = 0; c < n_ch; ++c) {
            ImGui::SameLine(0.0f, (c == 0) ? 6.0f : tile_gap);
            ImGui::PushID(c);
            const auto& ch = app.channels[c];
            const bool is_alias = ch.seq->is_pattern_aliased(static_cast<size_t>(p));
            const int alias_src = is_alias ? ch.seq->pattern_alias_source(static_cast<size_t>(p)) : -1;
            const int eff_p = is_alias ? alias_src : p;
            const auto& pat = ch.seq->pattern(static_cast<size_t>(eff_p));

            int active_cnt = 0;
            for (int s = 0; s < app.num_steps; ++s) {
                if (pat.steps[s].has_any_content()) ++active_cnt;
            }

            const ImVec2 tp0 = ImGui::GetCursorScreenPos();
            const ImVec2 tp1(tp0.x + row_tile_w, tp0.y + pat_row_h);
            if (c == 0) last_row_p0 = tp0;
            last_row_y1 = tp1.y;

            ImGui::InvisibleButton("##tile", ImVec2(row_tile_w, pat_row_h));
            const bool thov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            const bool is_cur_tile = (is_edit && app.selected_ch == c);
            const bool in_mx_sel = app.matrix_sel.contains(p, c);
            const bool in_fill_preview =
                (s_mx_drag == MxDragKind::FillVertical &&
                 c >= s_mx_src_c0 && c <= s_mx_src_c1 &&
                 ((s_mx_dst_p > s_mx_src_p1 && p > s_mx_src_p1 && p <= s_mx_dst_p) ||
                  (s_mx_dst_p < s_mx_src_p0 && p < s_mx_src_p0 && p >= s_mx_dst_p)));

            // Tile background (light CAD paper vs tinted active block vs soft violet Alias tint)
            ImU32 bg_col = has_pcol
                ? ImGui::ColorConvertFloat4ToU32(ImVec4(
                    0.95f + (pcol.x - 0.95f) * 0.06f,
                    0.96f + (pcol.y - 0.96f) * 0.06f,
                    0.98f + (pcol.z - 0.98f) * 0.06f, 1.0f))
                : IM_COL32(244, 246, 250, 255);
            if (is_alias) {
                bg_col = ImGui::ColorConvertFloat4ToU32(ImVec4(
                    0.46f * 0.45f + ch.accent_rgb[0] * 0.55f,
                    0.34f * 0.45f + ch.accent_rgb[1] * 0.55f,
                    0.78f * 0.45f + ch.accent_rgb[2] * 0.55f,
                    active_cnt > 0 ? (is_live ? 0.28f : 0.20f) : 0.12f));
            } else if (active_cnt > 0) {
                bg_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], is_live ? 0.30f : 0.18f));
            }
            if (in_mx_sel) {
                bg_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(0.14f, 0.38f, 0.85f, active_cnt > 0 ? 0.32f : 0.20f));
            }
            if (in_fill_preview) {
                bg_col = eff_drag_alias ? IM_COL32(124, 78, 198, 95) : IM_COL32(34, 108, 224, 92);
            } else if (thov && s_mx_drag == MxDragKind::None) {
                bg_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.34f));
            }
            const ImU32 brd_col = in_fill_preview ? (eff_drag_alias ? IM_COL32(114, 68, 192, 245) : IM_COL32(28, 94, 212, 245))
                                : in_mx_sel       ? IM_COL32(31, 97, 217, 245)
                                : is_alias        ? IM_COL32(124, 88, 194, 215)
                                : is_cur_tile     ? IM_COL32(31, 97, 217, 230)
                                : is_live         ? IM_COL32(150, 166, 194, 230)
                                                  : IM_COL32(204, 210, 220, 255);

            mdl->AddRectFilled(tp0, tp1, bg_col, 2.0f);
            mdl->AddRect(tp0, tp1, brd_col, 2.0f, 0, (in_mx_sel || in_fill_preview || is_cur_tile) ? 1.6f : 1.0f);

            // Miniature CAD step-activity barcode inside each block (scales cleanly for 4..64 steps!)
            if (active_cnt > 0) {
                const ImU32 bar_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], is_alias ? 0.65f : 0.90f));
                const int rows_draw = std::min(app.num_steps, 16);
                const float dy = (pat_row_h - 6.0f) / static_cast<float>(std::max(1, rows_draw));
                for (int r_bin = 0; r_bin < rows_draw; ++r_bin) {
                    const int s0 = (r_bin * app.num_steps) / rows_draw;
                    const int s1 = std::max(s0 + 1, ((r_bin + 1) * app.num_steps) / rows_draw);
                    bool has_s = false;
                    for (int s = s0; s < s1 && s < app.num_steps; ++s) {
                        if (pat.steps[s].has_any_content()) { has_s = true; break; }
                    }
                    if (has_s) {
                        const float y = tp0.y + 3.0f + static_cast<float>(r_bin) * dy;
                        mdl->AddLine(ImVec2(tp0.x + 2.5f, y), ImVec2(tp1.x - 2.5f, y), bar_col, 1.3f);
                    }
                }
            }

            // Crisp Alias Badge (=P1 or =1 when narrow) + top-left link notch on Aliased cells!
            if (is_alias) {
                mdl->AddTriangleFilled(tp0, ImVec2(tp0.x + 6.0f, tp0.y), ImVec2(tp0.x, tp0.y + 6.0f),
                                       IM_COL32(114, 68, 192, 235));
                char al_txt[12];
                if (row_tile_w >= app.sc(25.0f)) std::snprintf(al_txt, sizeof(al_txt), "=P%d", alias_src + 1);
                else std::snprintf(al_txt, sizeof(al_txt), "=%d", alias_src + 1);
                const ImVec2 tsz = ImGui::CalcTextSize(al_txt);
                if (tsz.x <= row_tile_w - 2.0f) {
                    mdl->AddText(ImVec2(tp0.x + (row_tile_w - tsz.x) * 0.5f, tp0.y + (pat_row_h - tsz.y) * 0.5f),
                                 IM_COL32(72, 36, 146, 245), al_txt);
                }
            }

            // Crisp Vermilion corner pip when this Pattern x Track block has active Automation curves!
            const int auto_cnt = ch.ode_lpg->count_auto_in_pattern(eff_p);
            if (auto_cnt > 0) {
                mdl->AddRectFilled(ImVec2(tp1.x - 6.0f, tp0.y + 2.0f),
                                   ImVec2(tp1.x - 2.0f, tp0.y + 6.0f),
                                   IM_COL32(217, 91, 22, 240), 1.0f);
            }

            // Subtle corner fill-handle grip on bottom-right cell of active Matrix selection!
            const bool is_sel_br = (app.matrix_sel.active && p == app.matrix_sel.pat_end && c == app.matrix_sel.ch_end);
            if (is_sel_br) {
                const float gs = app.sc(5.0f);
                mdl->AddRectFilled(ImVec2(tp1.x - gs, tp1.y - gs), tp1,
                                   eff_drag_alias ? IM_COL32(114, 68, 192, 255) : IM_COL32(28, 94, 212, 255), 1.0f);
            }

            // Left-Click: Focus + Start Selection / Drag-Down Copy/Alias Gesture
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                app.matrix_has_focus = true;
                const ImVec2 mp = ImGui::GetMousePos();
                const bool hit_grip = is_sel_br && (mp.x >= tp1.x - app.sc(8.0f)) && (mp.y >= tp1.y - app.sc(8.0f));
                if (hit_grip) {
                    s_mx_drag = MxDragKind::FillVertical;
                    s_mx_src_p0 = app.matrix_sel.pat_start;
                    s_mx_src_p1 = app.matrix_sel.pat_end;
                    s_mx_src_c0 = app.matrix_sel.ch_start;
                    s_mx_src_c1 = app.matrix_sel.ch_end;
                    s_mx_dst_p = p;
                } else if (shift_held) {
                    const int ap = app.matrix_sel.active ? app.matrix_sel.anchor_pat : app.active_pattern;
                    const int ac = app.matrix_sel.active ? app.matrix_sel.anchor_ch : app.selected_ch;
                    app.matrix_sel.set_from_anchor(ap, ac, p, c);
                    s_mx_drag = MxDragKind::SelectRect;
                    s_mx_anchor_p = ap;
                    s_mx_anchor_c = ac;
                } else {
                    const bool clicked_in_existing_sel = app.matrix_sel.contains(p, c);
                    if (!clicked_in_existing_sel) {
                        app.matrix_sel.set_from_anchor(p, c, p, c);
                    }
                    s_mx_drag = MxDragKind::Pending;
                    s_mx_anchor_p = p;
                    s_mx_anchor_c = c;
                    s_mx_src_p0 = app.matrix_sel.pat_start;
                    s_mx_src_p1 = app.matrix_sel.pat_end;
                    s_mx_src_c0 = app.matrix_sel.ch_start;
                    s_mx_src_c1 = app.matrix_sel.ch_end;
                    s_mx_dst_p = p;
                    s_mx_start_pos = mp;
                    app.select_pattern(p, false);
                    app.selected_ch = c;
                    app.tracker_ch = c;
                    app.tracker_note_col = std::clamp(app.tracker_note_col, 0, static_cast<int>(ch.seq->note_cols()) - 1);
                }
            }

            // Promote Pending Drag -> Vertical Drag-Copy/Alias (moving rows) OR Horizontal Multi-Track Select!
            if (s_mx_drag == MxDragKind::Pending && ImGui::IsMouseDown(ImGuiMouseButton_Left) && thov) {
                const ImVec2 mp = ImGui::GetMousePos();
                const float dx = std::abs(mp.x - s_mx_start_pos.x);
                const float dy = std::abs(mp.y - s_mx_start_pos.y);
                if (p != s_mx_anchor_p && dy >= dx * 0.75f) {
                    s_mx_drag = MxDragKind::FillVertical;
                    s_mx_dst_p = p;
                } else if (c != s_mx_anchor_c) {
                    s_mx_drag = MxDragKind::SelectRect;
                    app.matrix_sel.set_from_anchor(s_mx_anchor_p, s_mx_anchor_c, p, c);
                }
            } else if (s_mx_drag == MxDragKind::SelectRect && thov) {
                app.matrix_sel.set_from_anchor(s_mx_anchor_p, s_mx_anchor_c, p, c);
            } else if (s_mx_drag == MxDragKind::FillVertical && thov) {
                s_mx_dst_p = p;
            }

            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                app.matrix_has_focus = true;
                if (!app.matrix_sel.contains(p, c)) {
                    app.matrix_sel.set_from_anchor(p, c, p, c);
                }
                s_ctx_pat = p;
                s_ctx_ch = c;
                open_tile_ctx = true;
            }
            if (thov && s_mx_drag == MxDragKind::None) {
                const std::string pn = app.pattern_display_name(p, false);
                const std::string cn = app.channel_display_name(c, true, false);
                if (is_alias) {
                    ImGui::SetTooltip("%s : %s  [ALIAS = P%d] (%d notes%s)\nDrag Down: Copy/Alias | Shift+Drag: Select | Ctrl+C/V/Shift+V | Right-Click: Menu",
                                      pn.c_str(), cn.c_str(), alias_src + 1, active_cnt,
                                      auto_cnt > 0 ? ", +auto" : "");
                } else {
                    ImGui::SetTooltip("%s : %s (%d notes%s)\nDrag Down: Copy (+Alt: Alias) | Shift+Drag: Select | Ctrl+C/V/Shift+V | Right-Click: Menu",
                                      pn.c_str(), cn.c_str(), active_cnt,
                                      auto_cnt > 0 ? ", +auto" : "");
                }
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }

    // Drag-Down Below Last Row -> Ghost "+ New P(N+1)" Extension Target!
    if (s_mx_drag == MxDragKind::FillVertical && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const float my = ImGui::GetMousePos().y;
        if (my > last_row_y1 + 2.0f && app.num_patterns < kMaxPatterns) {
            const int extra_rows = std::max(1, static_cast<int>((my - last_row_y1) / std::max(12.0f, pat_row_h)) + 1);
            s_mx_dst_p = std::min(kMaxPatterns - 1, app.num_patterns - 1 + extra_rows);
            const ImVec2 gp0(last_row_p0.x, last_row_y1 + 3.0f);
            const ImVec2 gp1(gp0.x + static_cast<float>(n_ch) * (row_tile_w + tile_gap) - tile_gap, gp0.y + pat_row_h * 0.85f);
            mdl->AddRectFilled(gp0, gp1, eff_drag_alias ? IM_COL32(124, 78, 198, 70) : IM_COL32(34, 108, 224, 70), 3.0f);
            mdl->AddRect(gp0, gp1, eff_drag_alias ? IM_COL32(114, 68, 192, 230) : IM_COL32(28, 94, 212, 230), 3.0f);
            char glbl[48];
            std::snprintf(glbl, sizeof(glbl), "+ New -> P%d (%s)", s_mx_dst_p + 1, eff_drag_alias ? "ALIAS" : "COPY");
            mdl->AddText(ImVec2(gp0.x + 6.0f, gp0.y + 4.0f), IM_COL32(25, 32, 48, 240), glbl);
        }
        // Floating badge right next to cursor during vertical drag-fill
        ImGui::SetTooltip("%s P%d..P%d -> P%d  (Hold Alt for %s)",
                          eff_drag_alias ? "ALIAS" : "COPY",
                          s_mx_src_p0 + 1, s_mx_src_p1 + 1, s_mx_dst_p + 1,
                          eff_drag_alias ? "Copy" : "Alias");
    }

    // Complete Drag-Fill on Mouse Release!
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && s_mx_drag != MxDragKind::None) {
        if (s_mx_drag == MxDragKind::FillVertical) {
            app.fill_matrix_block_vertical(s_mx_src_p0, s_mx_src_p1, s_mx_src_c0, s_mx_src_c1, s_mx_dst_p, eff_drag_alias);
        }
        s_mx_drag = MxDragKind::None;
    }
    ImGui::EndChild();

    if (open_tile_ctx) {
        ImGui::OpenPopup("##MatrixTileCtx");
    }

    bool defer_open_pat_custom = false;
    if (ImGui::BeginPopup("##MatrixTileCtx")) {
        if (s_ctx_pat >= 0 && s_ctx_pat < app.num_patterns && s_ctx_ch >= 0 && s_ctx_ch < app.num_channels) {
            const bool has_multi = app.matrix_sel.active &&
                                   (app.matrix_sel.width_ch() > 1 || app.matrix_sel.height_pats() > 1);
            const int sp0 = app.matrix_sel.active ? app.matrix_sel.pat_start : s_ctx_pat;
            const int sp1 = app.matrix_sel.active ? app.matrix_sel.pat_end   : s_ctx_pat;
            const int sc0 = app.matrix_sel.active ? app.matrix_sel.ch_start  : s_ctx_ch;
            const int sc1 = app.matrix_sel.active ? app.matrix_sel.ch_end    : s_ctx_ch;
            bool any_aliased = false;
            for (int pp = sp0; pp <= sp1 && !any_aliased; ++pp) {
                for (int cc = sc0; cc <= sc1; ++cc) {
                    if (app.channels[cc].seq->is_pattern_aliased(static_cast<size_t>(pp))) {
                        any_aliased = true; break;
                    }
                }
            }

            if (has_multi) {
                ImGui::TextDisabled("MATRIX BLOCK %dx%d (P%d-P%d)",
                                    app.matrix_sel.width_ch(), app.matrix_sel.height_pats(), sp0 + 1, sp1 + 1);
            } else {
                const int asrc = app.channels[s_ctx_ch].seq->pattern_alias_source(static_cast<size_t>(s_ctx_pat));
                if (asrc >= 0) {
                    ImGui::TextDisabled("%s : %s  [=P%d]",
                                        app.pattern_display_name(s_ctx_pat, false).c_str(),
                                        app.channel_display_name(s_ctx_ch, true, false, 16).c_str(), asrc + 1);
                } else {
                    ImGui::TextDisabled("%s : %s",
                                        app.pattern_display_name(s_ctx_pat, false).c_str(),
                                        app.channel_display_name(s_ctx_ch, true, false, 18).c_str());
                }
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Copy Block", "Ctrl+C")) {
                app.copy_matrix_range(sp0, sp1, sc0, sc1);
            }
            if (ImGui::MenuItem("Cut Block", "Ctrl+X")) {
                app.copy_matrix_range(sp0, sp1, sc0, sc1);
                app.clear_matrix_range(sp0, sp1, sc0, sc1);
            }
            if (ImGui::MenuItem("Paste Copy", "Ctrl+V", false, !app.matrix_clip.empty())) {
                app.paste_matrix_at(s_ctx_pat, s_ctx_ch, false);
            }
            if (ImGui::MenuItem("Paste as Alias (Live Linked)", "Ctrl+Shift+V", false, !app.matrix_clip.empty())) {
                app.paste_matrix_at(s_ctx_pat, s_ctx_ch, true);
            }
            ImGui::Separator();

            if (ImGui::BeginMenu("Set Alias of Pattern...")) {
                for (int mp = 0; mp < app.num_patterns; ++mp) {
                    if (mp == s_ctx_pat) continue;
                    const std::string mlbl = app.pattern_display_name(mp, false);
                    if (ImGui::MenuItem(mlbl.c_str())) {
                        for (int pp = sp0; pp <= sp1; ++pp) {
                            for (int cc = sc0; cc <= sc1; ++cc) {
                                app.set_channel_pattern_alias(cc, pp, mp);
                            }
                        }
                    }
                }
                ImGui::EndMenu();
            }
            if (any_aliased && ImGui::MenuItem("Make Unique (Unlink Alias)")) {
                for (int pp = sp0; pp <= sp1; ++pp) {
                    for (int cc = sc0; cc <= sc1; ++cc) {
                        app.make_channel_pattern_unique(cc, pp);
                    }
                }
            }
            if (sp1 < app.num_patterns - 1) {
                if (ImGui::MenuItem("Fill Down to End (Copy)")) {
                    app.fill_matrix_block_vertical(sp0, sp1, sc0, sc1, app.num_patterns - 1, false);
                }
                if (ImGui::MenuItem("Fill Down to End (Alias)")) {
                    app.fill_matrix_block_vertical(sp0, sp1, sc0, sc1, app.num_patterns - 1, true);
                }
            }
            if (ImGui::MenuItem("Clear Block", "Del")) {
                app.clear_matrix_range(sp0, sp1, sc0, sc1);
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Rename / Color / Section...")) {
                s_edit_pat = s_ctx_pat;
                defer_open_pat_custom = true;
            }
            if (ImGui::MenuItem("Edit Automation Curves ->")) {
                app.select_pattern(s_ctx_pat, !app.is_playing);
                app.selected_ch = s_ctx_ch;
                app.tracker_ch = s_ctx_ch;
                if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
                app.view = Perspective::Modulation;
                app.mod_tab_submode = 1;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Clone Pattern -> New / Empty")) {
                const int dst = app.clone_pattern_to_next_empty(s_ctx_pat);
                app.select_pattern(dst, !app.is_playing);
            }
            if (ImGui::MenuItem("Clear Entire Pattern")) {
                app.clear_pattern_all(s_ctx_pat);
            }
            if (ImGui::MenuItem("Delete Pattern", nullptr, false, app.num_patterns > 1)) {
                app.delete_pattern(s_ctx_pat);
            }
        }
        ImGui::EndPopup();
    }
    if (open_pat_custom || defer_open_pat_custom) {
        ImGui::OpenPopup("##PatternCustomizePopup");
    }
    render_pattern_customize_popup(app, s_edit_pat, "##PatternCustomizePopup");

    // Dynamic Pattern Actions (+ Pat | + Clone | Clear)
    ImGui::Spacing();
    const float pbtn_w = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    if (ImGui::Button("+ Pat", ImVec2(pbtn_w, app.btn_h()))) {
        app.add_pattern(false);
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add a new empty pattern (up to %d patterns)", kMaxPatterns);

    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("+ Clone", ImVec2(pbtn_w, app.btn_h()))) {
        app.add_pattern(true);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Duplicate active pattern P%d (notes + automation) into a new pattern", app.active_pattern + 1);

    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Clear", ImVec2(pbtn_w, app.btn_h()))) {
        app.clear_pattern_all(app.active_pattern);
    }

    ImGui::Separator();

    // ========================================================================
    // SONG SEQUENCE CHAIN (Renoise Pattern Sequencer Order + Color & Names!)
    // ========================================================================
    ImGui::TextDisabled("SONG SEQUENCE");
    const bool was_song = app.song_mode;
    if (was_song) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.64f, 0.34f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(was_song ? "SONG: ON" : "SONG: OFF", ImVec2(app.sc(96.0f), app.btn_h()))) {
        app.song_mode = !was_song;
        if (app.song_mode && !app.song_chain.empty()) {
            app.song_play_idx = std::clamp(app.song_play_idx, 0, static_cast<int>(app.song_chain.size()) - 1);
            app.select_pattern(app.song_chain[app.song_play_idx], !app.is_playing);
        }
    }
    if (was_song) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("+ Add Cur", ImVec2(-1.0f, app.btn_h()))) {
        if (app.song_chain.size() < 64) {
            app.song_chain.push_back(app.active_pattern);
        }
    }

    const float exp_h = app.btn_h() + app.sc(8.0f);
    ImGui::BeginChild("##SongChainList", ImVec2(0.0f, -exp_h), false);
    ImDrawList* sdl = ImGui::GetWindowDrawList();
    const float sc_bw = app.sc(24.0f);
    const float sc_bh = app.sc(22.0f);
    const float sc_lbl_w = std::max(app.sc(104.0f), ImGui::GetContentRegionAvail().x - sc_bw * 3.0f - app.sc(20.0f));
    for (int i = 0; i < static_cast<int>(app.song_chain.size()); ++i) {
        ImGui::PushID(i);
        const int sp = std::clamp(app.song_chain[i], 0, std::max(0, app.num_patterns - 1));
        const auto& spm = app.pattern_meta[sp];
        const bool is_cur_seq = (app.song_mode && app.song_play_idx == i);
        const ImVec2 sr0 = ImGui::GetCursorScreenPos();

        if (is_cur_seq) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.36f, 0.09f, 1.0f));
        }
        const std::string pdisp = app.pattern_display_name(sp, true, 13);
        char row_lbl[64];
        std::snprintf(row_lbl, sizeof(row_lbl), " %02d %s%s", i + 1, pdisp.c_str(), is_cur_seq ? " <" : "");
        if (ImGui::Selectable(row_lbl, is_cur_seq, ImGuiSelectableFlags_None, ImVec2(sc_lbl_w, sc_bh))) {
            app.song_play_idx = i;
            app.select_pattern(sp, shift_held);
        }
        if (is_cur_seq) ImGui::PopStyleColor();

        if (spm.color_idx >= 0 && spm.color_idx < kNumCadColors) {
            const auto& col = kCadPalette[spm.color_idx];
            sdl->AddRectFilled(
                ImVec2(sr0.x, sr0.y + 2.0f),
                ImVec2(sr0.x + app.sc(3.5f), sr0.y + sc_bh - 2.0f),
                ImGui::ColorConvertFloat4ToU32(ImVec4(col.r, col.g, col.b, 0.95f)), 1.0f);
        }
        if (ImGui::IsItemHovered() && (!spm.name.empty() || !spm.section.empty())) {
            ImGui::SetTooltip("%s%s%s",
                              app.pattern_display_name(sp, false).c_str(),
                              spm.section.empty() ? "" : "  // Section: ",
                              spm.section.c_str());
        }

        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("-##sp", ImVec2(sc_bw, sc_bh))) {
            const int np = std::max(1, app.num_patterns);
            app.song_chain[i] = (app.song_chain[i] + np - 1) % np;
        }
        ImGui::SameLine(0.0f, app.sc(3.0f));
        if (ImGui::Button("+##sp", ImVec2(sc_bw, sc_bh))) {
            const int np = std::max(1, app.num_patterns);
            app.song_chain[i] = (app.song_chain[i] + 1) % np;
        }
        if (app.song_chain.size() > 1) {
            ImGui::SameLine(0.0f, app.sc(6.0f));
            if (ImGui::Button("x##sp", ImVec2(sc_bw, sc_bh))) {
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
    if (ImGui::Button("Export Song .WAV", ImVec2(-1.0f, app.btn_h()))) {
        app.export_song_wav();
    }

    ImGui::EndChild();
}

// ============================================================================
// SHARED CAD SELECTION TOOLBAR & GLOBAL CLIPBOARD SHORTCUTS (Tracker & FL Rack)
// Only visible when a selection is active or clipboard has data -> zero bloat!
// ============================================================================
inline void handle_selection_shortcuts(GrooveApp& app, int cur_ch, int cur_row) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || app.matrix_has_focus) return;

    // Note: ESC is handled globally in main.cpp (clears selection + click-free audio panic!)

    // Alt+Up / Alt+Down -> Transpose selection (or current cell / note column) in active Scale!
    if (io.KeyAlt && !io.KeyCtrl) {
        const bool by_oct = io.KeyShift;
        auto do_transpose = [&](int dir) {
            if (app.selection.active) {
                app.transpose_selection(dir, by_oct);
            } else {
                auto& st = app.effective_pattern_for_edit(cur_ch, app.active_pattern).steps[cur_row];
                const size_t ncol = (app.view == Perspective::RenoiseTracker)
                    ? static_cast<size_t>(std::clamp(app.tracker_note_col, 0, static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols) - 1))
                    : 0u;
                if (st.col_active(ncol)) {
                    const int cur_m = pitch_ratio_to_midi(st.col_pitch_ratio(ncol));
                    const int next_m = by_oct
                        ? std::clamp(cur_m + dir * 12, 12, 96)
                        : step_midi_in_scale(cur_m, dir, app.scale_root, app.scale_type);
                    st.set_col_note(ncol, st.col_slice_id(ncol), st.col_velocity(ncol), midi_to_pitch_ratio(next_m),
                                    (ncol == 0) ? st.micro_timing : st.poly_notes[ncol - 1].micro_timing);
                    app.audition_channel(cur_ch, next_m, st.col_velocity(ncol));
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
                app.selection.set_from_anchor(0, 0, app.num_channels - 1, app.num_steps - 1);
            } else {
                app.selection.set_from_anchor(cur_ch, 0, cur_ch, app.num_steps - 1);
            }
        }
    }
}

// ============================================================================
// SHARED SEQUENCER SUB-TAB [FL | TRK] & TIME-SIGNATURE / STEPS CONFIGURATOR
// ============================================================================
inline void render_sequencer_mode_and_meter_bar(GrooveApp& app, const char* popup_id) {
    const float sh = app.sm_btn_h();
    const bool is_fl = (app.view == Perspective::FlRack);

    if (is_fl) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("FL", ImVec2(0.0f, sh))) {
        app.view = Perspective::FlRack;
        app.last_seq_view = Perspective::FlRack;
    }
    if (is_fl) ImGui::PopStyleColor(2);
    ImGui::SameLine(0.0f, app.sc(2.0f));

    if (!is_fl) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("TRK", ImVec2(0.0f, sh))) {
        app.view = Perspective::RenoiseTracker;
        app.last_seq_view = Perspective::RenoiseTracker;
    }
    if (!is_fl) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle FL Channel Rack <-> Renoise Tracker (F1 or TAB)");

    ImGui::SameLine(0.0f, app.sc(5.0f));
    char m_lbl[32];
    std::snprintf(m_lbl, sizeof(m_lbl), "%d/%d · %dst", app.time_sig_num, app.time_sig_den, app.num_steps);
    if (ImGui::Button(m_lbl, ImVec2(0.0f, sh))) {
        ImGui::OpenPopup(popup_id);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Pattern Length & Time Signature (%d/%d, %d steps, beat group %d)\nClick to choose 4/4, 3/4, 6/8, 5/4, 7/8 or custom 4..64 steps",
                          app.time_sig_num, app.time_sig_den, app.num_steps, app.steps_per_beat);
    }

    if (ImGui::BeginPopup(popup_id)) {
        ImGui::TextDisabled("TIME SIGNATURE & PATTERN STEPS");
        ImGui::Separator();
        struct MeterPreset { const char* lbl; int steps; int num; int den; int grp; };
        static constexpr MeterPreset kPresets[9] = {
            {"4/4 · 1 Bar (16)",  16, 4, 4, 4},
            {"4/4 · 2 Bars (32)", 32, 4, 4, 4},
            {"4/4 · 4 Bars (64)", 64, 4, 4, 4},
            {"3/4 · Waltz (12)",  12, 3, 4, 4},
            {"3/4 · 2 Bars (24)", 24, 3, 4, 4},
            {"6/8 · Triplet (12)",12, 6, 8, 3},
            {"5/4 · Odd (20)",    20, 5, 4, 4},
            {"7/8 · IDM (14)",    14, 7, 8, 2},
            {"7/4 · Prog (28)",   28, 7, 4, 4},
        };
        const float pw = app.sc(132.0f);
        for (int i = 0; i < 9; ++i) {
            if (i % 3 != 0) ImGui::SameLine(0.0f, app.sc(4.0f));
            const auto& pr = kPresets[i];
            const bool act = (app.num_steps == pr.steps && app.time_sig_num == pr.num &&
                              app.time_sig_den == pr.den && app.steps_per_beat == pr.grp);
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(pr.lbl, ImVec2(pw, app.btn_h()))) {
                app.set_pattern_steps_and_sig(pr.steps, pr.num, pr.den, pr.grp);
            }
            if (act) ImGui::PopStyleColor(2);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("Custom Length & Beat Grouping:");
        int st = app.num_steps;
        ImGui::SetNextItemWidth(app.sc(195.0f));
        if (ImGui::SliderInt("##cust_steps", &st, 4, 64, "Steps: %d")) {
            app.set_pattern_steps_and_sig(st, app.time_sig_num, app.time_sig_den, app.steps_per_beat);
        }
        ImGui::SameLine(0.0f, app.sc(6.0f));
        int grp = app.steps_per_beat;
        ImGui::SetNextItemWidth(app.sc(195.0f));
        if (ImGui::SliderInt("##cust_grp", &grp, 2, 8, "Beat Grp: %d")) {
            app.set_pattern_steps_and_sig(app.num_steps, app.time_sig_num, app.time_sig_den, grp);
        }
        ImGui::EndPopup();
    }
}

inline void render_pattern_shifter_popup(GrooveApp& app, int cur_ch, const char* popup_id) {
    if (!ImGui::BeginPopup(popup_id)) return;
    const float sh = app.sm_btn_h();
    const int nst = std::max(4, app.num_steps);
    const int q_bar = 4;               // 1/4 Bar (1 Beat = 4 steps)
    const int h_bar = std::max(4, nst / 2); // Half pattern (8 steps on 16st, 16 steps on 32st)

    auto shift_row = [&](const char* title, bool entire_pat, const char* tag) {
        ImGui::TextDisabled("%s", title);
        struct BtnSpec { const char* lbl; int delta; };
        const BtnSpec specs[6] = {
            {(nst == 32) ? "-16" : "-8 (1/2)", -h_bar},
            {"-4 (1/4)", -q_bar},
            {"-1", -1},
            {"+1", +1},
            {"+4 (1/4)", +q_bar},
            {(nst == 32) ? "+16" : "+8 (1/2)", +h_bar},
        };
        for (int i = 0; i < 6; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
            char id[32];
            std::snprintf(id, sizeof(id), "%s##sh_%s_%d", specs[i].lbl, tag, i);
            if (ImGui::Button(id, ImVec2(0.0f, sh))) {
                app.rotate_steps(specs[i].delta, entire_pat, !entire_pat, cur_ch);
            }
        }
        if (nst == 32) {
            ImGui::SameLine(0.0f, app.sc(6.0f));
            char id8l[28], id8r[28];
            std::snprintf(id8l, sizeof(id8l), "-8##sh8l_%s", tag);
            std::snprintf(id8r, sizeof(id8r), "+8##sh8r_%s", tag);
            if (ImGui::Button(id8l, ImVec2(0.0f, sh))) app.rotate_steps(-8, entire_pat, !entire_pat, cur_ch);
            ImGui::SameLine(0.0f, app.sc(3.0f));
            if (ImGui::Button(id8r, ImVec2(0.0f, sh))) app.rotate_steps(+8, entire_pat, !entire_pat, cur_ch);
        }
    };

    ImGui::TextDisabled("CYCLIC PATTERN / TRACK SHIFTER (WRAP-AROUND)");
    ImGui::Separator();
    char trk_hdr[48];
    std::snprintf(trk_hdr, sizeof(trk_hdr), "ACTIVE TRACK (%s):", app.channel_display_name(cur_ch, true, false, 16).c_str());
    shift_row(trk_hdr, false, "trk");
    ImGui::Spacing();
    char pat_hdr[48];
    std::snprintf(pat_hdr, sizeof(pat_hdr), "ENTIRE PATTERN (%s — ALL TRACKS):", app.pattern_display_name(app.active_pattern, true, 14).c_str());
    shift_row(pat_hdr, true, "pat");
    ImGui::EndPopup();
}

inline void render_selection_toolbar(GrooveApp& app, int cur_ch, int cur_row) {
    if (!app.selection.active) return;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.38f, 0.85f, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.12f, 0.38f, 0.85f, 0.55f));
    const float sbh = app.sm_btn_h();
    ImGui::BeginChild("##CadSelBar", ImVec2(0.0f, sbh + app.sc(14.0f)), true, ImGuiWindowFlags_HorizontalScrollbar);

    ImGui::TextColored(ImVec4(0.12f, 0.38f, 0.85f, 1.0f), "SEL %dch x %dst",
                       app.selection.width_ch(), app.selection.height_rows());
    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (ImGui::Button("Copy", ImVec2(0.0f, sbh))) app.copy_selection();
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Cut", ImVec2(0.0f, sbh))) app.cut_selection();
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Paste", ImVec2(0.0f, sbh))) app.paste_selection_at(cur_ch, cur_row);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Dup", ImVec2(0.0f, sbh))) app.duplicate_selection();
    ImGui::SameLine(0.0f, app.sc(10.0f));
    if (ImGui::Button("-1", ImVec2(app.sc(30.0f), sbh)))   app.transpose_selection(-1, false);
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("+1", ImVec2(app.sc(30.0f), sbh)))   app.transpose_selection(+1, false);
    ImGui::SameLine(0.0f, app.sc(5.0f));
    if (ImGui::Button("-Oct", ImVec2(0.0f, sbh))) app.transpose_selection(-1, true);
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("+Oct", ImVec2(0.0f, sbh))) app.transpose_selection(+1, true);
    ImGui::SameLine(0.0f, app.sc(10.0f));
    if (ImGui::Button("<<4", ImVec2(0.0f, sbh))) app.rotate_steps(-4, false, false, cur_ch);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("<1", ImVec2(0.0f, sbh)))  app.rotate_steps(-1, false, false, cur_ch);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("1>", ImVec2(0.0f, sbh)))  app.rotate_steps(+1, false, false, cur_ch);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("4>>", ImVec2(0.0f, sbh))) app.rotate_steps(+4, false, false, cur_ch);
    if (app.scale_type > 0) {
        ImGui::SameLine(0.0f, app.sc(6.0f));
        if (ImGui::Button("Fit Scale", ImVec2(0.0f, sbh))) app.quantize_selection_to_scale();
    }
    ImGui::SameLine(0.0f, app.sc(10.0f));
    if (ImGui::Button("Clear [Del]", ImVec2(0.0f, sbh))) app.clear_selection();
    ImGui::SameLine(0.0f, app.sc(5.0f));
    if (ImGui::Button("Esc", ImVec2(0.0f, sbh))) app.selection.clear();

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
}

} // namespace aethel_groove

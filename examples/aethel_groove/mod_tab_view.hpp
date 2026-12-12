#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace aethel_groove {

// ============================================================================
// Architectural CAD-Light Palette Constants (White-Obsidian / Technical Plotter)
// ============================================================================
namespace cad_col {
inline constexpr ImU32 kPaperBg     = IM_COL32(246, 248, 251, 255); // #F6F8FB Millimeter paper
inline constexpr ImU32 kPaperBorder = IM_COL32(195, 202, 214, 255); // #C3CAD6 Technical hairline
inline constexpr ImU32 kGridMinor   = IM_COL32(228, 233, 241, 255); // Subtle CAD sub-grid
inline constexpr ImU32 kGridMajor   = IM_COL32(204, 212, 224, 255); // Major beat / axis grid
inline constexpr ImU32 kAxisLabel   = IM_COL32(124, 134, 150, 235); // Dimension notation ink
inline constexpr ImU32 kInkDark     = IM_COL32(26, 30, 40, 255);    // #1A1E28 Technical ink
inline constexpr ImU32 kCobalt      = IM_COL32(31, 97, 217, 255);   // #1F61D9 Blueprint cobalt
inline constexpr ImU32 kCobaltFill  = IM_COL32(31, 97, 217, 28);    // Light blueprint wash
inline constexpr ImU32 kSlate       = IM_COL32(62, 76, 98, 255);    // Technical graphite
inline constexpr ImU32 kSlateFill   = IM_COL32(62, 76, 98, 24);
inline constexpr ImU32 kSignal      = IM_COL32(217, 91, 22, 255);   // #D95B16 Drafting vermilion
inline constexpr ImU32 kGhost       = IM_COL32(158, 168, 184, 170); // Pencil ghost line
} // namespace cad_col

// Reusable Right-Click Automation, Cross-Mod & Mixer-Pin Menu + Live Drafting Signal Bar on ANY slider
inline void attach_cross_mod_overlay(GrooveApp& app, LiquidOdeLpgInsert& dsp, int dst_idx,
                                     float base_norm, float eff_norm, const char* popup_id) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetItemRectMin();
    const ImVec2 p1 = ImGui::GetItemRectMax();

    const int auto_ap = mod_dst_to_auto_param(dst_idx);
    const bool has_auto = (auto_ap >= 0) && dsp.has_auto_in_pattern(app.active_pattern, auto_ap);
    const bool has_mod = dsp.has_mod_for_dest(dst_idx);

    if (has_mod || has_auto) {
        const float w = p1.x - p0.x;
        const float x_base = p0.x + std::clamp(base_norm, 0.0f, 1.0f) * w;
        const float x_eff = p0.x + std::clamp(eff_norm, 0.0f, 1.0f) * w;
        dl->AddRectFilled(ImVec2(std::min(x_base, x_eff), p1.y - 3.5f),
                          ImVec2(std::max(x_base, x_eff) + 2.0f, p1.y),
                          cad_col::kSignal, 1.0f);
        dl->AddRectFilled(ImVec2(x_eff - 2.5f, p1.y - 5.0f),
                          ImVec2(x_eff + 2.5f, p1.y),
                          cad_col::kSignal, 0.0f);
    }

    const bool pinnable = GrooveApp::is_pinnable_dst(dst_idx);
    int pinned_slot = -1;
    float right_cursor = p1.x - 2.0f;
    if (pinnable && app.selected_ch >= 0 && app.selected_ch < app.num_channels) {
        const auto& pins = app.channels[app.selected_ch].mixer_pins;
        if (pins[0] == dst_idx) pinned_slot = 0;
        else if (pins[1] == dst_idx) pinned_slot = 1;
        if (pinned_slot >= 0) {
            const ImVec2 b0(right_cursor - 22.0f, p0.y + 2.0f);
            const ImVec2 b1(right_cursor,         p1.y - 2.0f);
            dl->AddRectFilled(b0, b1, IM_COL32(31, 97, 217, 215), 2.0f);
            dl->AddText(ImVec2(b0.x + 4.0f, b0.y + 1.0f), IM_COL32(255, 255, 255, 255),
                        pinned_slot == 0 ? "M1" : "M2");
            right_cursor -= 24.0f;
        }
    }
    if (has_auto) {
        const ImVec2 a0(right_cursor - 15.0f, p0.y + 2.0f);
        const ImVec2 a1(right_cursor,         p1.y - 2.0f);
        dl->AddRectFilled(a0, a1, cad_col::kSignal, 2.0f);
        dl->AddText(ImVec2(a0.x + 4.0f, a0.y + 1.0f), IM_COL32(255, 255, 255, 255), "A");
    }

    if (ImGui::BeginPopupContextItem(popup_id)) {
        const std::string dst_lbl = app.channel_dst_label(app.selected_ch, dst_idx);
        if (auto_ap >= 0) {
            char albl[64];
            std::snprintf(albl, sizeof(albl), "Automate [%s] in P%d ->", dst_lbl.c_str(), app.active_pattern + 1);
            if (ImGui::MenuItem(albl)) {
                app.jump_to_param_automation(app.selected_ch, auto_ap);
            }
            if (has_auto) {
                char clbl[48];
                std::snprintf(clbl, sizeof(clbl), "Clear P%d Automation", app.active_pattern + 1);
                if (ImGui::MenuItem(clbl)) {
                    dsp.auto_lane(app.active_pattern, auto_ap).clear(app.current_auto_param_norm(app.selected_ch, auto_ap));
                }
            }
            ImGui::Separator();
        }
        ImGui::TextDisabled("Map [%s] to Modulator:", dst_lbl.c_str());
        ImGui::Separator();
        for (int s = 0; s < kNumModSources; ++s) {
            std::string lbl = std::string("Map -> ") + mod_src_name(s) + " (+55%)";
            if (ImGui::MenuItem(lbl.c_str())) {
                dsp.bind_quick_route(s, dst_idx, 0.55f);
                if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
                app.selected_mod_src = s;
                app.inspected_mod_dst = dst_idx;
                app.mod_tab_submode = 0;
                app.view = Perspective::Modulation;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Clear Modulations on Parameter")) {
            dsp.clear_routes_for_dest(dst_idx);
        }
        if (pinnable) {
            ImGui::Separator();
            ImGui::TextDisabled("Mixer Strip Pin (CH%d):", app.selected_ch + 1);
            if (ImGui::MenuItem("Pin to Mixer Slot 1", nullptr, pinned_slot == 0)) {
                app.pin_param_to_mixer(app.selected_ch, 0, dst_idx);
            }
            if (ImGui::MenuItem("Pin to Mixer Slot 2", nullptr, pinned_slot == 1)) {
                app.pin_param_to_mixer(app.selected_ch, 1, dst_idx);
            }
            if (pinned_slot >= 0) {
                if (ImGui::MenuItem("Unpin from Mixer")) {
                    app.pin_param_to_mixer(app.selected_ch, pinned_slot, -1);
                }
            }
        }
        ImGui::EndPopup();
    }
}

// Helper: Draw light architectural CAD millimeter-paper plot background & axis ticks
inline void draw_cad_paper_grid(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float pad, bool bipolar) {
    const float iw = (p1.x - p0.x) - pad * 2.0f;
    const float ih = (p1.y - p0.y) - pad * 2.0f;

    dl->AddRectFilled(p0, p1, cad_col::kPaperBg, 2.0f);
    dl->AddRect(p0, p1, cad_col::kPaperBorder, 2.0f);

    // 8 vertical divisions (major every 2)
    for (int gx = 1; gx < 8; ++gx) {
        const float x = p0.x + pad + (iw * static_cast<float>(gx) / 8.0f);
        dl->AddLine(ImVec2(x, p0.y + 2), ImVec2(x, p1.y - 2),
                    (gx % 2 == 0) ? cad_col::kGridMajor : cad_col::kGridMinor, 1.0f);
    }
    // 4 horizontal divisions
    for (int gy = 1; gy < 4; ++gy) {
        const float y = p0.y + pad + (ih * static_cast<float>(gy) / 4.0f);
        const bool is_center = (bipolar && gy == 2);
        dl->AddLine(ImVec2(p0.x + 2, y), ImVec2(p1.x - 2, y),
                    is_center ? IM_COL32(165, 175, 192, 230) : cad_col::kGridMinor, 1.0f);
    }

    // Subtle CAD axis scale annotations on right edge
    if (ih >= 90.0f) {
        dl->AddText(ImVec2(p1.x - 24.0f, p0.y + pad - 2.0f), cad_col::kAxisLabel, bipolar ? "+1" : "1.0");
        dl->AddText(ImVec2(p1.x - 24.0f, p0.y + pad + ih * 0.5f - 6.0f), cad_col::kAxisLabel, bipolar ? " 0" : "0.5");
        dl->AddText(ImVec2(p1.x - 24.0f, p1.y - pad - 11.0f), cad_col::kAxisLabel, bipolar ? "-1" : "0.0");
    }
}

// ============================================================================
// ARCHITECTURAL CAD CUBIC BEZIER NODE EDITOR (FontLab / Illustrator Workflow)
// - Corner (Square), Smooth (Circle, collinear), Symmetric (Diamond, mirrored)
// - Drag anchors, drag Bezier handle tips, or drag curve segments directly!
// - Alt+Drag anchor = pull handles out | Alt+Drag handle = break cusp
// - Shift+Drag = snap anchor to CAD grid OR snap handle to 0 deg / 90 deg
// - Double-click curve = De Casteljau exact insert | Double-click anchor = cycle type
// - Double-click handle = retract to linear | Right-click anchor = CAD context menu
// ============================================================================
struct BezierEditorState {
    const char* active_id{nullptr};
    int selected_node{1};
    bool grid_snap{false};

    enum class DragMode : int {
        None = 0,
        Anchor = 1,
        InHandle = 2,
        OutHandle = 3,
        Segment = 4,
        PullHandles = 5 // Alt+Drag anchor (Illustrator Convert Anchor tool)
    };
    DragMode drag_mode{DragMode::None};
    int drag_idx{-1}; // node index or segment index
    int ctx_node{-1};

    // Segment bend initial snapshot
    float seg_grab_t{0.5f};
    ImVec2 seg_start_norm{0.0f, 0.0f};
    float seg_init_odx{0.0f}, seg_init_ody{0.0f};
    float seg_init_idx{0.0f}, seg_init_idy{0.0f};
};

inline BezierEditorState& bezier_editor_state() {
    static BezierEditorState s;
    return s;
}

inline void draw_bezier_node_glyph(ImDrawList* dl, ImVec2 sp, BezierNodeType type,
                                   float r, ImU32 fill, ImU32 stroke, bool is_selected) {
    if (is_selected) {
        const float hr = r + 3.0f;
        if (type == BezierNodeType::Smooth) {
            dl->AddCircle(sp, hr, IM_COL32(31, 97, 217, 130), 20, 1.2f);
        } else if (type == BezierNodeType::Symmetric) {
            ImVec2 q[4] = {{sp.x, sp.y - hr}, {sp.x + hr, sp.y}, {sp.x, sp.y + hr}, {sp.x - hr, sp.y}};
            dl->AddPolyline(q, 4, IM_COL32(31, 97, 217, 130), ImDrawFlags_Closed, 1.2f);
        } else {
            dl->AddRect(ImVec2(sp.x - hr, sp.y - hr), ImVec2(sp.x + hr, sp.y + hr),
                        IM_COL32(31, 97, 217, 130), 0.0f, 0, 1.2f);
        }
    }

    if (type == BezierNodeType::Smooth) {
        dl->AddCircleFilled(sp, r, fill, 20);
        dl->AddCircle(sp, r, stroke, 20, 1.8f);
    } else if (type == BezierNodeType::Symmetric) {
        const float d = r + 1.0f;
        ImVec2 q[4] = {{sp.x, sp.y - d}, {sp.x + d, sp.y}, {sp.x, sp.y + d}, {sp.x - d, sp.y}};
        dl->AddConvexPolyFilled(q, 4, fill);
        dl->AddPolyline(q, 4, stroke, ImDrawFlags_Closed, 1.8f);
    } else {
        dl->AddRectFilled(ImVec2(sp.x - r, sp.y - r), ImVec2(sp.x + r, sp.y + r), fill);
        dl->AddRect(ImVec2(sp.x - r, sp.y - r), ImVec2(sp.x + r, sp.y + r), stroke, 0.0f, 0, 1.8f);
    }
}

struct MsegCanvasOverlay {
    bool is_automation{false};
    bool lane_enabled{true};
    int pattern_idx{0};
    int num_steps{16};
    int auto_param{0};
    bool is_bipolar_axis{false};
    bool playhead_active{false};
    float playhead_phase{0.0f};
    bool has_parallel_mods{false};
    const audio_core::sequencer::Pattern* step_ref{nullptr};
    const char* param_name{nullptr};
};

inline bool draw_interactive_mseg_canvas(const char* id, MsegData& mseg, ImU32 trace_col, ImU32 fill_col,
                                         float height, const MsegCanvasOverlay* auto_ov = nullptr) {
    auto& ed = bezier_editor_state();
    bool edited = false;
    const bool is_auto = (auto_ov && auto_ov->is_automation);
    int n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
    if (ed.selected_node >= n) ed.selected_node = n - 1;
    if (ed.selected_node < 0) ed.selected_node = 0;

    // ------------------------------------------------------------------------
    // COMPACT FONTLAB / CAD NODE TOOLBAR (1-click discoverability)
    // ------------------------------------------------------------------------
    {
        const int sn = ed.selected_node;
        const auto s_type = static_cast<BezierNodeType>(mseg.node_type[sn].load(std::memory_order_relaxed));
        ImGui::TextDisabled("Node %d/%d:", sn + 1, n);

        auto type_btn = [&](const char* lbl, BezierNodeType target) {
            ImGui::SameLine(0.0f, 4.0f);
            const bool active = (s_type == target);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(lbl)) {
                edited = true;
                if (target == BezierNodeType::Corner) {
                    mseg.node_type[sn].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
                } else {
                    const float ilen = std::hypot(mseg.in_dx[sn].load(std::memory_order_relaxed),
                                                  mseg.in_dy[sn].load(std::memory_order_relaxed));
                    const float olen = std::hypot(mseg.out_dx[sn].load(std::memory_order_relaxed),
                                                  mseg.out_dy[sn].load(std::memory_order_relaxed));
                    if (ilen < 0.01f && olen < 0.01f) {
                        mseg.auto_smooth_node(sn, target);
                    } else {
                        mseg.node_type[sn].store(static_cast<int>(target), std::memory_order_relaxed);
                        if (olen >= ilen && sn < n - 1) {
                            mseg.set_handle_with_constraint(sn, true,
                                mseg.out_dx[sn].load(std::memory_order_relaxed),
                                mseg.out_dy[sn].load(std::memory_order_relaxed), false);
                        } else if (sn > 0) {
                            mseg.set_handle_with_constraint(sn, false,
                                mseg.in_dx[sn].load(std::memory_order_relaxed),
                                mseg.in_dy[sn].load(std::memory_order_relaxed), false);
                        }
                    }
                }
            }
            if (active) ImGui::PopStyleColor(2);
        };

        type_btn("Corner [ ]", BezierNodeType::Corner);
        type_btn("Smooth ( )", BezierNodeType::Smooth);
        type_btn("Sym <>",     BezierNodeType::Symmetric);

        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::Button("Linear")) { mseg.retract_node_handles(sn); edited = true; }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Auto"))   { mseg.auto_smooth_node(sn, BezierNodeType::Smooth); edited = true; }
        if (sn > 0 && sn < n - 1 && n > 2) {
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::Button("Del")) {
                if (mseg.remove_point(sn)) {
                    edited = true;
                    n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
                    ed.selected_node = std::clamp(sn - 1, 0, n - 1);
                }
            }
        }
        ImGui::SameLine(0.0f, 8.0f);
        const bool was_snap = ed.grid_snap;
        if (was_snap) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(was_snap ? "Snap: ON" : "Snap")) ed.grid_snap = !was_snap;
        if (was_snap) ImGui::PopStyleColor(2);
    }

    // ------------------------------------------------------------------------
    // MAIN CAD VECTOR PLOT CANVAS
    // ------------------------------------------------------------------------
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    const float pad = 18.0f;
    const float right_margin = is_auto ? 32.0f : 18.0f;
    const float iw = w - pad * 2.0f - right_margin;
    const float ih = height - pad * 2.0f;
    auto to_scr = [&](float nx, float ny) -> ImVec2 {
        return ImVec2(p0.x + pad + nx * iw, p1.y - pad - ny * ih);
    };
    auto to_norm = [&](ImVec2 sp) -> ImVec2 {
        return ImVec2(std::clamp((sp.x - (p0.x + pad)) / iw, 0.0f, 1.0f),
                      std::clamp((p1.y - pad - sp.y) / ih, 0.0f, 1.0f));
    };

    if (is_auto) {
        // Custom CAD millimeter paper for Pattern Automation (real parameter Y-axis + Step/Beat X-axis!)
        dl->AddRectFilled(p0, p1, cad_col::kPaperBg, 2.0f);
        dl->AddRect(p0, p1, cad_col::kPaperBorder, 2.0f);

        const int nsteps = std::max(4, auto_ov->num_steps);
        const int nbeats = std::max(1, nsteps / 4);
        for (int s = 1; s < nsteps; ++s) {
            const float x = p0.x + pad + (iw * static_cast<float>(s) / static_cast<float>(nsteps));
            const bool is_beat = (s % 4 == 0);
            const bool is_bar  = (s % 16 == 0);
            dl->AddLine(ImVec2(x, p0.y + pad), ImVec2(x, p1.y - pad),
                        is_bar ? IM_COL32(150, 166, 194, 230)
                               : (is_beat ? cad_col::kGridMajor : cad_col::kGridMinor), 1.0f);
        }
        for (int b = 0; b < nbeats; ++b) {
            const float bx = p0.x + pad + (iw * static_cast<float>(b * 4) / static_cast<float>(nsteps));
            char blbl[12];
            std::snprintf(blbl, sizeof(blbl), "%d.%d", (b / 4) + 1, (b % 4) + 1);
            dl->AddText(ImVec2(bx + 3.0f, p0.y + pad + 1.0f), cad_col::kAxisLabel, blbl);
        }
        // Horizontal lines + real parameter scale on right edge
        for (int gy = 1; gy < 4; ++gy) {
            const float y = p0.y + pad + (ih * static_cast<float>(gy) / 4.0f);
            const bool is_center = (auto_ov->is_bipolar_axis && gy == 2);
            dl->AddLine(ImVec2(p0.x + pad, y), ImVec2(p0.x + pad + iw, y),
                        is_center ? IM_COL32(155, 168, 190, 235) : cad_col::kGridMinor, 1.0f);
        }
        const char* top_lbl = "100%";
        const char* mid_lbl = " 50%";
        const char* bot_lbl = "  0%";
        switch (auto_ov->auto_param) {
            case 0:  top_lbl = "16k";  mid_lbl = "800";  bot_lbl = "40Hz"; break;
            case 9:  top_lbl = "R100"; mid_lbl = "  C";  bot_lbl = "L100"; break;
            case 10:
            case 12: top_lbl = "5.0s"; mid_lbl = "270";  bot_lbl = "15ms"; break;
            case 11:
            case 13:
            case 15: top_lbl = "+1.0"; mid_lbl = "0.0";  bot_lbl = "-1.0"; break;
            case 14: top_lbl = "25Hz"; mid_lbl = "1.1";  bot_lbl = ".05";  break;
            case 16: top_lbl = "400";  mid_lbl = "200";  bot_lbl = "0ms";  break;
            default: break;
        }
        dl->AddText(ImVec2(p1.x - 34.0f, p0.y + pad - 3.0f), cad_col::kAxisLabel, top_lbl);
        dl->AddText(ImVec2(p1.x - 34.0f, p0.y + pad + ih * 0.5f - 6.0f), cad_col::kAxisLabel, mid_lbl);
        dl->AddText(ImVec2(p1.x - 34.0f, p1.y - pad - 11.0f), cad_col::kAxisLabel, bot_lbl);

        // Subtle Pattern Note-Hit Ticks along bottom axis so you can draw sweeps right onto your notes!
        if (auto_ov->step_ref) {
            for (int s = 0; s < nsteps && s < static_cast<int>(audio_core::sequencer::Pattern::kMaxSteps); ++s) {
                const auto& st = auto_ov->step_ref->steps[s];
                const float sx = p0.x + pad + (iw * static_cast<float>(s) / static_cast<float>(nsteps));
                if (st.active) {
                    dl->AddRectFilled(ImVec2(sx, p1.y - pad - 7.0f), ImVec2(sx + 3.0f, p1.y - pad),
                                      IM_COL32(31, 97, 217, 170), 1.0f);
                } else if (st.note_off) {
                    dl->AddRectFilled(ImVec2(sx, p1.y - pad - 4.0f), ImVec2(sx + 3.0f, p1.y - pad),
                                      IM_COL32(140, 148, 162, 160), 1.0f);
                }
            }
        }
    } else {
        draw_cad_paper_grid(dl, p0, p1, pad, false);
        // Extra 1/16 vertical hairlines when Grid Snap is active
        if (ed.grid_snap || ImGui::GetIO().KeyShift) {
            for (int gx = 1; gx < 16; ++gx) {
                if (gx % 2 == 0) continue;
                const float x = p0.x + pad + (iw * static_cast<float>(gx) / 16.0f);
                dl->AddLine(ImVec2(x, p0.y + pad), ImVec2(x, p1.y - pad), IM_COL32(220, 226, 236, 150), 1.0f);
            }
        }
    }

    const float eff_crv = is_auto ? 0.0f : mseg.tel_eff_curve.load(std::memory_order_relaxed);
    const ImVec2 mp = ImGui::GetMousePos();
    const bool hovered = ImGui::IsItemHovered();
    const ImGuiIO& io = ImGui::GetIO();

    // Helper: screen position of a node's clamped in/out handle
    auto get_in_handle_norm = [&](int i) -> ImVec2 {
        const float x = mseg.px[i].load(std::memory_order_relaxed);
        const float y = mseg.py[i].load(std::memory_order_relaxed);
        if (i <= 0) return ImVec2(x, y);
        const float span = std::max(0.0f, x - mseg.px[i - 1].load(std::memory_order_relaxed));
        const float ix = std::clamp(mseg.in_dx[i].load(std::memory_order_relaxed), -span, 0.0f);
        const float iy = std::clamp(mseg.in_dy[i].load(std::memory_order_relaxed), -y, 1.0f - y);
        return ImVec2(x + ix, y + iy);
    };
    auto get_out_handle_norm = [&](int i) -> ImVec2 {
        const float x = mseg.px[i].load(std::memory_order_relaxed);
        const float y = mseg.py[i].load(std::memory_order_relaxed);
        if (i >= n - 1) return ImVec2(x, y);
        const float span = std::max(0.0f, mseg.px[i + 1].load(std::memory_order_relaxed) - x);
        const float ox = std::clamp(mseg.out_dx[i].load(std::memory_order_relaxed), 0.0f, span);
        const float oy = std::clamp(mseg.out_dy[i].load(std::memory_order_relaxed), -y, 1.0f - y);
        return ImVec2(x + ox, y + oy);
    };

    // ------------------------------------------------------------------------
    // HIT TESTING (Priority 1: Handles -> Priority 2: Anchors -> Priority 3: Curve)
    // ------------------------------------------------------------------------
    int hover_handle_node = -1;
    bool hover_handle_is_out = false;
    int hover_anchor = -1;
    int hover_seg = -1;

    auto test_node_handles = [&](int i) {
        if (hover_handle_node >= 0) return;
        const ImVec2 anc = to_scr(mseg.px[i].load(std::memory_order_relaxed),
                                  mseg.py[i].load(std::memory_order_relaxed));
        if (i > 0) {
            const ImVec2 hin = to_scr(get_in_handle_norm(i).x, get_in_handle_norm(i).y);
            if (std::hypot(hin.x - anc.x, hin.y - anc.y) >= 6.0f &&
                std::hypot(mp.x - hin.x, mp.y - hin.y) < 13.0f) {
                hover_handle_node = i;
                hover_handle_is_out = false;
                return;
            }
        }
        if (i < n - 1) {
            const ImVec2 hout = to_scr(get_out_handle_norm(i).x, get_out_handle_norm(i).y);
            if (std::hypot(hout.x - anc.x, hout.y - anc.y) >= 6.0f &&
                std::hypot(mp.x - hout.x, mp.y - hout.y) < 13.0f) {
                hover_handle_node = i;
                hover_handle_is_out = true;
                return;
            }
        }
    };

    // Check selected node handles first, then all other nodes
    test_node_handles(ed.selected_node);
    for (int i = 0; i < n; ++i) {
        if (i != ed.selected_node) test_node_handles(i);
    }

    if (hover_handle_node < 0) {
        for (int i = 0; i < n; ++i) {
            const ImVec2 sp = to_scr(mseg.px[i].load(std::memory_order_relaxed),
                                     mseg.py[i].load(std::memory_order_relaxed));
            if (std::hypot(mp.x - sp.x, mp.y - sp.y) < 14.0f) {
                hover_anchor = i;
                break;
            }
        }
    }

    if (hovered && hover_handle_node < 0 && hover_anchor < 0) {
        const ImVec2 mnorm = to_norm(mp);
        const float cy_raw = mseg.eval_bezier_raw(mnorm.x);
        const float cy_eff = mseg.eval_at(mnorm.x, eff_crv);
        if (std::abs(mp.y - to_scr(mnorm.x, cy_raw).y) < 15.0f ||
            std::abs(mp.y - to_scr(mnorm.x, cy_eff).y) < 15.0f) {
            for (int i = 0; i < n - 1; ++i) {
                const float x0 = mseg.px[i].load(std::memory_order_relaxed);
                const float x3 = mseg.px[i + 1].load(std::memory_order_relaxed);
                if (mnorm.x >= x0 + 0.01f && mnorm.x <= x3 - 0.01f) {
                    hover_seg = i;
                    break;
                }
            }
        }
    }

    // Visual cursor affordance
    if (hovered) {
        if (hover_handle_node >= 0 || hover_anchor >= 0 || hover_seg >= 0) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        // Keyboard Delete/Backspace removes selected interior node
        if (!io.WantTextInput &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            if (ed.selected_node > 0 && ed.selected_node < n - 1 && mseg.remove_point(ed.selected_node)) {
                n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
                ed.selected_node = std::clamp(ed.selected_node - 1, 0, n - 1);
            }
        }
    }

    // ------------------------------------------------------------------------
    // MOUSE INTERACTIONS (FontLab / Illustrator Semantics)
    // ------------------------------------------------------------------------
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        edited = true;
        if (hover_handle_node >= 0) {
            // Double-click handle tip -> retract that handle to 0 (straight tangent)
            if (hover_handle_is_out) {
                mseg.out_dx[hover_handle_node].store(0.0f, std::memory_order_relaxed);
                mseg.out_dy[hover_handle_node].store(0.0f, std::memory_order_relaxed);
            } else {
                mseg.in_dx[hover_handle_node].store(0.0f, std::memory_order_relaxed);
                mseg.in_dy[hover_handle_node].store(0.0f, std::memory_order_relaxed);
            }
            mseg.node_type[hover_handle_node].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
            ed.selected_node = hover_handle_node;
        } else if (hover_anchor >= 0) {
            // Double-click anchor -> cycle Corner -> Smooth -> Symmetric -> Corner
            const int cur_t = mseg.node_type[hover_anchor].load(std::memory_order_relaxed);
            const auto next_t = static_cast<BezierNodeType>((cur_t + 1) % 3);
            if (next_t == BezierNodeType::Corner) {
                mseg.node_type[hover_anchor].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
            } else {
                const float ilen = std::hypot(mseg.in_dx[hover_anchor].load(std::memory_order_relaxed),
                                              mseg.in_dy[hover_anchor].load(std::memory_order_relaxed));
                const float olen = std::hypot(mseg.out_dx[hover_anchor].load(std::memory_order_relaxed),
                                              mseg.out_dy[hover_anchor].load(std::memory_order_relaxed));
                if (ilen < 0.01f && olen < 0.01f) {
                    mseg.auto_smooth_node(hover_anchor, next_t);
                } else {
                    mseg.node_type[hover_anchor].store(static_cast<int>(next_t), std::memory_order_relaxed);
                    if (olen >= ilen && hover_anchor < n - 1) {
                        mseg.set_handle_with_constraint(hover_anchor, true,
                            mseg.out_dx[hover_anchor].load(std::memory_order_relaxed),
                            mseg.out_dy[hover_anchor].load(std::memory_order_relaxed), false);
                    } else if (hover_anchor > 0) {
                        mseg.set_handle_with_constraint(hover_anchor, false,
                            mseg.in_dx[hover_anchor].load(std::memory_order_relaxed),
                            mseg.in_dy[hover_anchor].load(std::memory_order_relaxed), false);
                    }
                }
            }
            ed.selected_node = hover_anchor;
        } else {
            // Double-click curve or paper -> Insert node (De Casteljau if on curve!)
            const ImVec2 np = to_norm(mp);
            const int inserted = mseg.insert_point(np.x, np.y, true);
            if (inserted >= 0) {
                ed.selected_node = inserted;
                n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
            }
        }
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_handle_node >= 0) {
            ed.active_id = id;
            ed.selected_node = hover_handle_node;
            ed.drag_idx = hover_handle_node;
            ed.drag_mode = hover_handle_is_out ? BezierEditorState::DragMode::OutHandle
                                               : BezierEditorState::DragMode::InHandle;
        } else if (hover_anchor >= 0) {
            ed.active_id = id;
            ed.selected_node = hover_anchor;
            ed.drag_idx = hover_anchor;
            if (io.KeyAlt) {
                // Illustrator Convert Anchor Tool: Alt+Drag pulls symmetric handles out of anchor!
                ed.drag_mode = BezierEditorState::DragMode::PullHandles;
                mseg.node_type[hover_anchor].store(static_cast<int>(BezierNodeType::Symmetric), std::memory_order_relaxed);
            } else {
                ed.drag_mode = BezierEditorState::DragMode::Anchor;
            }
        } else if (hover_seg >= 0) {
            // Direct curve segment reshape (FontLab / Illustrator Curvature drag!)
            ed.active_id = id;
            ed.drag_idx = hover_seg;
            ed.drag_mode = BezierEditorState::DragMode::Segment;
            ed.seg_start_norm = to_norm(mp);
            float sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3;
            mseg.get_clamped_segment(hover_seg, sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3);
            const float span = std::max(1e-4f, sx3 - sx0);
            ed.seg_grab_t = std::clamp((ed.seg_start_norm.x - sx0) / span, 0.15f, 0.85f);
            // If straight line (zero handles), seed clean 1/3 chord handles so bending is immediate!
            const bool z1 = (std::abs(sx1 - sx0) < 1e-4f && std::abs(sy1 - sy0) < 1e-4f);
            const bool z2 = (std::abs(sx2 - sx3) < 1e-4f && std::abs(sy2 - sy3) < 1e-4f);
            if (z1 && z2) {
                ed.seg_init_odx = span * 0.33f;
                ed.seg_init_ody = (sy3 - sy0) * 0.33f;
                ed.seg_init_idx = -span * 0.33f;
                ed.seg_init_idy = -(sy3 - sy0) * 0.33f;
            } else {
                ed.seg_init_odx = sx1 - sx0;
                ed.seg_init_ody = sy1 - sy0;
                ed.seg_init_idx = sx2 - sx3;
                ed.seg_init_idy = sy2 - sy3;
            }
        }
    }

    // Right-click on anchor -> FontLab Node Context Menu
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hover_anchor >= 0) {
        ed.selected_node = hover_anchor;
        ed.ctx_node = hover_anchor;
        ImGui::OpenPopup("##BezierNodeCtx");
    }
    if (ImGui::BeginPopup("##BezierNodeCtx")) {
        const int cn = std::clamp(ed.ctx_node, 0, n - 1);
        ImGui::TextDisabled("CAD Bezier Node #%d", cn + 1);
        ImGui::Separator();
        if (ImGui::MenuItem("Corner / Cusp [ ]  (Independent Handles)")) {
            mseg.node_type[cn].store(static_cast<int>(BezierNodeType::Corner), std::memory_order_relaxed);
        }
        if (ImGui::MenuItem("Smooth ( )  (Collinear Tangents)")) {
            mseg.auto_smooth_node(cn, BezierNodeType::Smooth);
        }
        if (ImGui::MenuItem("Symmetric <>  (Mirrored Handles)")) {
            mseg.auto_smooth_node(cn, BezierNodeType::Symmetric);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Retract Handles (Straight Linear)")) {
            mseg.retract_node_handles(cn);
        }
        if (cn > 0 && cn < n - 1 && n > 2) {
            ImGui::Separator();
            if (ImGui::MenuItem("Delete Node")) {
                if (mseg.remove_point(cn)) {
                    n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
                    ed.selected_node = std::clamp(cn - 1, 0, n - 1);
                }
            }
        }
        ImGui::EndPopup();
    }

    // ------------------------------------------------------------------------
    // ACTIVE DRAG UPDATE
    // ------------------------------------------------------------------------
    bool show_axis_guide_h = false;
    bool show_axis_guide_v = false;
    ImVec2 axis_guide_origin(0.0f, 0.0f);

    if (ed.active_id == id && ed.drag_mode != BezierEditorState::DragMode::None) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            edited = true;
            const ImVec2 np = to_norm(mp);
            const int cur_n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);

            if (ed.drag_mode == BezierEditorState::DragMode::Anchor && ed.drag_idx >= 0 && ed.drag_idx < cur_n) {
                float tx = np.x;
                float ty = np.y;
                if (ed.grid_snap || io.KeyShift) {
                    tx = std::round(tx * 16.0f) / 16.0f;
                    ty = std::round(ty * 8.0f) / 8.0f;
                }
                if (ed.drag_idx == 0) {
                    mseg.px[0].store(0.0f, std::memory_order_relaxed);
                } else if (ed.drag_idx == cur_n - 1) {
                    mseg.px[cur_n - 1].store(1.0f, std::memory_order_relaxed);
                } else {
                    const float min_x = mseg.px[ed.drag_idx - 1].load(std::memory_order_relaxed) + 0.015f;
                    const float max_x = mseg.px[ed.drag_idx + 1].load(std::memory_order_relaxed) - 0.015f;
                    mseg.px[ed.drag_idx].store(std::clamp(tx, min_x, max_x), std::memory_order_relaxed);
                }
                mseg.py[ed.drag_idx].store(std::clamp(ty, 0.0f, 1.0f), std::memory_order_relaxed);
                mseg.clamp_node_handles(ed.drag_idx);
                if (ed.drag_idx > 0) mseg.clamp_node_handles(ed.drag_idx - 1);
                if (ed.drag_idx < cur_n - 1) mseg.clamp_node_handles(ed.drag_idx + 1);

            } else if ((ed.drag_mode == BezierEditorState::DragMode::OutHandle ||
                        ed.drag_mode == BezierEditorState::DragMode::InHandle) &&
                       ed.drag_idx >= 0 && ed.drag_idx < cur_n) {
                const bool is_out = (ed.drag_mode == BezierEditorState::DragMode::OutHandle);
                const float ax = mseg.px[ed.drag_idx].load(std::memory_order_relaxed);
                const float ay = mseg.py[ed.drag_idx].load(std::memory_order_relaxed);
                float dx = np.x - ax;
                float dy = np.y - ay;

                // Shift snaps handle tangent to crisp 0 deg (horizontal) or 90 deg (vertical)!
                if (io.KeyShift) {
                    if (std::abs(dx * iw) >= std::abs(dy * ih)) {
                        dy = 0.0f;
                        show_axis_guide_h = true;
                        axis_guide_origin = to_scr(ax, ay);
                    } else {
                        dx = 0.0f;
                        show_axis_guide_v = true;
                        axis_guide_origin = to_scr(ax, ay);
                    }
                }
                // Alt breaks Smooth/Symmetric into Corner (Illustrator muscle memory!)
                mseg.set_handle_with_constraint(ed.drag_idx, is_out, dx, dy, io.KeyAlt);

            } else if (ed.drag_mode == BezierEditorState::DragMode::PullHandles &&
                       ed.drag_idx >= 0 && ed.drag_idx < cur_n) {
                const float ax = mseg.px[ed.drag_idx].load(std::memory_order_relaxed);
                const float ay = mseg.py[ed.drag_idx].load(std::memory_order_relaxed);
                float dx = np.x - ax;
                float dy = np.y - ay;
                if (io.KeyShift) {
                    if (std::abs(dx * iw) >= std::abs(dy * ih)) dy = 0.0f;
                    else dx = 0.0f;
                }
                if (dx >= 0.0f && ed.drag_idx < cur_n - 1) {
                    mseg.set_handle_with_constraint(ed.drag_idx, true, dx, dy, false);
                } else if (dx < 0.0f && ed.drag_idx > 0) {
                    mseg.set_handle_with_constraint(ed.drag_idx, false, dx, dy, false);
                }

            } else if (ed.drag_mode == BezierEditorState::DragMode::Segment &&
                       ed.drag_idx >= 0 && ed.drag_idx < cur_n - 1) {
                const int s = ed.drag_idx;
                const float dmx = np.x - ed.seg_start_norm.x;
                const float dmy = np.y - ed.seg_start_norm.y;
                const float t = ed.seg_grab_t;
                const float w1 = (1.0f - t) * 1.45f;
                const float w2 = t * 1.45f;
                mseg.set_handle_with_constraint(s,     true,  ed.seg_init_odx + dmx * w1, ed.seg_init_ody + dmy * w1, io.KeyAlt);
                mseg.set_handle_with_constraint(s + 1, false, ed.seg_init_idx + dmx * w2, ed.seg_init_idy + dmy * w2, io.KeyAlt);
            }
        } else {
            ed.active_id = nullptr;
            ed.drag_mode = BezierEditorState::DragMode::None;
            ed.drag_idx = -1;
        }
    }

    // ------------------------------------------------------------------------
    // RENDER CURVE + GHOST BASE CURVE + PLAYHEAD
    // ------------------------------------------------------------------------
    constexpr int kSamples = 160;
    const float base_crv = mseg.curve.load(std::memory_order_relaxed);
    if (std::abs(eff_crv - base_crv) > 0.02f) {
        std::array<ImVec2, kSamples + 1> ghost{};
        for (int i = 0; i <= kSamples; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSamples);
            ghost[i] = to_scr(t, mseg.eval_at(t, base_crv));
        }
        dl->AddPolyline(ghost.data(), kSamples + 1, cad_col::kGhost, ImDrawFlags_None, 1.2f);
    }

    std::array<ImVec2, kSamples + 1> pts{};
    const float y_base = p1.y - pad;
    for (int i = 0; i <= kSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSamples);
        pts[i] = to_scr(t, mseg.eval_at(t, eff_crv));
    }
    for (int i = 1; i <= kSamples; ++i) {
        dl->AddQuadFilled(pts[i - 1], pts[i], ImVec2(pts[i].x, y_base), ImVec2(pts[i - 1].x, y_base), fill_col);
    }
    dl->AddPolyline(pts.data(), kSamples + 1, trace_col, ImDrawFlags_None, 2.0f);

    // Highlight hovered or actively bent segment!
    const int hl_seg = (ed.active_id == id && ed.drag_mode == BezierEditorState::DragMode::Segment) ? ed.drag_idx : hover_seg;
    if (hl_seg >= 0 && hl_seg < n - 1) {
        const float sx0 = mseg.px[hl_seg].load(std::memory_order_relaxed);
        const float sx3 = mseg.px[hl_seg + 1].load(std::memory_order_relaxed);
        constexpr int kSegPts = 40;
        std::array<ImVec2, kSegPts + 1> spts{};
        for (int k = 0; k <= kSegPts; ++k) {
            const float x = sx0 + (sx3 - sx0) * (static_cast<float>(k) / static_cast<float>(kSegPts));
            spts[k] = to_scr(x, mseg.eval_at(x, eff_crv));
        }
        dl->AddPolyline(spts.data(), kSegPts + 1,
                        (ed.drag_mode == BezierEditorState::DragMode::Segment) ? cad_col::kSignal : cad_col::kCobalt,
                        ImDrawFlags_None, 3.0f);
    }

    // Shift-snap orthogonal alignment hairlines
    if (show_axis_guide_h) {
        dl->AddLine(ImVec2(p0.x + pad, axis_guide_origin.y), ImVec2(p1.x - pad - 18.0f, axis_guide_origin.y),
                    IM_COL32(217, 91, 22, 130), 1.0f);
    }
    if (show_axis_guide_v) {
        dl->AddLine(ImVec2(axis_guide_origin.x, p0.y + pad), ImVec2(axis_guide_origin.x, p1.y - pad),
                    IM_COL32(217, 91, 22, 130), 1.0f);
    }

    // Live CAD playhead hairline + small vermilion marker
    const float live_ph = is_auto
        ? std::clamp(auto_ov->playhead_phase, 0.0f, 1.0f)
        : std::clamp(mseg.tel_phase.load(std::memory_order_relaxed), 0.0f, 1.0f);
    const float live_y = mseg.eval_at(live_ph, eff_crv);
    if (!is_auto || auto_ov->playhead_active) {
        const ImVec2 beam_top(p0.x + pad + live_ph * iw, p0.y + 3.0f);
        const ImVec2 beam_bot(beam_top.x, p1.y - 3.0f);
        dl->AddLine(beam_top, beam_bot, IM_COL32(217, 91, 22, 130), 1.2f);
        const ImVec2 dot = to_scr(live_ph, live_y);
        dl->AddRectFilled(ImVec2(dot.x - 3.0f, dot.y - 3.0f), ImVec2(dot.x + 3.0f, dot.y + 3.0f), cad_col::kSignal);
    }

    // ------------------------------------------------------------------------
    // RENDER FONTLAB BEZIER HANDLES (TANGENT ARMS + CONTROL KNOBS)
    // ------------------------------------------------------------------------
    const int cur_n = std::clamp(mseg.num_pts.load(std::memory_order_acquire), 2, kMaxMsegPoints);
    for (int i = 0; i < cur_n; ++i) {
        const ImVec2 anc = to_scr(mseg.px[i].load(std::memory_order_relaxed),
                                  mseg.py[i].load(std::memory_order_relaxed));
        const bool emph = (i == ed.selected_node || i == hover_anchor || i == hover_handle_node ||
                           (hl_seg >= 0 && (i == hl_seg || i == hl_seg + 1)));

        auto draw_handle = [&](bool is_out) {
            if ((!is_out && i == 0) || (is_out && i == cur_n - 1)) return;
            const ImVec2 hn = is_out ? get_out_handle_norm(i) : get_in_handle_norm(i);
            const ImVec2 hs = to_scr(hn.x, hn.y);
            if (std::hypot(hs.x - anc.x, hs.y - anc.y) < 4.5f) return;

            const bool is_h_drag = (ed.active_id == id && ed.drag_idx == i &&
                                    ((is_out && ed.drag_mode == BezierEditorState::DragMode::OutHandle) ||
                                     (!is_out && ed.drag_mode == BezierEditorState::DragMode::InHandle) ||
                                     ed.drag_mode == BezierEditorState::DragMode::PullHandles));
            const bool is_h_hov = (hover_handle_node == i && hover_handle_is_out == is_out);

            const ImU32 arm_col = (is_h_drag || is_h_hov) ? cad_col::kSignal
                                : emph ? IM_COL32(31, 97, 217, 195)
                                       : IM_COL32(138, 148, 166, 145);
            const float arm_th = (is_h_drag || is_h_hov) ? 1.6f : (emph ? 1.3f : 1.0f);
            dl->AddLine(anc, hs, arm_col, arm_th);

            const float kr = (is_h_drag || is_h_hov) ? 4.5f : (emph ? 3.8f : 2.8f);
            const ImU32 kfill = (is_h_drag || is_h_hov) ? cad_col::kSignal : IM_COL32(252, 253, 254, 255);
            dl->AddCircleFilled(hs, kr, kfill, 16);
            dl->AddCircle(hs, kr, arm_col, 16, 1.5f);

            if (is_h_drag) {
                const float dx = hn.x - mseg.px[i].load(std::memory_order_relaxed);
                const float dy = hn.y - mseg.py[i].load(std::memory_order_relaxed);
                const float deg = std::atan2(dy, dx) * (180.0f / 3.14159265f);
                char htxt[48];
                std::snprintf(htxt, sizeof(htxt), "d(%.2f, %+.2f) %.0f deg", dx, dy, deg);
                dl->AddText(ImVec2(hs.x + 8.0f, hs.y - 14.0f), cad_col::kInkDark, htxt);
            }
        };

        draw_handle(false);
        draw_handle(true);
    }

    // ------------------------------------------------------------------------
    // RENDER FONTLAB ANCHOR GLYPHS (Square=Corner, Circle=Smooth, Diamond=Sym)
    // ------------------------------------------------------------------------
    for (int i = 0; i < cur_n; ++i) {
        const float nx = mseg.px[i].load(std::memory_order_relaxed);
        const float ny = mseg.py[i].load(std::memory_order_relaxed);
        const ImVec2 sp = to_scr(nx, ny);
        const auto nt = static_cast<BezierNodeType>(mseg.node_type[i].load(std::memory_order_relaxed));
        const bool is_sel = (ed.selected_node == i);
        const bool is_drag = (ed.active_id == id && ed.drag_idx == i && ed.drag_mode == BezierEditorState::DragMode::Anchor);
        const bool is_hl = (hover_anchor == i || is_drag);
        const float r = is_hl ? 5.2f : (is_sel ? 4.6f : 4.0f);

        const ImU32 fill = is_drag ? cad_col::kSignal
                         : is_hl   ? trace_col
                                   : IM_COL32(252, 253, 254, 255);
        const ImU32 stroke = is_drag ? cad_col::kSignal : trace_col;
        draw_bezier_node_glyph(dl, sp, nt, r, fill, stroke, is_sel);

        if (is_drag) {
            char coord[64];
            if (is_auto) {
                const float st_pos = 1.0f + nx * static_cast<float>(auto_ov->num_steps);
                const std::string val_str = GrooveApp::format_auto_param_value(auto_ov->auto_param, ny);
                std::snprintf(coord, sizeof(coord), "(St %.1f, %s)%s",
                              st_pos, val_str.c_str(), (ed.grid_snap || io.KeyShift) ? " SNAP" : "");
            } else {
                std::snprintf(coord, sizeof(coord), "(%.2f, %.2f)%s", nx, ny, (ed.grid_snap || io.KeyShift) ? " SNAP" : "");
            }
            dl->AddText(ImVec2(sp.x + 9.0f, sp.y - 15.0f), cad_col::kInkDark, coord);
        }
    }

    char hud[144];
    if (is_auto) {
        const std::string live_val = GrooveApp::format_auto_param_value(auto_ov->auto_param, live_y);
        std::snprintf(hud, sizeof(hud), "P%d AUTO [%s]  |  %s  |  VAL %s  |  NODES %d%s",
                      auto_ov->pattern_idx + 1,
                      auto_ov->lane_enabled ? "ON" : "OFF - Drag to enable",
                      auto_ov->param_name ? auto_ov->param_name : "Param",
                      live_val.c_str(), cur_n,
                      auto_ov->has_parallel_mods ? "  |  + MODS ON TOP" : "");
        dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 4.0f),
                    auto_ov->lane_enabled ? cad_col::kSignal : cad_col::kAxisLabel, hud);
    } else {
        std::snprintf(hud, sizeof(hud), "NOTE ENV  |  LEN %.0f ms  |  TENSION %+.2f  |  NODES %d%s",
                      mseg.tel_eff_len_ms.load(std::memory_order_relaxed), eff_crv, cur_n,
                      mseg.loop.load(std::memory_order_relaxed) ? "  |  LOOP" : "");
        dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 4.0f), cad_col::kInkDark, hud);
    }
    dl->AddText(ImVec2(p0.x + 10.0f, p1.y - 15.0f), cad_col::kAxisLabel,
                "Drag nodes/handles/curves  |  Alt: pull/break handle  |  Shift: snap  |  Dbl-click: add/cycle  |  R-click: menu");
    return edited;
}

inline void draw_big_adsr_canvas(const char* id, float a_ms, float d_ms, float s_lvl, float r_ms,
                                 float live_lvl, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    const float pad = 16.0f;
    const float iw = w - pad * 2.0f - 22.0f;
    const float ih = height - pad * 2.0f;
    const float y_bot = p1.y - pad;

    draw_cad_paper_grid(dl, p0, p1, pad, false);

    const float wa = 0.14f + 0.16f * std::clamp(std::log10(std::max(1.0f, a_ms)) / 3.5f, 0.0f, 1.0f);
    const float wd = 0.18f + 0.22f * std::clamp(std::log10(std::max(4.0f, d_ms)) / 3.7f, 0.0f, 1.0f);
    const float ws = 0.24f;
    const float wr = 0.14f + 0.16f * std::clamp(std::log10(std::max(4.0f, r_ms)) / 3.7f, 0.0f, 1.0f);
    const float sum = wa + wd + ws + wr;

    const float x0 = p0.x + pad;
    const float xA = x0 + (wa / sum) * iw;
    const float xD = xA + (wd / sum) * iw;
    const float xS = xD + (ws / sum) * iw;
    const float xR = xS + (wr / sum) * iw;
    auto y_of = [&](float v) { return y_bot - std::clamp(v, 0.0f, 1.0f) * ih; };

    ImVec2 pts[5] = { {x0, y_of(0)}, {xA, y_of(1)}, {xD, y_of(s_lvl)}, {xS, y_of(s_lvl)}, {xR, y_of(0)} };
    for (int i = 1; i < 5; ++i) {
        dl->AddQuadFilled(pts[i - 1], pts[i], ImVec2(pts[i].x, y_bot), ImVec2(pts[i - 1].x, y_bot), cad_col::kCobaltFill);
    }
    dl->AddPolyline(pts, 5, cad_col::kCobalt, ImDrawFlags_None, 2.0f);
    for (int i = 0; i < 5; ++i) {
        dl->AddRectFilled(ImVec2(pts[i].x - 3.5f, pts[i].y - 3.5f), ImVec2(pts[i].x + 3.5f, pts[i].y + 3.5f),
                          IM_COL32(252, 253, 254, 255));
        dl->AddRect(ImVec2(pts[i].x - 3.5f, pts[i].y - 3.5f), ImVec2(pts[i].x + 3.5f, pts[i].y + 3.5f),
                    cad_col::kCobalt, 0.0f, 0, 1.5f);
    }

    const float bar_h = std::clamp(live_lvl, 0.0f, 1.0f) * ih;
    dl->AddRectFilled(ImVec2(p1.x - 14.0f, y_bot - bar_h), ImVec2(p1.x - 8.0f, y_bot), cad_col::kSignal, 1.0f);

    char hud[80];
    std::snprintf(hud, sizeof(hud), "A %.0f ms  |  D %.0f ms  |  S %.0f%%  |  R %.0f ms", a_ms, d_ms, s_lvl * 100.0f, r_ms);
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 4.0f), cad_col::kInkDark, hud);
}

inline void draw_big_lfo_canvas(const char* id, int wave, float morph, float phase, float eff_hz, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    const float pad = 16.0f;
    const float iw = w - pad * 2.0f - 18.0f;
    const float ih = height - pad * 2.0f;
    draw_cad_paper_grid(dl, p0, p1, pad, true);

    constexpr int kPts = 128;
    std::array<ImVec2, kPts + 1> pts{};
    for (int i = 0; i <= kPts; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kPts);
        const float v = eval_morph_lfo(wave, t, morph);
        pts[i] = ImVec2(p0.x + pad + t * iw, p1.y - pad - (0.5f * (v + 1.0f)) * ih);
    }
    dl->AddPolyline(pts.data(), kPts + 1, cad_col::kCobalt, ImDrawFlags_None, 2.0f);

    const float px = p0.x + pad + std::clamp(phase, 0.0f, 1.0f) * iw;
    const float pv = eval_morph_lfo(wave, phase, morph);
    const float py = p1.y - pad - (0.5f * (pv + 1.0f)) * ih;
    dl->AddLine(ImVec2(px, p0.y + 3), ImVec2(px, p1.y - 3), IM_COL32(217, 91, 22, 130), 1.2f);
    dl->AddRectFilled(ImVec2(px - 3.5f, py - 3.5f), ImVec2(px + 3.5f, py + 3.5f), cad_col::kSignal);

    char hud[64];
    std::snprintf(hud, sizeof(hud), "RATE %.2f Hz  |  MORPH %+.2f", eff_hz, morph);
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 4.0f), cad_col::kInkDark, hud);
}

inline void draw_cad_dual_scope(const char* id,
                                const std::array<float, LiquidOdeLpgInsert::kModScopeSize>& trace1, ImU32 col1,
                                const std::array<float, LiquidOdeLpgInsert::kModScopeSize>* trace2, ImU32 col2,
                                bool bipolar, const char* hud_text, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(220.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    const float pad = (height > 90.0f) ? 14.0f : 8.0f;
    const float iw = w - pad * 2.0f - ((height > 90.0f) ? 18.0f : 0.0f);
    const float ih = height - pad * 2.0f;
    draw_cad_paper_grid(dl, p0, p1, pad, bipolar);

    auto draw_trace = [&](const std::array<float, LiquidOdeLpgInsert::kModScopeSize>& tr, ImU32 col) {
        std::array<ImVec2, LiquidOdeLpgInsert::kModScopeSize> pts{};
        for (size_t i = 0; i < tr.size(); ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(tr.size() - 1);
            const float n = bipolar ? std::clamp(0.5f + tr[i] * 0.48f, 0.0f, 1.0f) : std::clamp(tr[i], 0.0f, 1.0f);
            pts[i] = ImVec2(p0.x + pad + t * iw, p1.y - pad - n * ih);
        }
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), col, ImDrawFlags_None, 1.8f);
    };

    if (trace2) draw_trace(*trace2, col2);
    draw_trace(trace1, col1);
    if (hud_text) dl->AddText(ImVec2(p0.x + 8.0f, p0.y + 3.0f), cad_col::kInkDark, hud_text);
}

inline ImU32 cad_mod_src_color(int src, uint8_t alpha = 210) noexcept {
    switch (src) {
        case 0: return IM_COL32(62, 108, 178, alpha);  // AMP ENV: Slate Blue
        case 1: return IM_COL32(31, 97, 217, alpha);   // ENV A: Blueprint Cobalt
        case 2: return IM_COL32(18, 138, 126, alpha);  // ENV B: CAD Teal
        case 3: return IM_COL32(198, 120, 18, alpha);  // CLOCK LFO: Technical Ochre
        case 4: return IM_COL32(126, 72, 184, alpha);  // TURING: Drafting Violet
        case 5: return IM_COL32(217, 91, 22, alpha);   // VACTROL: Vermilion
        default: return IM_COL32(62, 76, 98, alpha);
    }
}

// Renoise-style Overlapping Multi-Modulator CAD Plot:
// Renders every active modulator targeting `insp_dst` as overlapping translucent CAD layers
// with the bold combined output sum plotted directly over them!
inline void draw_cad_overlapping_mod_scope(const char* id, const LiquidOdeLpgInsert& dsp, int insp_dst,
                                           int selected_src, const char* hud_text, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(220.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    const float pad = 8.0f;
    const float iw = w - pad * 2.0f - 18.0f;
    const float ih = height - pad * 2.0f;
    draw_cad_paper_grid(dl, p0, p1, pad, true);

    const float y_mid = p0.y + pad + ih * 0.5f;
    auto to_y = [&](float val) -> float {
        const float n = std::clamp(0.5f + val * 0.45f, 0.0f, 1.0f);
        return p1.y - pad - n * ih;
    };

    // 1. Draw each active source contributing to `insp_dst` as overlapping translucent CAD curves
    std::array<float, LiquidOdeLpgInsert::kModScopeSize> src_hist{};
    std::array<ImVec2, LiquidOdeLpgInsert::kModScopeSize> pts{};
    for (size_t r = 0; r < kMaxModRoutes; ++r) {
        const auto& rt = dsp.route(r);
        if (!rt.active.load(std::memory_order_relaxed)) continue;
        if (rt.dest.load(std::memory_order_relaxed) != insp_dst) continue;
        const int s = rt.source.load(std::memory_order_relaxed);
        const float dep = rt.depth.load(std::memory_order_relaxed);
        dsp.copy_src_scope(s, src_hist);

        const bool is_sel = (s == selected_src);
        const ImU32 line_col = cad_mod_src_color(s, is_sel ? 235 : 160);
        const ImU32 wash_col = cad_mod_src_color(s, is_sel ? 38 : 20);
        for (size_t i = 0; i < src_hist.size(); ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(src_hist.size() - 1);
            pts[i] = ImVec2(p0.x + pad + t * iw, to_y(src_hist[i] * dep));
        }
        for (size_t i = 1; i < pts.size(); ++i) {
            dl->AddQuadFilled(pts[i - 1], pts[i], ImVec2(pts[i].x, y_mid), ImVec2(pts[i - 1].x, y_mid), wash_col);
        }
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), line_col, ImDrawFlags_None, is_sel ? 1.8f : 1.3f);
    }

    // 2. Draw bold combined output sum right on top of the overlapping layers
    std::array<float, LiquidOdeLpgInsert::kModScopeSize> res_hist{};
    dsp.copy_result_scope(res_hist);
    for (size_t i = 0; i < res_hist.size(); ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(res_hist.size() - 1);
        pts[i] = ImVec2(p0.x + pad + t * iw, to_y(res_hist[i]));
    }
    dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), cad_col::kInkDark, ImDrawFlags_None, 2.2f);

    if (hud_text) dl->AddText(ImVec2(p0.x + 8.0f, p0.y + 3.0f), cad_col::kInkDark, hud_text);
}

// ============================================================================
// RENOISE-STYLE PER-PATTERN AUTOMATION SUBVIEW (Runs in Parallel with Envelopes!)
// ============================================================================
inline void render_automation_subview(GrooveApp& app, GrooveChannel& ch, LiquidOdeLpgInsert& dsp) {
    const int pat_idx = std::clamp(app.active_pattern, 0, kNumAutoPatterns - 1);
    const int sel_ap  = std::clamp(app.selected_auto_param, 0, kNumAutoParams - 1);
    auto& lane = dsp.auto_lane(pat_idx, sel_ap);
    const bool lane_on = lane.enabled.load(std::memory_order_relaxed);
    const std::string ap_name = app.auto_param_display_name(app.selected_ch, sel_ap);

    // ========================================================================
    // COLUMN 1 (LEFT): PARAMETER LIST FOR ACTIVE PATTERN (Responsive Scaled!)
    // ========================================================================
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();
    const float stage_w = ImGui::GetContentRegionAvail().x;
    const float left_auto_w = std::clamp(app.sc(230.0f), 190.0f, stage_w * 0.26f);
    ImGui::BeginChild("##ColAutoParamList", ImVec2(left_auto_w, 0.0f), true);

    ImGui::TextDisabled("%s (%s)",
                        app.pattern_display_name(pat_idx, true, 12).c_str(),
                        app.channel_display_name(app.selected_ch, true, false, 12).c_str());
    if (!app.show_matrix) {
        ImGui::SameLine();
        if (ImGui::Button("Matrix", ImVec2(0.0f, sh))) { app.show_matrix = true; app.show_browser = false; }
    }
    ImGui::Separator();

    auto draw_param_row = [&](int ap) {
        const bool is_sel = (sel_ap == ap);
        const bool is_on = dsp.has_auto_in_pattern(pat_idx, ap);
        const bool wasm_missing = (ap >= 4 && ap <= 7) && (!ch.wasm_fx || (ap - 4) >= ch.wasm_fx->num_params());
        const float cur_norm = is_on
            ? (dsp.is_auto_param_live(ap) ? dsp.live_auto_param_val(ap) : dsp.auto_lane(pat_idx, ap).mseg.eval_bezier_raw(0.0f))
            : app.current_auto_param_norm(app.selected_ch, ap);
        const std::string val_txt = GrooveApp::format_auto_param_value(ap, cur_norm);
        const std::string nm = app.auto_param_display_name(app.selected_ch, ap);

        ImGui::PushID(400 + ap);
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (wasm_missing) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.58f, 0.64f, 0.85f));
        }

        char row_lbl[64];
        std::snprintf(row_lbl, sizeof(row_lbl), "%-13.13s %7s", nm.c_str(), val_txt.c_str());
        if (ImGui::Button(row_lbl, ImVec2(-1.0f, bh))) {
            app.selected_auto_param = ap;
        }
        if (is_sel) ImGui::PopStyleColor(2);
        else if (wasm_missing) ImGui::PopStyleColor();

        if (is_on) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(bp0.x + 1.0f, bp0.y + 2.0f),
                ImVec2(bp0.x + 5.0f, bp0.y + bh - 2.0f),
                is_sel ? IM_COL32(255, 255, 255, 235) : cad_col::kSignal, 1.0f);
        }
        ImGui::PopID();
    };

    ImGui::BeginChild("##AutoParamScroll", ImVec2(0.0f, 0.0f), false);
    ImGui::TextDisabled("ODE & DRIVE");
    for (int ap = 0; ap < 4; ++ap) draw_param_row(ap);
    ImGui::Spacing();
    ImGui::TextDisabled("SYNTH ENGINE%s", (ch.kind == ChannelKind::SynthVoice) ? "" : " (Sample Ch)");
    for (int ap = 17; ap < kNumAutoParams; ++ap) draw_param_row(ap);
    ImGui::Spacing();
    ImGui::TextDisabled("WASM FX%s", ch.wasm_fx ? "" : " (Empty)");
    for (int ap = 4; ap < 8; ++ap) draw_param_row(ap);
    ImGui::Spacing();
    ImGui::TextDisabled("TRACK STRIP");
    draw_param_row(8);
    draw_param_row(9);
    ImGui::Spacing();
    ImGui::TextDisabled("MODULATORS (CROSS-AUTO)");
    for (int ap = 10; ap < 17; ++ap) draw_param_row(ap);
    ImGui::EndChild();

    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // COLUMN 2 (CENTER): GIANT FONTLAB BEZIER PATTERN AUTOMATION CANVAS
    // ========================================================================
    const float right_w = std::clamp(app.sc(246.0f), 200.0f, stage_w * 0.27f);
    const float center_w = std::max(app.sc(290.0f), ImGui::GetContentRegionAvail().x - right_w - app.sc(8.0f));
    ImGui::BeginChild("##ColAutoCanvas", ImVec2(center_w, 0.0f), true);

    ImGui::Text("%s · %s · %s",
                app.channel_display_name(app.selected_ch, true, false, 16).c_str(),
                app.pattern_display_name(pat_idx, false, 16).c_str(),
                ap_name.c_str());
    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (lane_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(lane_on ? "AUTO: ON" : "AUTO: OFF", ImVec2(0.0f, sh))) {
        if (lane_on) {
            lane.enabled.store(false, std::memory_order_release);
        } else {
            app.enable_auto_lane_seeded(app.selected_ch, pat_idx, sel_ap);
        }
    }
    if (lane_on) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, app.sc(6.0f));
    if (ImGui::Button("Copy", ImVec2(0.0f, sh))) {
        app.auto_clipboard.copy_from(lane);
        app.auto_clipboard.enabled.store(true, std::memory_order_relaxed);
        app.auto_clipboard_has_data = true;
        app.status_banner = "Copied automation curve (" + ap_name + " P" + std::to_string(pat_idx + 1) + ")";
    }
    if (app.auto_clipboard_has_data) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("Paste", ImVec2(0.0f, sh))) {
            lane.copy_from(app.auto_clipboard);
            lane.enabled.store(true, std::memory_order_release);
            app.status_banner = "Pasted automation curve -> P" + std::to_string(pat_idx + 1);
        }
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("-> All Pats", ImVec2(0.0f, sh))) {
        for (int p = 0; p < app.num_patterns; ++p) {
            if (p != pat_idx) dsp.auto_lane(p, sel_ap).copy_from(lane);
        }
        app.status_banner = "Copied [" + ap_name + "] automation to all " + std::to_string(app.num_patterns) + " patterns";
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Clear", ImVec2(0.0f, sh))) {
        lane.clear(app.current_auto_param_norm(app.selected_ch, sel_ap));
    }
    ImGui::Separator();

    ImGui::TextDisabled("Shapes:");
    const char* a_presets[6] = {"Flat (Cur)", "Ramp Up", "Ramp Dn", "Arch", "4-Step", "Drop"};
    const float cur_base_n = app.current_auto_param_norm(app.selected_ch, sel_ap);
    for (int pr = 0; pr < 6; ++pr) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button(a_presets[pr], ImVec2(0.0f, sh))) {
            lane.mseg.load_auto_preset(pr, cur_base_n);
            lane.enabled.store(true, std::memory_order_release);
        }
    }

    const int mod_dst = auto_param_to_mod_dst(sel_ap);
    const bool has_par_mods = (mod_dst >= 0) && dsp.has_mod_for_dest(mod_dst);
    MsegCanvasOverlay ov{};
    ov.is_automation = true;
    ov.lane_enabled = lane.enabled.load(std::memory_order_relaxed);
    ov.pattern_idx = pat_idx;
    ov.num_steps = app.num_steps;
    ov.auto_param = sel_ap;
    ov.is_bipolar_axis = auto_param_is_bipolar(sel_ap);
    ov.playhead_active = app.is_playing && (dsp.auto_active_pattern() == pat_idx);
    ov.playhead_phase = dsp.auto_playhead_phase();
    ov.has_parallel_mods = has_par_mods;
    ov.step_ref = &ch.seq->effective_pattern(static_cast<size_t>(pat_idx));
    ov.param_name = ap_name.c_str();

    const ImU32 trace_col = ov.lane_enabled ? cad_col::kSignal : IM_COL32(148, 158, 174, 210);
    const ImU32 fill_col  = ov.lane_enabled ? IM_COL32(217, 91, 22, 24) : IM_COL32(148, 158, 174, 16);
    const float auto_h = std::max(220.0f, ImGui::GetContentRegionAvail().y - 54.0f);
    if (draw_interactive_mseg_canvas("##PatternAutoBezierCanvas", lane.mseg, trace_col, fill_col, auto_h, &ov)) {
        if (!lane.enabled.load(std::memory_order_relaxed)) {
            lane.enabled.store(true, std::memory_order_release);
        }
    }

    ImGui::Spacing();
    const std::string base_val = GrooveApp::format_auto_param_value(sel_ap, cur_base_n);
    ImGui::TextDisabled("Pattern P%d (%d/%d · %d Steps)  |  Static Knob: %s  |  Envelopes & LFOs run in parallel on top",
                        pat_idx + 1, app.time_sig_num, app.time_sig_den, app.num_steps, base_val.c_str());

    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // COLUMN 3 (RIGHT): ACTIVE LANES IN P1 + PARALLEL MODULATORS ON THIS KNOB
    // ========================================================================
    ImGui::BeginChild("##ColAutoRight", ImVec2(0.0f, 0.0f), true);

    ImGui::Text("ACTIVE IN P%d (CH%d)", pat_idx + 1, app.selected_ch + 1);
    ImGui::Separator();

    ImGui::BeginChild("##AutoActiveScroll", ImVec2(0.0f, -155.0f), false);
    int active_cnt = 0;
    for (int ap = 0; ap < kNumAutoParams; ++ap) {
        if (!dsp.has_auto_in_pattern(pat_idx, ap)) continue;
        ++active_cnt;
        ImGui::PushID(700 + ap);
        const bool is_sel = (sel_ap == ap);
        const std::string nm = app.auto_param_display_name(app.selected_ch, ap);
        if (ImGui::Selectable(nm.c_str(), is_sel, ImGuiSelectableFlags_None, ImVec2(ImGui::GetContentRegionAvail().x - 28.0f, 20.0f))) {
            app.selected_auto_param = ap;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("X")) {
            dsp.auto_lane(pat_idx, ap).clear(app.current_auto_param_norm(app.selected_ch, ap));
        }
        ImGui::PopID();
    }
    if (active_cnt == 0) {
        ImGui::TextDisabled("No automation in P%d yet.\nPick a parameter on the left and drag on the canvas!", pat_idx + 1);
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::TextDisabled("PARALLEL MODULATORS");
    ImGui::TextDisabled("on %s:", ap_name.c_str());
    int par_cnt = 0;
    if (mod_dst >= 0) {
        for (size_t i = 0; i < kMaxModRoutes; ++i) {
            const auto& rt = dsp.route(i);
            if (!rt.active.load(std::memory_order_relaxed)) continue;
            if (rt.dest.load(std::memory_order_relaxed) != mod_dst) continue;
            ++par_cnt;
            const int s = rt.source.load(std::memory_order_relaxed);
            const float dep = rt.depth.load(std::memory_order_relaxed);
            char mlbl[64];
            std::snprintf(mlbl, sizeof(mlbl), "%s (%+.0f%%) ->##pm%zu", mod_src_short(s), dep * 100.0f, i);
            if (ImGui::SmallButton(mlbl)) {
                app.selected_mod_src = s;
                app.inspected_mod_dst = mod_dst;
                app.mod_tab_submode = 0;
            }
        }
    }
    if (par_cnt == 0) {
        ImGui::TextDisabled("(none mapped)");
        if (mod_dst >= 0 && ImGui::SmallButton("+ Add Env/LFO Mod ->")) {
            app.inspected_mod_dst = mod_dst;
            app.mod_tab_submode = 0;
        }
    }

    ImGui::EndChild();
}

// ============================================================================
// MAIN 3-COLUMN CAD-LIGHT MODULATION & AUTOMATION WORKBENCH
// ============================================================================
inline void render_modulation_tab(GrooveApp& app) {
    auto& ch = app.channels[app.selected_ch];
    auto& dsp = *ch.ode_lpg;

    ImGui::BeginChild("##CadModTab", ImVec2(0, 0), true);

    // Unified Workbench Header: [ MODULATORS ] | [ AUTOMATION (P1) ] + CH1..CHN
    const float bh = app.btn_h();
    const float sh = app.sm_btn_h();
    const bool is_auto_tab = (app.mod_tab_submode == 1);
    if (!is_auto_tab) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("MODULATORS", ImVec2(0.0f, bh))) app.mod_tab_submode = 0;
    if (!is_auto_tab) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, app.sc(4.0f));
    const int cur_pat_auto_cnt = dsp.count_auto_in_pattern(app.active_pattern);
    const std::string pat_lbl = app.pattern_display_name(app.active_pattern, true, 14);
    char auto_btn_lbl[56];
    if (cur_pat_auto_cnt > 0) {
        std::snprintf(auto_btn_lbl, sizeof(auto_btn_lbl), "AUTOMATION %s (%d)", pat_lbl.c_str(), cur_pat_auto_cnt);
    } else {
        std::snprintf(auto_btn_lbl, sizeof(auto_btn_lbl), "AUTOMATION %s", pat_lbl.c_str());
    }
    if (is_auto_tab) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(auto_btn_lbl, ImVec2(0.0f, bh))) app.mod_tab_submode = 1;
    if (is_auto_tab) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, app.sc(10.0f));
    ImGui::TextDisabled("//");
    for (int c = 0; c < app.num_channels; ++c) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        const auto& pch = app.channels[c];
        const bool sel = (app.selected_ch == c);
        const ImVec2 cp0 = ImGui::GetCursorScreenPos();
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pch.accent_rgb[0], pch.accent_rgb[1], pch.accent_rgb[2], 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        const std::string clbl = app.channel_short_pill(c);
        ImGui::PushID(600 + c);
        if (ImGui::Button(clbl.c_str(), ImVec2(0.0f, sh))) { app.selected_ch = c; app.tracker_ch = c; }
        ImGui::PopID();
        if (sel) ImGui::PopStyleColor(2);
        const ImVec2 csz = ImGui::GetItemRectSize();
        if (!sel) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(cp0.x + 2.0f, cp0.y + csz.y - 3.0f),
                ImVec2(cp0.x + csz.x - 2.0f, cp0.y + csz.y),
                ImGui::ColorConvertFloat4ToU32(ImVec4(pch.accent_rgb[0], pch.accent_rgb[1], pch.accent_rgb[2], 0.85f)), 1.0f);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", app.channel_display_name(c, true, true).c_str());
        if (app.channels[c].ode_lpg->count_auto_in_pattern(app.active_pattern) > 0) {
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(cp0.x + csz.x - 3.5f, cp0.y + 3.5f), 2.5f,
                sel ? IM_COL32(255, 255, 255, 235) : cad_col::kSignal);
        }
    }
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::TextDisabled(is_auto_tab
        ? "Per-Pattern Bezier Curves (P1..P32) — runs in parallel with ENV A/B & LFO"
        : "Voice Envelopes, LFO, Chaos & Vactrol — Right-Click any knob to cross-wire");
    ImGui::Separator();

    if (is_auto_tab) {
        render_automation_subview(app, ch, dsp);
        ImGui::EndChild();
        return;
    }

    const int sel_src = std::clamp(app.selected_mod_src, 0, kNumModSources - 1);

    // ========================================================================
    // COLUMN 1 (LEFT): CALM MONOCHROME MODULATOR LIST (Responsive Scaled!)
    // ========================================================================
    const float mod_stage_w = ImGui::GetContentRegionAvail().x;
    const float mod_left_w = std::clamp(app.sc(212.0f), 175.0f, mod_stage_w * 0.25f);
    ImGui::BeginChild("##ColModList", ImVec2(mod_left_w, 0.0f), true);
    ImGui::TextDisabled("MODULATORS");
    ImGui::Separator();

    const float mod_card_h = app.sc(38.0f);
    for (int s = 0; s < kNumModSources; ++s) {
        const bool is_sel = (sel_src == s);
        const int n_mapped = dsp.count_routes_for_src(s);
        const float live_v = std::clamp(std::abs(dsp.mod_src_telemetry(s)), 0.0f, 1.0f);

        ImGui::PushID(s);
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char lbl[64];
        if (s == 0) {
            std::snprintf(lbl, sizeof(lbl), "AMP ENV [%s]", ch.seq->is_amp_env_enabled() ? "ON" : "OFF");
        } else if (n_mapped > 0) {
            std::snprintf(lbl, sizeof(lbl), "%s  (%d)", mod_src_name(s), n_mapped);
        } else {
            std::snprintf(lbl, sizeof(lbl), "%s", mod_src_name(s));
        }
        if (ImGui::Button(lbl, ImVec2(-1.0f, mod_card_h))) {
            app.selected_mod_src = s;
            for (size_t ri = 0; ri < kMaxModRoutes; ++ri) {
                if (dsp.route(ri).active.load(std::memory_order_relaxed) &&
                    dsp.route(ri).source.load(std::memory_order_relaxed) == s) {
                    app.inspected_mod_dst = dsp.route(ri).dest.load(std::memory_order_relaxed);
                    break;
                }
            }
        }
        if (is_sel) ImGui::PopStyleColor(2);

        // Minimal 2px live technical activity line
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float bw = ImGui::GetItemRectSize().x;
        const ImU32 bar_col = is_sel ? IM_COL32(255, 255, 255, 210) : cad_col::kSignal;
        dl->AddRectFilled(ImVec2(bp0.x + 2.0f, bp0.y + mod_card_h - 3.0f),
                          ImVec2(bp0.x + 2.0f + (bw - 4.0f) * live_v, bp0.y + mod_card_h - 1.0f), bar_col, 0.0f);
        ImGui::PopID();
        ImGui::Spacing();
    }

    ImGui::Separator();
    ImGui::TextWrapped("Right-click any knob in the Inspector or Synth tab to cross-wire.");
    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // COLUMN 2 (CENTER): COMBINED RESULT PLOT + GIANT CAD ENVELOPE / LFO PLOT
    // ========================================================================
    const float right_w = std::clamp(app.sc(256.0f), 210.0f, mod_stage_w * 0.28f);
    const float center_w = std::max(app.sc(290.0f), ImGui::GetContentRegionAvail().x - right_w - app.sc(8.0f));
    ImGui::BeginChild("##ColBigCanvas", ImVec2(center_w, 0.0f), true);

    // Compact CAD Combined Result Strip
    const int insp_dst = std::clamp(app.inspected_mod_dst, 0, kNumModDests - 1);
    dsp.set_inspected_dest(insp_dst);

    const std::string insp_lbl = app.channel_dst_label(app.selected_ch, insp_dst);
    ImGui::TextDisabled("COMBINED ->");
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::Text("%s:", insp_lbl.c_str());

    const int insp_ap = mod_dst_to_auto_param(insp_dst);
    if (insp_ap >= 0 && dsp.has_auto_in_pattern(app.active_pattern, insp_ap)) {
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        char auto_chip[32];
        std::snprintf(auto_chip, sizeof(auto_chip), "P%d AUTO +", app.active_pattern + 1);
        if (ImGui::SmallButton(auto_chip)) {
            app.selected_auto_param = insp_ap;
            app.mod_tab_submode = 1;
        }
        ImGui::PopStyleColor(2);
    }

    int chain_n = 0;
    for (size_t i = 0; i < kMaxModRoutes; ++i) {
        const auto& rt = dsp.route(i);
        if (!rt.active.load(std::memory_order_relaxed)) continue;
        if (rt.dest.load(std::memory_order_relaxed) != insp_dst) continue;
        const int s = rt.source.load(std::memory_order_relaxed);
        const int op = rt.op.load(std::memory_order_relaxed);
        const float dep = rt.depth.load(std::memory_order_relaxed);
        ImGui::SameLine(0.0f, 4.0f);
        if (chain_n > 0) {
            ImGui::TextDisabled("%s", (op == 1) ? "x" : "+");
            ImGui::SameLine(0.0f, 4.0f);
        }
        char chip[40];
        std::snprintf(chip, sizeof(chip), "%s %+.0f%%##ch%zu", mod_src_short(s), dep * 100.0f, i);
        const bool is_cur_chip = (s == sel_src);
        const ImVec4 scol = ImGui::ColorConvertU32ToFloat4(cad_mod_src_color(s, 235));
        if (is_cur_chip) {
            ImGui::PushStyleColor(ImGuiCol_Button, scol);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else {
            ImGui::PushStyleColor(ImGuiCol_Border, scol);
            ImGui::PushStyleColor(ImGuiCol_Text, scol);
        }
        if (ImGui::SmallButton(chip)) app.selected_mod_src = s;
        ImGui::PopStyleColor(2);
        ++chain_n;
    }

    char res_hud[112];
    if (insp_dst == 0) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  OUT %.0f Hz (base %.0f Hz)", dsp.eff_cutoff_hz(), dsp.cutoff_hz());
    else if (insp_dst == 5) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  ENV A Len: %.0f ms", dsp.env_a().tel_eff_len_ms.load(std::memory_order_relaxed));
    else if (insp_dst == 6) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  ENV A Curve: %+.2f", dsp.env_a().tel_eff_curve.load(std::memory_order_relaxed));
    else if (insp_dst == 7) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  ENV B Len: %.0f ms", dsp.env_b().tel_eff_len_ms.load(std::memory_order_relaxed));
    else if (insp_dst == 8) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  ENV B Curve: %+.2f", dsp.env_b().tel_eff_curve.load(std::memory_order_relaxed));
    else if (insp_dst == 9) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  LFO Rate: %.2f Hz", dsp.eff_lfo_hz());
    else if (insp_dst == 10) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  LFO Morph: %+.2f", dsp.eff_lfo_morph());
    else if (insp_dst == 11) std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  Chaos Slew: %.0f ms", dsp.eff_chaos_slew_ms());
    else if (insp_dst >= 12 && insp_dst <= 15 && ch.wasm_fx && (insp_dst - 12) < ch.wasm_fx->num_params()) {
        const int wp = insp_dst - 12;
        std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  %s: %.0f%% (base %.0f%%)",
                      ch.wasm_fx->param_label(wp).c_str(),
                      ch.wasm_fx->eff_parameter(wp) * 100.0f,
                      ch.wasm_fx->get_parameter(static_cast<uint32_t>(wp)) * 100.0f);
    } else if (insp_dst >= 16 && insp_dst <= 19 && ch.synth) {
        const int sp = insp_dst - 16;
        std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  %s: %.0f%% (base %.0f%%)",
                      ch.synth->synth_mod_param_label(sp).c_str(),
                      ch.synth->eff_param(sp) * 100.0f,
                      ch.synth->synth_mod_param_base(sp) * 100.0f);
    } else if (insp_dst >= kSfzFxModBase && insp_dst < kSfzFxModBase + kNumSfzFxChains * kSfzFxModStride && ch.synth) {
        const int rel = insp_dst - kSfzFxModBase;
        const int ci = rel / kSfzFxModStride;
        const int ps = rel % kSfzFxModStride;
        const auto& chn = ch.synth->sfz_chain(ci);
        if (ps == 0) {
            std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  %s: %.0f Hz (base %.0f Hz)",
                          insp_lbl.c_str(), chn.tel_eff_cutoff.load(std::memory_order_relaxed),
                          chn.cutoff_hz.load(std::memory_order_relaxed));
        } else if (ps == 1) {
            std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  %s: %.0f%% (base %.0f%%)",
                          insp_lbl.c_str(), chn.tel_eff_drive.load(std::memory_order_relaxed) * 100.0f,
                          chn.drive.load(std::memory_order_relaxed) * 100.0f);
        } else if (ps == 2) {
            std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  %s: %.0f%% (base %.0f%%)",
                          insp_lbl.c_str(), chn.tel_eff_gain.load(std::memory_order_relaxed) * 100.0f,
                          chn.gain.load(std::memory_order_relaxed) * 100.0f);
        } else if (chn.wasm_fx && (ps - 3) < chn.wasm_fx->num_params()) {
            const int wp = ps - 3;
            const float bv = chn.wasm_fx->get_parameter(static_cast<uint32_t>(wp));
            const float ev = std::clamp(bv + dsp.sfz_fx_mod_offset(ci, ps), 0.0f, 1.0f);
            std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  |  %s: %.0f%% (base %.0f%%)",
                          insp_lbl.c_str(), ev * 100.0f, bv * 100.0f);
        } else {
            std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  ->  %s", insp_lbl.c_str());
        }
    } else std::snprintf(res_hud, sizeof(res_hud), "OVERLAP SUM (Ink)  ->  %s", insp_lbl.c_str());
    draw_cad_overlapping_mod_scope("##CombinedResScope", dsp, insp_dst, sel_src, res_hud, 84.0f);

    ImGui::Spacing();
    ImGui::Text("%s  //  CURVE PLOT", mod_src_name(sel_src));
    ImGui::Separator();

    const float canvas_h = std::max(180.0f, ImGui::GetContentRegionAvail().y - 140.0f);

    if (sel_src == static_cast<int>(ModSrc::AmpEnv)) {
        bool e1_on = ch.seq->is_amp_env_enabled();
        if (ImGui::Checkbox("Enable Amp ADSR (Off = Sample One-Shot)", &e1_on)) {
            ch.seq->set_amp_env_enabled(e1_on);
        }
        float a = ch.seq->env_attack_ms(), d = ch.seq->env_decay_ms();
        float s = ch.seq->env_sustain(),   r = ch.seq->env_release_ms();
        draw_big_adsr_canvas("##BigAmpAdsr", a, d, s, r, ch.seq->amp_env_level(), canvas_h);
        bool chg = false;
        ImGui::SetNextItemWidth(center_w * 0.42f); chg |= ImGui::SliderFloat("Attack",  &a, 0.0f, 1500.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-60.0f);           chg |= ImGui::SliderFloat("Decay",   &d, 5.0f, 2000.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        float s_pct = s * 100.0f;
        ImGui::SetNextItemWidth(center_w * 0.42f);
        if (ImGui::SliderFloat("Sustain", &s_pct, 0.0f, 100.0f, "%.0f%%")) { s = s_pct * 0.01f; chg = true; }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-60.0f);           chg |= ImGui::SliderFloat("Release", &r, 5.0f, 2500.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        if (chg) ch.seq->set_amp_adsr(a, d, s, r);

    } else if (sel_src == static_cast<int>(ModSrc::EnvA) || sel_src == static_cast<int>(ModSrc::EnvB)) {
        const bool is_a = (sel_src == static_cast<int>(ModSrc::EnvA));
        MsegData& mseg = is_a ? dsp.env_a() : dsp.env_b();
        const ImU32 col = is_a ? cad_col::kCobalt : cad_col::kSlate;
        const ImU32 fill = is_a ? cad_col::kCobaltFill : cad_col::kSlateFill;
        const int dst_len = static_cast<int>(is_a ? ModDst::EnvALength : ModDst::EnvBLength);
        const int dst_crv = static_cast<int>(is_a ? ModDst::EnvACurve  : ModDst::EnvBCurve);

        ImGui::TextDisabled("Presets:");
        const char* pnames[6] = {"Pluck", "2-Peak", "Steps", "Build-Up", "Wobble", "Ramp"};
        for (int p = 0; p < 6; ++p) {
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton(pnames[p])) mseg.load_preset(p);
        }

        draw_interactive_mseg_canvas(is_a ? "##MsegCanvasA" : "##MsegCanvasB", mseg, col, fill, std::max(165.0f, canvas_h - 24.0f));

        bool sync = mseg.sync.load(std::memory_order_relaxed);
        bool loop = mseg.loop.load(std::memory_order_relaxed);
        bool bip  = mseg.bipolar.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Clock Sync", &sync)) mseg.sync.store(sync, std::memory_order_relaxed);
        ImGui::SameLine();
        if (ImGui::Checkbox("Loop / Cycle", &loop)) mseg.loop.store(loop, std::memory_order_relaxed);
        ImGui::SameLine();
        if (ImGui::Checkbox("Bipolar", &bip)) mseg.bipolar.store(bip, std::memory_order_relaxed);
        if (app.is_sfz_channel(app.selected_ch) && ch.synth) {
            ImGui::SameLine(0.0f, app.sc(10.0f));
            int tbus = is_a ? dsp.env_a_trig_bus() : dsp.env_b_trig_bus();
            int combo_idx = std::clamp(tbus + 1, 0, 5); // 0=Any, 1=Main, 2..5=FX 1..4
            std::string items[6] = {
                "Any Hit", "Main (Dry)",
                std::string(ch.synth->sfz_chain(0).name),
                std::string(ch.synth->sfz_chain(1).name),
                std::string(ch.synth->sfz_chain(2).name),
                std::string(ch.synth->sfz_chain(3).name)
            };
            const char* c_items[6] = {
                items[0].c_str(), items[1].c_str(), items[2].c_str(),
                items[3].c_str(), items[4].c_str(), items[5].c_str()
            };
            ImGui::SetNextItemWidth(app.sc(108.0f));
            if (ImGui::Combo(is_a ? "Trig##ea_trig" : "Trig##eb_trig", &combo_idx, c_items, 6)) {
                if (is_a) dsp.set_env_a_trig_bus(combo_idx - 1);
                else      dsp.set_env_b_trig_bus(combo_idx - 1);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("SFZ Envelope Trigger Source:\n• Any Hit: fires on any note/drum on this track\n• FX 1..4: fires ONLY when a sample routed to that chain hits (e.g. Kick won't retrigger Snare's ENV!)");
            }
        }

        if (sync) {
            int div = std::clamp(mseg.sync_div_idx.load(std::memory_order_relaxed), 0, kNumSyncDivs - 1);
            ImGui::SetNextItemWidth(center_w * 0.40f);
            if (ImGui::Combo("Length", &div, kSyncDivLabels, kNumSyncDivs)) {
                mseg.sync_div_idx.store(div, std::memory_order_relaxed);
            }
            const float bn = static_cast<float>(div) / static_cast<float>(kNumSyncDivs - 1);
            const float en = std::clamp(std::log(std::max(10.0f, mseg.tel_eff_len_ms.load(std::memory_order_relaxed)) / 10.0f) / std::log(1600.0f), 0.0f, 1.0f);
            attach_cross_mod_overlay(app, dsp, dst_len, bn, en, "##cm_mseg_len");
        } else {
            float len = mseg.length_ms.load(std::memory_order_relaxed);
            ImGui::SetNextItemWidth(center_w * 0.40f);
            if (ImGui::SliderFloat("Length", &len, 15.0f, 5000.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic)) {
                mseg.length_ms.store(len, std::memory_order_relaxed);
            }
            const float bn = std::log(std::max(15.0f, len) / 15.0f) / std::log(5000.0f / 15.0f);
            const float en = std::log(std::max(15.0f, mseg.tel_eff_len_ms.load(std::memory_order_relaxed)) / 15.0f) / std::log(5000.0f / 15.0f);
            attach_cross_mod_overlay(app, dsp, dst_len, bn, en, "##cm_mseg_len");
        }

        ImGui::SameLine(0.0f, 14.0f);
        float crv = mseg.curve.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-58.0f);
        if (ImGui::SliderFloat("Curve", &crv, -1.0f, 1.0f, "%+.2f")) mseg.curve.store(crv, std::memory_order_relaxed);
        attach_cross_mod_overlay(app, dsp, dst_crv, 0.5f * (crv + 1.0f),
                                 0.5f * (mseg.tel_eff_curve.load(std::memory_order_relaxed) + 1.0f), "##cm_mseg_crv");

    } else if (sel_src == static_cast<int>(ModSrc::ClockLfo)) {
        int wf = dsp.lfo_wave(), div = dsp.lfo_div_idx();
        float hz = dsp.lfo_rate_hz(), morph = dsp.lfo_morph();
        bool sync = dsp.lfo_sync(), bip = dsp.lfo_bipolar(), rst = dsp.lfo_key_reset();

        draw_big_lfo_canvas("##BigLfoCanvas", wf, dsp.eff_lfo_morph(), dsp.lfo_phase_telemetry(), dsp.eff_lfo_hz(), canvas_h);

        static const char* l_waves[4] = {"Morph Sine", "Var Tri/Saw", "PWM Square", "Sharkfin"};
        bool chg = false;
        ImGui::SetNextItemWidth(145.0f); chg |= ImGui::Combo("Wave", &wf, l_waves, 4);
        ImGui::SameLine(); chg |= ImGui::Checkbox("Sync", &sync);
        ImGui::SameLine(); chg |= ImGui::Checkbox("Bip", &bip);
        ImGui::SameLine(); chg |= ImGui::Checkbox("Reset", &rst);

        if (sync) {
            ImGui::SetNextItemWidth(center_w * 0.40f);
            chg |= ImGui::Combo("Div", &div, kSyncDivLabels, kNumSyncDivs);
            attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::LfoRate),
                                     static_cast<float>(div) / static_cast<float>(kNumSyncDivs - 1),
                                     std::clamp(std::log(std::max(0.05f, dsp.eff_lfo_hz()) / 0.05f) / std::log(500.0f), 0.0f, 1.0f),
                                     "##cm_lfo_rate");
        } else {
            ImGui::SetNextItemWidth(center_w * 0.40f);
            chg |= ImGui::SliderFloat("Rate", &hz, 0.05f, 25.0f, "%.2f Hz", ImGuiSliderFlags_Logarithmic);
            attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::LfoRate),
                                     std::log(hz / 0.05f) / std::log(500.0f),
                                     std::log(std::max(0.05f, dsp.eff_lfo_hz()) / 0.05f) / std::log(500.0f),
                                     "##cm_lfo_rate");
        }
        ImGui::SameLine(0.0f, 14.0f);
        ImGui::SetNextItemWidth(-58.0f);
        chg |= ImGui::SliderFloat("Morph", &morph, -1.0f, 1.0f, "%+.2f");
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::LfoMorph),
                                 0.5f * (morph + 1.0f), 0.5f * (dsp.eff_lfo_morph() + 1.0f), "##cm_lfo_morph");
        if (chg) dsp.set_lfo1(wf, hz, sync, div, morph, bip, rst);

    } else if (sel_src == static_cast<int>(ModSrc::Turing)) {
        std::array<float, LiquidOdeLpgInsert::kModScopeSize> c_hist{};
        dsp.copy_chaos_scope(c_hist);
        char chud[64];
        std::snprintf(chud, sizeof(chud), "TURING REGISTER + SLEW (%.0f ms)", dsp.eff_chaos_slew_ms());
        draw_cad_dual_scope("##BigChaosScope", c_hist, cad_col::kCobalt, nullptr, 0,
                            dsp.chaos_bipolar(), chud, canvas_h * 0.54f);

        const int cur_st = dsp.turing_active_step();
        const float bar_w = std::max(22.0f, (ImGui::GetContentRegionAvail().x - 36.0f) / 8.0f);
        for (int i = 0; i < 8; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 4.0f);
            ImGui::PushID(i);
            float v = dsp.turing_step(i);
            if (i == cur_st) ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.85f, 0.36f, 0.09f, 1.0f));
            if (ImGui::VSliderFloat("##ts", ImVec2(bar_w, canvas_h * 0.38f), &v, -1.0f, 1.0f, "")) {
                dsp.set_turing_step(i, v);
            }
            if (i == cur_st) ImGui::PopStyleColor();
            ImGui::PopID();
        }

        int cdiv = dsp.chaos_div_idx();
        float lk = dsp.chaos_lock(), sl = dsp.chaos_slew_ms();
        bool bip = dsp.chaos_bipolar();
        bool chg = false;
        ImGui::SetNextItemWidth(86.0f);  chg |= ImGui::Combo("Div", &cdiv, kSyncDivLabels, kNumSyncDivs);
        ImGui::SameLine();
        float lk_pct = lk * 100.0f;
        ImGui::SetNextItemWidth(100.0f);
        if (ImGui::SliderFloat("Lock", &lk_pct, 0.0f, 100.0f, "%.0f%%")) { lk = lk_pct * 0.01f; chg = true; }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(105.0f); chg |= ImGui::SliderFloat("Slew", &sl, 0.0f, 400.0f, "%.0f ms");
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::ChaosSlew),
                                 sl / 400.0f, std::clamp(dsp.eff_chaos_slew_ms() / 400.0f, 0.0f, 1.0f), "##cm_chaos_slew");
        ImGui::SameLine(); chg |= ImGui::Checkbox("Bip", &bip);
        ImGui::SameLine(); if (ImGui::SmallButton("Rnd")) dsp.randomize_turing();
        if (chg) dsp.set_chaos(cdiv, lk, sl, bip);

    } else {
        std::array<float, LiquidOdeLpgInsert::kModScopeSize> vc{}, vt{};
        dsp.copy_vactrol_scopes(vc, vt);
        char vhud[96];
        std::snprintf(vhud, sizeof(vhud), "BUCHLA 292  |  CdS %.2f (Cobalt)  |  Trap Q(t) %.2f (Vermilion)",
                      dsp.vactrol_conductance(), dsp.vactrol_trap_charge());
        draw_cad_dual_scope("##BigVactScope", vc, cad_col::kCobalt, &vt, cad_col::kSignal, false, vhud, canvas_h);
        if (dsp.mode() != 4) {
            ImGui::TextDisabled("Set CH%d filter to [LPG] in the Inspector to excite the Buchla 292 cell.", app.selected_ch + 1);
            ImGui::SameLine();
            if (ImGui::SmallButton("Enable LPG")) dsp.set_mode(4);
        } else {
            ImGui::TextDisabled("Physical CdS optical cell active — map to any parameter on the right.");
        }
    }

    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // COLUMN 3 (RIGHT): MAPPED PARAMETERS FOR THIS MODULATOR
    // ========================================================================
    ImGui::BeginChild("##ColMappedParams", ImVec2(0.0f, 0.0f), true);

    auto dst_display_name = [&](int d) -> std::string {
        if (d >= 12 && d <= 15 && ch.wasm_fx && (d - 12) < ch.wasm_fx->num_params()) {
            return "WASM: " + ch.wasm_fx->param_label(d - 12);
        }
        if (d >= 16 && d <= 19 && ch.synth) {
            return "Synth: " + ch.synth->synth_mod_param_label(d - 16);
        }
        if (d >= kSfzFxModBase && d < kSfzFxModBase + kNumSfzFxChains * kSfzFxModStride && ch.synth) {
            return ch.synth->sfz_fx_mod_param_label(d);
        }
        return mod_dst_name(d);
    };

    ImGui::Text("MAPPED (%s)", mod_src_short(sel_src));
    ImGui::SameLine();
    if (ImGui::Button("+ Map", ImVec2(0.0f, sh))) ImGui::OpenPopup("##AddMapPopup");
    if (ImGui::BeginPopup("##AddMapPopup")) {
        ImGui::TextDisabled("FX Targets:");
        for (int d = 0; d < 5; ++d) {
            if (ImGui::MenuItem(mod_dst_name(d))) {
                dsp.bind_quick_route(sel_src, d, 0.50f);
                app.inspected_mod_dst = d;
            }
        }
        ImGui::Separator();
        ImGui::TextDisabled("Synth Engine:");
        for (int d = 16; d < 20; ++d) {
            const std::string lbl = dst_display_name(d);
            if (ImGui::MenuItem(lbl.c_str())) {
                dsp.bind_quick_route(sel_src, d, 0.45f);
                app.inspected_mod_dst = d;
            }
        }
        ImGui::Separator();
        ImGui::TextDisabled("WASM FX Plugin Slot:");
        for (int d = 12; d < 16; ++d) {
            const std::string lbl = dst_display_name(d);
            if (ImGui::MenuItem(lbl.c_str())) {
                dsp.bind_quick_route(sel_src, d, 0.45f);
                app.inspected_mod_dst = d;
            }
        }
        ImGui::Separator();
        if (app.is_sfz_channel(app.selected_ch) && ch.synth) {
            if (ImGui::BeginMenu("SFZ FX Chains (1..4)")) {
                for (int ci = 0; ci < kNumSfzFxChains; ++ci) {
                    const auto& chn = ch.synth->sfz_chain(ci);
                    char mhdr[48];
                    std::snprintf(mhdr, sizeof(mhdr), "FX %d (%s)##sfzfxm%d", ci + 1, chn.name, ci);
                    if (ImGui::BeginMenu(mhdr)) {
                        for (int ps = 0; ps < kSfzFxModStride; ++ps) {
                            const int d = sfz_fx_mod_dst(ci, ps);
                            const std::string lbl = dst_display_name(d);
                            if (ImGui::MenuItem(lbl.c_str())) {
                                dsp.bind_quick_route(sel_src, d, 0.45f);
                                app.inspected_mod_dst = d;
                            }
                        }
                        ImGui::EndMenu();
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
        }
        ImGui::TextDisabled("Cross-Mod (Env / LFO / Chaos):");
        for (int d = 5; d < 12; ++d) {
            if (ImGui::MenuItem(mod_dst_name(d))) {
                dsp.bind_quick_route(sel_src, d, 0.55f);
                app.inspected_mod_dst = d;
            }
        }
        ImGui::EndPopup();
    }
    ImGui::Separator();

    ImGui::BeginChild("##MappedListScroll", ImVec2(0.0f, -86.0f), false);
    int mapped_count = 0;
    for (size_t i = 0; i < kMaxModRoutes; ++i) {
        auto& rt = dsp.route(i);
        if (!rt.active.load(std::memory_order_relaxed)) continue;
        if (rt.source.load(std::memory_order_relaxed) != sel_src) continue;
        ++mapped_count;

        const int d = rt.dest.load(std::memory_order_relaxed);
        float dep = rt.depth.load(std::memory_order_relaxed);
        int op = rt.op.load(std::memory_order_relaxed);
        const bool is_insp = (app.inspected_mod_dst == d);

        ImGui::PushID(static_cast<int>(i));
        if (is_insp) ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.12f, 0.38f, 0.85f, 0.95f));
        ImGui::BeginChild("##MapCard", ImVec2(0.0f, app.sc(64.0f)), true);
        const std::string d_lbl = dst_display_name(d);
        if (ImGui::Selectable(d_lbl.c_str(), is_insp, ImGuiSelectableFlags_None, ImVec2(ImGui::GetContentRegionAvail().x - app.sc(76.0f), sh))) {
            app.inspected_mod_dst = d;
        }
        ImGui::SameLine();
        if (ImGui::Button(op == 0 ? "ADD" : "MUL*", ImVec2(0.0f, sh))) {
            rt.op.store(op == 0 ? 1 : 0, std::memory_order_relaxed);
            app.inspected_mod_dst = d;
        }
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("X", ImVec2(app.sc(24.0f), sh))) rt.active.store(false, std::memory_order_relaxed);

        float dep_pct = dep * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##dep", &dep_pct, -100.0f, 100.0f, "%+.0f%%")) {
            rt.depth.store(dep_pct * 0.01f, std::memory_order_relaxed);
            app.inspected_mod_dst = d;
        }
        ImGui::EndChild();
        if (is_insp) ImGui::PopStyleColor();
        ImGui::PopID();
    }
    if (mapped_count == 0) {
        ImGui::TextDisabled("No targets mapped yet.\nClick [+ Map] or Right-Click any slider.");
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::TextDisabled("INCOMING:");
    int inc_count = 0;
    for (size_t i = 0; i < kMaxModRoutes; ++i) {
        const auto& rt = dsp.route(i);
        if (!rt.active.load(std::memory_order_relaxed)) continue;
        const int d = rt.dest.load(std::memory_order_relaxed);
        const bool targets_me =
            (sel_src == static_cast<int>(ModSrc::EnvA) && (d == 5 || d == 6)) ||
            (sel_src == static_cast<int>(ModSrc::EnvB) && (d == 7 || d == 8)) ||
            (sel_src == static_cast<int>(ModSrc::ClockLfo) && (d == 9 || d == 10)) ||
            (sel_src == static_cast<int>(ModSrc::Turing) && (d == 11));
        if (!targets_me) continue;
        ++inc_count;
        const int src = rt.source.load(std::memory_order_relaxed);
        char inc_lbl[72];
        std::snprintf(inc_lbl, sizeof(inc_lbl), "<- %s (%+.0f%%)##im%zu", mod_src_short(src), rt.depth.load(std::memory_order_relaxed) * 100.0f, i);
        if (ImGui::SmallButton(inc_lbl)) {
            app.selected_mod_src = src;
            app.inspected_mod_dst = d;
        }
    }
    // Mirror Pattern Automation curves driving this Modulator's own parameters!
    const int auto_checks[2] = {
        (sel_src == static_cast<int>(ModSrc::EnvA)) ? 10 :
        (sel_src == static_cast<int>(ModSrc::EnvB)) ? 12 :
        (sel_src == static_cast<int>(ModSrc::ClockLfo)) ? 14 :
        (sel_src == static_cast<int>(ModSrc::Turing)) ? 16 : -1,
        (sel_src == static_cast<int>(ModSrc::EnvA)) ? 11 :
        (sel_src == static_cast<int>(ModSrc::EnvB)) ? 13 :
        (sel_src == static_cast<int>(ModSrc::ClockLfo)) ? 15 : -1
    };
    for (int ap : auto_checks) {
        if (ap < 0 || !dsp.has_auto_in_pattern(app.active_pattern, ap)) continue;
        ++inc_count;
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.88f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        char albl[64];
        std::snprintf(albl, sizeof(albl), "<- P%d AUTO (%s)##ia%d", app.active_pattern + 1, auto_param_name(ap), ap);
        if (ImGui::SmallButton(albl)) {
            app.selected_auto_param = ap;
            app.mod_tab_submode = 1;
        }
        ImGui::PopStyleColor(2);
    }
    if (inc_count == 0) ImGui::TextDisabled("(none)");

    ImGui::EndChild();
    ImGui::EndChild();
}

} // namespace aethel_groove

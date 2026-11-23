#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace aethel_groove {

// Reusable Right-Click Cross-Mod Menu + Live Orange Modulation Bar for ANY slider (FX or Modulator-on-Modulator!)
inline void attach_cross_mod_overlay(GrooveApp& app, LiquidOdeLpgInsert& dsp, int dst_idx,
                                     float base_norm, float eff_norm, const char* popup_id) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetItemRectMin();
    const ImVec2 p1 = ImGui::GetItemRectMax();

    if (dsp.has_mod_for_dest(dst_idx)) {
        const float w = p1.x - p0.x;
        const float x_base = p0.x + std::clamp(base_norm, 0.0f, 1.0f) * w;
        const float x_eff = p0.x + std::clamp(eff_norm, 0.0f, 1.0f) * w;
        dl->AddRectFilled(ImVec2(std::min(x_base, x_eff), p1.y - 4.0f),
                          ImVec2(std::max(x_base, x_eff) + 2.0f, p1.y),
                          IM_COL32(245, 145, 15, 240), 1.0f);
        dl->AddCircleFilled(ImVec2(x_eff, p1.y - 2.0f), 3.0f, IM_COL32(255, 115, 0, 255));
    }

    if (ImGui::BeginPopupContextItem(popup_id)) {
        ImGui::TextDisabled("Map [%s] to Modulator:", mod_dst_name(dst_idx));
        ImGui::Separator();
        for (int s = 0; s < kNumModSources; ++s) {
            std::string lbl = std::string("Map -> ") + mod_src_name(s) + " (+55%)";
            if (ImGui::MenuItem(lbl.c_str())) {
                dsp.bind_quick_route(s, dst_idx, 0.55f);
                if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
                app.selected_mod_src = s;
                app.inspected_mod_dst = dst_idx;
                app.view = Perspective::Modulation;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Clear Modulations on Parameter")) {
            dsp.clear_routes_for_dest(dst_idx);
        }
        ImGui::EndPopup();
    }
}

// ============================================================================
// GIANT INTERACTIVE MULTI-POINT ENVELOPE CANVAS (Renoise / Serum / Maths Style)
// Drag nodes to sculpt | Double-click to add point | Right-click node to delete
// ============================================================================
inline void draw_interactive_mseg_canvas(const char* id, MsegData& mseg, ImU32 trace_col, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    const float pad = 12.0f;
    const float iw = w - pad * 2.0f;
    const float ih = height - pad * 2.0f;
    auto to_scr = [&](float nx, float ny) -> ImVec2 {
        return ImVec2(p0.x + pad + nx * iw, p1.y - pad - ny * ih);
    };
    auto to_norm = [&](ImVec2 sp) -> ImVec2 {
        return ImVec2(std::clamp((sp.x - (p0.x + pad)) / iw, 0.0f, 1.0f),
                      std::clamp((p1.y - pad - sp.y) / ih, 0.0f, 1.0f));
    };

    // Dark Sci-Fi blueprint oscilloscope background
    dl->AddRectFilled(p0, p1, IM_COL32(13, 18, 27, 255), 4.0f);
    dl->AddRect(p0, p1, IM_COL32(48, 70, 102, 255), 4.0f);

    // Beat/Time grid (8 vertical, 4 horizontal)
    for (int gx = 1; gx < 8; ++gx) {
        const float x = p0.x + pad + (iw * static_cast<float>(gx) / 8.0f);
        const ImU32 gcol = (gx % 2 == 0) ? IM_COL32(44, 66, 98, 150) : IM_COL32(30, 44, 66, 100);
        dl->AddLine(ImVec2(x, p0.y + 3), ImVec2(x, p1.y - 3), gcol, 1.0f);
    }
    for (int gy = 1; gy < 4; ++gy) {
        const float y = p0.y + pad + (ih * static_cast<float>(gy) / 4.0f);
        dl->AddLine(ImVec2(p0.x + 3, y), ImVec2(p1.x - 3, y), IM_COL32(34, 50, 74, 120), 1.0f);
    }

    const int n = std::clamp(mseg.num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
    const float eff_crv = mseg.tel_eff_curve.load(std::memory_order_relaxed);
    const ImVec2 mp = ImGui::GetMousePos();
    const bool hovered = ImGui::IsItemHovered();

    // Drag & Double-Click & Right-Click node interaction
    static const char* s_drag_id = nullptr;
    static int s_drag_pt = -1;

    int hover_pt = -1;
    for (int i = 0; i < n; ++i) {
        const ImVec2 sp = to_scr(mseg.px[i].load(std::memory_order_relaxed),
                                 mseg.py[i].load(std::memory_order_relaxed));
        const float d2 = (mp.x - sp.x) * (mp.x - sp.x) + (mp.y - sp.y) * (mp.y - sp.y);
        if (d2 < 144.0f) { hover_pt = i; break; }
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_pt >= 0) {
            s_drag_id = id;
            s_drag_pt = hover_pt;
        }
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hover_pt < 0) {
        const ImVec2 np = to_norm(mp);
        mseg.insert_point(np.x, np.y);
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hover_pt > 0 && hover_pt < n - 1) {
        mseg.remove_point(hover_pt);
    }
    if (s_drag_id == id && s_drag_pt >= 0) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const ImVec2 np = to_norm(mp);
            const int cur_n = std::clamp(mseg.num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
            if (s_drag_pt < cur_n) {
                if (s_drag_pt == 0) {
                    mseg.px[0].store(0.0f, std::memory_order_relaxed);
                } else if (s_drag_pt == cur_n - 1) {
                    mseg.px[cur_n - 1].store(1.0f, std::memory_order_relaxed);
                } else {
                    const float min_x = mseg.px[s_drag_pt - 1].load(std::memory_order_relaxed) + 0.015f;
                    const float max_x = mseg.px[s_drag_pt + 1].load(std::memory_order_relaxed) - 0.015f;
                    mseg.px[s_drag_pt].store(std::clamp(np.x, min_x, max_x), std::memory_order_relaxed);
                }
                mseg.py[s_drag_pt].store(np.y, std::memory_order_relaxed);
            }
        } else {
            s_drag_id = nullptr;
            s_drag_pt = -1;
        }
    }

    // Plot subtle unmodulated Ghost Base Curve when cross-modulated by another Envelope/LFO!
    constexpr int kSamples = 128;
    const float base_crv = mseg.curve.load(std::memory_order_relaxed);
    if (std::abs(eff_crv - base_crv) > 0.02f) {
        std::array<ImVec2, kSamples + 1> ghost{};
        for (int i = 0; i <= kSamples; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSamples);
            ghost[i] = to_scr(t, mseg.eval_at(t, base_crv));
        }
        dl->AddPolyline(ghost.data(), kSamples + 1, IM_COL32(180, 200, 225, 85), ImDrawFlags_None, 1.4f);
    }

    // Plot smooth curved MSEG curve (128 samples)
    std::array<ImVec2, kSamples + 1> pts{};
    const float y_base = p1.y - pad;
    for (int i = 0; i <= kSamples; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSamples);
        const float v = mseg.eval_at(t, eff_crv);
        pts[i] = to_scr(t, v);
    }

    const ImU32 fill_col = (trace_col & 0x00FFFFFFu) | 0x2E000000u;
    for (int i = 1; i <= kSamples; ++i) {
        dl->AddQuadFilled(pts[i - 1], pts[i], ImVec2(pts[i].x, y_base), ImVec2(pts[i - 1].x, y_base), fill_col);
    }
    dl->AddPolyline(pts.data(), kSamples + 1, trace_col, ImDrawFlags_None, 2.6f);

    // Live playhead vertical beam & glowing dot
    const float live_ph = std::clamp(mseg.tel_phase.load(std::memory_order_relaxed), 0.0f, 1.0f);
    const float live_y = mseg.eval_at(live_ph, eff_crv);
    const ImVec2 beam_top(p0.x + pad + live_ph * iw, p0.y + 4.0f);
    const ImVec2 beam_bot(beam_top.x, p1.y - 4.0f);
    dl->AddLine(beam_top, beam_bot, IM_COL32(255, 255, 255, 90), 1.5f);
    const ImVec2 dot = to_scr(live_ph, live_y);
    dl->AddCircleFilled(dot, 8.0f, (trace_col & 0x00FFFFFFu) | 0x55000000u);
    dl->AddCircleFilled(dot, 3.8f, IM_COL32(255, 255, 255, 255));

    // Draggable control point handles
    const int cur_n = std::clamp(mseg.num_pts.load(std::memory_order_relaxed), 2, kMaxMsegPoints);
    for (int i = 0; i < cur_n; ++i) {
        const ImVec2 sp = to_scr(mseg.px[i].load(std::memory_order_relaxed),
                                 mseg.py[i].load(std::memory_order_relaxed));
        const bool is_hl = (hover_pt == i || (s_drag_id == id && s_drag_pt == i));
        dl->AddCircleFilled(sp, is_hl ? 7.0f : 5.5f, is_hl ? IM_COL32(255, 255, 255, 255) : trace_col);
        dl->AddCircle(sp, is_hl ? 7.0f : 5.5f, IM_COL32(13, 18, 27, 255), 0, 1.8f);
    }

    // Top-right HUD readout inside canvas
    char hud[64];
    std::snprintf(hud, sizeof(hud), "LEN: %.0f ms | CRV: %+.2f | PTS: %d%s",
                  mseg.tel_eff_len_ms.load(std::memory_order_relaxed), eff_crv, cur_n,
                  mseg.loop.load(std::memory_order_relaxed) ? " | LOOP" : "");
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 5.0f), IM_COL32(190, 215, 240, 230), hud);
    dl->AddText(ImVec2(p0.x + 10.0f, p1.y - 18.0f), IM_COL32(125, 148, 178, 190),
                "Drag nodes | Double-click: add point | Right-click node: delete");
}

// Big Sci-Fi ADSR Plot for AMP ENV
inline void draw_big_adsr_canvas(const char* id, float a_ms, float d_ms, float s_lvl, float r_ms,
                                 float live_lvl, ImU32 trace_col, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    dl->AddRectFilled(p0, p1, IM_COL32(13, 18, 27, 255), 4.0f);
    dl->AddRect(p0, p1, IM_COL32(48, 70, 102, 255), 4.0f);

    const float pad = 12.0f;
    const float iw = w - pad * 2.0f;
    const float ih = height - pad * 2.0f;
    const float y_bot = p1.y - pad;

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
    const ImU32 fill_col = (trace_col & 0x00FFFFFFu) | 0x2C000000u;
    for (int i = 1; i < 5; ++i) {
        dl->AddQuadFilled(pts[i - 1], pts[i], ImVec2(pts[i].x, y_bot), ImVec2(pts[i - 1].x, y_bot), fill_col);
    }
    dl->AddPolyline(pts, 5, trace_col, ImDrawFlags_None, 2.6f);
    for (int i = 0; i < 5; ++i) dl->AddCircleFilled(pts[i], 4.5f, trace_col);

    // Live level meter bar on right
    const float bar_h = std::clamp(live_lvl, 0.0f, 1.0f) * ih;
    dl->AddRectFilled(ImVec2(p1.x - 14.0f, y_bot - bar_h), ImVec2(p1.x - 6.0f, y_bot), IM_COL32(255, 255, 255, 220), 2.0f);

    char hud[80];
    std::snprintf(hud, sizeof(hud), "A: %.0f ms | D: %.0f ms | S: %.0f%% | R: %.0f ms", a_ms, d_ms, s_lvl * 100.0f, r_ms);
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 6.0f), IM_COL32(190, 215, 240, 230), hud);
}

// Big Sci-Fi Morphing LFO Canvas
inline void draw_big_lfo_canvas(const char* id, int wave, float morph, float phase, float eff_hz,
                                ImU32 trace_col, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    dl->AddRectFilled(p0, p1, IM_COL32(13, 18, 27, 255), 4.0f);
    dl->AddRect(p0, p1, IM_COL32(48, 70, 102, 255), 4.0f);
    dl->AddLine(ImVec2(p0.x + 3, p0.y + height * 0.5f), ImVec2(p1.x - 3, p0.y + height * 0.5f),
                IM_COL32(50, 74, 108, 170), 1.0f);

    const float pad = 12.0f;
    const float iw = w - pad * 2.0f;
    const float ih = height - pad * 2.0f;

    constexpr int kPts = 128;
    std::array<ImVec2, kPts + 1> pts{};
    for (int i = 0; i <= kPts; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kPts);
        const float v = eval_morph_lfo(wave, t, morph);
        pts[i] = ImVec2(p0.x + pad + t * iw, p1.y - pad - (0.5f * (v + 1.0f)) * ih);
    }
    dl->AddPolyline(pts.data(), kPts + 1, trace_col, ImDrawFlags_None, 2.6f);

    const float px = p0.x + pad + std::clamp(phase, 0.0f, 1.0f) * iw;
    const float pv = eval_morph_lfo(wave, phase, morph);
    const float py = p1.y - pad - (0.5f * (pv + 1.0f)) * ih;
    dl->AddLine(ImVec2(px, p0.y + 4), ImVec2(px, p1.y - 4), IM_COL32(255, 255, 255, 95), 1.5f);
    dl->AddCircleFilled(ImVec2(px, py), 8.0f, (trace_col & 0x00FFFFFFu) | 0x50000000u);
    dl->AddCircleFilled(ImVec2(px, py), 3.8f, IM_COL32(255, 255, 255, 255));

    char hud[64];
    std::snprintf(hud, sizeof(hud), "LIVE RATE: %.2f Hz | MORPH: %+.2f", eff_hz, morph);
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 6.0f), IM_COL32(190, 215, 240, 230), hud);
}

// Dual-Trace Rolling Scope (Chaos or Vactrol CdS + Trap Q)
inline void draw_big_dual_scope(const char* id,
                                const std::array<float, LiquidOdeLpgInsert::kModScopeSize>& trace1, ImU32 col1,
                                const std::array<float, LiquidOdeLpgInsert::kModScopeSize>* trace2, ImU32 col2,
                                bool bipolar, const char* hud_text, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = std::max(260.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(w, height));

    dl->AddRectFilled(p0, p1, IM_COL32(13, 18, 27, 255), 4.0f);
    dl->AddRect(p0, p1, IM_COL32(48, 70, 102, 255), 4.0f);
    if (bipolar) {
        dl->AddLine(ImVec2(p0.x + 3, p0.y + height * 0.5f), ImVec2(p1.x - 3, p0.y + height * 0.5f),
                    IM_COL32(50, 74, 108, 160), 1.0f);
    }

    const float pad = 12.0f;
    const float iw = w - pad * 2.0f;
    const float ih = height - pad * 2.0f;

    auto draw_trace = [&](const std::array<float, LiquidOdeLpgInsert::kModScopeSize>& tr, ImU32 col) {
        std::array<ImVec2, LiquidOdeLpgInsert::kModScopeSize> pts{};
        for (size_t i = 0; i < tr.size(); ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(tr.size() - 1);
            const float n = bipolar ? std::clamp(0.5f + tr[i] * 0.48f, 0.0f, 1.0f) : std::clamp(tr[i], 0.0f, 1.0f);
            pts[i] = ImVec2(p0.x + pad + t * iw, p1.y - pad - n * ih);
        }
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), col, ImDrawFlags_None, 2.4f);
    };

    if (trace2) draw_trace(*trace2, col2);
    draw_trace(trace1, col1);
    if (hud_text) dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 6.0f), IM_COL32(190, 215, 240, 230), hud_text);
}

// ============================================================================
// MAIN 3-COLUMN SCI-FI MOD LAB (Source-First: Pick Mod -> Huge Canvas -> Mapped Params!)
// ============================================================================
inline void render_modulation_tab(GrooveApp& app) {
    auto& ch = app.channels[app.selected_ch];
    auto& dsp = *ch.ode_lpg;

    ImGui::BeginChild("##SciFiModTab", ImVec2(0, 0), true);

    // Top Channel selector strip
    ImGui::Text("MOD LAB  //");
    for (int c = 0; c < kNumChannels; ++c) {
        ImGui::SameLine(0.0f, 4.0f);
        const bool sel = (app.selected_ch == c);
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(app.channels[c].accent_rgb[0], app.channels[c].accent_rgb[1], app.channels[c].accent_rgb[2], 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char clbl[16];
        std::snprintf(clbl, sizeof(clbl), "CH%d", c + 1);
        if (ImGui::SmallButton(clbl)) { app.selected_ch = c; app.tracker_ch = c; }
        if (sel) ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, 14.0f);
    ImGui::TextDisabled("Left: Pick Modulator  |  Center: Sculpt Big Curve (Right-Click sliders to Cross-Wire!)  |  Right: Mapped Params");
    ImGui::Separator();

    const int sel_src = std::clamp(app.selected_mod_src, 0, kNumModSources - 1);

    // ========================================================================
    // COLUMN 1 (LEFT): WHICH MODULATOR ARE YOU LOOKING AT?
    // ========================================================================
    ImGui::BeginChild("##ColModList", ImVec2(215.0f, 0.0f), true);
    ImGui::TextDisabled("CHANNEL MODULATORS");
    ImGui::Separator();

    const ImVec4 src_colors[kNumModSources] = {
        {0.20f, 0.52f, 0.92f, 1.0f}, // AMP ENV
        {0.92f, 0.55f, 0.08f, 1.0f}, // ENV A
        {0.58f, 0.34f, 0.90f, 1.0f}, // ENV B
        {0.05f, 0.68f, 0.82f, 1.0f}, // CLOCK LFO
        {0.14f, 0.66f, 0.42f, 1.0f}, // TURING CHAOS
        {0.85f, 0.30f, 0.24f, 1.0f}  // VACTROL CdS
    };

    for (int s = 0; s < kNumModSources; ++s) {
        const bool is_sel = (sel_src == s);
        const int n_mapped = dsp.count_routes_for_src(s);
        const float live_v = std::clamp(std::abs(dsp.mod_src_telemetry(s)), 0.0f, 1.0f);

        ImGui::PushID(s);
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(src_colors[s].x, src_colors[s].y, src_colors[s].z, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char lbl[64];
        if (s == 0) {
            std::snprintf(lbl, sizeof(lbl), "AMP ENV [%s]%s",
                          ch.seq->is_amp_env_enabled() ? "ON" : "OFF",
                          n_mapped > 0 ? " +" : "");
        } else if (n_mapped > 0) {
            std::snprintf(lbl, sizeof(lbl), "%s  [%d]", mod_src_name(s), n_mapped);
        } else {
            std::snprintf(lbl, sizeof(lbl), "%s", mod_src_name(s));
        }
        if (ImGui::Button(lbl, ImVec2(-1.0f, 38.0f))) {
            app.selected_mod_src = s;
            // Auto-focus the Combined Result Scope onto the first destination this modulator drives
            for (size_t ri = 0; ri < kMaxModRoutes; ++ri) {
                if (dsp.route(ri).active.load(std::memory_order_relaxed) &&
                    dsp.route(ri).source.load(std::memory_order_relaxed) == s) {
                    app.inspected_mod_dst = dsp.route(ri).dest.load(std::memory_order_relaxed);
                    break;
                }
            }
        }
        if (is_sel) ImGui::PopStyleColor(2);

        // Live energy bar along bottom of modulator button
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float bw = ImGui::GetItemRectSize().x;
        const ImU32 bar_col = is_sel ? IM_COL32(255, 255, 255, 210)
                                     : ImGui::ColorConvertFloat4ToU32(src_colors[s]);
        dl->AddRectFilled(ImVec2(bp0.x + 2.0f, bp0.y + 34.0f),
                          ImVec2(bp0.x + 2.0f + (bw - 4.0f) * live_v, bp0.y + 37.0f), bar_col, 1.0f);

        ImGui::PopID();
        ImGui::Spacing();
    }

    ImGui::Separator();
    ImGui::TextWrapped("Tip: Right-click any knob (Cutoff, Drive, or even ENV A Length!) to cross-wire Envelopes & LFOs.");
    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // COLUMN 2 (CENTER): COMBINED RESULT WAVEFORM + GIANT MODULATOR EDITOR
    // ========================================================================
    const float right_w = 305.0f;
    const float center_w = std::max(320.0f, ImGui::GetContentRegionAvail().x - right_w - 8.0f);
    ImGui::BeginChild("##ColBigCanvas", ImVec2(center_w, 0.0f), true);

    // Minimal Combined Result Waveform Strip (Zero extra clutter — shows combined ADD/MUL* output!)
    const int insp_dst = std::clamp(app.inspected_mod_dst, 0, kNumModDests - 1);
    dsp.set_inspected_dest(insp_dst);

    ImGui::TextDisabled("COMBINED ->");
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::TextColored(ImVec4(0.05f, 0.65f, 0.80f, 1.0f), "%s:", mod_dst_name(insp_dst));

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
        std::snprintf(chip, sizeof(chip), "%s (%+.0f%%)##ch%zu", mod_src_short(s), dep * 100.0f, i);
        const bool is_cur_chip = (s == sel_src);
        if (is_cur_chip) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(src_colors[s].x, src_colors[s].y, src_colors[s].z, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::SmallButton(chip)) {
            app.selected_mod_src = s;
        }
        if (is_cur_chip) ImGui::PopStyleColor(2);
        ++chain_n;
    }
    if (chain_n == 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("(no modulators active on this target)");
    }

    std::array<float, LiquidOdeLpgInsert::kModScopeSize> res_hist{};
    dsp.copy_result_scope(res_hist);
    char res_hud[80];
    if (insp_dst == 0) std::snprintf(res_hud, sizeof(res_hud), "LIVE OUTPUT -> %.0f Hz (base %.0f Hz)", dsp.eff_cutoff_hz(), dsp.cutoff_hz());
    else if (insp_dst == 5) std::snprintf(res_hud, sizeof(res_hud), "LIVE OUTPUT -> ENV A Length: %.0f ms", dsp.env_a().tel_eff_len_ms.load(std::memory_order_relaxed));
    else if (insp_dst == 6) std::snprintf(res_hud, sizeof(res_hud), "LIVE OUTPUT -> ENV A Curve: %+.2f", dsp.env_a().tel_eff_curve.load(std::memory_order_relaxed));
    else if (insp_dst == 7) std::snprintf(res_hud, sizeof(res_hud), "LIVE OUTPUT -> ENV B Length: %.0f ms", dsp.env_b().tel_eff_len_ms.load(std::memory_order_relaxed));
    else std::snprintf(res_hud, sizeof(res_hud), "LIVE COMBINED WAVEFORM -> %s", mod_dst_name(insp_dst));
    draw_big_dual_scope("##CombinedResScope", res_hist, IM_COL32(0, 220, 255, 255), nullptr, 0, true, res_hud, 64.0f);

    ImGui::Spacing();
    ImGui::TextColored(src_colors[sel_src], "%s  //  EDITOR", mod_src_name(sel_src));
    ImGui::Separator();

    const float canvas_h = std::max(145.0f, ImGui::GetContentRegionAvail().y - 148.0f);

    if (sel_src == static_cast<int>(ModSrc::AmpEnv)) {
        bool e1_on = ch.seq->is_amp_env_enabled();
        if (ImGui::Checkbox("Enable Channel Amp ADSR (Off = Sample One-Shot)", &e1_on)) {
            ch.seq->set_amp_env_enabled(e1_on);
        }
        float a = ch.seq->env_attack_ms(), d = ch.seq->env_decay_ms();
        float s = ch.seq->env_sustain(),   r = ch.seq->env_release_ms();
        draw_big_adsr_canvas("##BigAmpAdsr", a, d, s, r, ch.seq->amp_env_level(), IM_COL32(66, 153, 255, 255), canvas_h);
        bool chg = false;
        ImGui::SetNextItemWidth(center_w * 0.44f); chg |= ImGui::SliderFloat("Attack",  &a, 0.0f, 1500.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-60.0f);           chg |= ImGui::SliderFloat("Decay",   &d, 5.0f, 2000.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        ImGui::SetNextItemWidth(center_w * 0.44f); chg |= ImGui::SliderFloat("Sustain", &s, 0.0f, 1.0f,    "%.0f%%");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-60.0f);           chg |= ImGui::SliderFloat("Release", &r, 5.0f, 2500.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        if (chg) ch.seq->set_amp_adsr(a, d, s, r);

    } else if (sel_src == static_cast<int>(ModSrc::EnvA) || sel_src == static_cast<int>(ModSrc::EnvB)) {
        const bool is_a = (sel_src == static_cast<int>(ModSrc::EnvA));
        MsegData& mseg = is_a ? dsp.env_a() : dsp.env_b();
        const ImU32 col = is_a ? IM_COL32(250, 165, 25, 255) : IM_COL32(168, 105, 255, 255);
        const int dst_len = static_cast<int>(is_a ? ModDst::EnvALength : ModDst::EnvBLength);
        const int dst_crv = static_cast<int>(is_a ? ModDst::EnvACurve  : ModDst::EnvBCurve);

        // Quick Preset Shapes bar
        ImGui::TextDisabled("Shapes:");
        const char* pnames[5] = {"Acid Pluck", "2-Peak", "Staircase", "Build-Up", "Wobble"};
        for (int p = 0; p < 5; ++p) {
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton(pnames[p])) mseg.load_preset(p);
        }

        draw_interactive_mseg_canvas(is_a ? "##MsegCanvasA" : "##MsegCanvasB", mseg, col, canvas_h);

        bool sync = mseg.sync.load(std::memory_order_relaxed);
        bool loop = mseg.loop.load(std::memory_order_relaxed);
        bool bip  = mseg.bipolar.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Clock Sync", &sync)) mseg.sync.store(sync, std::memory_order_relaxed);
        ImGui::SameLine();
        if (ImGui::Checkbox("Loop / Cycle", &loop)) mseg.loop.store(loop, std::memory_order_relaxed);
        ImGui::SameLine();
        if (ImGui::Checkbox("Bipolar (-/+)", &bip)) mseg.bipolar.store(bip, std::memory_order_relaxed);
        ImGui::SameLine();
        ImGui::TextDisabled("(Right-click sliders below to Cross-Modulate!)");

        // Length / Decay slider (Right-click to map Clock LFO or ENV B -> ENV A Length!)
        if (sync) {
            int div = mseg.sync_div_idx.load(std::memory_order_relaxed);
            ImGui::SetNextItemWidth(center_w * 0.44f);
            if (ImGui::Combo("Sync Length", &div, kSyncDivLabels, kNumSyncDivs)) {
                mseg.sync_div_idx.store(div, std::memory_order_relaxed);
            }
            const float base_n = static_cast<float>(div) / static_cast<float>(kNumSyncDivs - 1);
            const float eff_n = std::clamp(std::log(std::max(10.0f, mseg.tel_eff_len_ms.load(std::memory_order_relaxed)) / 10.0f) / std::log(1600.0f), 0.0f, 1.0f);
            attach_cross_mod_overlay(app, dsp, dst_len, base_n, eff_n, "##cm_mseg_len");
        } else {
            float len = mseg.length_ms.load(std::memory_order_relaxed);
            ImGui::SetNextItemWidth(center_w * 0.44f);
            if (ImGui::SliderFloat("Length / Decay", &len, 15.0f, 5000.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic)) {
                mseg.length_ms.store(len, std::memory_order_relaxed);
            }
            const float bn = std::log(std::max(15.0f, len) / 15.0f) / std::log(5000.0f / 15.0f);
            const float en = std::log(std::max(15.0f, mseg.tel_eff_len_ms.load(std::memory_order_relaxed)) / 15.0f) / std::log(5000.0f / 15.0f);
            attach_cross_mod_overlay(app, dsp, dst_len, bn, en, "##cm_mseg_len");
        }

        ImGui::SameLine(0.0f, 14.0f);
        float crv = mseg.curve.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-64.0f);
        if (ImGui::SliderFloat("Curve", &crv, -1.0f, 1.0f, "%+.2f")) {
            mseg.curve.store(crv, std::memory_order_relaxed);
        }
        attach_cross_mod_overlay(app, dsp, dst_crv, 0.5f * (crv + 1.0f),
                                 0.5f * (mseg.tel_eff_curve.load(std::memory_order_relaxed) + 1.0f), "##cm_mseg_crv");

    } else if (sel_src == static_cast<int>(ModSrc::ClockLfo)) {
        int wf = dsp.lfo_wave(), div = dsp.lfo_div_idx();
        float hz = dsp.lfo_rate_hz(), morph = dsp.lfo_morph();
        bool sync = dsp.lfo_sync(), bip = dsp.lfo_bipolar(), rst = dsp.lfo_key_reset();

        draw_big_lfo_canvas("##BigLfoCanvas", wf, dsp.eff_lfo_morph(), dsp.lfo_phase_telemetry(),
                            dsp.eff_lfo_hz(), IM_COL32(0, 212, 255, 255), canvas_h);

        static const char* l_waves[4] = {"Morph Sine", "Var Tri/Saw", "PWM Square", "Acid Sharkfin"};
        bool chg = false;
        ImGui::SetNextItemWidth(160.0f); chg |= ImGui::Combo("Wave", &wf, l_waves, 4);
        ImGui::SameLine(); chg |= ImGui::Checkbox("Clock Sync", &sync);
        ImGui::SameLine(); chg |= ImGui::Checkbox("Bipolar", &bip);
        ImGui::SameLine(); chg |= ImGui::Checkbox("Key Reset", &rst);

        if (sync) {
            ImGui::SetNextItemWidth(center_w * 0.42f);
            chg |= ImGui::Combo("Clock Div", &div, kSyncDivLabels, kNumSyncDivs);
            attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::LfoRate),
                                     static_cast<float>(div) / 8.0f,
                                     std::clamp(std::log(std::max(0.05f, dsp.eff_lfo_hz()) / 0.05f) / std::log(600.0f), 0.0f, 1.0f),
                                     "##cm_lfo_rate");
        } else {
            ImGui::SetNextItemWidth(center_w * 0.42f);
            chg |= ImGui::SliderFloat("Rate", &hz, 0.05f, 25.0f, "%.2f Hz", ImGuiSliderFlags_Logarithmic);
            attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::LfoRate),
                                     std::log(hz / 0.05f) / std::log(500.0f),
                                     std::log(std::max(0.05f, dsp.eff_lfo_hz()) / 0.05f) / std::log(500.0f),
                                     "##cm_lfo_rate");
        }
        ImGui::SameLine(0.0f, 14.0f);
        ImGui::SetNextItemWidth(-64.0f);
        chg |= ImGui::SliderFloat("Morph", &morph, -1.0f, 1.0f, "%+.2f");
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::LfoMorph),
                                 0.5f * (morph + 1.0f), 0.5f * (dsp.eff_lfo_morph() + 1.0f), "##cm_lfo_morph");
        if (chg) dsp.set_lfo1(wf, hz, sync, div, morph, bip, rst);

    } else if (sel_src == static_cast<int>(ModSrc::Turing)) {
        std::array<float, LiquidOdeLpgInsert::kModScopeSize> c_hist{};
        dsp.copy_chaos_scope(c_hist);
        char chud[64];
        std::snprintf(chud, sizeof(chud), "TURING MACHINE S&H + BUCHLA SLEW (%.0f ms)", dsp.eff_chaos_slew_ms());
        draw_big_dual_scope("##BigChaosScope", c_hist, IM_COL32(52, 211, 153, 255), nullptr, 0,
                            dsp.chaos_bipolar(), chud, canvas_h * 0.56f);

        // 8 Interactive Turing Shift-Register Step Bars
        const int cur_st = dsp.turing_active_step();
        const float bar_w = std::max(24.0f, (ImGui::GetContentRegionAvail().x - 36.0f) / 8.0f);
        for (int i = 0; i < 8; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 4.0f);
            ImGui::PushID(i);
            float v = dsp.turing_step(i);
            if (i == cur_st) ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.95f, 0.60f, 0.10f, 1.0f));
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
        ImGui::SetNextItemWidth(100.0f); chg |= ImGui::Combo("Clock", &cdiv, kSyncDivLabels, kNumSyncDivs);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(115.0f); chg |= ImGui::SliderFloat("Lock", &lk, 0.0f, 1.0f, "%.0f%%");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f); chg |= ImGui::SliderFloat("Slew", &sl, 0.0f, 400.0f, "%.0f ms", ImGuiSliderFlags_Logarithmic);
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::ChaosSlew),
                                 sl / 400.0f, std::clamp(dsp.eff_chaos_slew_ms() / 400.0f, 0.0f, 1.0f), "##cm_chaos_slew");
        ImGui::SameLine(); chg |= ImGui::Checkbox("Bip", &bip);
        ImGui::SameLine(); if (ImGui::SmallButton("Randomize")) dsp.randomize_turing();
        if (chg) dsp.set_chaos(cdiv, lk, sl, bip);

    } else {
        // VACTROL CdS Physical Optical Monitor
        std::array<float, LiquidOdeLpgInsert::kModScopeSize> vc{}, vt{};
        dsp.copy_vactrol_scopes(vc, vt);
        char vhud[96];
        std::snprintf(vhud, sizeof(vhud), "BUCHLA 292 OPTICS  |  CdS Conductance: %.2f (Amber)  |  Dark Trap Q(t): %.2f (Cyan)",
                      dsp.vactrol_conductance(), dsp.vactrol_trap_charge());
        draw_big_dual_scope("##BigVactScope", vc, IM_COL32(250, 165, 25, 255),
                            &vt, IM_COL32(0, 212, 255, 230), false, vhud, canvas_h);
        if (dsp.mode() != 4) {
            ImGui::TextColored(ImVec4(0.85f, 0.45f, 0.05f, 1.0f), "Note: Switch CH%d filter to [LPG] to excite the Buchla 292 Vactrol cell!", app.selected_ch + 1);
            ImGui::SameLine();
            if (ImGui::SmallButton("Enable Buchla LPG")) dsp.set_mode(4);
        } else {
            ImGui::TextDisabled("Live physical CdS cell output is active and freely routable to any parameter on the right!");
        }
    }

    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // COLUMN 3 (RIGHT): WHICH PARAMETERS ARE MAPPED TO THIS MODULATOR?
    // ========================================================================
    ImGui::BeginChild("##ColMappedParams", ImVec2(0.0f, 0.0f), true);

    ImGui::Text("MAPPED TO %s", mod_src_short(sel_src));
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Map Param")) {
        ImGui::OpenPopup("##AddMapPopup");
    }
    if (ImGui::BeginPopup("##AddMapPopup")) {
        ImGui::TextDisabled("FX & Channel Targets:");
        for (int d = 0; d < 5; ++d) {
            if (ImGui::MenuItem(mod_dst_name(d))) dsp.bind_quick_route(sel_src, d, 0.50f);
        }
        ImGui::Separator();
        ImGui::TextDisabled("Cross-Mod (Envelope / LFO / Chaos):");
        for (int d = 5; d < kNumModDests; ++d) {
            if (ImGui::MenuItem(mod_dst_name(d))) dsp.bind_quick_route(sel_src, d, 0.55f);
        }
        ImGui::EndPopup();
    }
    ImGui::Separator();

    // List all parameters driven by `sel_src`
    ImGui::BeginChild("##MappedListScroll", ImVec2(0.0f, -68.0f), false);
    int mapped_count = 0;
    for (size_t i = 0; i < kMaxModRoutes; ++i) {
        auto& rt = dsp.route(i);
        if (!rt.active.load(std::memory_order_relaxed)) continue;
        if (rt.source.load(std::memory_order_relaxed) != sel_src) continue;
        ++mapped_count;

        const int d = rt.dest.load(std::memory_order_relaxed);
        float dep = rt.depth.load(std::memory_order_relaxed);
        int op = rt.op.load(std::memory_order_relaxed);

        ImGui::PushID(static_cast<int>(i));
        const bool is_insp = (app.inspected_mod_dst == d);
        if (is_insp) ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.05f, 0.65f, 0.85f, 0.95f));
        ImGui::BeginChild("##MapCard", ImVec2(0.0f, 54.0f), true);
        if (ImGui::Selectable(mod_dst_name(d), is_insp, ImGuiSelectableFlags_None, ImVec2(ImGui::GetContentRegionAvail().x - 64.0f, 18.0f))) {
            app.inspected_mod_dst = d;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(op == 0 ? "ADD" : "MUL*")) {
            rt.op.store(op == 0 ? 1 : 0, std::memory_order_relaxed);
            app.inspected_mod_dst = d;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("ADD = sum\nMUL* = VCA scale other mods");
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("X")) rt.active.store(false, std::memory_order_relaxed);

        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##dep", &dep, -1.0f, 1.0f, "Depth %+.0f%%")) {
            rt.depth.store(dep, std::memory_order_relaxed);
            app.inspected_mod_dst = d;
        }
        ImGui::EndChild();
        if (is_insp) ImGui::PopStyleColor();
        ImGui::PopID();
    }

    if (mapped_count == 0) {
        ImGui::TextDisabled("Nothing mapped to %s yet.\n\nClick [+ Map Param] above\nor Right-Click any knob!", mod_src_short(sel_src));
    }
    ImGui::EndChild();

    // Incoming Cross-Modulation Footer (Shows who is modulating THIS modulator right now!)
    ImGui::Separator();
    ImGui::TextDisabled("INCOMING CROSS-MODS:");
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
        char inc_lbl[80];
        std::snprintf(inc_lbl, sizeof(inc_lbl), "<- %s -> %s (%+.0f%%)",
                      mod_src_short(src), mod_dst_name(d), rt.depth.load(std::memory_order_relaxed) * 100.0f);
        if (ImGui::SmallButton(inc_lbl)) {
            app.selected_mod_src = src; // Jump straight to the modulator driving us!
        }
    }
    if (inc_count == 0) {
        ImGui::TextDisabled("(none - Right-click sliders to wire!)");
    }

    ImGui::EndChild();
    ImGui::EndChild();
}

} // namespace aethel_groove

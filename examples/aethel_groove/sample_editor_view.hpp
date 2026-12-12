#pragma once

#include "groove_state.hpp"
#include "mod_tab_view.hpp"
#include "phrase_editor_view.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace aethel_groove {

inline ImU32 transient_band_color(uint8_t band) noexcept {
    switch (band) {
        case 1: return IM_COL32(31, 97, 217, 220);  // SubBass: Cobalt
        case 2: return IM_COL32(18, 138, 126, 220); // MidPunch: Teal
        case 3: return IM_COL32(198, 120, 18, 220); // HighCrisp: Ochre
        default: return IM_COL32(110, 122, 142, 180);
    }
}

// ============================================================================
// SFZ MULTISAMPLE REGION & WAVEFORM WORKBENCH (Inside F2 SAMPLE!)
// Lets the user inspect, audition, loop-edit, tune, pan, level, DSP-process
// (copy-on-write), extract to standalone track, or export an edited .sfz
// directly on any loaded SFZ Drum Kit or Chromatic Hardware Synth!
// ============================================================================
inline void render_sfz_sample_workbench(GrooveApp& app) {
    auto& ch = app.channels[app.selected_ch];
    auto& sy = *ch.synth;
    auto& sfz_player = sy.sfz();
    auto inst = sfz_player.instrument();
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();

    if (!inst || inst->regions.empty()) {
        ImGui::TextDisabled("SFZ has no playable regions.");
        return;
    }

    const int num_reg = static_cast<int>(inst->regions.size());

    // Live Auto-Follow: automatically jumps to whichever region/vel-layer/RR was just triggered!
    if (app.sfz_auto_follow) {
        const int live_r = sfz_player.last_region_idx();
        if (live_r >= 0 && live_r < num_reg && live_r != app.sfz_last_followed_region) {
            app.sfz_sel_region = live_r;
            app.sfz_last_followed_region = live_r;
        }
    }
    app.sfz_sel_region = std::clamp(app.sfz_sel_region, 0, num_reg - 1);
    sfz_player.set_inspected_region(app.sfz_sel_region);

    auto& reg = inst->regions[static_cast<size_t>(app.sfz_sel_region)];
    auto clip = reg.clip;

    // Keyboard shortcuts: Enter = Audition exact region, Left/Right = Step Region
    {
        const ImGuiIO& kio = ImGui::GetIO();
        if (!kio.WantTextInput && !kio.KeyCtrl && !kio.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) {
                sfz_player.request_audition_region(app.sfz_sel_region, 0.92f);
            } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                app.sfz_auto_follow = false;
                app.sfz_sel_region = (app.sfz_sel_region - 1 + num_reg) % num_reg;
                sfz_player.request_audition_region(app.sfz_sel_region, 0.90f);
            } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                app.sfz_auto_follow = false;
                app.sfz_sel_region = (app.sfz_sel_region + 1) % num_reg;
                sfz_player.request_audition_region(app.sfz_sel_region, 0.90f);
            }
        }
    }

    // Outer-scope popup state (guaranteed reliable ImGui ID stack for right-click & browser popups!)
    static int s_pad_ctx_key = -1;
    static std::string s_pad_ctx_name;
    static int s_sfz_wasm_chain = 0;
    static char s_sfz_wasm_search[64] = "";
    static int s_sfz_wasm_cat = 0;
    static bool s_sfz_wasm_curated = false;
    bool open_pad_ctx = false;
    bool open_sfz_wasm_browser = false;

    static constexpr ImU32 kChainAccentU32[5] = {
        IM_COL32(110, 122, 142, 220), // 0 Main
        IM_COL32(31, 97, 217, 240),   // 1 FX 1: Cobalt
        IM_COL32(18, 138, 126, 240),  // 2 FX 2: Teal
        IM_COL32(214, 118, 22, 240),  // 3 FX 3: Amber
        IM_COL32(132, 62, 198, 240)   // 4 FX 4: Violet
    };
    static constexpr ImVec4 kChainAccentV4[5] = {
        ImVec4(0.42f, 0.48f, 0.56f, 0.92f),
        ImVec4(0.12f, 0.38f, 0.85f, 0.94f),
        ImVec4(0.07f, 0.54f, 0.49f, 0.94f),
        ImVec4(0.84f, 0.46f, 0.09f, 0.94f),
        ImVec4(0.52f, 0.24f, 0.78f, 0.94f)
    };

    // Count how many internal FX chains currently have routed regions or active WASM FX
    int routed_chains_cnt = 0;
    std::array<int, kNumSfzFxChains> chain_reg_counts{};
    for (const auto& rr : inst->regions) {
        if (rr.output >= 1 && rr.output <= kNumSfzFxChains) {
            ++chain_reg_counts[static_cast<size_t>(rr.output - 1)];
        }
    }
    for (int ci = 0; ci < kNumSfzFxChains; ++ci) {
        if (chain_reg_counts[static_cast<size_t>(ci)] > 0 || sy.sfz_chain(ci).wasm_fx != nullptr) {
            ++routed_chains_cnt;
        }
    }

    // ------------------------------------------------------------------------
    // ROW 1: MODE SWITCH [ Regions | FX Chains ] + CONTEXT TOOLS
    // ------------------------------------------------------------------------
    {
        const bool is_reg_mode = (app.sfz_workbench_submode == 0);
        if (is_reg_mode) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.22f, 0.32f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Regions##sfz_m0", ImVec2(0.0f, sh))) app.sfz_workbench_submode = 0;
        if (is_reg_mode) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(3.0f));
        const bool is_fx_mode = (app.sfz_workbench_submode == 1);
        if (is_fx_mode) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (routed_chains_cnt > 0) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.16f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.10f, 0.32f, 0.72f, 1.0f));
        }
        char fx_tab_lbl[36];
        if (routed_chains_cnt > 0) std::snprintf(fx_tab_lbl, sizeof(fx_tab_lbl), "FX Chains (%d)##sfz_m1", routed_chains_cnt);
        else std::snprintf(fx_tab_lbl, sizeof(fx_tab_lbl), "FX Chains (1..4)##sfz_m1");
        if (ImGui::Button(fx_tab_lbl, ImVec2(0.0f, sh))) app.sfz_workbench_submode = 1;
        if (is_fx_mode || routed_chains_cnt > 0) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("4 internal in-instrument FX Chains (Filter, Drive, Airwindows/WASM FX, Gain/Pan)\nSums cleanly back into CH%d — right-click any knob to modulate with ENV A/B/LFO/Chaos!", app.selected_ch + 1);
        }
        ImGui::SameLine(0.0f, app.sc(8.0f));
    }

    if (app.sfz_workbench_submode == 0) {
    if (app.sfz_auto_follow) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(app.sfz_auto_follow ? "Auto-Follow: ON" : "Auto-Follow: OFF", ImVec2(0.0f, sh))) {
        app.sfz_auto_follow = !app.sfz_auto_follow;
    }
    if (app.sfz_auto_follow) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Automatically jumps waveform to whichever SFZ region/velocity/RR you play live!");

    ImGui::SameLine(0.0f, app.sc(5.0f));
    if (ImGui::Button("<##sfz_prev", ImVec2(app.sc(26.0f), sh))) {
        app.sfz_auto_follow = false;
        app.sfz_sel_region = (app.sfz_sel_region - 1 + num_reg) % num_reg;
        app.sample_zoom = 1.0f; app.sample_scroll = 0.0f;
        sfz_player.request_audition_region(app.sfz_sel_region, 0.90f);
    }
    ImGui::SameLine(0.0f, app.sc(3.0f));
    char reg_preview[128];
    std::snprintf(reg_preview, sizeof(reg_preview), "[%d/%d] %s",
                  app.sfz_sel_region + 1, num_reg, reg.label.c_str());
    ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x * 0.34f, app.sc(190.0f), app.sc(360.0f)));
    if (ImGui::BeginCombo("##SfzRegionCombo", reg_preview)) {
        for (int i = 0; i < num_reg; ++i) {
            char it_lbl[128];
            std::snprintf(it_lbl, sizeof(it_lbl), "[%d] %s##sfzr%d",
                          i + 1, inst->regions[static_cast<size_t>(i)].label.c_str(), i);
            const bool is_cur = (i == app.sfz_sel_region);
            if (ImGui::Selectable(it_lbl, is_cur)) {
                app.sfz_auto_follow = false;
                app.sfz_sel_region = i;
                app.sample_zoom = 1.0f; app.sample_scroll = 0.0f;
                sfz_player.request_audition_region(i, 0.90f);
            }
            if (is_cur) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button(">##sfz_next", ImVec2(app.sc(26.0f), sh))) {
        app.sfz_auto_follow = false;
        app.sfz_sel_region = (app.sfz_sel_region + 1) % num_reg;
        app.sample_zoom = 1.0f; app.sample_scroll = 0.0f;
        sfz_player.request_audition_region(app.sfz_sel_region, 0.90f);
    }

    ImGui::SameLine(0.0f, app.sc(6.0f));
    if (ImGui::Button("Play Region [Enter]", ImVec2(0.0f, sh))) {
        sfz_player.request_audition_region(app.sfz_sel_region, 0.92f);
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Extract -> Track", ImVec2(0.0f, sh))) {
        app.sfz_extract_region_to_new_track(app.selected_ch, app.sfz_sel_region);
        return;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Copies this exact SFZ region [Start..End] into a brand-new standalone Sample Track for slicing/beat-sync!");
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    if (ImGui::Button("Save Edited .sfz", ImVec2(0.0f, sh))) {
        app.sfz_save_edited(app.selected_ch);
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Saves all loop/trim/gain/pan/tune/CC edits to ~/.config/aethel_groove/edited_sfz/ (never modifies originals!)");
    }

    // ------------------------------------------------------------------------
    // ROW 2: LIVE SFZ <control> CC MACRO STRIP (Filter Open / Warmth / Res / Atk / Rel / Vib)
    // ------------------------------------------------------------------------
    if (!inst->cc_macros.empty()) {
        const int nm = static_cast<int>(std::min<size_t>(inst->cc_macros.size(), 6));
        const float sw = std::max(app.sc(92.0f), (ImGui::GetContentRegionAvail().x - app.sc(4.0f) * static_cast<float>(nm - 1)) / static_cast<float>(nm));
        for (int mi = 0; mi < nm; ++mi) {
            if (mi > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
            const auto& m = inst->cc_macros[static_cast<size_t>(mi)];
            float pct = sy.sfz_cc_base(m.cc_num) * 100.0f;
            char fmt[64];
            std::snprintf(fmt, sizeof(fmt), "%s %%.0f%%%%", m.label.substr(0, 14).c_str());
            char cid[24];
            std::snprintf(cid, sizeof(cid), "##sfzcc%d", m.cc_num);
            ImGui::SetNextItemWidth(sw);
            if (ImGui::SliderFloat(cid, &pct, 0.0f, 100.0f, fmt)) {
                sy.set_sfz_cc_base(m.cc_num, pct * 0.01f);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                sy.set_sfz_cc_base(m.cc_num, m.default_val);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("SFZ CC%d: %s (Right-click resets to default %.0f%%)", m.cc_num, m.label.c_str(), m.default_val * 100.0f);
            }
        }
    }

    // ------------------------------------------------------------------------
    // ROW 3: INTERACTIVE CAD WAVEFORM CANVAS FOR SELECTED SFZ REGION
    // ------------------------------------------------------------------------
    if (!clip || clip->num_frames() == 0) {
        ImGui::TextColored(ImVec4(0.84f, 0.24f, 0.16f, 1.0f), "Missing audio file: %s", reg.sample_rel_path.c_str());
        return;
    }

    const uint32_t total_frames = clip->num_frames();
    const uint32_t sr = std::max(1u, clip->sample_rate());
    uint32_t r_start = std::min(reg.offset, total_frames > 64u ? total_frames - 64u : 0u);
    uint32_t r_end   = (reg.end > r_start + 32u && reg.end <= total_frames) ? reg.end : total_frames;
    const bool loop_active = (reg.loop_mode == audio_core::sampling::SfzLoopMode::LoopContinuous ||
                              reg.loop_mode == audio_core::sampling::SfzLoopMode::LoopSustain);
    uint32_t lp_start = std::clamp(reg.loop_start, r_start, r_end > 32u ? r_end - 32u : r_start);
    uint32_t lp_end   = (reg.loop_end > lp_start + 32u && reg.loop_end <= r_end) ? reg.loop_end : r_end;

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float wave_h = std::clamp(avail_h * 0.42f, 160.0f, 290.0f);
    const float w = std::max(320.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + wave_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::InvisibleButton("##CadSfzWaveCanvas", ImVec2(w, wave_h));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetMousePos();
    const ImGuiIO& io = ImGui::GetIO();

    app.sample_zoom = std::clamp(app.sample_zoom, 1.0f, 64.0f);
    const float vis_frac = 1.0f / app.sample_zoom;
    const float max_scroll = std::max(0.0f, 1.0f - vis_frac);
    app.sample_scroll = std::clamp(app.sample_scroll, 0.0f, max_scroll);

    const float pad_x = 10.0f, pad_top = 24.0f, pad_bot = 18.0f;
    const float iw = std::max(100.0f, w - pad_x * 2.0f);
    const float ih = std::max(60.0f, wave_h - pad_top - pad_bot);
    const float y_mid = p0.y + pad_top + ih * 0.5f;

    if (hovered && std::abs(io.MouseWheel) > 0.01f) {
        if (io.KeyShift) {
            app.sample_scroll = std::clamp(app.sample_scroll - io.MouseWheel * vis_frac * 0.15f, 0.0f, max_scroll);
        } else {
            const float cu = std::clamp((mp.x - (p0.x + pad_x)) / iw, 0.0f, 1.0f);
            const float cnorm = app.sample_scroll + cu * vis_frac;
            const float fac = (io.MouseWheel > 0.0f) ? 1.32f : (1.0f / 1.32f);
            app.sample_zoom = std::clamp(app.sample_zoom * fac, 1.0f, 64.0f);
            const float nv = 1.0f / app.sample_zoom;
            app.sample_scroll = std::clamp(cnorm - cu * nv, 0.0f, std::max(0.0f, 1.0f - nv));
        }
    }
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        const float dxn = -io.MouseDelta.x / iw * (1.0f / app.sample_zoom);
        app.sample_scroll = std::clamp(app.sample_scroll + dxn, 0.0f, std::max(0.0f, 1.0f - 1.0f / app.sample_zoom));
    }

    const double v_start_f = static_cast<double>(app.sample_scroll) * static_cast<double>(total_frames);
    const double v_end_f   = static_cast<double>(std::min(1.0f, app.sample_scroll + 1.0f / app.sample_zoom)) * static_cast<double>(total_frames);
    const double v_span_f  = std::max(1.0, v_end_f - v_start_f);

    auto f2x = [&](double fr) -> float {
        return p0.x + pad_x + static_cast<float>((fr - v_start_f) / v_span_f) * iw;
    };
    auto x2f = [&](float x) -> uint32_t {
        const double u = std::clamp(static_cast<double>(x - (p0.x + pad_x)) / static_cast<double>(iw), 0.0, 1.0);
        return static_cast<uint32_t>(std::clamp(std::llround(v_start_f + u * v_span_f), 0LL, static_cast<long long>(total_frames)));
    };

    dl->AddRectFilled(p0, p1, cad_col::kPaperBg, 2.0f);
    dl->AddRect(p0, p1, cad_col::kPaperBorder, 2.0f);
    dl->AddLine(ImVec2(p0.x + pad_x, y_mid), ImVec2(p0.x + pad_x + iw, y_mid), cad_col::kGridMajor, 1.0f);

    // Hit-test & drag S (offset), E (end), LS (loop_start), LE (loop_end) with Zero-Crossing Snap!
    const float xs = f2x(static_cast<double>(r_start));
    const float xe = f2x(static_cast<double>(r_end));
    const float xls = f2x(static_cast<double>(lp_start));
    const float xle = f2x(static_cast<double>(lp_end));

    int hover_h = 0;
    if (hovered) {
        const bool top_b = (mp.y <= p0.y + pad_top + 12.0f);
        const bool bot_b = (mp.y >= p1.y - pad_bot - 14.0f);
        if (std::abs(mp.x - xs) < (top_b ? 14.0f : 7.0f)) hover_h = 1;
        else if (std::abs(mp.x - xe) < (top_b ? 14.0f : 7.0f)) hover_h = 2;
        else if (loop_active && std::abs(mp.x - xls) < (bot_b ? 14.0f : 7.0f)) hover_h = 3;
        else if (loop_active && std::abs(mp.x - xle) < (bot_b ? 14.0f : 7.0f)) hover_h = 4;
    }
    if (hover_h != 0 || app.sfz_drag_handle != 0) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_h != 0) {
            app.sfz_drag_handle = hover_h;
        } else {
            // Single click waveform = audition exact region!
            sfz_player.request_audition_region(app.sfz_sel_region, 0.92f);
        }
    }
    if (app.sfz_drag_handle != 0) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            uint32_t target = x2f(mp.x);
            auto snap_zc = [&](uint32_t fr, uint32_t lo, uint32_t hi) -> uint32_t {
                if (io.KeyShift) return std::clamp(fr, lo, hi);
                uint32_t z = audio_core::analysis::TransientDetector::find_nearest_zero_crossing(
                    clip->channel(0), fr, 48, total_frames);
                return std::clamp(z, lo, hi);
            };
            if (app.sfz_drag_handle == 1) {
                r_start = snap_zc(target, 0u, r_end > 64u ? r_end - 64u : 0u);
                reg.offset = r_start;
                if (reg.loop_start < r_start) reg.loop_start = r_start;
            } else if (app.sfz_drag_handle == 2) {
                r_end = snap_zc(target, std::min(total_frames, r_start + 64u), total_frames);
                reg.end = r_end;
                if (reg.loop_end > r_end) reg.loop_end = r_end;
            } else if (app.sfz_drag_handle == 3) {
                lp_start = snap_zc(target, r_start, lp_end > r_start + 64u ? lp_end - 64u : r_start);
                reg.loop_start = lp_start;
            } else if (app.sfz_drag_handle == 4) {
                lp_end = snap_zc(target, std::min(r_end, lp_start + 64u), r_end);
                reg.loop_end = lp_end;
            }
        } else {
            app.sfz_drag_handle = 0;
        }
    }

    // Shade trimmed-out regions + active sustain loop + loop crossfade zone!
    const float wx0 = p0.x + pad_x, wx1 = p0.x + pad_x + iw;
    const float wy0 = p0.y + pad_top, wy1 = p1.y - pad_bot;
    if (xs > wx0) dl->AddRectFilled(ImVec2(wx0, wy0), ImVec2(std::min(xs, wx1), wy1), IM_COL32(30, 38, 52, 34));
    if (xe < wx1) dl->AddRectFilled(ImVec2(std::max(xe, wx0), wy0), ImVec2(wx1, wy1), IM_COL32(30, 38, 52, 34));
    if (loop_active) {
        const float lx0 = std::clamp(xls, wx0, wx1);
        const float lx1 = std::clamp(xle, wx0, wx1);
        if (lx1 > lx0) {
            dl->AddRectFilled(ImVec2(lx0, wy0), ImVec2(lx1, wy1), IM_COL32(18, 138, 126, 28));
            // Visualize exact loop_crossfade band right before loop_end!
            if (reg.loop_crossfade_sec > 0.0002f) {
                const double xf_f = std::min(static_cast<double>(reg.loop_crossfade_sec) * static_cast<double>(sr),
                                             static_cast<double>(lp_end - lp_start) * 0.48);
                const float xxf = std::clamp(f2x(static_cast<double>(lp_end) - xf_f), lx0, lx1);
                if (lx1 > xxf) {
                    dl->AddRectFilled(ImVec2(xxf, wy0), ImVec2(lx1, wy1), IM_COL32(217, 92, 23, 52));
                }
            }
        }
    }

    // Draw real-time peak waveform directly from AudioClip buffer (works instantaneously even for lazy-loaded SFZ clips!)
    const float* ch0 = clip->channel(0);
    const float* ch1 = (clip->num_channels() > 1) ? clip->channel(1) : ch0;
    const int px_cols = std::max(1, static_cast<int>(iw));
    const float half_h = ih * 0.46f;
    for (int px = 0; px < px_cols; ++px) {
        const double f0 = v_start_f + (static_cast<double>(px) / static_cast<double>(px_cols)) * v_span_f;
        const double f1 = v_start_f + (static_cast<double>(px + 1) / static_cast<double>(px_cols)) * v_span_f;
        const uint32_t i0 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(f0), 0, static_cast<int64_t>(total_frames - 1)));
        const uint32_t i1 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::ceil(f1)), static_cast<int64_t>(i0 + 1), static_cast<int64_t>(total_frames)));
        const uint32_t stride = std::max<uint32_t>(1u, (i1 - i0) / 32u);
        float mn = 0.0f, mx = 0.0f;
        for (uint32_t k = i0; k < i1; k += stride) {
            const float s = 0.5f * (ch0[k] + ch1[k]);
            if (s < mn) mn = s;
            if (s > mx) mx = s;
        }
        const float x = wx0 + static_cast<float>(px);
        const float y_hi = y_mid - std::clamp(mx, -1.0f, 1.0f) * half_h;
        const float y_lo = y_mid - std::clamp(mn, -1.0f, 1.0f) * half_h;
        const bool in_active = (i0 >= r_start && i0 <= r_end);
        const ImU32 col = in_active
            ? (reg.reverse ? IM_COL32(180, 74, 34, 215) : IM_COL32(18, 128, 118, 220))
            : IM_COL32(130, 140, 155, 110);
        dl->AddLine(ImVec2(x, y_hi), ImVec2(x, std::max(y_lo, y_hi + 1.0f)), col, 1.0f);
    }

    // Draw Start [S] / End [E] / Loop [LS..LE] handles
    auto draw_flag = [&](float fx, bool is_top, ImU32 col, const char* tag) {
        if (fx < wx0 - 2.0f || fx > wx1 + 2.0f) return;
        dl->AddLine(ImVec2(fx, wy0), ImVec2(fx, wy1), col, 2.0f);
        const float fy = is_top ? (p0.y + 4.0f) : (p1.y - 16.0f);
        dl->AddRectFilled(ImVec2(fx - 10.0f, fy), ImVec2(fx + 10.0f, fy + 14.0f), col, 2.0f);
        dl->AddText(ImVec2(fx - 7.0f, fy + 1.0f), IM_COL32(255, 255, 255, 255), tag);
    };
    draw_flag(xs, true, IM_COL32(31, 97, 217, 240), "S");
    draw_flag(xe, true, IM_COL32(204, 62, 46, 240), "E");
    if (loop_active) {
        draw_flag(xls, false, IM_COL32(18, 138, 126, 240), "LS");
        draw_flag(xle, false, IM_COL32(217, 110, 23, 240), "LE");
    }

    // Live SFZ Playhead Line!
    const float sfz_ph = sfz_player.last_playhead_norm();
    if (sfz_ph >= 0.0f && sfz_ph <= 1.0f) {
        const float px_ph = f2x(static_cast<double>(sfz_ph) * static_cast<double>(total_frames));
        if (px_ph >= wx0 && px_ph <= wx1) {
            dl->AddLine(ImVec2(px_ph, wy0), ImVec2(px_ph, wy1), IM_COL32(235, 84, 24, 245), 2.0f);
        }
    }

    // Top-right filename & zoom readout
    {
        char info[140];
        const float dur_ms = 1000.0f * static_cast<float>(r_end - r_start) / static_cast<float>(sr);
        std::snprintf(info, sizeof(info), "%s | %uHz %.0fms | Zoom %.1fx (Shift=NoSnap)",
                      std::filesystem::path(reg.sample_rel_path).filename().string().c_str(),
                      sr, dur_ms, app.sample_zoom);
        const ImVec2 tsz = ImGui::CalcTextSize(info);
        dl->AddText(ImVec2(p1.x - tsz.x - 10.0f, p0.y + 4.0f), IM_COL32(92, 102, 118, 225), info);
    }

    // ------------------------------------------------------------------------
    // ROW 4: 3-COLUMN DEEP SFZ REGION EDITOR (Loop/Mapping | Level/Pitch/Filter | Region DSP)
    // ------------------------------------------------------------------------
    const float bottom_h = app.sc(52.0f);
    const float cols_h = std::max(app.sc(155.0f), ImGui::GetContentRegionAvail().y - bottom_h - app.sc(6.0f));
    ImGui::BeginChild("##SfzColsScroll", ImVec2(0.0f, cols_h), false, ImGuiWindowFlags_HorizontalScrollbar);
    const float col_w = std::max(app.sc(230.0f), (ImGui::GetContentRegionAvail().x - app.sc(12.0f)) / 3.0f);
    const float inner_h = std::max(app.sc(148.0f), ImGui::GetContentRegionAvail().y - 2.0f);

    // COL 1: MAPPING, LOOP MODE & CROSSFADE
    ImGui::BeginChild("##SfzCol1", ImVec2(col_w, inner_h), true);
    ImGui::TextDisabled("01 // REGION MAPPING & LOOP");
    ImGui::Separator();
    ImGui::Text("Key: %d..%d (Root %d) | Vel: %d..%d",
                reg.lokey, reg.hikey, reg.pitch_keycenter, reg.lovel, reg.hivel);
    ImGui::TextDisabled("RR: %d/%d | Group: %d | OffBy: %d | Poly: %d",
                        reg.seq_position, reg.seq_length, reg.group, reg.off_by, reg.note_polyphony);

    int lm = static_cast<int>(reg.loop_mode);
    const char* lm_names[4] = {"No Loop", "One-Shot", "Loop Cont", "Loop Sust"};
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##sfz_lm", &lm, lm_names, 4)) {
        reg.loop_mode = static_cast<audio_core::sampling::SfzLoopMode>(std::clamp(lm, 0, 3));
        if ((reg.loop_mode == audio_core::sampling::SfzLoopMode::LoopContinuous ||
             reg.loop_mode == audio_core::sampling::SfzLoopMode::LoopSustain) &&
            reg.loop_end <= reg.loop_start + 32u) {
            reg.loop_start = r_start + (r_end - r_start) / 4u;
            reg.loop_end = r_end;
        }
    }

    float xf_ms = reg.loop_crossfade_sec * 1000.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##sfz_xf", &xf_ms, 0.0f, 100.0f, "Loop XFade: %.1f ms")) {
        reg.loop_crossfade_sec = xf_ms * 0.001f;
    }

    const float hw1 = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
    if (ImGui::Button("Reset S/E", ImVec2(hw1, sh))) {
        reg.offset = 0;
        reg.end = total_frames;
        app.sample_zoom = 1.0f;
        app.sample_scroll = 0.0f;
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("XFade -> All", ImVec2(hw1, sh))) {
        for (auto& rr : inst->regions) {
            if (rr.loop_mode == audio_core::sampling::SfzLoopMode::LoopContinuous ||
                rr.loop_mode == audio_core::sampling::SfzLoopMode::LoopSustain) {
                rr.loop_crossfade_sec = reg.loop_crossfade_sec;
            }
        }
        app.status_banner = "Applied Loop Crossfade to all looped SFZ regions!";
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Applies this Loop XFade duration to every looped region in this SFZ");
    ImGui::EndChild();

    ImGui::SameLine(0.0f, app.sc(6.0f));

    // COL 2: LEVEL, PAN, PITCH & FILTER (PER-REGION!)
    ImGui::BeginChild("##SfzCol2", ImVec2(col_w, inner_h), true);
    ImGui::TextDisabled("02 // LEVEL, PAN & PITCH (REGION)");
    ImGui::Separator();
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::SliderFloat("##sfz_vol", &reg.volume_db, -24.0f, 12.0f, "Volume: %+.1f dB");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) reg.volume_db = 0.0f;

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::SliderFloat("##sfz_pan", &reg.pan, -100.0f, 100.0f, "Pan: %+.0f%%");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) reg.pan = 0.0f;

    const float hw2 = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
    ImGui::SetNextItemWidth(hw2);
    ImGui::SliderInt("##sfz_tr", &reg.transpose, -24, 24, "Semi: %+d");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) reg.transpose = 0;
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(hw2);
    ImGui::SliderFloat("##sfz_ct", &reg.tune_cents, -100.0f, 100.0f, "Fine: %+.0fct");
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) reg.tune_cents = 0.0f;

    ImGui::SetNextItemWidth(hw2);
    ImGui::SliderFloat("##sfz_cut", &reg.cutoff_hz, 80.0f, 20000.0f, "Cut: %.0fHz", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::Checkbox("Reverse", &reg.reverse);

    // Per-Region / Per-Key Internal FX Chain Routing (output=0..4)
    {
        int out_b = std::clamp(reg.output, 0, kNumSfzFxChains);
        std::string out_lbls[5] = {
            "Main (Dry)",
            std::string("FX 1: ") + sy.sfz_chain(0).name,
            std::string("FX 2: ") + sy.sfz_chain(1).name,
            std::string("FX 3: ") + sy.sfz_chain(2).name,
            std::string("FX 4: ") + sy.sfz_chain(3).name
        };
        const char* out_c[5] = {
            out_lbls[0].c_str(), out_lbls[1].c_str(), out_lbls[2].c_str(),
            out_lbls[3].c_str(), out_lbls[4].c_str()
        };
        const float out_w = std::max(app.sc(92.0f), ImGui::GetContentRegionAvail().x - app.sc(98.0f));
        ImGui::SetNextItemWidth(out_w);
        if (ImGui::Combo("##sfz_fxout", &out_b, out_c, 5)) {
            app.set_sfz_region_output(app.selected_ch, app.sfz_sel_region, out_b, app.sfz_route_all_key_layers);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Route this sample (or all velocity/RR layers on this key) to an internal FX Chain 1..4.\nAll chains sum cleanly back into CH%d!", app.selected_ch + 1);
        }
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::Checkbox("Key##sfz_rk", &app.sfz_route_all_key_layers);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Apply FX Out to ALL velocity & round-robin layers sharing this drum key!");
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("FX>")) app.sfz_workbench_submode = 1;
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, app.sc(6.0f));

    // COL 3: DIRECT SAMPLE DSP ON THIS SFZ REGION (COPY-ON-WRITE!)
    ImGui::BeginChild("##SfzCol3", ImVec2(col_w, inner_h), true);
    ImGui::TextDisabled("03 // REGION SAMPLE DSP (SAFE COPY)");
    ImGui::Separator();
    const float bw3 = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;
    if (ImGui::Button("Normalize", ImVec2(bw3, bh))) app.sfz_process_region_clip(app.selected_ch, app.sfz_sel_region, 0);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Fade In", ImVec2(bw3, bh)))   app.sfz_process_region_clip(app.selected_ch, app.sfz_sel_region, 2);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Fade Out", ImVec2(bw3, bh)))  app.sfz_process_region_clip(app.selected_ch, app.sfz_sel_region, 3);

    if (ImGui::Button("Crop [S..E]", ImVec2(bw3, bh))) app.sfz_process_region_clip(app.selected_ch, app.sfz_sel_region, 5);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("DC Remove", ImVec2(bw3, bh)))   app.sfz_process_region_clip(app.selected_ch, app.sfz_sel_region, 1);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("De-Click", ImVec2(bw3, bh)))    app.sfz_process_region_clip(app.selected_ch, app.sfz_sel_region, 4);

    if (ImGui::Button("Extract Region -> New Choppable Track", ImVec2(-1.0f, bh))) {
        app.sfz_extract_region_to_new_track(app.selected_ch, app.sfz_sel_region);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Spawns a clean standalone Sample Track from this SFZ region so you can transient-slice, beat-sync & mangle it!");
    }
    ImGui::EndChild();
    ImGui::EndChild(); // ##SfzColsScroll
    } else {
        // ====================================================================
        // INTERNAL IN-INSTRUMENT SFZ FX CHAINS STUDIO (FX 1..4 -> SUM TO CH#)
        // ====================================================================
        ImGui::TextDisabled("Internal FX Chains -> sum cleanly back into CH%d  ·  Right-click any knob to wire ENV A/B/LFO/Chaos!", app.selected_ch + 1);
        ImGui::SameLine(0.0f, app.sc(8.0f));
        if (ImGui::Button("MOD / ENV ->", ImVec2(0.0f, sh))) {
            app.view = Perspective::Modulation;
            app.mod_tab_submode = 0;
        }
        ImGui::SameLine(0.0f, app.sc(4.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("Save .sfz##fx_save", ImVec2(0.0f, sh))) {
            app.sfz_save_edited(app.selected_ch);
        }
        ImGui::PopStyleColor(2);

        ImGui::Spacing();
        const float bottom_h = app.sc(54.0f);
        const float deck_h = std::max(app.sc(240.0f), ImGui::GetContentRegionAvail().y - bottom_h - app.sc(6.0f));
        ImGui::BeginChild("##SfzFxDeckScroll", ImVec2(0.0f, deck_h), false, ImGuiWindowFlags_HorizontalScrollbar);

        auto& dsp = *ch.ode_lpg;
        const float gap = app.sc(6.0f);
        const float card_w = std::max(app.sc(210.0f), (ImGui::GetContentRegionAvail().x - gap * 3.0f) / 4.0f);
        const float card_h = std::max(app.sc(228.0f), ImGui::GetContentRegionAvail().y - 2.0f);

        for (int ci = 0; ci < kNumSfzFxChains; ++ci) {
            if (ci > 0) ImGui::SameLine(0.0f, gap);
            auto& chn = sy.sfz_chain(ci);
            ImGui::PushID(700 + ci);

            ImGui::BeginChild("##SfzFxCard", ImVec2(card_w, card_h), true);
            const ImVec2 cp0 = ImGui::GetWindowPos();
            ImGui::GetWindowDrawList()->AddRectFilled(
                cp0, ImVec2(cp0.x + card_w, cp0.y + 3.0f), kChainAccentU32[ci + 1], 1.0f);

            // Header: Chain Name + BYP + MUTE
            const float hdr_btn_w = app.sc(34.0f);
            ImGui::SetNextItemWidth(std::max(app.sc(64.0f), ImGui::GetContentRegionAvail().x - hdr_btn_w * 2.0f - app.sc(10.0f)));
            ImGui::InputText("##chn_nm", chn.name, sizeof(chn.name));

            ImGui::SameLine(0.0f, app.sc(3.0f));
            bool byp = chn.bypass.load(std::memory_order_relaxed);
            if (byp) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.46f, 0.09f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button("BYP", ImVec2(hdr_btn_w, sh))) chn.bypass.store(!byp, std::memory_order_relaxed);
            if (byp) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Bypass FX processing on FX %d (signal still passes dry!)", ci + 1);

            ImGui::SameLine(0.0f, app.sc(3.0f));
            bool mut = chn.muted.load(std::memory_order_relaxed);
            if (mut) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.22f, 0.20f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button("M", ImVec2(hdr_btn_w * 0.85f, sh))) chn.muted.store(!mut, std::memory_order_relaxed);
            if (mut) ImGui::PopStyleColor(2);

            // Live Mini Peak Meter + Assigned Keys Summary
            {
                const float pk = std::clamp(chn.tel_peak.load(std::memory_order_relaxed), 0.0f, 1.0f);
                const ImVec2 mp0 = ImGui::GetCursorScreenPos();
                const float mw = ImGui::GetContentRegionAvail().x;
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(mp0, ImVec2(mp0.x + mw, mp0.y + 4.0f), IM_COL32(28, 34, 44, 24), 1.0f);
                if (pk > 0.004f) {
                    dl->AddRectFilled(mp0, ImVec2(mp0.x + mw * std::min(1.0f, pk), mp0.y + 4.0f), kChainAccentU32[ci + 1], 1.0f);
                }
                ImGui::Dummy(ImVec2(mw, 5.0f));
            }

            // Build concise fed-keys summary (e.g. "Snare, Rim (12)" or "Empty")
            std::string fed;
            int fed_regs = 0;
            std::vector<int> seen_keys;
            for (const auto& rr : inst->regions) {
                if (rr.output != ci + 1) continue;
                ++fed_regs;
                if (std::find(seen_keys.begin(), seen_keys.end(), rr.lokey) == seen_keys.end()) {
                    seen_keys.push_back(rr.lokey);
                    if (seen_keys.size() <= 3) {
                        if (!fed.empty()) fed += ", ";
                        const char* gm = audio_core::sampling::sfz_detail::gm_drum_name(rr.lokey);
                        fed += (inst->is_drum_kit && gm) ? std::string(gm) : midi_to_note_name(rr.lokey);
                    }
                }
            }
            if (fed_regs > 0) {
                if (seen_keys.size() > 3) fed += " +" + std::to_string(seen_keys.size() - 3);
                ImGui::TextColored(kChainAccentV4[ci + 1], "In: %s (%d)", fed.c_str(), fed_regs);
            } else {
                ImGui::TextDisabled("In: Empty (R-Click pad below -> FX %d)", ci + 1);
            }
            ImGui::Separator();

            // 1. FILTER (Off / LP / HP / BP) + Modulated Cutoff + Res
            int fm = std::clamp(chn.filter_mode.load(std::memory_order_relaxed), 0, 3);
            static constexpr const char* kFmLbl[4] = {"Off", "LP", "HP", "BP"};
            const float fbw = (ImGui::GetContentRegionAvail().x - 9.0f) / 4.0f;
            for (int fi = 0; fi < 4; ++fi) {
                if (fi > 0) ImGui::SameLine(0.0f, 3.0f);
                const bool act = (fm == fi);
                if (act) {
                    ImGui::PushStyleColor(ImGuiCol_Button, kChainAccentV4[ci + 1]);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                if (ImGui::Button(kFmLbl[fi], ImVec2(fbw, sh * 0.88f))) {
                    chn.filter_mode.store(fi, std::memory_order_relaxed);
                }
                if (act) ImGui::PopStyleColor(2);
            }

            float fc = chn.cutoff_hz.load(std::memory_order_relaxed);
            const float hw = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.58f;
            ImGui::SetNextItemWidth(hw);
            if (ImGui::SliderFloat("##fc", &fc, 40.0f, 18000.0f, "Cut %.0fHz", ImGuiSliderFlags_Logarithmic)) {
                chn.cutoff_hz.store(fc, std::memory_order_relaxed);
                if (fm == 0) chn.filter_mode.store(1, std::memory_order_relaxed);
            }
            {
                const float bn = std::clamp(std::log(std::max(40.0f, fc) / 40.0f) / std::log(18000.0f / 40.0f), 0.0f, 1.0f);
                const float eff_fc = chn.tel_eff_cutoff.load(std::memory_order_relaxed);
                const float en = std::clamp(std::log(std::max(40.0f, eff_fc) / 40.0f) / std::log(18000.0f / 40.0f), 0.0f, 1.0f);
                char mid[24];
                std::snprintf(mid, sizeof(mid), "##cm_sfxfc_%d", ci);
                attach_cross_mod_overlay(app, dsp, sfz_fx_mod_dst(ci, 0), bn, en, mid);
            }
            ImGui::SameLine(0.0f, 4.0f);
            float qv = chn.res.load(std::memory_order_relaxed);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##q", &qv, 0.5f, 6.0f, "Q %.2f")) {
                chn.res.store(qv, std::memory_order_relaxed);
            }

            // 2. PURESTDRIVE SATURATION (Modulated!)
            float drv = chn.drive.load(std::memory_order_relaxed);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##drv", &drv, 0.0f, 1.0f, "Drive %.0f%%")) {
                chn.drive.store(drv, std::memory_order_relaxed);
            }
            {
                char mid[24];
                std::snprintf(mid, sizeof(mid), "##cm_sfxdr_%d", ci);
                attach_cross_mod_overlay(app, dsp, sfz_fx_mod_dst(ci, 1), drv,
                                         chn.tel_eff_drive.load(std::memory_order_relaxed), mid);
            }

            // 3. WASM3 / AIRWINDOWS FX SLOT (519 Plugins, P1 & P2 Modulated!)
            ImGui::Spacing();
            const std::string wlbl = chn.wasm_fx
                ? chn.wasm_fx->plugin_name()
                : ("+ WASM FX (" + std::to_string(app.wasm_fx_entries.size()) + ")");
            const float wpick_w = chn.wasm_fx
                ? std::max(app.sc(72.0f), ImGui::GetContentRegionAvail().x - app.sc(54.0f))
                : -1.0f;
            if (ImGui::Button((wlbl + "##wpick").c_str(), ImVec2(wpick_w, sh))) {
                s_sfz_wasm_chain = ci;
                open_sfz_wasm_browser = true;
            }
            if (chn.wasm_fx) {
                ImGui::SameLine(0.0f, 3.0f);
                bool wb = chn.wasm_fx->is_bypassed();
                if (wb) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.46f, 0.09f, 0.85f));
                if (ImGui::Button("B##wb", ImVec2(app.sc(24.0f), sh))) chn.wasm_fx->set_bypassed(!wb);
                if (wb) ImGui::PopStyleColor();
                ImGui::SameLine(0.0f, 3.0f);
                if (ImGui::Button("X##wx", ImVec2(app.sc(24.0f), sh))) {
                    app.unload_sfz_chain_wasm(app.selected_ch, ci);
                }
            }

            if (chn.wasm_fx && chn.wasm_fx->num_params() > 0) {
                const int np = chn.wasm_fx->num_params();
                const float params_h = std::max(app.sc(42.0f), ImGui::GetContentRegionAvail().y - app.sc(68.0f));
                ImGui::BeginChild("##WParams", ImVec2(0.0f, params_h), false);
                for (int p = 0; p < np; ++p) {
                    float pv = chn.wasm_fx->get_parameter(static_cast<uint32_t>(p));
                    char pfmt[64];
                    std::snprintf(pfmt, sizeof(pfmt), "%s: %%.0f%%%%", chn.wasm_fx->param_label(p).substr(0, 14).c_str());
                    float pct = pv * 100.0f;
                    char pid[24];
                    std::snprintf(pid, sizeof(pid), "##wp%d", p);
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::SliderFloat(pid, &pct, 0.0f, 100.0f, pfmt)) {
                        chn.wasm_fx->set_parameter(static_cast<uint32_t>(p), pct * 0.01f);
                    }
                    if (p < 2) {
                        const float mod_off = dsp.sfz_fx_mod_offset(ci, 3 + p);
                        const float en = std::clamp(pv + mod_off, 0.0f, 1.0f);
                        char mid[28];
                        std::snprintf(mid, sizeof(mid), "##cm_sfxw_%d_%d", ci, p);
                        attach_cross_mod_overlay(app, dsp, sfz_fx_mod_dst(ci, 3 + p), pv, en, mid);
                    }
                }
                ImGui::EndChild();
            }

            // 4. OUTPUT GAIN (Modulated!) + PAN + 1-CLICK ENV A/B TRIGGER ISOLATION
            ImGui::Separator();
            float gn = chn.gain.load(std::memory_order_relaxed);
            float gn_pct = gn * 100.0f;
            const float ghw = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.55f;
            ImGui::SetNextItemWidth(ghw);
            if (ImGui::SliderFloat("##gn", &gn_pct, 0.0f, 150.0f, "Gain %.0f%%")) {
                chn.gain.store(gn_pct * 0.01f, std::memory_order_relaxed);
            }
            {
                char mid[24];
                std::snprintf(mid, sizeof(mid), "##cm_sfxgn_%d", ci);
                attach_cross_mod_overlay(app, dsp, sfz_fx_mod_dst(ci, 2),
                                         std::clamp(gn / 1.5f, 0.0f, 1.0f),
                                         std::clamp(chn.tel_eff_gain.load(std::memory_order_relaxed) / 1.5f, 0.0f, 1.0f), mid);
            }
            ImGui::SameLine(0.0f, 4.0f);
            float pv = chn.pan.load(std::memory_order_relaxed) * 100.0f;
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##pn", &pv, -100.0f, 100.0f, "Pan %+.0f")) {
                chn.pan.store(pv * 0.01f, std::memory_order_relaxed);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) chn.pan.store(0.0f, std::memory_order_relaxed);

            // 1-Click ENV A / ENV B Trigger Isolation toggles (so Kick doesn't steal Snare's ENV!)
            const bool ea_here = (dsp.env_a_trig_bus() == ci + 1);
            const bool eb_here = (dsp.env_b_trig_bus() == ci + 1);
            const float tbw = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
            if (ea_here) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(ea_here ? "ENV A: Here" : "Trig ENV A", ImVec2(tbw, sh * 0.86f))) {
                dsp.set_env_a_trig_bus(ea_here ? -1 : (ci + 1));
            }
            if (ea_here) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lock ENV A so it ONLY triggers on hits routed to FX %d (click again for Any Hit)", ci + 1);

            ImGui::SameLine(0.0f, 4.0f);
            if (eb_here) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.31f, 0.43f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(eb_here ? "ENV B: Here" : "Trig ENV B", ImVec2(tbw, sh * 0.86f))) {
                dsp.set_env_b_trig_bus(eb_here ? -1 : (ci + 1));
            }
            if (eb_here) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lock ENV B so it ONLY triggers on hits routed to FX %d (click again for Any Hit)", ci + 1);

            ImGui::EndChild(); // ##SfzFxCard
            ImGui::PopID();
        }
        ImGui::EndChild(); // ##SfzFxDeckScroll
    }

    // ------------------------------------------------------------------------
    // ROW 5: BOTTOM QUICK-PLAY STRIP (GM DRUM PADS — RIGHT-CLICK TO ROUTE -> FX 1..4!)
    // ------------------------------------------------------------------------
    ImGui::BeginChild("##SfzQuickStrip", ImVec2(0.0f, 0.0f), true, ImGuiWindowFlags_HorizontalScrollbar);
    if (inst->is_drum_kit && !inst->drum_keys.empty()) {
        ImGui::TextDisabled("GM KIT (R-Click -> FX 1..4):");
        for (size_t di = 0; di < inst->drum_keys.size(); ++di) {
            ImGui::SameLine(0.0f, app.sc(4.0f));
            const int dk = inst->drum_keys[di];
            const bool is_cur_k = (dk >= reg.lokey && dk <= reg.hikey);
            int key_out = 0;
            for (const auto& rr : inst->regions) {
                if (dk >= rr.lokey && dk <= rr.hikey && rr.output > 0) { key_out = rr.output; break; }
            }
            const ImVec2 pbp0 = ImGui::GetCursorScreenPos();
            if (is_cur_k) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            } else if (key_out > 0) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(kChainAccentV4[key_out].x, kChainAccentV4[key_out].y, kChainAccentV4[key_out].z, 0.16f));
                ImGui::PushStyleColor(ImGuiCol_Text, kChainAccentV4[key_out]);
            }
            char dlbl[64];
            const std::string& dn = (di < inst->drum_key_names.size()) ? inst->drum_key_names[di] : midi_to_note_name(dk);
            if (key_out > 0) std::snprintf(dlbl, sizeof(dlbl), "%d %s [FX%d]##sfzdk%zu", dk, dn.substr(0, 9).c_str(), key_out, di);
            else std::snprintf(dlbl, sizeof(dlbl), "%d %s##sfzdk%zu", dk, dn.substr(0, 10).c_str(), di);
            if (ImGui::Button(dlbl, ImVec2(0.0f, app.sc(30.0f)))) {
                app.audition_channel(app.selected_ch, dk, 0.92f, false);
            }
            if (is_cur_k || key_out > 0) ImGui::PopStyleColor(2);
            if (key_out > 0) {
                const ImVec2 bsz = ImGui::GetItemRectSize();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(pbp0.x + 2.0f, pbp0.y + bsz.y - 3.0f),
                    ImVec2(pbp0.x + bsz.x - 2.0f, pbp0.y + bsz.y),
                    kChainAccentU32[key_out], 1.0f);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_pad_ctx_key = dk;
                s_pad_ctx_name = dn;
                open_pad_ctx = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Left-Click: Audition %s (MIDI %d)\nRight-Click: Route all layers of this drum -> Main or FX 1..4", dn.c_str(), dk);
            }
        }
    } else {
        static float s_test_vel = 0.85f;
        ImGui::TextDisabled("AUDITION VEL:");
        ImGui::SameLine(0.0f, app.sc(4.0f));
        const float vels[3] = {0.28f, 0.62f, 0.96f};
        const char* vlbls[3] = {"Soft", "Mid", "Hard"};
        for (int vi = 0; vi < 3; ++vi) {
            if (vi > 0) ImGui::SameLine(0.0f, app.sc(2.0f));
            const bool sel_v = (std::abs(s_test_vel - vels[vi]) < 0.1f);
            if (sel_v) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(vlbls[vi], ImVec2(0.0f, app.sc(30.0f)))) s_test_vel = vels[vi];
            if (sel_v) ImGui::PopStyleColor(2);
        }
        const int base_oct = std::clamp(reg.pitch_keycenter / 12, 2, 5) * 12;
        for (int s = 0; s <= 12; ++s) {
            ImGui::SameLine(0.0f, app.sc(3.0f));
            const int m = std::clamp(base_oct + s, 12, 96);
            const bool is_cur = (m >= reg.lokey && m <= reg.hikey);
            if (is_cur) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            char klbl[24];
            std::snprintf(klbl, sizeof(klbl), "%s##sfzk%d", midi_to_note_name(m).c_str(), m);
            if (ImGui::Button(klbl, ImVec2(app.sc(42.0f), app.sc(30.0f)))) {
                app.audition_channel(app.selected_ch, m, s_test_vel, false);
            }
            if (is_cur) ImGui::PopStyleColor(2);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                s_pad_ctx_key = m;
                s_pad_ctx_name = midi_to_note_name(m);
                open_pad_ctx = true;
            }
        }
    }
    ImGui::EndChild();

    // ========================================================================
    // OUTER-SCOPE POPUPS (Guaranteed reliable opening from any child/ID!)
    // ========================================================================
    if (open_pad_ctx) ImGui::OpenPopup("##SfzPadRouteCtx");
    if (ImGui::BeginPopup("##SfzPadRouteCtx")) {
        ImGui::TextDisabled("Route '%s' (MIDI %d) ->", s_pad_ctx_name.c_str(), s_pad_ctx_key);
        ImGui::Separator();
        int cur_bus = 0;
        for (const auto& rr : inst->regions) {
            if (s_pad_ctx_key >= rr.lokey && s_pad_ctx_key <= rr.hikey) { cur_bus = rr.output; break; }
        }
        if (ImGui::MenuItem("Main (Dry / Track Direct)", nullptr, cur_bus == 0)) {
            app.set_sfz_key_output(app.selected_ch, s_pad_ctx_key, 0);
        }
        for (int ci = 0; ci < kNumSfzFxChains; ++ci) {
            char mlbl[64];
            std::snprintf(mlbl, sizeof(mlbl), "FX %d  (%s)", ci + 1, sy.sfz_chain(ci).name);
            if (ImGui::MenuItem(mlbl, nullptr, cur_bus == ci + 1)) {
                app.set_sfz_key_output(app.selected_ch, s_pad_ctx_key, ci + 1);
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Open FX Chains Studio")) {
            app.sfz_workbench_submode = 1;
        }
        ImGui::EndPopup();
    }

    if (open_sfz_wasm_browser) ImGui::OpenPopup("##SfzFxWasmBrowserPopup");
    ImGui::SetNextWindowSize(ImVec2(app.sc(420.0f), app.sc(430.0f)), ImGuiCond_Appearing);
    if (ImGui::BeginPopup("##SfzFxWasmBrowserPopup")) {
        const int target_ci = std::clamp(s_sfz_wasm_chain, 0, kNumSfzFxChains - 1);
        auto& target_chn = sy.sfz_chain(target_ci);
        ImGui::Text("SFZ FX %d (%s) // WASM3 & AIRWINDOWS FX", target_ci + 1, target_chn.name);
        ImGui::Separator();

        ImGui::SetNextItemWidth(app.sc(210.0f));
        ImGui::InputTextWithHint("##sfz_wsearch", "Search Reverb, Tape, Drive, EQ...", s_sfz_wasm_search, sizeof(s_sfz_wasm_search));
        ImGui::SameLine(0.0f, 4.0f);
        if (s_sfz_wasm_curated) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::SmallButton("Curated")) s_sfz_wasm_curated = !s_sfz_wasm_curated;
        if (s_sfz_wasm_curated) ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("Clear")) {
            app.unload_sfz_chain_wasm(app.selected_ch, target_ci);
            ImGui::CloseCurrentPopup();
        }

        static constexpr const char* kCats[] = {
            "All", "Sovereign", "Reverb", "Delay", "Saturation", "Tape", "Dynamics", "EQ/Filter", "Lo-Fi", "Modulation", "Console", "Stereo"
        };
        static constexpr int kNumCats = static_cast<int>(sizeof(kCats) / sizeof(kCats[0]));
        for (int ci = 0; ci < kNumCats; ++ci) {
            if (ci > 0 && ci != 6) ImGui::SameLine(0.0f, 3.0f);
            const bool sel = (s_sfz_wasm_cat == ci);
            if (sel) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.22f, 0.32f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::SmallButton(kCats[ci])) s_sfz_wasm_cat = ci;
            if (sel) ImGui::PopStyleColor(2);
        }

        std::string q(s_sfz_wasm_search);
        std::transform(q.begin(), q.end(), q.begin(), [](unsigned char x) { return static_cast<char>(std::tolower(x)); });
        const char* want_cat = kCats[std::clamp(s_sfz_wasm_cat, 0, kNumCats - 1)];
        std::vector<size_t> filtered;
        filtered.reserve(app.wasm_fx_entries.size());
        for (size_t i = 0; i < app.wasm_fx_entries.size(); ++i) {
            const auto& e = app.wasm_fx_entries[i];
            if (s_sfz_wasm_curated && !e.recommended) continue;
            if (s_sfz_wasm_cat > 0 && e.category != want_cat) continue;
            if (!q.empty()) {
                std::string nl = e.name;
                std::transform(nl.begin(), nl.end(), nl.begin(), [](unsigned char x) { return static_cast<char>(std::tolower(x)); });
                if (nl.find(q) == std::string::npos) continue;
            }
            filtered.push_back(i);
        }

        ImGui::TextDisabled("%zu plugins", filtered.size());
        if (ImGui::BeginChild("##SfzWasmList", ImVec2(0.0f, -1.0f), false)) {
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(filtered.size()));
            while (clip.Step()) {
                for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row) {
                    const auto& e = app.wasm_fx_entries[filtered[static_cast<size_t>(row)]];
                    const bool is_cur = (target_chn.wasm_fx && target_chn.wasm_path == e.path.string());
                    char rlbl[128];
                    std::snprintf(rlbl, sizeof(rlbl), "%s  [%s]##sfzw%d", e.name.c_str(), e.category.c_str(), row);
                    if (ImGui::Selectable(rlbl, is_cur)) {
                        app.load_sfz_chain_wasm(app.selected_ch, target_ci, e.path.string());
                        ImGui::CloseCurrentPopup();
                    }
                }
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
}

inline void render_sample_editor_view(GrooveApp& app) {
    ImGui::BeginChild("##CadSampleEditorRoot", ImVec2(0, 0), true);

    auto& ch = app.channels[app.selected_ch];

    // ========================================================================
    // TOP HEADER: CHANNEL PICKER + CLIP METADATA + QUICK BROWSE
    // ========================================================================
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();
    // Instrument Sub-Tab Switcher: [ SAMPLE | LOOP DECK | SYNTH | PHRASES ]
    render_instrument_subtab_bar(app, Perspective::SampleEditor);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::TextDisabled("//");
    for (int c = 0; c < app.num_channels; ++c) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool sel = (app.selected_ch == c);
        const bool has_wav = (app.channels[c].kind == ChannelKind::SampleSlot && app.channels[c].seq->clip() != nullptr);
        const bool has_sfz = app.is_sfz_channel(c);
        const auto& pch = app.channels[c];
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pch.accent_rgb[0], pch.accent_rgb[1], pch.accent_rgb[2], 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        const std::string clbl = app.channel_short_pill(c);
        ImGui::PushID(400 + c);
        if (ImGui::Button(clbl.c_str(), ImVec2(0.0f, sh))) {
            app.selected_ch = c;
            app.tracker_ch = c;
            app.sample_sel_slice = 0;
            app.sample_has_sel = false;
            app.sample_zoom = 1.0f;
            app.sample_scroll = 0.0f;
        }
        ImGui::PopID();
        if (sel) ImGui::PopStyleColor(2);
        const ImVec2 bsz = ImGui::GetItemRectSize();
        if (!sel) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(bp0.x + 2.0f, bp0.y + bsz.y - 3.0f),
                ImVec2(bp0.x + bsz.x - 2.0f, bp0.y + bsz.y),
                ImGui::ColorConvertFloat4ToU32(ImVec4(pch.accent_rgb[0], pch.accent_rgb[1], pch.accent_rgb[2], 0.85f)), 1.0f);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", app.channel_display_name(c, true, true).c_str());
        if (has_wav || has_sfz) {
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(bp0.x + bsz.x - 3.5f, bp0.y + 3.5f), 2.5f,
                sel ? IM_COL32(255, 255, 255, 235) : (has_sfz ? IM_COL32(18, 150, 136, 240) : cad_col::kSignal));
        }
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    if (ImGui::Button("Browse Audio/SFZ...", ImVec2(0.0f, sh))) {
        app.show_browser = true;
        app.show_matrix = false;
    }

    if (app.is_sfz_channel(app.selected_ch)) {
        auto inst = ch.synth->sfz().instrument();
        if (inst) {
            ImGui::SameLine(0.0f, app.sc(10.0f));
            ImGui::TextColored(ImVec4(0.08f, 0.56f, 0.50f, 1.0f), "SFZ: %s  [%s | %zu reg | %zu files]",
                               inst->name.c_str(), inst->is_drum_kit ? "DRUM KIT" : "SYNTH",
                               inst->regions.size(), inst->unique_samples_loaded);
        }
        ImGui::Separator();
        render_sfz_sample_workbench(app);
        ImGui::EndChild();
        return;
    }

    auto clip = (ch.kind == ChannelKind::SampleSlot) ? ch.seq->clip() : nullptr;
    if (clip && clip->num_frames() > 0) {
        const float dur_sec = static_cast<float>(clip->num_frames()) / static_cast<float>(std::max(1u, clip->sample_rate()));
        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::TextDisabled("%s | %uHz %.2fs (%zu sl)",
                            ch.wav_filename.empty() ? clip->name().c_str() : ch.wav_filename.c_str(),
                            clip->sample_rate(), dur_sec, clip->slices().size());
    }
    ImGui::Separator();

    // ========================================================================
    // EMPTY / SYNTH PLACEHOLDER STATE
    // ========================================================================
    if (!clip || clip->num_frames() == 0) {
        ImGui::Spacing();
        ImGui::Spacing();
        if (ch.kind == ChannelKind::SynthVoice) {
            ImGui::Text("CH%d is currently a PolyBLEP Synth track.", app.selected_ch + 1);
            ImGui::TextDisabled("Pick one of your Sample Slots (S1..S4) above, drop a .WAV file onto the window, or switch this track:");
            ImGui::Spacing();
            if (ImGui::Button("Open Sample Browser (.WAV)", ImVec2(220.0f, 30.0f))) {
                ch.kind = ChannelKind::SampleSlot;
                app.show_browser = true;
                app.show_matrix = false;
            }
            for (int c = 0; c < app.num_channels; ++c) {
                if (app.channels[c].kind == ChannelKind::SampleSlot && app.channels[c].seq->clip()) {
                    ImGui::SameLine(0.0f, 8.0f);
                    char jlbl[40];
                    std::snprintf(jlbl, sizeof(jlbl), "Jump to S%d (%s)", c + 1, app.channels[c].wav_filename.c_str());
                    if (ImGui::Button(jlbl, ImVec2(220.0f, 30.0f))) {
                        app.selected_ch = c;
                        app.tracker_ch = c;
                        app.sample_sel_slice = 0;
                        app.sample_has_sel = false;
                    }
                    break;
                }
            }
        } else {
            ImGui::Text("Sample Slot S%d is empty.", app.selected_ch + 1);
            ImGui::TextDisabled("Load a drum loop, breakbeat, or one-shot .WAV to trim, loop, detect transients, beat-sync, and chop.");
            ImGui::Spacing();
            if (ImGui::Button("Browse .WAV Samples...", ImVec2(220.0f, 30.0f))) {
                app.show_browser = true;
                app.show_matrix = false;
            }
        }
        ImGui::EndChild();
        return;
    }

    // Ensure at least 1 slice exists
    if (clip->slices().empty()) {
        app.sample_clear_slices(app.selected_ch);
    }
    const uint32_t total_frames = clip->num_frames();
    const uint32_t sr = std::max(1u, clip->sample_rate());
    int num_slices = static_cast<int>(clip->slices().size());
    app.sample_sel_slice = std::clamp(app.sample_sel_slice, 0, std::max(0, num_slices - 1));

    // Resolve active Sample Region [reg_start .. reg_end] & Loop Region [lp_start .. lp_end]
    uint32_t reg_start = std::min(ch.seq->sample_start_frame(), total_frames > 64u ? total_frames - 64u : 0u);
    uint32_t reg_end_raw = ch.seq->sample_end_frame();
    uint32_t reg_end = (reg_end_raw > reg_start + 32u && reg_end_raw <= total_frames) ? reg_end_raw : total_frames;

    const auto loop_mode = ch.seq->loop_mode();
    const bool loop_active = (loop_mode != audio_core::sequencer::LoopMode::Off);
    uint32_t lp_start = std::clamp(ch.seq->loop_start_frame(), reg_start, reg_end > 32u ? reg_end - 32u : reg_start);
    uint32_t lp_end_raw = ch.seq->loop_end_frame();
    uint32_t lp_end = (lp_end_raw > lp_start + 32u && lp_end_raw <= reg_end) ? lp_end_raw : reg_end;

    if (app.sample_has_sel) {
        app.sample_sel_start = std::min(app.sample_sel_start, total_frames);
        app.sample_sel_end = std::min(app.sample_sel_end, total_frames);
        if (app.sample_sel_end <= app.sample_sel_start + 16u) app.sample_has_sel = false;
    }

    // Sample Editor keyboard shortcuts (Enter = Play selection/slice, Left/Right = select slice, Del = silence sel or merge slice)
    {
        const ImGuiIO& kio = ImGui::GetIO();
        if (!kio.WantTextInput && !kio.KeyCtrl && !kio.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) {
                app.sample_audition_selection_or_slice(app.selected_ch);
            } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                app.sample_has_sel = false;
                app.sample_sel_slice = (app.sample_sel_slice - 1 + num_slices) % num_slices;
                if (app.sample_click_audition) app.audition_slice(app.selected_ch, app.sample_sel_slice);
            } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                app.sample_has_sel = false;
                app.sample_sel_slice = (app.sample_sel_slice + 1) % num_slices;
                if (app.sample_click_audition) app.audition_slice(app.selected_ch, app.sample_sel_slice);
            } else if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
                if (app.sample_has_sel) {
                    app.sample_silence_range(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
                } else if (app.sample_sel_slice > 0) {
                    if (app.sample_delete_boundary(app.selected_ch, app.sample_sel_slice)) {
                        num_slices = static_cast<int>(clip->slices().size());
                        app.sample_sel_slice = std::clamp(app.sample_sel_slice - 1, 0, std::max(0, num_slices - 1));
                    }
                }
            }
        }
    }

    // ========================================================================
    // INTERACTIVE CAD WAVEFORM + START/END + LOOP + RANGE SELECTION + SLICES
    // ========================================================================
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float wave_h = std::clamp(avail_h * 0.44f, 178.0f, 320.0f);
    const float w = std::max(320.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + wave_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::InvisibleButton("##CadSampleWaveCanvas", ImVec2(w, wave_h));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetMousePos();
    const ImGuiIO& io = ImGui::GetIO();

    // Zoom & Scroll viewport calculation
    app.sample_zoom = std::clamp(app.sample_zoom, 1.0f, 32.0f);
    const float vis_frac = 1.0f / app.sample_zoom;
    const float max_scroll = std::max(0.0f, 1.0f - vis_frac);
    app.sample_scroll = std::clamp(app.sample_scroll, 0.0f, max_scroll);

    const float pad_x = 10.0f;
    const float pad_top = 24.0f;
    const float pad_bot = 18.0f;
    const float iw = std::max(100.0f, w - pad_x * 2.0f);
    const float ih = std::max(60.0f, wave_h - pad_top - pad_bot);
    const float y_mid = p0.y + pad_top + ih * 0.5f;

    // Mouse Wheel Zoom (anchored under cursor!) or Shift+Wheel horizontal scroll
    if (hovered && std::abs(io.MouseWheel) > 0.01f) {
        if (io.KeyShift) {
            app.sample_scroll = std::clamp(app.sample_scroll - io.MouseWheel * vis_frac * 0.15f, 0.0f, max_scroll);
        } else {
            const float cursor_u = std::clamp((mp.x - (p0.x + pad_x)) / iw, 0.0f, 1.0f);
            const float cursor_norm = app.sample_scroll + cursor_u * vis_frac;
            const float factor = (io.MouseWheel > 0.0f) ? 1.28f : (1.0f / 1.28f);
            app.sample_zoom = std::clamp(app.sample_zoom * factor, 1.0f, 32.0f);
            const float new_vis = 1.0f / app.sample_zoom;
            app.sample_scroll = std::clamp(cursor_norm - cursor_u * new_vis, 0.0f, std::max(0.0f, 1.0f - new_vis));
        }
    }

    // Middle-mouse drag to pan horizontally when zoomed in
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        const float dx_norm = -io.MouseDelta.x / iw * (1.0f / app.sample_zoom);
        app.sample_scroll = std::clamp(app.sample_scroll + dx_norm, 0.0f, std::max(0.0f, 1.0f - 1.0f / app.sample_zoom));
    }

    const float v_start_norm = app.sample_scroll;
    const float v_end_norm = std::min(1.0f, app.sample_scroll + (1.0f / app.sample_zoom));
    const double v_start_f = static_cast<double>(v_start_norm) * static_cast<double>(total_frames);
    const double v_end_f   = static_cast<double>(v_end_norm) * static_cast<double>(total_frames);
    const double v_span_f  = std::max(1.0, v_end_f - v_start_f);

    auto frame_to_x = [&](double fr) -> float {
        return p0.x + pad_x + static_cast<float>((fr - v_start_f) / v_span_f) * iw;
    };
    auto x_to_frame = [&](float x) -> uint32_t {
        const double u = std::clamp(static_cast<double>(x - (p0.x + pad_x)) / static_cast<double>(iw), 0.0, 1.0);
        return static_cast<uint32_t>(std::clamp(std::llround(v_start_f + u * v_span_f), 0LL, static_cast<long long>(total_frames)));
    };

    // CAD Millimeter Paper Frame
    dl->AddRectFilled(p0, p1, cad_col::kPaperBg, 2.0f);
    dl->AddRect(p0, p1, cad_col::kPaperBorder, 2.0f);

    // Beat / Grid subdivision lines
    const float sync_bars = ch.seq->beat_sync_bars();
    const int grid_divs = (sync_bars > 0.01f)
        ? std::clamp(static_cast<int>(std::lround(sync_bars * 4.0f)), 2, 32)
        : 8;
    for (int g = 1; g < grid_divs; ++g) {
        const double gf = static_cast<double>(reg_start) + (static_cast<double>(g) / static_cast<double>(grid_divs)) * static_cast<double>(reg_end - reg_start);
        if (gf <= v_start_f || gf >= v_end_f) continue;
        const float gx = frame_to_x(gf);
        const bool is_bar = (sync_bars > 0.01f && g % 4 == 0);
        dl->AddLine(ImVec2(gx, p0.y + pad_top), ImVec2(gx, p1.y - pad_bot),
                    is_bar ? cad_col::kGridMajor : cad_col::kGridMinor, 1.0f);
    }
    dl->AddLine(ImVec2(p0.x + pad_x, y_mid), ImVec2(p0.x + pad_x + iw, y_mid), cad_col::kGridMajor, 1.0f);

    // Drag state machine: None | SampleStart | SampleEnd | LoopStart | LoopEnd | SliceBoundary | RangeSelect
    enum class WaveDragKind : int { None = 0, SampleStart, SampleEnd, LoopStart, LoopEnd, SliceBoundary, RangeSelect };
    static WaveDragKind s_drag_kind = WaveDragKind::None;
    static int s_drag_boundary = -1;
    static uint32_t s_sel_anchor = 0;
    static float s_click_start_x = 0.0f;
    static bool s_sel_moved = false;
    static int s_ctx_boundary = -1;
    static uint32_t s_ctx_frame = 0;

    // Hit-test priority: 1) Start/End flags -> 2) Loop flags (if loop ON) -> 3) Slice boundaries
    WaveDragKind hover_kind = WaveDragKind::None;
    int hover_boundary = -1;

    const float xs_flag = frame_to_x(static_cast<double>(reg_start));
    const float xe_flag = frame_to_x(static_cast<double>(reg_end));
    const float xls_flag = frame_to_x(static_cast<double>(lp_start));
    const float xle_flag = frame_to_x(static_cast<double>(lp_end));

    if (hovered) {
        const bool in_top_band = (mp.y <= p0.y + pad_top + 10.0f);
        const bool in_bot_band = (mp.y >= p1.y - pad_bot - 14.0f);

        // Sample Start [S and End E] handles (draggable anywhere along their vertical line or top flag!)
        if (std::abs(mp.x - xs_flag) < (in_top_band ? 14.0f : 7.0f) && mp.x >= p0.x && mp.x <= p1.x) {
            hover_kind = WaveDragKind::SampleStart;
        } else if (std::abs(mp.x - xe_flag) < (in_top_band ? 14.0f : 7.0f) && mp.x >= p0.x && mp.x <= p1.x) {
            hover_kind = WaveDragKind::SampleEnd;
        } else if (loop_active && std::abs(mp.x - xls_flag) < (in_bot_band ? 14.0f : 7.0f)) {
            hover_kind = WaveDragKind::LoopStart;
        } else if (loop_active && std::abs(mp.x - xle_flag) < (in_bot_band ? 14.0f : 7.0f)) {
            hover_kind = WaveDragKind::LoopEnd;
        } else {
            for (int i = 1; i < num_slices; ++i) {
                const float bx = frame_to_x(static_cast<double>(clip->slices()[i].start_frame));
                if (bx >= p0.x + pad_x - 4.0f && bx <= p0.x + pad_x + iw + 4.0f && std::abs(mp.x - bx) < 7.0f) {
                    hover_kind = WaveDragKind::SliceBoundary;
                    hover_boundary = i;
                    break;
                }
            }
        }
    }

    if (hover_kind != WaveDragKind::None || (s_drag_kind != WaveDragKind::None && s_drag_kind != WaveDragKind::RangeSelect)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    // Active drag handling
    if (s_drag_kind != WaveDragKind::None) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            uint32_t target = x_to_frame(mp.x);
            auto snap_zc = [&](uint32_t fr, uint32_t lo, uint32_t hi) -> uint32_t {
                if (io.KeyShift) return std::clamp(fr, lo, hi);
                uint32_t z = audio_core::analysis::TransientDetector::find_nearest_zero_crossing(
                    clip->channel(0), fr, 48, total_frames);
                return std::clamp(z, lo, hi);
            };
            if (s_drag_kind == WaveDragKind::SampleStart) {
                const uint32_t hi = (reg_end > 64u) ? (reg_end - 64u) : 0u;
                reg_start = snap_zc(target, 0u, hi);
                app.sample_set_region(app.selected_ch, reg_start, reg_end);
            } else if (s_drag_kind == WaveDragKind::SampleEnd) {
                const uint32_t lo = std::min(total_frames, reg_start + 64u);
                reg_end = snap_zc(target, lo, total_frames);
                app.sample_set_region(app.selected_ch, reg_start, reg_end);
            } else if (s_drag_kind == WaveDragKind::LoopStart) {
                const uint32_t hi = (lp_end > reg_start + 64u) ? (lp_end - 64u) : reg_start;
                lp_start = snap_zc(target, reg_start, hi);
                app.sample_set_loop_region(app.selected_ch, lp_start, lp_end);
            } else if (s_drag_kind == WaveDragKind::LoopEnd) {
                const uint32_t lo = std::min(reg_end, lp_start + 64u);
                lp_end = snap_zc(target, lo, reg_end);
                app.sample_set_loop_region(app.selected_ch, lp_start, lp_end);
            } else if (s_drag_kind == WaveDragKind::SliceBoundary && s_drag_boundary >= 1 && s_drag_boundary < num_slices) {
                const auto& sl_prev = clip->slices()[s_drag_boundary - 1];
                const auto& sl_cur = clip->slices()[s_drag_boundary];
                const uint32_t min_f = sl_prev.start_frame + 64u;
                const uint32_t max_f = (sl_cur.end_frame > 64u) ? (sl_cur.end_frame - 64u) : min_f;
                if (max_f > min_f) {
                    target = snap_zc(target, min_f, max_f);
                    clip->slices()[s_drag_boundary - 1].end_frame = target;
                    clip->slices()[s_drag_boundary].start_frame = target;
                }
            } else if (s_drag_kind == WaveDragKind::RangeSelect) {
                if (std::abs(mp.x - s_click_start_x) > 5.0f) {
                    s_sel_moved = true;
                    app.sample_has_sel = true;
                    app.sample_sel_start = std::min(s_sel_anchor, target);
                    app.sample_sel_end = std::max(s_sel_anchor, target);
                }
            }
        } else {
            // Mouse released: if RangeSelect didn't drag -> treat as clean single-click slice select!
            if (s_drag_kind == WaveDragKind::RangeSelect && !s_sel_moved) {
                app.sample_has_sel = false;
                for (int i = 0; i < num_slices; ++i) {
                    if (s_sel_anchor >= clip->slices()[i].start_frame && s_sel_anchor <= clip->slices()[i].end_frame) {
                        app.sample_sel_slice = i;
                        if (app.sample_click_audition || io.KeyAlt) {
                            app.audition_slice(app.selected_ch, i);
                        }
                        break;
                    }
                }
            }
            s_drag_kind = WaveDragKind::None;
            s_drag_boundary = -1;
        }
    } else if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        // Double-click -> insert a new slice marker cleanly at cursor!
        const uint32_t click_f = x_to_frame(mp.x);
        const int inserted = app.sample_insert_marker(app.selected_ch, click_f, !io.KeyShift);
        if (inserted >= 0) {
            app.sample_sel_slice = inserted;
            num_slices = static_cast<int>(clip->slices().size());
            if (app.sample_click_audition) app.audition_slice(app.selected_ch, inserted);
        }
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hover_kind != WaveDragKind::None) {
            s_drag_kind = hover_kind;
            s_drag_boundary = hover_boundary;
            if (hover_kind == WaveDragKind::SliceBoundary) app.sample_sel_slice = hover_boundary;
        } else {
            s_drag_kind = WaveDragKind::RangeSelect;
            s_sel_anchor = x_to_frame(mp.x);
            s_click_start_x = mp.x;
            s_sel_moved = false;
        }
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        s_ctx_boundary = hover_boundary;
        s_ctx_frame = x_to_frame(mp.x);
        for (int i = 0; i < num_slices; ++i) {
            if (s_ctx_frame >= clip->slices()[i].start_frame && s_ctx_frame <= clip->slices()[i].end_frame) {
                app.sample_sel_slice = i;
                break;
            }
        }
        ImGui::OpenPopup("##SampleWaveCtx");
    }

    if (ImGui::BeginPopup("##SampleWaveCtx")) {
        ImGui::TextDisabled("Cursor %.0f ms (Slice S%02d)",
                            (static_cast<float>(s_ctx_frame) / static_cast<float>(sr)) * 1000.0f,
                            app.sample_sel_slice + 1);
        ImGui::Separator();
        if (app.sample_has_sel) {
            if (ImGui::MenuItem("Play Selection [Enter]")) {
                app.sample_audition_selection_or_slice(app.selected_ch);
            }
            if (ImGui::MenuItem("Set Sample Start/End = Selection")) {
                app.sample_set_region(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
            }
            if (ImGui::MenuItem("Set Loop Region = Selection")) {
                if (ch.seq->loop_mode() == audio_core::sequencer::LoopMode::Off) {
                    ch.seq->set_loop_mode(audio_core::sequencer::LoopMode::Forward);
                }
                app.sample_set_loop_region(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
            }
            if (ImGui::MenuItem("Crop Sample to Selection")) {
                app.sample_crop(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
            }
            if (ImGui::MenuItem("Silence Selection [Del]")) {
                app.sample_silence_range(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
            }
            if (ImGui::MenuItem("Fade-In Selection")) {
                app.sample_fade_range(app.selected_ch, app.sample_sel_start, app.sample_sel_end, true);
            }
            if (ImGui::MenuItem("Fade-Out Selection")) {
                app.sample_fade_range(app.selected_ch, app.sample_sel_start, app.sample_sel_end, false);
            }
            if (ImGui::MenuItem("Reverse Selection")) {
                app.sample_reverse_range(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
            }
            if (ImGui::MenuItem("Clear Selection")) {
                app.sample_has_sel = false;
            }
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Set Sample Start Here")) {
            if (s_ctx_frame + 64u < reg_end) app.sample_set_region(app.selected_ch, s_ctx_frame, reg_end);
        }
        if (ImGui::MenuItem("Set Sample End Here")) {
            if (s_ctx_frame > reg_start + 64u) app.sample_set_region(app.selected_ch, reg_start, s_ctx_frame);
        }
        if (ImGui::MenuItem("Insert Slice Marker Here")) {
            const int ins = app.sample_insert_marker(app.selected_ch, s_ctx_frame, true);
            if (ins >= 0) app.sample_sel_slice = ins;
        }
        if (s_ctx_boundary >= 1 && ImGui::MenuItem("Delete This Slice Boundary (Merge)")) {
            if (app.sample_delete_boundary(app.selected_ch, s_ctx_boundary)) {
                app.sample_sel_slice = std::max(0, s_ctx_boundary - 1);
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Launch Beat-Synced Loop From This Slice")) {
            app.sample_jump_start_from_slice(app.selected_ch, app.sample_sel_slice);
        }
        if (ImGui::MenuItem("Map All Slices -> Pattern Steps")) {
            app.sample_map_slices_linear(app.selected_ch);
        }
        ImGui::EndPopup();
    }

    // Re-read clip/region in case popup cropped or edited slices
    clip = ch.seq->clip();
    if (!clip || clip->num_frames() == 0) {
        ImGui::EndChild();
        return;
    }
    const uint32_t cur_nf = clip->num_frames();
    num_slices = static_cast<int>(clip->slices().size());
    app.sample_sel_slice = std::clamp(app.sample_sel_slice, 0, std::max(0, num_slices - 1));
    reg_start = std::min(ch.seq->sample_start_frame(), cur_nf > 64u ? cur_nf - 64u : 0u);
    reg_end_raw = ch.seq->sample_end_frame();
    reg_end = (reg_end_raw > reg_start + 32u && reg_end_raw <= cur_nf) ? reg_end_raw : cur_nf;
    lp_start = std::clamp(ch.seq->loop_start_frame(), reg_start, reg_end > 32u ? reg_end - 32u : reg_start);
    lp_end_raw = ch.seq->loop_end_frame();
    lp_end = (lp_end_raw > lp_start + 32u && lp_end_raw <= reg_end) ? lp_end_raw : reg_end;

    const int live_sl = ch.seq->live_slice_id();

    // 1. Draw Alternating Slice Region Shaded Bands
    for (int i = 0; i < num_slices; ++i) {
        const auto& sl = clip->slices()[i];
        const float x0 = std::clamp(frame_to_x(static_cast<double>(sl.start_frame)), p0.x + pad_x, p0.x + pad_x + iw);
        const float x1 = std::clamp(frame_to_x(static_cast<double>(sl.end_frame)),   p0.x + pad_x, p0.x + pad_x + iw);
        if (x1 <= x0 + 0.5f) continue;

        const bool is_sel = (i == app.sample_sel_slice && !app.sample_has_sel);
        const bool is_live = (i == live_sl && ch.seq->live_playhead_norm() >= 0.0f);
        ImU32 band_bg = (i % 2 == 0) ? IM_COL32(255, 255, 255, 100) : IM_COL32(232, 237, 246, 115);
        if (is_sel && num_slices > 1) band_bg = IM_COL32(31, 97, 217, 24);
        if (is_live) band_bg = IM_COL32(217, 91, 22, 32);
        dl->AddRectFilled(ImVec2(x0, p0.y + pad_top), ImVec2(x1, p1.y - pad_bot), band_bg);

        if (num_slices > 1 && x1 - x0 >= 22.0f) {
            const uint8_t bnd = (i < static_cast<int>(ch.slice_bands.size())) ? ch.slice_bands[i] : 0;
            dl->AddRectFilled(ImVec2(x0 + 1.0f, p0.y + 3.0f), ImVec2(x1 - 1.0f, p0.y + pad_top - 4.0f),
                              is_sel ? cad_col::kCobalt : (is_live ? cad_col::kSignal : IM_COL32(226, 231, 240, 235)), 2.0f);
            if (bnd > 0 && !is_sel && !is_live) {
                dl->AddRectFilled(ImVec2(x0 + 1.0f, p0.y + 3.0f), ImVec2(x0 + 4.0f, p0.y + pad_top - 4.0f),
                                  transient_band_color(bnd), 1.0f);
            }
            char stag[16];
            std::snprintf(stag, sizeof(stag), "S%02d", i + 1);
            dl->AddText(ImVec2(x0 + 6.0f, p0.y + 4.0f),
                        (is_sel || is_live) ? IM_COL32(255, 255, 255, 255) : cad_col::kInkDark, stag);
        }
    }

    // 2. Render Crisp High-Resolution CAD Waveform Envelope
    const float* ch0 = clip->channel(0);
    const float* ch1 = (clip->num_channels() > 1) ? clip->channel(1) : ch0;
    const int cols = std::max(64, static_cast<int>(iw));
    const double frames_per_col = v_span_f / static_cast<double>(cols);
    const float half_h = ih * 0.45f;

    for (int px = 0; px < cols; ++px) {
        const uint32_t f0 = static_cast<uint32_t>(std::clamp(v_start_f + static_cast<double>(px) * frames_per_col, 0.0, static_cast<double>(cur_nf - 1)));
        const uint32_t f1 = static_cast<uint32_t>(std::clamp(v_start_f + static_cast<double>(px + 1) * frames_per_col, static_cast<double>(f0 + 1), static_cast<double>(cur_nf)));
        const uint32_t step = std::max(1u, (f1 - f0) / 32u);
        float mn = 0.0f, mx = 0.0f;
        for (uint32_t f = f0; f < f1; f += step) {
            const float s = 0.5f * (ch0[f] + ch1[f]);
            if (s < mn) mn = s;
            if (s > mx) mx = s;
        }
        const float x = p0.x + pad_x + static_cast<float>(px);
        const float y_hi = y_mid - std::clamp(mx, -1.0f, 1.0f) * half_h;
        const float y_lo = y_mid - std::clamp(mn, -1.0f, 1.0f) * half_h;
        const bool outside_reg = (f1 <= reg_start || f0 >= reg_end);
        const ImU32 wcol = outside_reg ? IM_COL32(148, 158, 174, 145) : cad_col::kCobalt;
        dl->AddLine(ImVec2(x, y_hi), ImVec2(x, std::max(y_hi + 1.0f, y_lo)), wcol, 1.0f);
    }

    // 3. Dim Trimmed-Out Regions Outside [Sample Start .. Sample End]
    const float rx0 = std::clamp(frame_to_x(static_cast<double>(reg_start)), p0.x + pad_x, p0.x + pad_x + iw);
    const float rx1 = std::clamp(frame_to_x(static_cast<double>(reg_end)),   p0.x + pad_x, p0.x + pad_x + iw);
    if (rx0 > p0.x + pad_x + 0.5f) {
        dl->AddRectFilled(ImVec2(p0.x + pad_x, p0.y + pad_top), ImVec2(rx0, p1.y - pad_bot), IM_COL32(36, 44, 58, 42));
    }
    if (rx1 < p0.x + pad_x + iw - 0.5f) {
        dl->AddRectFilled(ImVec2(rx1, p0.y + pad_top), ImVec2(p0.x + pad_x + iw, p1.y - pad_bot), IM_COL32(36, 44, 58, 42));
    }

    // 4. Highlight Active Loop Region [L .. L] (when Forward / PingPong Loop is ON)
    if (loop_active) {
        const float lx0 = std::clamp(frame_to_x(static_cast<double>(lp_start)), p0.x + pad_x, p0.x + pad_x + iw);
        const float lx1 = std::clamp(frame_to_x(static_cast<double>(lp_end)),   p0.x + pad_x, p0.x + pad_x + iw);
        if (lx1 > lx0 + 1.0f) {
            dl->AddRectFilled(ImVec2(lx0, p0.y + pad_top), ImVec2(lx1, p1.y - pad_bot), IM_COL32(217, 132, 18, 22));
            dl->AddRectFilled(ImVec2(lx0, p1.y - pad_bot - 5.0f), ImVec2(lx1, p1.y - pad_bot), IM_COL32(217, 132, 18, 195));
        }
        const bool hl_ls = (hover_kind == WaveDragKind::LoopStart || s_drag_kind == WaveDragKind::LoopStart);
        const bool hl_le = (hover_kind == WaveDragKind::LoopEnd || s_drag_kind == WaveDragKind::LoopEnd);
        const ImU32 lcol = IM_COL32(204, 114, 12, 240);
        if (static_cast<double>(lp_start) >= v_start_f && static_cast<double>(lp_start) <= v_end_f) {
            dl->AddLine(ImVec2(lx0, p0.y + pad_top), ImVec2(lx0, p1.y - pad_bot), lcol, hl_ls ? 2.4f : 1.5f);
            dl->AddRectFilled(ImVec2(lx0, p1.y - pad_bot - 16.0f), ImVec2(lx0 + 18.0f, p1.y - pad_bot), lcol, 2.0f);
            dl->AddText(ImVec2(lx0 + 3.0f, p1.y - pad_bot - 15.0f), IM_COL32(255, 255, 255, 255), "L[");
        }
        if (static_cast<double>(lp_end) >= v_start_f && static_cast<double>(lp_end) <= v_end_f) {
            dl->AddLine(ImVec2(lx1, p0.y + pad_top), ImVec2(lx1, p1.y - pad_bot), lcol, hl_le ? 2.4f : 1.5f);
            dl->AddRectFilled(ImVec2(lx1 - 18.0f, p1.y - pad_bot - 16.0f), ImVec2(lx1, p1.y - pad_bot), lcol, 2.0f);
            dl->AddText(ImVec2(lx1 - 15.0f, p1.y - pad_bot - 15.0f), IM_COL32(255, 255, 255, 255), "]L");
        }
    }

    // 5. Highlight Dragged Range Selection Overlay
    if (app.sample_has_sel && app.sample_sel_end > app.sample_sel_start) {
        const float sx0 = std::clamp(frame_to_x(static_cast<double>(app.sample_sel_start)), p0.x + pad_x, p0.x + pad_x + iw);
        const float sx1 = std::clamp(frame_to_x(static_cast<double>(app.sample_sel_end)),   p0.x + pad_x, p0.x + pad_x + iw);
        if (sx1 > sx0 + 1.0f) {
            dl->AddRectFilled(ImVec2(sx0, p0.y + pad_top), ImVec2(sx1, p1.y - pad_bot), IM_COL32(31, 97, 217, 52));
            dl->AddRect(ImVec2(sx0, p0.y + pad_top), ImVec2(sx1, p1.y - pad_bot), IM_COL32(31, 97, 217, 220), 0.0f, 0, 1.5f);
        }
    }

    // 6. Draw Draggable Slice Boundary Markers
    for (int i = 1; i < num_slices; ++i) {
        const uint32_t bf = clip->slices()[i].start_frame;
        if (static_cast<double>(bf) < v_start_f || static_cast<double>(bf) > v_end_f) continue;
        const float bx = frame_to_x(static_cast<double>(bf));
        const bool hl = (hover_boundary == i || (s_drag_kind == WaveDragKind::SliceBoundary && s_drag_boundary == i));
        const ImU32 mcol = hl ? cad_col::kSignal : IM_COL32(62, 76, 98, 200);
        dl->AddLine(ImVec2(bx, p0.y + pad_top), ImVec2(bx, p1.y - pad_bot), mcol, hl ? 2.2f : 1.2f);
        ImVec2 tri[3] = {{bx, p1.y - pad_bot - 6.0f}, {bx - 4.5f, p1.y - pad_bot}, {bx + 4.5f, p1.y - pad_bot}};
        dl->AddConvexPolyFilled(tri, 3, mcol);
    }

    // 7. Draw Draggable Sample Start [S and Sample End E] Flags (Emerald Green!)
    {
        const bool hl_s = (hover_kind == WaveDragKind::SampleStart || s_drag_kind == WaveDragKind::SampleStart);
        const bool hl_e = (hover_kind == WaveDragKind::SampleEnd || s_drag_kind == WaveDragKind::SampleEnd);
        const ImU32 scol = hl_s ? IM_COL32(16, 175, 96, 255) : IM_COL32(20, 146, 84, 235);
        const ImU32 ecol = hl_e ? IM_COL32(215, 58, 48, 255) : IM_COL32(188, 52, 44, 230);
        if (static_cast<double>(reg_start) >= v_start_f && static_cast<double>(reg_start) <= v_end_f) {
            dl->AddLine(ImVec2(rx0, p0.y + 4.0f), ImVec2(rx0, p1.y - pad_bot), scol, hl_s ? 2.6f : 1.8f);
            dl->AddRectFilled(ImVec2(rx0, p0.y + 3.0f), ImVec2(rx0 + 20.0f, p0.y + pad_top - 3.0f), scol, 2.0f);
            dl->AddText(ImVec2(rx0 + 3.0f, p0.y + 4.0f), IM_COL32(255, 255, 255, 255), "[S");
        }
        if (static_cast<double>(reg_end) >= v_start_f && static_cast<double>(reg_end) <= v_end_f) {
            dl->AddLine(ImVec2(rx1, p0.y + 4.0f), ImVec2(rx1, p1.y - pad_bot), ecol, hl_e ? 2.6f : 1.8f);
            dl->AddRectFilled(ImVec2(rx1 - 20.0f, p0.y + 3.0f), ImVec2(rx1, p0.y + pad_top - 3.0f), ecol, 2.0f);
            dl->AddText(ImVec2(rx1 - 17.0f, p0.y + 4.0f), IM_COL32(255, 255, 255, 255), "E]");
        }
    }

    // 8. Live Playhead Beam (60 FPS from StepSequencer!)
    const float ph = ch.seq->live_playhead_norm();
    if (ph >= 0.0f) {
        const double ph_frame = static_cast<double>(ph) * static_cast<double>(cur_nf);
        if (ph_frame >= v_start_f && ph_frame <= v_end_f) {
            const float px = frame_to_x(ph_frame);
            dl->AddLine(ImVec2(px, p0.y + pad_top), ImVec2(px, p1.y - pad_bot), cad_col::kSignal, 2.0f);
        }
    }

    dl->AddText(ImVec2(p0.x + pad_x, p1.y - 15.0f), cad_col::kAxisLabel,
                "Drag [S / E] or L[ / ]L: Start/End/Loop  |  Drag wave: Select  |  Enter: Play  |  Shift+ESC: Stop  |  Dbl-click: Slice  |  Wheel: Zoom");

    // ========================================================================
    // COMPACT PLAYBACK, SELECTION READOUT & ZOOM STRIP (Ergonomic Scaled!)
    // ========================================================================
    if (ImGui::Button(app.sample_has_sel ? "Play Sel [Enter]" : "Play [Enter]", ImVec2(0.0f, sh))) {
        app.sample_audition_selection_or_slice(app.selected_ch);
    }
    ImGui::SameLine(0.0f, app.sc(5.0f));
    const bool smp_active = ch.seq->is_voice_active();
    if (smp_active) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.24f, 0.16f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("Stop [S-ESC]", ImVec2(0.0f, sh))) {
        app.stop_channel_voices(app.selected_ch);
    }
    if (smp_active) ImGui::PopStyleColor(2);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::Checkbox("Click-Play", &app.sample_click_audition);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("OFF (default): click selects slice without playing. Use Enter, Alt+Click, or Pads to audition.");
    }

    if (app.sample_has_sel) {
        const float sel_ms0 = (static_cast<float>(app.sample_sel_start) / static_cast<float>(sr)) * 1000.0f;
        const float sel_dur = (static_cast<float>(app.sample_sel_end - app.sample_sel_start) / static_cast<float>(sr)) * 1000.0f;
        ImGui::SameLine(0.0f, app.sc(8.0f));
        ImGui::TextColored(ImVec4(0.12f, 0.38f, 0.85f, 1.0f), "SEL %.0fms (%.0fms)", sel_ms0, sel_dur);
        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("x##clrsel", ImVec2(app.sc(24.0f), sh))) app.sample_has_sel = false;
    }

    ImGui::SameLine(0.0f, app.sc(12.0f));
    ImGui::TextDisabled("Zoom %.1fx", app.sample_zoom);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("-##zm", ImVec2(app.sc(26.0f), sh))) app.sample_zoom = std::max(1.0f, app.sample_zoom / 1.5f);
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("+##zm", ImVec2(app.sc(26.0f), sh))) app.sample_zoom = std::min(32.0f, app.sample_zoom * 1.5f);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("Fit", ImVec2(0.0f, sh))) { app.sample_zoom = 1.0f; app.sample_scroll = 0.0f; }
    if (app.sample_zoom > 1.01f) {
        ImGui::SameLine(0.0f, app.sc(8.0f));
        ImGui::SetNextItemWidth(std::max(app.sc(100.0f), ImGui::GetContentRegionAvail().x - 6.0f));
        ImGui::SliderFloat("##wscroll", &app.sample_scroll, 0.0f, std::max(0.001f, 1.0f - 1.0f / app.sample_zoom), "Pan");
    }

    ImGui::Spacing();

    // ========================================================================
    // 3-COLUMN RESPONSIVE WORKBENCH (Horizontal scroll fallback on small screens!)
    // ========================================================================
    const float pad_strip_h = app.sc(52.0f);
    const float ctrl_h = std::max(app.sc(190.0f), ImGui::GetContentRegionAvail().y - pad_strip_h - app.sc(6.0f));
    ImGui::BeginChild("##SampleColsScroll", ImVec2(0.0f, ctrl_h), false, ImGuiWindowFlags_HorizontalScrollbar);
    const float inner_col_h = std::max(app.sc(170.0f), ImGui::GetContentRegionAvail().y - 2.0f);
    const float col_w = std::max(app.sc(245.0f), (ImGui::GetContentRegionAvail().x - app.sc(12.0f)) / 3.0f);

    // --- COLUMN 1: SAMPLE START/END, BASE BPM, LOOP MODE & TUNING ---
    ImGui::BeginChild("##SampleColRegion", ImVec2(col_w, inner_col_h), true);
    const float rs_ms = (static_cast<float>(reg_start) / static_cast<float>(sr)) * 1000.0f;
    const float re_ms = (static_cast<float>(reg_end) / static_cast<float>(sr)) * 1000.0f;
    ImGui::TextDisabled("01 // REGION, BASE BPM & TUNE");
    ImGui::Separator();

    ImGui::Text("Play: %.0f - %.0f ms (%.2fs)", rs_ms, re_ms, (re_ms - rs_ms) * 0.001f);
    const float rbw2 = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
    if (app.sample_has_sel) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.54f, 0.32f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("Sel -> Start/End", ImVec2(rbw2, bh))) {
            app.sample_set_region(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
        }
        ImGui::PopStyleColor(2);
    } else {
        if (ImGui::Button("Full Range", ImVec2(rbw2, bh))) {
            app.sample_set_region(app.selected_ch, 0, cur_nf);
        }
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Trim Silence", ImVec2(rbw2, bh))) {
        app.sample_trim_silence(app.selected_ch);
    }

    // --- SAMPLE BASE BPM DETECTION, EDITING & LIVE SONG-BPM SYNC ---
    ImGui::Spacing();
    float sbpm = ch.sample_base_bpm;
    const float bpm_btns_w = app.sc(44.0f) + app.sc(28.0f) * 2.0f + app.sc(12.0f);
    ImGui::SetNextItemWidth(std::max(app.sc(92.0f), ImGui::GetContentRegionAvail().x - bpm_btns_w));
    if (ImGui::DragFloat("##sbpm", &sbpm, 0.2f, 40.0f, 240.0f, "Base %.1f BPM")) {
        app.sample_set_base_bpm(app.selected_ch, sbpm);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Original tempo of this sample (drag or double-click to type).\nEnable BPM Sync below to lock playback to Song BPM (%.1f -> %.2fx).",
                          app.bpm, app.bpm / std::max(10.0f, ch.sample_base_bpm));
    }
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Auto##abpm", ImVec2(app.sc(44.0f), sh))) {
        app.sample_detect_base_bpm(app.selected_ch, false);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Auto-detect sample Base BPM (uses Selection if active, else [S..E])");
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("/2##hbpm", ImVec2(app.sc(28.0f), sh))) app.sample_set_base_bpm(app.selected_ch, ch.sample_base_bpm * 0.5f);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("x2##dbpm", ImVec2(app.sc(28.0f), sh))) app.sample_set_base_bpm(app.selected_ch, ch.sample_base_bpm * 2.0f);

    const bool bpm_sync = ch.sample_bpm_sync;
    if (bpm_sync) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    char bsync_lbl[48];
    if (bpm_sync) {
        std::snprintf(bsync_lbl, sizeof(bsync_lbl), "BPM Sync: ON (%.2fx)", app.bpm / std::max(10.0f, ch.sample_base_bpm));
    } else {
        std::snprintf(bsync_lbl, sizeof(bsync_lbl), "Sync Base BPM -> Song (%.0f)", app.bpm);
    }
    if (ImGui::Button(bsync_lbl, ImVec2(-1.0f, sh))) {
        app.sample_set_bpm_sync(app.selected_ch, !bpm_sync);
    }
    if (bpm_sync) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Locks sample playback speed to Song BPM / Base BPM (works on ANY sample length without bar-trimming!)");
    }

    // --- WARP ENGINE MODE: REPITCH (TAPE) vs WSOLA TIME-STRETCH (PITCH-PRESERVING!) ---
    {
        const bool is_wsola = (ch.seq->warp_mode() == audio_core::sequencer::WarpMode::WsolaStretch);
        const float wbw3 = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;
        if (!is_wsola) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Repitch", ImVec2(wbw3, sh))) {
            ch.seq->set_warp_mode(audio_core::sequencer::WarpMode::Repitch);
        }
        if (!is_wsola) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Classic tape/vinyl vari-speed: tempo changes shift pitch");

        ImGui::SameLine(0.0f, 4.0f);
        if (is_wsola) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("WSOLA Warp", ImVec2(wbw3, sh))) {
            ch.seq->set_warp_mode(audio_core::sequencer::WarpMode::WsolaStretch);
        }
        if (is_wsola) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Real-time WSOLA Time-Stretch: beatmatches to Song BPM while keeping original pitch (Tune works independently!)");

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Auto-Snap", ImVec2(wbw3, sh))) {
            app.sample_snap_loop_auto(app.selected_ch);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Auto-detect BPM (ACID/Filename/Bars), snap to exact Bar count, enable WSOLA Warp & seamless loop!");
    }

    ImGui::Spacing();
    ImGui::TextDisabled("Loop Mode:");
    const char* lm_lbls[3] = {"Off", "Forward", "Ping-Pong"};
    const float lmw = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;
    for (int m = 0; m < 3; ++m) {
        if (m > 0) ImGui::SameLine(0.0f, 4.0f);
        const bool act_m = (static_cast<int>(loop_mode) == m);
        if (act_m) {
            ImGui::PushStyleColor(ImGuiCol_Button, (m == 0) ? ImVec4(0.20f, 0.25f, 0.33f, 0.90f)
                                                            : ImVec4(0.82f, 0.45f, 0.06f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(lm_lbls[m], ImVec2(lmw, bh))) {
            ch.seq->set_loop_mode(static_cast<audio_core::sequencer::LoopMode>(m));
        }
        if (act_m) ImGui::PopStyleColor(2);
    }
    if (loop_mode == audio_core::sequencer::LoopMode::Forward) {
        float lxf = ch.seq->loop_crossfade_ms();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##lxf", &lxf, 0.0f, 50.0f, "Loop Seam XFade: %.1f ms")) {
            ch.seq->set_loop_crossfade_ms(lxf);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Equal-power crossfade at Forward loop wrap boundary (0ms = hard wrap, 6ms = click-free seam)");
    }
    if (app.sample_has_sel) {
        if (ImGui::Button("Set Loop Region = Selection", ImVec2(-1.0f, sh))) {
            if (ch.seq->loop_mode() == audio_core::sequencer::LoopMode::Off) {
                ch.seq->set_loop_mode(audio_core::sequencer::LoopMode::Forward);
            }
            app.sample_set_loop_region(app.selected_ch, app.sample_sel_start, app.sample_sel_end);
        }
    }

    ImGui::Spacing();
    int st_val = ch.sample_tune_semitones;
    int ct_val = ch.sample_tune_cents;
    const float tw = (ImGui::GetContentRegionAvail().x - app.sc(38.0f)) * 0.5f;
    ImGui::SetNextItemWidth(tw);
    if (ImGui::SliderInt("##stune", &st_val, -24, 24, "Tune %+d st")) {
        app.sample_set_tune(app.selected_ch, st_val, ct_val);
    }
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(tw);
    if (ImGui::SliderInt("##sfine", &ct_val, -100, 100, "%+d ct")) {
        app.sample_set_tune(app.selected_ch, st_val, ct_val);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("0##trst", ImVec2(app.sc(28.0f), sh))) app.sample_set_tune(app.selected_ch, 0, 0);

    bool mono = (ch.seq->voice_mode() == audio_core::sequencer::VoiceMode::Monophonic);
    if (ImGui::Checkbox("Mono Choke", &mono)) {
        ch.seq->set_voice_mode(mono ? audio_core::sequencer::VoiceMode::Monophonic
                                    : audio_core::sequencer::VoiceMode::Polyphonic);
    }
    ImGui::SameLine(0.0f, app.sc(8.0f));
    bool env_on = ch.seq->is_amp_env_enabled();
    if (ImGui::Checkbox("Amp ADSR", &env_on)) ch.seq->set_amp_env_enabled(env_on);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, app.sc(6.0f));

    // --- COLUMN 2: DRUM-SAFE TRANSIENTS, BEAT-SYNC & PATTERN REARRANGE ---
    ImGui::BeginChild("##SampleColSync", ImVec2(col_w, inner_col_h), true);
    ImGui::TextDisabled("02 // TRANSIENTS & SLICING");
    ImGui::Separator();

    float sens_pct = app.sample_detect_sens * 100.0f;
    const float ssw = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
    ImGui::SetNextItemWidth(ssw);
    if (ImGui::SliderFloat("##ssens", &sens_pct, 5.0f, 95.0f, "Sens %.0f%%")) {
        app.sample_detect_sens = sens_pct * 0.01f;
    }
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(ssw);
    ImGui::SliderFloat("##sgap", &app.sample_min_gap_ms, 30.0f, 350.0f, "Gap %.0fms");

    // Top-N Max Slices Cap (prevents 64-slice visual overload on long samples!)
    ImGui::TextDisabled("Max:");
    const int cap_opts[4] = {8, 16, 32, 64};
    const char* cap_lbls[4] = {"8", "16", "32", "64"};
    const float cap_w = (ImGui::GetContentRegionAvail().x - app.sc(42.0f) - 9.0f) * 0.25f;
    for (int ci = 0; ci < 4; ++ci) {
        ImGui::SameLine(0.0f, (ci == 0) ? app.sc(6.0f) : 3.0f);
        const bool act_c = (app.sample_max_slices == cap_opts[ci]);
        if (act_c) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char cid[16];
        std::snprintf(cid, sizeof(cid), "%s##mcap%d", cap_lbls[ci], ci);
        if (ImGui::Button(cid, ImVec2(cap_w, sh))) {
            app.sample_max_slices = cap_opts[ci];
        }
        if (act_c) ImGui::PopStyleColor(2);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keeps only the top N strongest drum/hit transients (no slice clutter!)");

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    if (ImGui::Button(app.sample_has_sel ? "Detect (Sel)" : "Detect Transients", ImVec2(ssw, bh))) {
        app.sample_detect_slices(app.selected_ch, app.sample_detect_sens, app.sample_min_gap_ms);
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Drum-safe log-RMS transient detector (keeps top %d strongest hits inside %s)",
                          app.sample_max_slices, app.sample_has_sel ? "dragged Selection" : "[S..E] range");
    }
    ImGui::SameLine(0.0f, 4.0f);
    const uint32_t grids[4] = {4, 8, 16, 1};
    const char* glbls[4] = {"4", "8", "16", "1"};
    const float gbw = (ssw - 9.0f) / 4.0f;
    for (int g = 0; g < 4; ++g) {
        if (g > 0) ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::Button(glbls[g], ImVec2(gbw, bh))) {
            if (grids[g] == 1) app.sample_clear_slices(app.selected_ch);
            else app.sample_slice_grid(app.selected_ch, grids[g]);
        }
    }

    // Mode: One-Shot Slice vs Loop-From-Slice + Renoise Keys=Slices toggle
    const bool is_pt = ch.seq->is_slice_play_through();
    if (!is_pt) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("One-Shot Slice", ImVec2(ssw, bh))) ch.seq->set_slice_play_through(false);
    if (!is_pt) ImGui::PopStyleColor(2);
    ImGui::SameLine(0.0f, 4.0f);
    if (is_pt) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("Loop-From-Slice", ImVec2(ssw, bh))) {
        ch.seq->set_slice_play_through(true);
        ch.seq->set_loop_mode(audio_core::sequencer::LoopMode::Forward);
        ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Monophonic);
    }
    if (is_pt) ImGui::PopStyleColor(2);

    ImGui::Checkbox("Keys = Slices (Tracker & FL: Z..M -> S01..S16)", &ch.sample_keys_as_slices);

    // Beat-Sync Bar Fit buttons
    ImGui::TextDisabled("Bar-Fit Sync:");
    const float bar_opts[6] = {0.0f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};
    const char* bar_lbls[6] = {"Off", "1/2", "1B", "2B", "4B", "8B"};
    const float bbw = (ImGui::GetContentRegionAvail().x - 15.0f) / 6.0f;
    for (int b = 0; b < 6; ++b) {
        if (b > 0) ImGui::SameLine(0.0f, 3.0f);
        const bool act_b = (!ch.sample_bpm_sync && std::abs(sync_bars - bar_opts[b]) < 0.05f);
        if (act_b) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(bar_lbls[b], ImVec2(bbw, sh))) {
            if (bar_opts[b] > 0.0f) app.sample_set_bpm_sync(app.selected_ch, false);
            ch.seq->set_beat_sync_bars(bar_opts[b]);
        }
        if (act_b) ImGui::PopStyleColor(2);
    }

    // Pattern Rearrange Actions
    if (ImGui::Button("Map Linear -> P", ImVec2(ssw, bh))) app.sample_map_slices_linear(app.selected_ch);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Auto-Groove", ImVec2(ssw, bh))) app.auto_chop_channel(app.selected_ch);

    if (ImGui::Button("Shuffle Slices", ImVec2(ssw, bh))) app.sample_shuffle_slices(app.selected_ch);
    ImGui::SameLine(0.0f, 4.0f);
    char lbtn[32];
    std::snprintf(lbtn, sizeof(lbtn), "Start From S%02d", app.sample_sel_slice + 1);
    if (ImGui::Button(lbtn, ImVec2(ssw, bh))) app.sample_jump_start_from_slice(app.selected_ch, app.sample_sel_slice);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, app.sc(6.0f));

    // --- COLUMN 3: WAVEFORM EDITING (DESTRUCTIVE WITH UNDO) & SLICE TOOLS ---
    ImGui::BeginChild("##SampleColTools", ImVec2(col_w, inner_col_h), true);
    const bool has_sel = app.sample_has_sel;
    const uint32_t op_a = has_sel ? app.sample_sel_start : reg_start;
    const uint32_t op_b = has_sel ? app.sample_sel_end : reg_end;
    ImGui::TextDisabled("03 // EDIT (%s)", has_sel ? "SELECTION" : "RANGE");
    if (ch.undo_clip) {
        ImGui::SameLine(0.0f, app.sc(8.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("Undo Audio", ImVec2(0.0f, sh))) app.sample_undo_audio(app.selected_ch);
        ImGui::PopStyleColor(2);
    }
    ImGui::Separator();

    const float cbw3 = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;
    if (ImGui::Button("Crop", ImVec2(cbw3, bh))) {
        app.sample_crop(app.selected_ch, op_a, op_b);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Crop .wav to dragged Selection (or to [S..E] range)");
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Fade In", ImVec2(cbw3, bh))) {
        const uint32_t fi_end = has_sel ? op_b : std::min(op_b, op_a + (sr * 60u) / 1000u);
        app.sample_fade_range(app.selected_ch, op_a, fi_end, true);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Fade Out", ImVec2(cbw3, bh))) {
        const uint32_t fo_len = (sr * 80u) / 1000u;
        const uint32_t fo_start = has_sel ? op_a : (op_b > op_a + fo_len ? op_b - fo_len : op_a);
        app.sample_fade_range(app.selected_ch, fo_start, op_b, false);
    }

    if (ImGui::Button("Silence", ImVec2(cbw3, bh))) {
        app.sample_silence_range(app.selected_ch, op_a, op_b);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Reverse", ImVec2(cbw3, bh))) {
        app.sample_reverse_range(app.selected_ch, has_sel ? op_a : 0u, has_sel ? op_b : cur_nf);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("Normalize", ImVec2(cbw3, bh))) {
        app.sample_normalize_range(app.selected_ch, has_sel ? op_a : 0u, has_sel ? op_b : cur_nf);
    }

    const float cbw2 = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
    if (ImGui::Button("DC Remove", ImVec2(cbw2, bh))) app.sample_process_clip(app.selected_ch, 1);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("3ms De-Click", ImVec2(cbw2, bh))) app.sample_process_clip(app.selected_ch, 3);

    ImGui::Separator();
    // Selected Slice Inspector (Gain, Choke, Split, Merge)
    clip = ch.seq->clip();
    if (clip && !clip->slices().empty()) {
        app.sample_sel_slice = std::clamp(app.sample_sel_slice, 0, static_cast<int>(clip->slices().size()) - 1);
        auto& sel_sl = clip->slices()[app.sample_sel_slice];
        float sl_gain_pct = sel_sl.gain * 100.0f;
        char gfmt[24];
        std::snprintf(gfmt, sizeof(gfmt), "S%02d %%.0f%%%%", app.sample_sel_slice + 1);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.54f);
        if (ImGui::SliderFloat("##slg", &sl_gain_pct, 0.0f, 200.0f, gfmt)) {
            sel_sl.gain = sl_gain_pct * 0.01f;
        }
        ImGui::SameLine(0.0f, 4.0f);
        int chk = static_cast<int>(sel_sl.choke_group);
        const char* chk_lbls[5] = {"Chk Off", "Chk 1", "Chk 2", "Chk 3", "Chk 4"};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##slchk", &chk, chk_lbls, 5)) {
            sel_sl.choke_group = static_cast<uint8_t>(std::clamp(chk, 0, 4));
        }

        if (ImGui::Button("Split Slice Mid", ImVec2(cbw2, bh))) {
            const uint32_t mid = sel_sl.start_frame + (sel_sl.end_frame - sel_sl.start_frame) / 2;
            const int ins = app.sample_insert_marker(app.selected_ch, mid, true);
            if (ins >= 0) app.sample_sel_slice = ins;
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Merge Boundary", ImVec2(cbw2, bh)) && app.sample_sel_slice > 0) {
            if (app.sample_delete_boundary(app.selected_ch, app.sample_sel_slice)) {
                app.sample_sel_slice = std::max(0, app.sample_sel_slice - 1);
            }
        }

        char ex_lbl[40];
        std::snprintf(ex_lbl, sizeof(ex_lbl), "Extract S%02d -> New Track", app.sample_sel_slice + 1);
        if (ImGui::Button(ex_lbl, ImVec2(-1.0f, sh))) {
            app.sample_extract_slice_to_new_track(app.selected_ch, app.sample_sel_slice);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Copies only slice S%02d into a clean standalone one-shot track!", app.sample_sel_slice + 1);
        }
    }
    ImGui::EndChild();
    ImGui::EndChild(); // ##SampleColsScroll

    // ========================================================================
    // BOTTOM INTERACTIVE SLICE PAD STRIP (MPC 16-Pad Banks A..D — Zero Overload!)
    // ========================================================================
    ImGui::BeginChild("##SlicePadStrip", ImVec2(0.0f, 0.0f), true, ImGuiWindowFlags_HorizontalScrollbar);
    clip = ch.seq->clip();
    num_slices = clip ? static_cast<int>(clip->slices().size()) : 0;
    const int num_banks = std::max(1, (num_slices + 15) / 16);
    app.sample_pad_bank = std::clamp(app.sample_pad_bank, 0, num_banks - 1);

    if (num_banks > 1) {
        static constexpr const char* kBankNames[4] = {"A", "B", "C", "D"};
        for (int bk = 0; bk < num_banks && bk < 4; ++bk) {
            if (bk > 0) ImGui::SameLine(0.0f, app.sc(3.0f));
            const bool act_bk = (app.sample_pad_bank == bk);
            if (act_bk) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            char bkl[16];
            std::snprintf(bkl, sizeof(bkl), "Bk %s##pbnk%d", kBankNames[bk], bk);
            if (ImGui::Button(bkl, ImVec2(app.sc(42.0f), app.sc(32.0f)))) {
                app.sample_pad_bank = bk;
            }
            if (act_bk) ImGui::PopStyleColor(2);
        }
    } else {
        ImGui::TextDisabled("PADS (Z..M / Q..U):");
    }

    const int pad_start = app.sample_pad_bank * 16;
    const int pad_end = std::min(num_slices, pad_start + 16);
    for (int i = pad_start; i < pad_end; ++i) {
        ImGui::SameLine(0.0f, app.sc(5.0f));
        const bool is_sel = (i == app.sample_sel_slice);
        const bool is_live = (i == live_sl && ph >= 0.0f);
        if (is_live) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char plbl[16];
        std::snprintf(plbl, sizeof(plbl), "S%02d", i + 1);
        if (ImGui::Button(plbl, ImVec2(app.sc(48.0f), app.sc(32.0f)))) {
            app.sample_has_sel = false;
            app.sample_sel_slice = i;
            app.audition_slice(app.selected_ch, i);
        }
        if (is_live || is_sel) ImGui::PopStyleColor(2);
    }
    ImGui::EndChild();

    ImGui::EndChild();
}

} // namespace aethel_groove

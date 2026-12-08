#pragma once

#include "groove_state.hpp"
#include "pattern_matrix_view.hpp"
#include "imgui.h"

#include <cmath>
#include <cstdio>

namespace aethel_groove {

inline float gain_to_db(float g) noexcept {
    return (g > 1e-4f) ? (20.0f * std::log10(g)) : -96.0f;
}

// Technical CAD Stereo Level Meter with dB scale ticks (Light Drafting Look)
inline void draw_cad_stereo_meter(const char* id, float peak_l, float peak_r,
                                  float rms_l, float rms_r, float width, float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + width, p0.y + height);
    ImGui::InvisibleButton(id, ImVec2(width, height));

    // Recessed drafting meter trough
    dl->AddRectFilled(p0, p1, IM_COL32(238, 241, 246, 255), 2.0f);
    dl->AddRect(p0, p1, IM_COL32(195, 202, 214, 255), 2.0f);

    // Subtle dB grid ticks (-6, -12, -24, -48 dB mapped in 0..1 linear-ish perceptual scale)
    const float ticks[4] = {0.15f, 0.35f, 0.58f, 0.80f};
    for (float t : ticks) {
        const float ty = p0.y + t * height;
        dl->AddLine(ImVec2(p0.x + 1, ty), ImVec2(p1.x - 1, ty), IM_COL32(205, 212, 224, 180), 1.0f);
    }

    auto level_to_norm = [](float lin) -> float {
        if (lin <= 1e-4f) return 0.0f;
        const float db = 20.0f * std::log10(lin);
        return std::clamp((db + 54.0f) / 60.0f, 0.0f, 1.0f); // -54 dB .. +6 dB
    };

    const float pad = 2.0f;
    const float bar_w = std::max(4.0f, (width - pad * 3.0f) * 0.5f);
    const float inner_h = height - pad * 2.0f;

    auto draw_bar = [&](float x0, float pk, float rms) {
        const float n_pk = level_to_norm(pk);
        const float n_rms = level_to_norm(rms);
        const float y_bot = p1.y - pad;
        const float y_pk = y_bot - n_pk * inner_h;
        const float y_rms = y_bot - n_rms * inner_h;

        // RMS body in calm Blueprint Cobalt (turns Vermilion above 0 dBFS!)
        const ImU32 body_col = (pk > 0.98f) ? IM_COL32(217, 60, 42, 220) : IM_COL32(31, 97, 217, 175);
        const ImU32 rms_col  = (pk > 0.98f) ? IM_COL32(217, 60, 42, 245) : IM_COL32(26, 30, 40, 210);
        if (n_pk > 0.005f) {
            dl->AddRectFilled(ImVec2(x0, y_pk), ImVec2(x0 + bar_w, y_bot), body_col, 1.0f);
        }
        if (n_rms > 0.005f) {
            dl->AddRectFilled(ImVec2(x0, y_rms), ImVec2(x0 + bar_w, y_bot), rms_col, 1.0f);
        }
        // Crisp peak hairline cap
        if (n_pk > 0.01f) {
            dl->AddLine(ImVec2(x0, y_pk), ImVec2(x0 + bar_w, y_pk),
                        (pk > 0.98f) ? IM_COL32(217, 46, 56, 255) : IM_COL32(217, 91, 22, 255), 2.0f);
        }
    };

    draw_bar(p0.x + pad, peak_l, rms_l);
    draw_bar(p0.x + pad * 2.0f + bar_w, peak_r, rms_r);
}

inline void render_mixer_view(GrooveApp& app) {
    ImGui::BeginChild("##CadMixerRoot", ImVec2(0, 0), true);

    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();
    ImGui::Text("MIXER  //  CONSOLE STRIPS (%d)", app.num_channels);
    if (app.num_channels < kMaxChannels) {
        ImGui::SameLine(0.0f, app.sc(12.0f));
        if (ImGui::Button("+ Synth", ImVec2(0.0f, sh))) app.add_track(ChannelKind::SynthVoice);
        ImGui::SameLine(0.0f, app.sc(5.0f));
        if (ImGui::Button("+ Sample", ImVec2(0.0f, sh))) app.add_track(ChannelKind::SampleSlot);
    }
    ImGui::SameLine(0.0f, app.sc(12.0f));
    ImGui::TextDisabled("Right-click slots to pin FX/Synth/WASM | Double-click Pan/Fader to reset");
    ImGui::Separator();

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float master_w = app.sc(168.0f);
    const float ch_area_w = std::max(app.sc(260.0f), avail_w - master_w - app.sc(10.0f));
    const float strip_w = std::clamp((ch_area_w - static_cast<float>(app.num_channels - 1) * app.sc(6.0f)) / static_cast<float>(app.num_channels),
                                     app.sc(122.0f), app.sc(184.0f));

    // ========================================================================
    // CHANNEL STRIPS (CH1 .. CHN, horizontally scrollable when > 6 tracks!)
    // ========================================================================
    static int s_mix_edit_ch = -1;
    bool open_mix_ch_edit = false;
    ImGui::BeginChild("##MixerStripsScroll", ImVec2(ch_area_w, avail_h), false, ImGuiWindowFlags_HorizontalScrollbar);
    const float strip_h = std::max(260.0f, ImGui::GetContentRegionAvail().y - 4.0f);
    for (int c = 0; c < app.num_channels; ++c) {
        if (c > 0) ImGui::SameLine(0.0f, 6.0f);
        auto& ch = app.channels[c];
        const bool is_sel = (app.selected_ch == c);

        ImGui::PushID(c);
        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.95f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.5f);
        }
        ImGui::BeginChild("##Strip", ImVec2(strip_w, strip_h), true);

        // Top 4px architectural accent bar (click to Rename & Color-Code!)
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 sp0 = ImGui::GetCursorScreenPos();
        const float cw = ImGui::GetContentRegionAvail().x;
        const ImU32 accent = ImGui::ColorConvertFloat4ToU32(
            ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 1.0f));
        dl->AddRectFilled(sp0, ImVec2(sp0.x + cw, sp0.y + app.sc(4.0f)), accent, 1.5f);
        ImGui::InvisibleButton("##strip_col_bar", ImVec2(cw, app.sc(7.0f)));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            s_mix_edit_ch = c;
            open_mix_ch_edit = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: Rename & Color-Code Track");

        // Channel Select Header (Right-click to Rename & Color-Code!)
        const std::string hdr = app.channel_display_name(c, true, false, 15);

        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.16f));
        }
        if (ImGui::Button(hdr.c_str(), ImVec2(-1.0f, bh))) {
            app.selected_ch = c;
            app.tracker_ch = c;
        }
        if (is_sel) ImGui::PopStyleColor();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            s_mix_edit_ch = c;
            open_mix_ch_edit = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nLeft-Click: Select Track | Right-Click: Rename & Color",
                              app.channel_display_name(c, true, true).c_str());
        }

        // Compact 1-Line Insert Status Bar (ODE + WASM; click -> Inspector)
        const char* mode_names[5] = {"OFF", "LP", "HP", "BP", "LPG"};
        const int cur_m = ch.ode_lpg->mode();
        const bool byp = ch.track->is_dsp_bypassed();

        ImGui::PushStyleColor(ImGuiCol_Button, (cur_m > 0 && !byp) ? ImVec4(0.92f, 0.94f, 0.98f, 1.0f)
                                                                   : ImVec4(0.91f, 0.92f, 0.94f, 0.6f));
        char fx_hdr[40];
        if (ch.wasm_fx) {
            std::snprintf(fx_hdr, sizeof(fx_hdr), "%s · %.8s", mode_names[cur_m], ch.wasm_fx->plugin_name().c_str());
        } else {
            std::snprintf(fx_hdr, sizeof(fx_hdr), "ODE %s", mode_names[cur_m]);
        }
        if (ImGui::Button(fx_hdr, ImVec2(-1.0f, sh))) {
            app.selected_ch = c;
            app.show_inspector = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Click to inspect ODE / WASM FX on right");
        }
        ImGui::PopStyleColor();

        // 2 LIVE PINNED MACRO SLIDERS (Right-click to choose ANY FX or WASM param!)
        for (int ps = 0; ps < GrooveChannel::kNumMixerPins; ++ps) {
            ImGui::PushID(100 + ps);
            const int pin = ch.mixer_pins[ps];
            float bn = 0.0f, en = 0.0f;
            bool drew_slider = false;

            ImGui::SetNextItemWidth(-1.0f);
            if (pin == static_cast<int>(ModDst::OdeCutoff)) {
                float fc = ch.ode_lpg->cutoff_hz();
                if (ImGui::SliderFloat("##pin", &fc, 40.0f, 16000.0f, "Cut %.0fHz", ImGuiSliderFlags_Logarithmic)) {
                    ch.ode_lpg->set_cutoff_hz(fc);
                }
                bn = std::log(std::max(40.0f, fc) / 40.0f) / std::log(16000.0f / 40.0f);
                en = std::log(std::max(40.0f, ch.ode_lpg->eff_cutoff_hz()) / 40.0f) / std::log(16000.0f / 40.0f);
                drew_slider = true;
            } else if (pin == static_cast<int>(ModDst::OdeDrive)) {
                float v = ch.ode_lpg->drive();
                float pct = v * 100.0f;
                if (ImGui::SliderFloat("##pin", &pct, 0.0f, 100.0f, "Drv %.0f%%")) {
                    v = pct * 0.01f;
                    ch.ode_lpg->set_drive(v);
                }
                bn = v; en = ch.ode_lpg->eff_drive();
                drew_slider = true;
            } else if (pin == static_cast<int>(ModDst::DarkMemory)) {
                float v = ch.ode_lpg->memory_depth();
                float pct = v * 100.0f;
                if (ImGui::SliderFloat("##pin", &pct, 0.0f, 100.0f, "Mem %.0f%%")) {
                    v = pct * 0.01f;
                    ch.ode_lpg->set_memory_depth(v);
                }
                bn = v; en = ch.ode_lpg->eff_memory();
                drew_slider = true;
            } else if (pin == static_cast<int>(ModDst::PurestDrive)) {
                float v = ch.ode_lpg->purest_drive();
                float pct = v * 100.0f;
                if (ImGui::SliderFloat("##pin", &pct, 0.0f, 100.0f, "Sat %.0f%%")) {
                    v = pct * 0.01f;
                    ch.ode_lpg->set_purest_drive(v);
                }
                bn = v; en = ch.ode_lpg->eff_purest_drive();
                drew_slider = true;
            } else if (pin >= 12 && pin <= 15 && ch.wasm_fx && (pin - 12) < ch.wasm_fx->num_params()) {
                const int wp = pin - 12;
                float v = ch.wasm_fx->get_parameter(static_cast<uint32_t>(wp));
                float pct = v * 100.0f;
                std::string pshort = ch.wasm_fx->param_label(wp);
                if (pshort.size() > 6) pshort = pshort.substr(0, 6);
                char fmt[32];
                std::snprintf(fmt, sizeof(fmt), "%s %%.0f%%%%", pshort.c_str());
                if (ImGui::SliderFloat("##pin", &pct, 0.0f, 100.0f, fmt)) {
                    v = pct * 0.01f;
                    ch.wasm_fx->set_parameter(static_cast<uint32_t>(wp), v);
                }
                bn = v; en = ch.wasm_fx->eff_parameter(wp);
                drew_slider = true;
            } else if (pin >= 16 && pin <= 19 && ch.synth) {
                const int sp = pin - 16;
                float v = ch.synth->synth_mod_param_base(sp);
                float pct = v * 100.0f;
                std::string pshort = ch.synth->synth_mod_param_label(sp);
                if (pshort.size() > 6) pshort = pshort.substr(0, 6);
                char fmt[32];
                std::snprintf(fmt, sizeof(fmt), "%s %%.0f%%%%", pshort.c_str());
                if (ImGui::SliderFloat("##pin", &pct, 0.0f, 100.0f, fmt)) {
                    v = pct * 0.01f;
                    ch.synth->set_synth_mod_param_base(sp, v);
                }
                bn = v; en = ch.synth->eff_param(sp);
                drew_slider = true;
            } else {
                const char* empty_lbl = (pin >= 12 && pin <= 15) ? "[WASM Empty]" : "[+ Pin Param]";
                if (ImGui::Button(empty_lbl, ImVec2(-1.0f, sh))) {
                    ImGui::OpenPopup("##PinPickPopup");
                }
            }

            // Live Vermilion modulation / automation indicator bar right on the pinned mixer slider!
            const int pin_ap = mod_dst_to_auto_param(pin);
            const bool pin_auto_on = (pin_ap >= 0) && ch.ode_lpg->has_auto_in_pattern(app.active_pattern, pin_ap);
            if (drew_slider && (ch.ode_lpg->has_mod_for_dest(pin) || pin_auto_on)) {
                const ImVec2 r0 = ImGui::GetItemRectMin();
                const ImVec2 r1 = ImGui::GetItemRectMax();
                const float rw = r1.x - r0.x;
                const float xb = r0.x + std::clamp(bn, 0.0f, 1.0f) * rw;
                const float xe = r0.x + std::clamp(en, 0.0f, 1.0f) * rw;
                dl->AddRectFilled(ImVec2(std::min(xb, xe), r1.y - 3.0f),
                                  ImVec2(std::max(xb, xe) + 2.0f, r1.y),
                                  IM_COL32(217, 91, 22, 255), 1.0f);
            }

            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s (Slot %d)\nRight-click to change pin or automate in P%d",
                                  app.channel_dst_label(c, pin).c_str(), ps + 1, app.active_pattern + 1);
            }
            if (ImGui::BeginPopupContextItem("##PinPickPopup")) {
                if (pin_ap >= 0) {
                    char albl[64];
                    std::snprintf(albl, sizeof(albl), "Automate [%s] in P%d ->",
                                  app.channel_dst_label(c, pin).c_str(), app.active_pattern + 1);
                    if (ImGui::MenuItem(albl)) {
                        app.jump_to_param_automation(c, pin_ap);
                    }
                    ImGui::Separator();
                }
                ImGui::TextDisabled("CH%d Mixer Slot %d:", c + 1, ps + 1);
                ImGui::Separator();
                const int fx_ids[4] = {0, 1, 2, 3};
                for (int id : fx_ids) {
                    if (ImGui::MenuItem(mod_dst_name(id), nullptr, pin == id)) {
                        app.pin_param_to_mixer(c, ps, id);
                    }
                }
                ImGui::Separator();
                if (ch.wasm_fx) {
                    ImGui::TextDisabled("WASM (%s):", ch.wasm_fx->plugin_name().c_str());
                    const int np = std::min(4, ch.wasm_fx->num_params());
                    for (int wp = 0; wp < np; ++wp) {
                        const int wid = 12 + wp;
                        if (ImGui::MenuItem(ch.wasm_fx->param_label(wp).c_str(), nullptr, pin == wid)) {
                            app.pin_param_to_mixer(c, ps, wid);
                        }
                    }
                } else {
                    ImGui::TextDisabled("(No WASM FX loaded on CH%d)", c + 1);
                }
                if (ch.synth && ch.kind == ChannelKind::SynthVoice) {
                    ImGui::Separator();
                    ImGui::TextDisabled("Synth (%s):", (ch.synth->engine_mode() == SynthEngineMode::WasmSynth && ch.synth->has_wasm_synth())
                                                        ? ch.synth->wasm_name().c_str() : "Native");
                    for (int sp = 0; sp < 4; ++sp) {
                        const int sid = 16 + sp;
                        if (ImGui::MenuItem(ch.synth->synth_mod_param_label(sp).c_str(), nullptr, pin == sid)) {
                            app.pin_param_to_mixer(c, ps, sid);
                        }
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Clear Slot", nullptr, pin == -1)) {
                    app.pin_param_to_mixer(c, ps, -1);
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }

        // FX Bypass toggle
        if (byp) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.45f, 0.05f, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(byp ? "FX BYPASSED" : "FX ACTIVE", ImVec2(-1.0f, sh))) {
            ch.track->set_dsp_bypass(!byp);
        }
        if (byp) ImGui::PopStyleColor(2);

        ImGui::Separator();

        // Stereo Pan Control (+ Right-click -> Track Pan Automation!)
        float pan = ch.track->pan();
        char pan_lbl[16];
        if (std::abs(pan) < 0.02f) std::snprintf(pan_lbl, sizeof(pan_lbl), "PAN C");
        else if (pan < 0.0f) std::snprintf(pan_lbl, sizeof(pan_lbl), "L %.0f", -pan * 100.0f);
        else std::snprintf(pan_lbl, sizeof(pan_lbl), "R %.0f", pan * 100.0f);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##pan", &pan, -1.0f, 1.0f, pan_lbl)) {
            ch.track->set_pan(pan);
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            ch.track->set_pan(0.0f);
        }
        const bool pan_auto_on = ch.ode_lpg->has_auto_in_pattern(app.active_pattern, static_cast<int>(AutoParam::TrackPan));
        if (pan_auto_on) {
            const ImVec2 pr0 = ImGui::GetItemRectMin();
            const ImVec2 pr1 = ImGui::GetItemRectMax();
            const float pn = ch.ode_lpg->is_auto_pan_active() ? ch.ode_lpg->auto_pan_val() : 0.5f;
            const float px = pr0.x + std::clamp(pn, 0.0f, 1.0f) * (pr1.x - pr0.x);
            const float pc = pr0.x + 0.5f * (pr1.x - pr0.x);
            dl->AddRectFilled(ImVec2(std::min(pc, px), pr1.y - 3.0f), ImVec2(std::max(pc, px) + 2.0f, pr1.y),
                              IM_COL32(217, 91, 22, 255), 1.0f);
        }
        if (ImGui::BeginPopupContextItem("##PanAutoCtx")) {
            char albl[48];
            std::snprintf(albl, sizeof(albl), "Automate Track Pan in P%d ->", app.active_pattern + 1);
            if (ImGui::MenuItem(albl)) app.jump_to_param_automation(c, static_cast<int>(AutoParam::TrackPan));
            if (pan_auto_on && ImGui::MenuItem("Clear Track Pan Auto")) {
                ch.ode_lpg->auto_lane(app.active_pattern, static_cast<int>(AutoParam::TrackPan)).clear(0.5f);
            }
            ImGui::EndPopup();
        }

        ImGui::Spacing();

        // Vertical Fader + Live Stereo Meter side by side!
        const float fader_h = std::max(110.0f, ImGui::GetContentRegionAvail().y - 68.0f);
        const float fader_w = std::max(28.0f, (cw - 32.0f) * 0.56f);
        const float meter_w = std::max(18.0f, cw - fader_w - 8.0f);

        float gain = ch.track->gain();
        if (ImGui::VSliderFloat("##fader", ImVec2(fader_w, fader_h), &gain, 0.0f, 1.4f, "")) {
            ch.track->set_gain(gain);
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            ch.track->set_gain(1.0f);
        }
        const bool vol_auto_on = ch.ode_lpg->has_auto_in_pattern(app.active_pattern, static_cast<int>(AutoParam::TrackVol));
        if (vol_auto_on) {
            const ImVec2 fr0 = ImGui::GetItemRectMin();
            const ImVec2 fr1 = ImGui::GetItemRectMax();
            const float vn = ch.ode_lpg->is_auto_vol_active() ? ch.ode_lpg->auto_vol_val() : 1.0f;
            const float eff_g = std::clamp((gain * vn) / 1.4f, 0.0f, 1.0f);
            const float fy = fr1.y - eff_g * (fr1.y - fr0.y);
            dl->AddRectFilled(ImVec2(fr0.x + 2.0f, fy - 1.5f), ImVec2(fr1.x - 2.0f, fy + 1.5f),
                              IM_COL32(217, 91, 22, 245), 1.0f);
        }
        if (ImGui::BeginPopupContextItem("##VolAutoCtx")) {
            char albl[52];
            std::snprintf(albl, sizeof(albl), "Automate Track Volume in P%d ->", app.active_pattern + 1);
            if (ImGui::MenuItem(albl)) app.jump_to_param_automation(c, static_cast<int>(AutoParam::TrackVol));
            if (vol_auto_on && ImGui::MenuItem("Clear Track Volume Auto")) {
                ch.ode_lpg->auto_lane(app.active_pattern, static_cast<int>(AutoParam::TrackVol)).clear(1.0f);
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, 6.0f);
        const auto m = ch.track->meter();
        draw_cad_stereo_meter("##trk_meter", m.peak_l, m.peak_r, m.rms_l, m.rms_r, meter_w, fader_h);

        // dB readout
        const float db = gain_to_db(gain);
        if (db <= -90.0f) ImGui::TextDisabled("  -inf dB");
        else ImGui::TextDisabled(" %+.1f dB", db);

        // M / S / > Transport Strip (generous 30px * scale!)
        const float ms_h = app.sc(30.0f);
        const float btn3_w = (cw - app.sc(8.0f)) / 3.0f;
        const bool muted = ch.track->is_muted();
        if (muted) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.22f, 0.22f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("M", ImVec2(btn3_w, ms_h))) ch.track->set_mute(!muted);
        if (muted) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool solo = ch.track->is_solo();
        if (solo) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.48f, 0.05f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("S", ImVec2(btn3_w, ms_h))) ch.track->set_solo(!solo);
        if (solo) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button(">", ImVec2(btn3_w, ms_h))) {
            app.selected_ch = c;
            app.audition_channel(c);
        }

        ImGui::EndChild();
        if (is_sel) {
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
    ImGui::EndChild(); // ##MixerStripsScroll
    if (open_mix_ch_edit) {
        ImGui::OpenPopup("##MixChCustomize");
    }
    render_channel_customize_popup(app, s_mix_edit_ch, "##MixChCustomize");

    // ========================================================================
    // MASTER STRIP (FAR RIGHT)
    // ========================================================================
    ImGui::SameLine(0.0f, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.10f, 0.12f, 0.16f, 0.70f));
    ImGui::BeginChild("##MasterStrip", ImVec2(0.0f, avail_h), true);

    ImDrawList* mdl = ImGui::GetWindowDrawList();
    const ImVec2 mp0 = ImGui::GetCursorScreenPos();
    const float mw = ImGui::GetContentRegionAvail().x;
    mdl->AddRectFilled(mp0, ImVec2(mp0.x + mw, mp0.y + 3.0f), IM_COL32(26, 30, 40, 255), 1.0f);
    ImGui::Dummy(ImVec2(mw, 6.0f));

    ImGui::Text("MASTER OUT");
    ImGui::Separator();

    float comp_pct = app.master_chain->comp_amount() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##mcomp", &comp_pct, 0.0f, 100.0f, "Comp %.0f%%")) {
        app.master_chain->set_comp_amount(comp_pct * 0.01f);
    }

    bool lim = app.master_chain->limiter_enabled();
    if (ImGui::Checkbox("ClipOnly2", &lim)) {
        app.master_chain->set_limiter_enabled(lim);
    }

    ImGui::Separator();

    const float mf_h = std::max(110.0f, ImGui::GetContentRegionAvail().y - 68.0f);
    const float mf_w = std::max(34.0f, (mw - 34.0f) * 0.54f);
    const float mm_w = std::max(22.0f, mw - mf_w - 8.0f);

    float mvol = app.mixer.master_volume();
    if (ImGui::VSliderFloat("##mfader", ImVec2(mf_w, mf_h), &mvol, 0.0f, 1.5f, "")) {
        app.mixer.set_master_volume(mvol);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        app.mixer.set_master_volume(0.85f);
    }

    ImGui::SameLine(0.0f, 6.0f);
    const float pk_l = app.master_chain->peak_l();
    const float pk_r = app.master_chain->peak_r();
    draw_cad_stereo_meter("##m_meter", pk_l, pk_r, pk_l * 0.72f, pk_r * 0.72f, mm_w, mf_h);

    const float mdb = gain_to_db(mvol);
    if (mdb <= -90.0f) ImGui::TextDisabled("  -inf dB");
    else ImGui::TextDisabled(" %+.1f dB", mdb);

    if (app.list_output_sinks && app.get_active_sink_display && app.set_output_sink) {
        std::string cur_sink = app.get_active_sink_display();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##MixerSink", cur_sink.c_str())) {
            for (const auto& [node_name, disp] : app.list_output_sinks()) {
                const bool is_cur = (disp == cur_sink);
                if (ImGui::Selectable(disp.c_str(), is_cur)) app.set_output_sink(node_name);
            }
            ImGui::EndCombo();
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::EndChild();
}

} // namespace aethel_groove

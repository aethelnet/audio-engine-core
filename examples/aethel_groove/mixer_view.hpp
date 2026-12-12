#pragma once

#include "groove_state.hpp"
#include "pattern_matrix_view.hpp"
#include "universal_midi_host.hpp"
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

inline void render_mixer_view(GrooveApp& app, UniversalMidiHost* midi_host = nullptr) {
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
    const float master_w = app.sc(368.0f);
    const float ch_area_w = std::max(app.sc(240.0f), avail_w - master_w - app.sc(10.0f));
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
        if (midi_host) {
            char pid[16]; std::snprintf(pid, sizeof(pid), "pan%d", c);
            midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::FixedTrackPan, c}, pid, false);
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
        if (midi_host) {
            char fid[16]; std::snprintf(fid, sizeof(fid), "vol%d", c);
            midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::FixedTrackVol, c}, fid, false);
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

        // M / S / C (Cue) / > Transport Strip
        const float ms_h = app.sc(30.0f);
        const float btn4_w = (cw - app.sc(9.0f)) / 4.0f;
        const bool muted = ch.track->is_muted();
        if (muted) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.22f, 0.22f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("M", ImVec2(btn4_w, ms_h))) ch.track->set_mute(!muted);
        if (muted) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mute on Main Out (PA)");

        ImGui::SameLine(0.0f, app.sc(3.0f));
        const bool solo = ch.track->is_solo();
        if (solo) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.48f, 0.05f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("S", ImVec2(btn4_w, ms_h))) ch.track->set_solo(!solo);
        if (solo) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Solo on Main Out");

        ImGui::SameLine(0.0f, app.sc(3.0f));
        const bool cued = ch.track->is_cue();
        if (cued) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.72f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("C", ImVec2(btn4_w, ms_h))) ch.track->set_cue(!cued);
        if (cued) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Cue / PFL Headphone Monitor\nTip: Mute (M) + Cue (C) to audition/rehearse privately on Cue Out while audience hears only Main!");
        }

        ImGui::SameLine(0.0f, app.sc(3.0f));
        if (ImGui::Button(">", ImVec2(btn4_w, ms_h))) {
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
    // MASTER 2-BUS CONSOLE & OUTPUT STRIP (FAR RIGHT)
    // ========================================================================
    ImGui::SameLine(0.0f, 10.0f);
    const bool bus_byp = app.master_chain->chain_bypass();
    ImGui::PushStyleColor(ImGuiCol_Border, bus_byp
        ? ImVec4(0.85f, 0.35f, 0.12f, 0.90f)
        : ImVec4(0.10f, 0.12f, 0.16f, 0.72f));
    ImGui::BeginChild("##MasterStrip", ImVec2(0.0f, avail_h), true);

    ImDrawList* mdl = ImGui::GetWindowDrawList();
    const ImVec2 mp0 = ImGui::GetCursorScreenPos();
    const float mw_total = ImGui::GetContentRegionAvail().x;
    mdl->AddRectFilled(mp0, ImVec2(mp0.x + mw_total, mp0.y + 3.0f),
                       bus_byp ? IM_COL32(217, 91, 22, 255) : IM_COL32(26, 30, 40, 255), 1.0f);
    ImGui::Dummy(ImVec2(mw_total, 5.0f));

    // Top 2-Bus Header: Title + A/B Bypass + Reset Neutral
    ImGui::Text("2-BUS MASTERING");
    ImGui::SameLine(0.0f, app.sc(8.0f));
    if (bus_byp) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.08f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::SmallButton(bus_byp ? "A/B BYP" : "A/B ON")) {
        app.set_two_bus_bypass(!bus_byp);
    }
    if (bus_byp) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("SHIFT + STOP on BeatStep: Clean A/B Bypass (Console Summing + 2-Bus Chain)");

    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::SmallButton("Reset")) {
        app.reset_two_bus_neutral();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset all 2-Bus controls to transparent Neutral Hygiene defaults");

    ImGui::Separator();

    const float sub_avail_h = std::max(220.0f, ImGui::GetContentRegionAvail().y);
    const float out_col_w = app.sc(110.0f);
    const float chain_col_w = std::max(app.sc(184.0f), mw_total - out_col_w - app.sc(8.0f));

    // ---- LEFT COLUMN: 2-BUS SIGNAL CHAIN (100% Continuous K1..K15 | Setup Switches at Top) ----
    ImGui::BeginChild("##TwoBusChainCol", ImVec2(chain_col_w, sub_avail_h), false);
    const float tiny_h = app.sc(20.0f);
    const float half_w = (ImGui::GetContentRegionAvail().x - app.sc(4.0f)) * 0.5f;

    // 0. Silent Hygiene Guards + Console Model Setup (once-per-mix choice, NOT on encoder!)
    bool inf_on = app.master_chain->infrasonic_enabled();
    if (inf_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.28f, 0.72f, 1.0f));
    }
    if (ImGui::Button(inf_on ? "20Hz" : "20Hz-", ImVec2(app.sc(46.0f), tiny_h))) {
        app.master_chain->set_infrasonic_enabled(!inf_on);
    }
    if (inf_on) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Airwindows Infrasonic (0-knob): 20 Hz 10th-order Butterworth sub-hygiene");

    ImGui::SameLine(0.0f, app.sc(2.0f));
    bool ult_on = app.master_chain->ultrasonic_enabled();
    if (ult_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.28f, 0.72f, 1.0f));
    }
    if (ImGui::Button(ult_on ? "21k" : "21k-", ImVec2(app.sc(38.0f), tiny_h))) {
        app.master_chain->set_ultrasonic_enabled(!ult_on);
    }
    if (ult_on) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Airwindows UltrasonicLite (0-knob): 21/24 kHz Butterworth anti-aliasing guard");

    ImGui::SameLine(0.0f, app.sc(2.0f));
    bool clip_on = app.master_chain->limiter_enabled();
    const bool clip_hit = app.master_chain->clip_active();
    if (clip_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, clip_hit ? ImVec4(0.86f, 0.26f, 0.14f, 0.88f)
                                                        : ImVec4(0.12f, 0.38f, 0.85f, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_Text, clip_hit ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                                      : ImVec4(0.08f, 0.28f, 0.72f, 1.0f));
    }
    if (ImGui::Button(clip_on ? "Clip" : "Clip-", ImVec2(app.sc(38.0f), tiny_h))) {
        app.master_chain->set_limiter_enabled(!clip_on);
    }
    if (clip_on) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Output Safety Clipper ON/OFF (-0.4 dBFS; knee morphed continuously via K14)");

    ImGui::SameLine(0.0f, app.sc(3.0f));
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##ConsoleModel", console_type_short_name(app.console_type))) {
        for (int ci = 1; ci < kNumConsoleTypes; ++ci) {
            const auto ct = console_from_order(ci);
            if (ImGui::Selectable(console_type_short_name(ct), app.console_type == ct)) {
                app.set_console_type(ct);
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Console Circuit Model (driven continuously from 0%% bypass -> 100%% via K1)");

    // 1. K1 Console Depth (0% Linear Bypass -> 100% Hot Analog Summing)
    float cdep_pct = app.console_depth * 100.0f;
    char k1_fmt[40];
    if (cdep_pct <= 0.5f) std::snprintf(k1_fmt, sizeof(k1_fmt), "K1 Console OFF");
    else std::snprintf(k1_fmt, sizeof(k1_fmt), "K1 Console %.0f%%", cdep_pct);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K1ConsoleDepth", &cdep_pct, 0.0f, 100.0f, k1_fmt)) {
        app.set_console_depth(cdep_pct * 0.01f);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.set_console_depth(0.0f);
        app.set_hover_dial("Console Depth", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.console_depth + 0.02f * d, 0.0f, 1.0f);
            a.set_console_depth(v);
            char b[40];
            if (v <= 0.001f) std::snprintf(b, sizeof(b), "Console OFF");
            else std::snprintf(b, sizeof(b), "Console %.0f%% (%s)", v * 100.0f, console_type_short_name(a.console_type));
            return std::string(b);
        });
    }

    // 2. Stereo & Bessel Tone (K2..K5)
    float sp = app.master_chain->sidepass();
    const float sp_hz = audio_core::dsp::Sidepass::approx_corner_hz(sp, GrooveApp::kSampleRate);
    char sp_fmt[32];
    if (sp <= 0.001f) std::snprintf(sp_fmt, sizeof(sp_fmt), "K2 BassMono OFF");
    else std::snprintf(sp_fmt, sizeof(sp_fmt), "K2 BassMono %.0fHz", sp_hz);
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::SliderFloat("##K2Sidepass", &sp, 0.0f, 1.0f, sp_fmt)) {
        app.master_chain->set_sidepass(sp);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_sidepass(0.0f);
        app.set_hover_dial("2-Bus Sidepass", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->sidepass() + 0.02f * d, 0.0f, 1.0f);
            a.master_chain->set_sidepass(v);
            char b[40];
            if (v <= 0.001f) std::snprintf(b, sizeof(b), "BassMono OFF");
            else std::snprintf(b, sizeof(b), "BassMono %.0fHz", audio_core::dsp::Sidepass::approx_corner_hz(v, GrooveApp::kSampleRate));
            return std::string(b);
        });
    }

    ImGui::SameLine(0.0f, app.sc(4.0f));
    float w_pct = app.master_chain->stereo_width() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K3Width", &w_pct, 0.0f, 150.0f, "K3 Width %.0f%%")) {
        app.master_chain->set_stereo_width(w_pct * 0.01f);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_stereo_width(1.0f);
        app.set_hover_dial("2-Bus Width", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->stereo_width() + 0.02f * d, 0.0f, 1.5f);
            a.master_chain->set_stereo_width(v);
            char b[32]; std::snprintf(b, sizeof(b), "Width %.0f%%", v * 100.0f);
            return std::string(b);
        });
    }

    float bax_b = app.master_chain->bax_bass_db();
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::SliderFloat("##K4BaxBass", &bax_b, -6.0f, 6.0f, "K4 Bass %+.1fdB")) {
        app.master_chain->set_bax_bass_db(bax_b);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_bax_bass_db(0.0f);
        app.set_hover_dial("Bax3 Bass", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->bax_bass_db() + 0.2f * d, -6.0f, 6.0f);
            a.master_chain->set_bax_bass_db(v);
            char b[32]; std::snprintf(b, sizeof(b), "Bax Bass %+.1fdB", v);
            return std::string(b);
        });
    }

    ImGui::SameLine(0.0f, app.sc(4.0f));
    float bax_t = app.master_chain->bax_treble_db();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K5BaxTreb", &bax_t, -6.0f, 6.0f, "K5 Treb %+.1fdB")) {
        app.master_chain->set_bax_treble_db(bax_t);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_bax_treble_db(0.0f);
        app.set_hover_dial("Bax3 Treble", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->bax_treble_db() + 0.2f * d, -6.0f, 6.0f);
            a.master_chain->set_bax_treble_db(v);
            char b[32]; std::snprintf(b, sizeof(b), "Bax Treb %+.1fdB", v);
            return std::string(b);
        });
    }

    // 3. Analog Color (K6 Tube, K7 Sinew, K8 Interstage)
    float tube_pct = app.master_chain->tube_drive() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K6Tube", &tube_pct, 0.0f, 100.0f, "K6 Tube v1 %.0f%%")) {
        app.master_chain->set_tube_drive(tube_pct * 0.01f);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_tube_drive(0.0f);
        app.set_hover_dial("Tube v1", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->tube_drive() + 0.02f * d, 0.0f, 1.0f);
            a.master_chain->set_tube_drive(v);
            char b[32]; std::snprintf(b, sizeof(b), "Tube %.0f%%", v * 100.0f);
            return std::string(b);
        });
    }

    float sinew_pct = app.master_chain->sinew_amount() * 100.0f;
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::SliderFloat("##K7Sinew", &sinew_pct, 0.0f, 100.0f, "K7 Sinew %.0f%%")) {
        app.master_chain->set_sinew_amount(sinew_pct * 0.01f);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_sinew_amount(0.0f);

    ImGui::SameLine(0.0f, app.sc(4.0f));
    float ist_pct = app.master_chain->interstage_blend() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K8Istg", &ist_pct, 0.0f, 100.0f, "K8 Trafo %.0f%%")) {
        app.master_chain->set_interstage_blend(ist_pct * 0.01f);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_interstage_blend(0.0f);

    ImGui::Separator();

    // 4. Stereo-Linked Bus Compressor (Setup Model + K9 SC-HPF, K10 Amt, K11 Speed, K12 Mix)
    const TwoBusCompMode cm = app.master_chain->comp_mode();
    const float gr_db = app.master_chain->comp_gr_db();
    const float comp_btn_w = (ImGui::GetContentRegionAvail().x - app.sc(56.0f)) * 0.5f;
    for (int m = 0; m < 2; ++m) {
        if (m > 0) ImGui::SameLine(0.0f, app.sc(2.0f));
        const bool active = (static_cast<int>(cm) == m);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.22f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.28f, 0.72f, 1.0f));
        }
        if (ImGui::Button(m == 0 ? "Butter2" : "Press5", ImVec2(comp_btn_w, tiny_h))) {
            app.master_chain->set_comp_mode(static_cast<TwoBusCompMode>(m));
        }
        if (active) ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (gr_db < -0.15f) {
        ImGui::TextColored(ImVec4(0.85f, 0.32f, 0.08f, 1.0f), "%.1fdB", gr_db);
    } else {
        ImGui::TextDisabled(" 0.0dB");
    }

    float sc_hpf = app.master_chain->comp_sc_hpf();
    char sc_fmt[32];
    if (sc_hpf <= 0.001f) std::snprintf(sc_fmt, sizeof(sc_fmt), "K9 SC-HPF OFF");
    else std::snprintf(sc_fmt, sizeof(sc_fmt), "K9 SC %.0fHz", MasterChainInsert::comp_sc_hpf_hz(sc_hpf));
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::SliderFloat("##K9ScHpf", &sc_hpf, 0.0f, 1.0f, sc_fmt)) {
        app.master_chain->set_comp_sc_hpf(sc_hpf);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_comp_sc_hpf(0.0f);

    ImGui::SameLine(0.0f, app.sc(4.0f));
    float comp_pct = app.master_chain->comp_amount() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K10Comp", &comp_pct, 0.0f, 100.0f, "K10 Comp %.0f%%")) {
        app.master_chain->set_comp_amount(comp_pct * 0.01f);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_comp_amount(0.0f);
        app.set_hover_dial("2-Bus Comp", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->comp_amount() + 0.02f * d, 0.0f, 1.0f);
            a.master_chain->set_comp_amount(v);
            char b[32]; std::snprintf(b, sizeof(b), "Comp %.0f%%", v * 100.0f);
            return std::string(b);
        });
    }

    float cspd = app.master_chain->comp_speed() * 100.0f;
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::SliderFloat("##K11Spd", &cspd, 0.0f, 100.0f, (cm == TwoBusCompMode::Pressure5) ? "K11 Paws %.0f%%" : "K11 Spd %.0f%%")) {
        app.master_chain->set_comp_speed(cspd * 0.01f);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_comp_speed(0.5f);

    ImGui::SameLine(0.0f, app.sc(4.0f));
    float cmix = app.master_chain->comp_mix() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K12Mix", &cmix, 0.0f, 100.0f, "K12 Mix %.0f%%")) {
        app.master_chain->set_comp_mix(cmix * 0.01f);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_comp_mix(1.0f);

    ImGui::Separator();

    // 5. Ceiling & Trim: K13 Pre-Clip Drive, K14 Clip Softness (ClipOnly2 <-> ClipSoftly), K15 Output Trim
    float pdrv = app.master_chain->pre_clip_db();
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::SliderFloat("##K13Drive", &pdrv, 0.0f, 12.0f, "K13 Drv +%0.1fdB")) {
        app.master_chain->set_pre_clip_db(pdrv);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_pre_clip_db(0.0f);
        app.set_hover_dial("Pre-Clip Drive", [](GrooveApp& a, int d) {
            const float v = std::clamp(a.master_chain->pre_clip_db() + 0.25f * d, 0.0f, 12.0f);
            a.master_chain->set_pre_clip_db(v);
            char b[32]; std::snprintf(b, sizeof(b), "Drive +%.1fdB", v);
            return std::string(b);
        });
    }

    ImGui::SameLine(0.0f, app.sc(4.0f));
    float csoft_pct = app.master_chain->clip_softness() * 100.0f;
    char k14_fmt[32];
    if (csoft_pct <= 0.5f) std::snprintf(k14_fmt, sizeof(k14_fmt), "K14 ClipOnly2");
    else if (csoft_pct >= 99.5f) std::snprintf(k14_fmt, sizeof(k14_fmt), "K14 ClipSoftly");
    else std::snprintf(k14_fmt, sizeof(k14_fmt), "K14 Soft %.0f%%", csoft_pct);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K14Soft", &csoft_pct, 0.0f, 100.0f, k14_fmt)) {
        app.master_chain->set_clip_softness(csoft_pct * 0.01f);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_clip_softness(0.0f);
        ImGui::SetTooltip("K14: Continuous phase-aligned blend from 0%% pure ClipOnly2 -> 100%% soft-knee ClipSoftly");
    }

    float otrim = app.master_chain->output_trim_db();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##K15Trim", &otrim, -12.0f, 6.0f, "K15 2-Bus Trim %+.1f dB")) {
        app.master_chain->set_output_trim_db(otrim);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.master_chain->set_output_trim_db(0.0f);
        ImGui::SetTooltip("K15: Phase-pure post-clipper gain trim (-12..+6 dB) for loudness-matched A/B comparison");
    }

    ImGui::Separator();

    // 6. SNAPSHOT MORPH BAR (A <-> B <-> C <-> D | Controlled by BeatStep Big Dial!)
    ImGui::TextDisabled("MORPH SNAPSHOTS (R-Click = Snap)");
    const float sn_w = (ImGui::GetContentRegionAvail().x - app.sc(6.0f)) / 4.0f;
    const int cur_zone = std::clamp(static_cast<int>(std::lround(app.two_bus_morph * 3.0f)), 0, 3);
    for (int s = 0; s < GrooveApp::kNumTwoBusSnapshots; ++s) {
        if (s > 0) ImGui::SameLine(0.0f, app.sc(2.0f));
        const bool near = (cur_zone == s);
        if (near) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.42f, 0.10f, 0.22f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.28f, 0.04f, 1.0f));
        }
        char sbtn[24];
        std::snprintf(sbtn, sizeof(sbtn), "%c:%s", 'A' + s, app.two_bus_snaps[s].name.c_str());
        if (ImGui::Button(sbtn, ImVec2(sn_w, tiny_h))) {
            if (ImGui::GetIO().KeyShift) app.capture_two_bus_snapshot(s);
            else app.recall_two_bus_snapshot(s);
        }
        if (near) ImGui::PopStyleColor(2);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            app.capture_two_bus_snapshot(s);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Snap %c (%s)\nLeft-Click: Recall | Right-Click or Shift+Click: Overwrite Snapshot with current 2-Bus",
                              'A' + s, app.two_bus_snaps[s].name.c_str());
        }
    }

    float morph_pct = app.two_bus_morph * 100.0f;
    char m_lbl[40];
    std::snprintf(m_lbl, sizeof(m_lbl), "Morph %.0f%% [%c:%s]", morph_pct, 'A' + cur_zone, app.two_bus_snaps[cur_zone].name.c_str());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##TwoBusMorph", &morph_pct, 0.0f, 100.0f, m_lbl)) {
        app.apply_two_bus_morph(morph_pct * 0.01f);
    }
    if (midi_host) midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::TwoBusMorph, 0}, "2bmorph", true);
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.recall_two_bus_snapshot(0);
        ImGui::SetTooltip("Big Dial on 2-Bus Page smoothly morphs A -> B -> C -> D!");
    }

    ImGui::EndChild(); // ##TwoBusChainCol

    // ---- RIGHT COLUMN: MASTER OUT FADER (K16), TRUE PEAK/RMS METER & SINK ----
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::BeginChild("##TwoBusOutCol", ImVec2(0.0f, sub_avail_h), false);
    const float ow = ImGui::GetContentRegionAvail().x;
    ImGui::TextDisabled("OUT (K16)");

    const float mf_h = std::max(84.0f, ImGui::GetContentRegionAvail().y - app.sc(146.0f));
    const float mf_w = std::max(28.0f, (ow - 28.0f) * 0.50f);
    const float mm_w = std::max(20.0f, ow - mf_w - 6.0f);

    float mvol = app.mixer.master_volume();
    if (ImGui::VSliderFloat("##mfader", ImVec2(mf_w, mf_h), &mvol, 0.0f, 1.4f, "")) {
        app.mixer.set_master_volume(mvol);
    }
    if (midi_host) midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::MasterVol, 0}, "mvol", true);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        app.mixer.set_master_volume(0.85f);
    }

    ImGui::SameLine(0.0f, 6.0f);
    const float pk_l = app.master_chain->peak_l();
    const float pk_r = app.master_chain->peak_r();
    const float rms_l = app.master_chain->rms_l();
    const float rms_r = app.master_chain->rms_r();
    draw_cad_stereo_meter("##m_meter", pk_l, pk_r, rms_l, rms_r, mm_w, mf_h);

    const float mdb = gain_to_db(mvol);
    if (mdb <= -90.0f) ImGui::TextDisabled(" -inf dB");
    else ImGui::TextDisabled("%+.1f dB", mdb);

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
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Main PA Output Device (Master Out L/R)");
    }

    // ---- INDEPENDENT HEADPHONE CUE / PFL MONITOR SECTION ----
    ImGui::Separator();
    const bool any_cue = app.mixer.has_any_cue();
    if (any_cue) {
        ImGui::TextColored(ImVec4(0.06f, 0.48f, 0.64f, 1.0f), "CUE ACTIVE");
    } else {
        ImGui::TextDisabled("CUE / PHONES");
    }
    if (app.list_output_sinks && app.get_active_cue_sink_display && app.set_cue_output_sink) {
        std::string cur_cue = app.get_active_cue_sink_display();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##CueSink", cur_cue.c_str())) {
            if (ImGui::Selectable("Cue: Off (Unpatched)", cur_cue == "Cue: Off")) {
                app.set_cue_output_sink("");
            }
            for (const auto& [node_name, disp] : app.list_output_sinks()) {
                const bool is_cur = (disp == cur_cue);
                if (ImGui::Selectable(disp.c_str(), is_cur)) app.set_cue_output_sink(node_name);
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Independent Cue / Headphone Output (Cue Out L/R)\nSelect a separate headphone/interface sink to audition Cued (C) tracks privately!");
        }
    }
    float cvol_pct = app.mixer.cue_volume() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##CueVol", &cvol_pct, 0.0f, 140.0f, "Vol %.0f%%")) {
        app.mixer.set_cue_volume(cvol_pct * 0.01f);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.mixer.set_cue_volume(0.85f);

    float cmix_pct = app.mixer.cue_main_mix() * 100.0f;
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##CueMix", &cmix_pct, 0.0f, 100.0f, "Main %.0f%%")) {
        app.mixer.set_cue_main_mix(cmix_pct * 0.01f);
    }
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.mixer.set_cue_main_mix(0.35f);
        ImGui::SetTooltip("Headphone Cue/Main Blend: 0%% = Cued Tracks Only | 35%% = Cue over soft Main Beat | 100%% = Full Main");
    }
    ImGui::EndChild(); // ##TwoBusOutCol

    ImGui::EndChild(); // ##MasterStrip
    ImGui::PopStyleColor();

    ImGui::EndChild();
}

} // namespace aethel_groove

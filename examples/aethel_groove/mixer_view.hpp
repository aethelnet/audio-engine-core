#pragma once

#include "groove_state.hpp"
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

    ImGui::Text("MIXER  //  CONSOLE STRIPS");
    ImGui::SameLine(0.0f, 16.0f);
    ImGui::TextDisabled("Click any strip header to inspect FX & Modulation on the right  |  Double-click Pan/Fader to reset");
    ImGui::Separator();

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float master_w = 156.0f;
    const float ch_area_w = std::max(360.0f, avail_w - master_w - 10.0f);
    const float strip_w = std::clamp((ch_area_w - static_cast<float>(kNumChannels - 1) * 6.0f) / static_cast<float>(kNumChannels),
                                     102.0f, 168.0f);

    // ========================================================================
    // CHANNEL STRIPS (CH1 .. CH6)
    // ========================================================================
    for (int c = 0; c < kNumChannels; ++c) {
        if (c > 0) ImGui::SameLine(0.0f, 6.0f);
        auto& ch = app.channels[c];
        const bool is_sel = (app.selected_ch == c);

        ImGui::PushID(c);
        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.12f, 0.38f, 0.85f, 0.95f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.5f);
        }
        ImGui::BeginChild("##Strip", ImVec2(strip_w, avail_h), true);

        // Top 3px architectural accent bar
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 sp0 = ImGui::GetCursorScreenPos();
        const float cw = ImGui::GetContentRegionAvail().x;
        const ImU32 accent = ImGui::ColorConvertFloat4ToU32(
            ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 1.0f));
        dl->AddRectFilled(sp0, ImVec2(sp0.x + cw, sp0.y + 3.0f), accent, 1.0f);
        ImGui::Dummy(ImVec2(cw, 6.0f));

        // Channel Select Header
        std::string hdr = (ch.kind == ChannelKind::SampleSlot)
            ? (ch.wav_filename.empty() ? ("S" + std::to_string(c + 1) + " [WAV]") : ("S" + std::to_string(c + 1) + " " + ch.wav_filename))
            : ("CH" + std::to_string(c + 1) + " " + waveform_label(ch.synth_waveform));
        if (hdr.size() > 14) hdr = hdr.substr(0, 13) + "~";

        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.14f));
        }
        if (ImGui::Button(hdr.c_str(), ImVec2(-1.0f, 26.0f))) {
            app.selected_ch = c;
            app.tracker_ch = c;
        }
        if (is_sel) ImGui::PopStyleColor();

        // Compact Vertical Insert FX Summary (Click to jump straight to Inspector / Mod!)
        const char* mode_names[5] = {"ODE OFF", "ODE LP", "ODE HP", "ODE BP", "292 LPG"};
        const int cur_m = ch.ode_lpg->mode();
        const bool byp = ch.track->is_dsp_bypassed();

        ImGui::PushStyleColor(ImGuiCol_Button, (cur_m > 0 && !byp) ? ImVec4(0.92f, 0.94f, 0.98f, 1.0f)
                                                                   : ImVec4(0.91f, 0.92f, 0.94f, 0.6f));
        char fx1[32];
        std::snprintf(fx1, sizeof(fx1), "%s  %.0fHz", mode_names[cur_m], ch.ode_lpg->cutoff_hz());
        if (ImGui::Button(fx1, ImVec2(-1.0f, 22.0f))) {
            app.selected_ch = c;
            app.show_inspector = true;
        }
        ImGui::PopStyleColor();

        char fx2[32];
        std::snprintf(fx2, sizeof(fx2), "Drive  %.0f%%", ch.ode_lpg->purest_drive() * 100.0f);
        if (ImGui::Button(fx2, ImVec2(-1.0f, 22.0f))) {
            app.selected_ch = c;
            app.show_inspector = true;
        }

        // FX Bypass toggle
        if (byp) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.45f, 0.05f, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(byp ? "FX BYPASSED" : "FX ACTIVE", ImVec2(-1.0f, 20.0f))) {
            ch.track->set_dsp_bypass(!byp);
        }
        if (byp) ImGui::PopStyleColor(2);

        ImGui::Separator();

        // Stereo Pan Control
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

        ImGui::SameLine(0.0f, 6.0f);
        const auto m = ch.track->meter();
        draw_cad_stereo_meter("##trk_meter", m.peak_l, m.peak_r, m.rms_l, m.rms_r, meter_w, fader_h);

        // dB readout
        const float db = gain_to_db(gain);
        if (db <= -90.0f) ImGui::TextDisabled("  -inf dB");
        else ImGui::TextDisabled(" %+.1f dB", db);

        // M / S / > Transport Strip
        const float btn3_w = (cw - 6.0f) / 3.0f;
        const bool muted = ch.track->is_muted();
        if (muted) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.22f, 0.22f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("M", ImVec2(btn3_w, 26.0f))) ch.track->set_mute(!muted);
        if (muted) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 3.0f);
        const bool solo = ch.track->is_solo();
        if (solo) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.48f, 0.05f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("S", ImVec2(btn3_w, 26.0f))) ch.track->set_solo(!solo);
        if (solo) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::Button(">", ImVec2(btn3_w, 26.0f))) {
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

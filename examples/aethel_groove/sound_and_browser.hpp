#pragma once

#include "groove_state.hpp"
#include "imgui.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace aethel_groove {

// Helper: Draws a live Bitwig/Vital-style modulation bar overlay on top of the last ImGui slider
// AND provides a right-click menu to send the parameter directly into the Sci-Fi Modulation Tab!
inline void draw_slider_mod_overlay_and_menu(GrooveApp& app, LiquidOdeLpgInsert& dsp, int dst_idx,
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
                          IM_COL32(235, 130, 10, 235), 1.0f);
        dl->AddCircleFilled(ImVec2(x_eff, p1.y - 2.0f), 3.0f, IM_COL32(235, 110, 0, 255));
    }

    if (ImGui::BeginPopupContextItem(popup_id)) {
        ImGui::TextDisabled("Map [%s] to Modulator:", mod_dst_name(dst_idx));
        ImGui::Separator();
        for (int s = 0; s < kNumModSources; ++s) {
            std::string lbl_pos = std::string("Map -> ") + mod_src_name(s) + " (+55%)";
            if (ImGui::MenuItem(lbl_pos.c_str())) {
                dsp.bind_quick_route(s, dst_idx, 0.55f);
                if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
                app.selected_mod_src = s;
                app.inspected_mod_dst = dst_idx;
                app.view = Perspective::Modulation;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Open MOD LAB ->")) {
            if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
            app.view = Perspective::Modulation;
        }
        if (ImGui::MenuItem("Clear Modulations")) {
            dsp.clear_routes_for_dest(dst_idx);
        }
        ImGui::EndPopup();
    }
}

inline void render_sample_browser(GrooveApp& app) {
    ImGui::BeginChild("##SampleBrowser", ImVec2(290.0f, 0.0f), true);

    ImGui::Text("SAMPLE BROWSER -> CH%d", app.selected_ch + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("X##close_br")) app.show_browser = false;
    ImGui::Separator();

    if (ImGui::SmallButton(".. Up")) {
        std::filesystem::path p(app.browser_dir);
        if (p.has_parent_path()) {
            app.browser_dir = p.parent_path().string();
            app.refresh_browser();
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) app.refresh_browser();
    ImGui::TextWrapped("%s", app.browser_dir.c_str());
    ImGui::Separator();

    ImGui::BeginChild("##BrowserList", ImVec2(0, 0), false);
    for (const auto& d : app.browser_dirs) {
        std::string lbl = "[DIR] " + d.filename().string();
        if (ImGui::Selectable(lbl.c_str())) {
            app.browser_dir = d.string();
            app.refresh_browser();
            break;
        }
    }
    for (const auto& w : app.browser_wavs) {
        std::string lbl = "WAV  " + w.filename().string();
        if (ImGui::Selectable(lbl.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
            app.load_sample_into_channel(app.selected_ch, w.string());
        }
    }
    if (app.browser_dirs.empty() && app.browser_wavs.empty()) {
        ImGui::TextDisabled("No .wav files here.\nDrop .wav files directly onto window!");
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// Clean, airy bottom strip (Envelopes & Modulators now have their own spacious Sci-Fi Mod Tab!)
inline void render_bottom_sound_strip(GrooveApp& app) {
    ImGui::BeginChild("##BottomStrip", ImVec2(0.0f, 198.0f), true);

    auto& ch = app.channels[app.selected_ch];
    auto& pat = ch.seq->pattern(app.active_pattern);
    const int step_idx = std::clamp(app.selected_step, 0, app.num_steps - 1);
    auto& st = pat.steps[step_idx];

    const float total_w = ImGui::GetContentRegionAvail().x;
    const float col1_w = total_w * 0.34f;
    const float col2_w = total_w * 0.36f;

    // ========================================================================
    // Column 1: Channel Source + Selected Step P-Locks
    // ========================================================================
    ImGui::BeginChild("##ColSourceClean", ImVec2(col1_w, 0.0f), true);
    ImGui::Text("CH%d SOURCE & STEP %02d", app.selected_ch + 1, step_idx + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("Mod Lab ->")) {
        if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
        app.view = Perspective::Modulation;
    }
    ImGui::Separator();

    const bool is_sample = (ch.kind == ChannelKind::SampleSlot);
    if (is_sample) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.20f));
    if (ImGui::SmallButton("Sample (.WAV)")) {
        ch.kind = ChannelKind::SampleSlot;
        app.show_browser = true;
    }
    if (is_sample) ImGui::PopStyleColor();
    ImGui::SameLine();

    if (!is_sample) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.20f));
    if (ImGui::SmallButton("PolyBLEP Synth")) {
        app.set_synth_waveform(app.selected_ch, ch.synth_waveform);
    }
    if (!is_sample) ImGui::PopStyleColor();

    if (ch.kind == ChannelKind::SampleSlot) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Browse...")) app.show_browser = true;
        if (ch.seq->clip()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Auto-Chop")) app.auto_chop_channel(app.selected_ch);
        }
        ImGui::TextDisabled("WAV: %s", ch.wav_filename.empty() ? "(empty - drop .wav or Browse)" : ch.wav_filename.c_str());
    } else {
        const audio_core::dsp::Waveform wfs[4] = {
            audio_core::dsp::Waveform::Saw, audio_core::dsp::Waveform::Square,
            audio_core::dsp::Waveform::Triangle, audio_core::dsp::Waveform::Sine
        };
        for (int i = 0; i < 4; ++i) {
            ImGui::SameLine();
            const bool active_wf = (ch.synth_waveform == wfs[i]);
            if (active_wf) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.85f));
            if (active_wf) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            if (ImGui::SmallButton(waveform_label(wfs[i]))) {
                app.set_synth_waveform(app.selected_ch, wfs[i]);
                app.audition_channel(app.selected_ch);
            }
            if (active_wf) ImGui::PopStyleColor(2);
        }
    }

    ImGui::Separator();

    // Clean Selected Step P-Locks
    if (ImGui::SmallButton(st.note_off ? "OFF [ON]" : "Set OFF")) {
        if (st.note_off) pat.clear_step(static_cast<size_t>(step_idx));
        else pat.set_note_off(static_cast<size_t>(step_idx));
    }
    ImGui::SameLine();
    bool rev = st.reverse;
    if (ImGui::Checkbox("Rev (0B)", &rev)) st.reverse = rev;
    ImGui::SameLine();
    int rat = static_cast<int>(st.ratchet_count);
    ImGui::SetNextItemWidth(76.0f);
    if (ImGui::SliderInt("##rat", &rat, 1, 8, "Rat x%d")) st.ratchet_count = static_cast<uint8_t>(std::clamp(rat, 1, 8));

    int midi_note = pitch_ratio_to_midi(st.pitch_ratio);
    const std::string note_fmt = midi_to_note_name(midi_note);
    ImGui::SetNextItemWidth(86.0f);
    if (ImGui::SliderInt("##note", &midi_note, 24, 84, note_fmt.c_str())) st.pitch_ratio = midi_to_pitch_ratio(midi_note);
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(78.0f);
    ImGui::SliderFloat("##vel", &st.velocity, 0.05f, 1.0f, "Vel %.2f");
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::SliderFloat("##scut", &st.filter_cutoff, 80.0f, 20000.0f, "0F %.0f", ImGuiSliderFlags_Logarithmic);

    int prob = static_cast<int>(st.probability);
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::SliderInt("Prob##st", &prob, 0, 100, "%d%%")) st.probability = static_cast<uint8_t>(std::clamp(prob, 0, 100));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::SliderFloat("Delay##st", &st.micro_timing, -0.5f, 0.5f, "%+.2f");

    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // Column 2: Liquid ODE / Buchla 292 LPG + PurestDrive (Right-click -> Mod Tab!)
    // ========================================================================
    ImGui::BeginChild("##ColOdeClean", ImVec2(col2_w, 0.0f), true);
    ImGui::Text("CH%d LIQUID ODE / BUCHLA 292 LPG", app.selected_ch + 1);
    ImGui::SameLine();
    ImGui::TextDisabled("(Right-click -> Mod)");
    ImGui::Separator();

    const char* ode_modes[5] = {"OFF", "LP", "HP", "BP", "LPG"};
    const int cur_mode = ch.ode_lpg->mode();
    for (int m = 0; m < 5; ++m) {
        if (m > 0) ImGui::SameLine(0.0f, 4.0f);
        const bool sel = (cur_mode == m);
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, (m == 4) ? ImVec4(0.16f, 0.62f, 0.35f, 0.90f)
                                                            : ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(ode_modes[m], ImVec2(48.0f, 22.0f))) ch.ode_lpg->set_mode(m);
        if (sel) ImGui::PopStyleColor(2);
    }

    float fc = ch.ode_lpg->cutoff_hz();
    ImGui::SetNextItemWidth(-90.0f);
    if (ImGui::SliderFloat("Cutoff / LPG", &fc, 40.0f, 16000.0f, "%.0f Hz", ImGuiSliderFlags_Logarithmic)) ch.ode_lpg->set_cutoff_hz(fc);
    const float fc_base_n = std::log(std::max(40.0f, fc) / 40.0f) / std::log(16000.0f / 40.0f);
    const float fc_eff_n = std::log(std::max(40.0f, ch.ode_lpg->eff_cutoff_hz()) / 40.0f) / std::log(16000.0f / 40.0f);
    draw_slider_mod_overlay_and_menu(app, *ch.ode_lpg, static_cast<int>(ModDst::OdeCutoff), fc_base_n, fc_eff_n, "##mod_cut");

    float ode_drv = ch.ode_lpg->drive();
    ImGui::SetNextItemWidth(-90.0f);
    if (ImGui::SliderFloat("ODE Drive/Q", &ode_drv, 0.0f, 1.0f, "%.0f%%")) ch.ode_lpg->set_drive(ode_drv);
    draw_slider_mod_overlay_and_menu(app, *ch.ode_lpg, static_cast<int>(ModDst::OdeDrive), ode_drv, ch.ode_lpg->eff_drive(), "##mod_drv");

    float mem = ch.ode_lpg->memory_depth();
    ImGui::SetNextItemWidth(-90.0f);
    if (ImGui::SliderFloat("Dark Memory", &mem, 0.0f, 1.0f, "%.0f%%")) ch.ode_lpg->set_memory_depth(mem);
    draw_slider_mod_overlay_and_menu(app, *ch.ode_lpg, static_cast<int>(ModDst::DarkMemory), mem, ch.ode_lpg->eff_memory(), "##mod_mem");

    float pdrv = ch.ode_lpg->purest_drive();
    ImGui::SetNextItemWidth(-90.0f);
    if (ImGui::SliderFloat("PurestDrive", &pdrv, 0.0f, 1.0f, "%.0f%%")) ch.ode_lpg->set_purest_drive(pdrv);
    draw_slider_mod_overlay_and_menu(app, *ch.ode_lpg, static_cast<int>(ModDst::PurestDrive), pdrv, ch.ode_lpg->eff_purest_drive(), "##mod_pdrv");

    ImGui::EndChild();
    ImGui::SameLine();

    // ========================================================================
    // Column 3: Master Bus Dynamics, Output Sink & Live Oscilloscope
    // ========================================================================
    ImGui::BeginChild("##ColMasterScope", ImVec2(0.0f, 0.0f), true);
    ImGui::Text("MASTER BUS & LIVE OSCILLOSCOPE");
    ImGui::Separator();

    static std::array<float, MasterChainInsert::kScopeSize> scope_buf{};
    app.master_chain->copy_scope(scope_buf);
    int trig = 0;
    for (int i = 1; i < 256; ++i) {
        if (scope_buf[i - 1] <= 0.0f && scope_buf[i] > 0.0f) { trig = i; break; }
    }
    ImGui::PlotLines("##Scope", scope_buf.data() + trig, 220, 0, nullptr, -1.0f, 1.0f, ImVec2(-1.0f, 64.0f));

    ImGui::ProgressBar(std::clamp(app.master_chain->peak_l(), 0.0f, 1.0f), ImVec2(-1.0f, 6.0f), "");
    ImGui::ProgressBar(std::clamp(app.master_chain->peak_r(), 0.0f, 1.0f), ImVec2(-1.0f, 6.0f), "");

    float mvol = app.mixer.master_volume();
    ImGui::SetNextItemWidth(105.0f);
    if (ImGui::SliderFloat("Master", &mvol, 0.0f, 1.5f, "%.2f")) app.mixer.set_master_volume(mvol);
    ImGui::SameLine();
    float comp = app.master_chain->comp_amount();
    ImGui::SetNextItemWidth(80.0f);
    if (ImGui::SliderFloat("Comp", &comp, 0.0f, 1.0f, "%.2f")) app.master_chain->set_comp_amount(comp);

    bool lim = app.master_chain->limiter_enabled();
    if (ImGui::Checkbox("ClipOnly2", &lim)) app.master_chain->set_limiter_enabled(lim);

    if (app.list_output_sinks && app.get_active_sink_display && app.set_output_sink) {
        ImGui::SameLine();
        std::string cur_sink = app.get_active_sink_display();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##OutSink", cur_sink.c_str())) {
            for (const auto& [node_name, disp] : app.list_output_sinks()) {
                const bool is_cur = (disp == cur_sink);
                if (ImGui::Selectable(disp.c_str(), is_cur)) app.set_output_sink(node_name);
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::SameLine();
        ImGui::TextDisabled("[%s]", app.audio_driver_label.c_str());
    }

    ImGui::EndChild();
    ImGui::EndChild();
}

} // namespace aethel_groove

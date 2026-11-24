#pragma once

#include "groove_state.hpp"
#include "mod_tab_view.hpp"
#include "imgui.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace aethel_groove {

inline void render_sample_browser(GrooveApp& app) {
    ImGui::BeginChild("##SampleBrowser", ImVec2(265.0f, 0.0f), true);

    ImGui::Text("SAMPLES -> CH%d", app.selected_ch + 1);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 16.0f);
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
        ImGui::TextDisabled("No .wav files here.\nDrop .wav files onto the window.");
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// ============================================================================
// RIGHT VERTICAL CHANNEL INSPECTOR (CAD / Obsidian / Figma Properties Panel)
// Effects stacked cleanly top-to-bottom — ZERO horizontal squishing!
// ============================================================================
inline void render_right_inspector(GrooveApp& app) {
    ImGui::BeginChild("##CadRightInspector", ImVec2(320.0f, 0.0f), true);

    auto& ch = app.channels[app.selected_ch];
    auto& pat = ch.seq->pattern(app.active_pattern);
    const int step_idx = std::clamp(app.selected_step, 0, app.num_steps - 1);
    auto& st = pat.steps[step_idx];

    // Inspector Header with quick channel switch
    ImGui::Text("INSPECTOR  //  CH%d", app.selected_ch + 1);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 16.0f);
    if (ImGui::SmallButton("X##close_insp")) app.show_inspector = false;
    ImGui::Separator();

    // ========================================================================
    // 01 // CHANNEL SOURCE
    // ========================================================================
    if (ImGui::CollapsingHeader("01 // SOURCE", ImGuiTreeNodeFlags_DefaultOpen)) {
        const bool is_sample = (ch.kind == ChannelKind::SampleSlot);
        if (is_sample) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Sample (.WAV)", ImVec2(142.0f, 24.0f))) {
            ch.kind = ChannelKind::SampleSlot;
            app.show_browser = true;
            app.show_matrix = false;
        }
        if (is_sample) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, 4.0f);
        if (!is_sample) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("PolyBLEP Synth", ImVec2(-1.0f, 24.0f))) {
            app.set_synth_waveform(app.selected_ch, ch.synth_waveform);
        }
        if (!is_sample) ImGui::PopStyleColor(2);

        if (ch.kind == ChannelKind::SampleSlot) {
            ImGui::TextWrapped("%s", ch.wav_filename.empty() ? "(empty slot — drop .wav or Browse)" : ch.wav_filename.c_str());
            if (ImGui::Button("Browse .WAV...", ImVec2(142.0f, 24.0f))) {
                app.show_browser = true;
                app.show_matrix = false;
            }
            if (ch.seq->clip()) {
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button("Auto-Chop", ImVec2(-1.0f, 24.0f))) app.auto_chop_channel(app.selected_ch);
            }
        } else {
            const audio_core::dsp::Waveform wfs[4] = {
                audio_core::dsp::Waveform::Saw, audio_core::dsp::Waveform::Square,
                audio_core::dsp::Waveform::Triangle, audio_core::dsp::Waveform::Sine
            };
            const float bw = (ImGui::GetContentRegionAvail().x - 12.0f) * 0.25f;
            for (int i = 0; i < 4; ++i) {
                if (i > 0) ImGui::SameLine(0.0f, 4.0f);
                const bool active_wf = (ch.synth_waveform == wfs[i]);
                if (active_wf) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                if (ImGui::Button(waveform_label(wfs[i]), ImVec2(bw, 24.0f))) {
                    app.set_synth_waveform(app.selected_ch, wfs[i]);
                    app.audition_channel(app.selected_ch);
                }
                if (active_wf) ImGui::PopStyleColor(2);
            }
        }

        bool env_on = ch.seq->is_amp_env_enabled();
        if (ImGui::Checkbox("Amp ADSR", &env_on)) ch.seq->set_amp_env_enabled(env_on);
        ImGui::SameLine();
        if (ImGui::SmallButton("Edit in Modulator ->")) {
            if (app.view != Perspective::Modulation) app.last_seq_view = app.view;
            app.selected_mod_src = static_cast<int>(ModSrc::AmpEnv);
            app.view = Perspective::Modulation;
        }
        ImGui::Spacing();
    }

    // ========================================================================
    // 02 // FX 1: LIQUID ODE FILTER / BUCHLA 292 LPG (Full-Width, Zero Squish!)
    // ========================================================================
    if (ImGui::CollapsingHeader("02 // LIQUID ODE & 292 LPG", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* ode_modes[5] = {"OFF", "LP", "HP", "BP", "LPG"};
        const int cur_mode = ch.ode_lpg->mode();
        const float mbw = (ImGui::GetContentRegionAvail().x - 16.0f) * 0.20f;
        for (int m = 0; m < 5; ++m) {
            if (m > 0) ImGui::SameLine(0.0f, 4.0f);
            const bool sel = (cur_mode == m);
            if (sel) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(ode_modes[m], ImVec2(mbw, 24.0f))) ch.ode_lpg->set_mode(m);
            if (sel) ImGui::PopStyleColor(2);
        }

        ImGui::TextDisabled("Cutoff / LPG Strike (Right-click -> Mod)");
        float fc = ch.ode_lpg->cutoff_hz();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_cut", &fc, 40.0f, 16000.0f, "%.0f Hz", ImGuiSliderFlags_Logarithmic)) {
            ch.ode_lpg->set_cutoff_hz(fc);
        }
        const float fc_bn = std::log(std::max(40.0f, fc) / 40.0f) / std::log(16000.0f / 40.0f);
        const float fc_en = std::log(std::max(40.0f, ch.ode_lpg->eff_cutoff_hz()) / 40.0f) / std::log(16000.0f / 40.0f);
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::OdeCutoff), fc_bn, fc_en, "##mod_cut");

        ImGui::TextDisabled("ODE Drive / Resonance");
        float ode_drv = ch.ode_lpg->drive();
        float ode_drv_pct = ode_drv * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_drv", &ode_drv_pct, 0.0f, 100.0f, "%.0f%%")) {
            ode_drv = ode_drv_pct * 0.01f;
            ch.ode_lpg->set_drive(ode_drv);
        }
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::OdeDrive), ode_drv, ch.ode_lpg->eff_drive(), "##mod_drv");

        ImGui::TextDisabled("Buchla Vactrol Dark Memory");
        float mem = ch.ode_lpg->memory_depth();
        float mem_pct = mem * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_mem", &mem_pct, 0.0f, 100.0f, "%.0f%%")) {
            mem = mem_pct * 0.01f;
            ch.ode_lpg->set_memory_depth(mem);
        }
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::DarkMemory), mem, ch.ode_lpg->eff_memory(), "##mod_mem");

        if (cur_mode == 4) {
            ImGui::TextDisabled("CdS %.2f | Trap Q %.2f", ch.ode_lpg->vactrol_conductance(), ch.ode_lpg->vactrol_trap_charge());
        }
        ImGui::Spacing();
    }

    // ========================================================================
    // 03 // FX 2: AIRWINDOWS PURESTDRIVE
    // ========================================================================
    if (ImGui::CollapsingHeader("03 // PURESTDRIVE", ImGuiTreeNodeFlags_DefaultOpen)) {
        float pdrv = ch.ode_lpg->purest_drive();
        float pdrv_pct = pdrv * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_pdrv", &pdrv_pct, 0.0f, 100.0f, "Saturation %.0f%%")) {
            pdrv = pdrv_pct * 0.01f;
            ch.ode_lpg->set_purest_drive(pdrv);
        }
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::PurestDrive), pdrv, ch.ode_lpg->eff_purest_drive(), "##mod_pdrv");
        ImGui::Spacing();
    }

    // ========================================================================
    // 04 // SELECTED STEP P-LOCK
    // ========================================================================
    char st_hdr[48];
    std::snprintf(st_hdr, sizeof(st_hdr), "04 // STEP %02d P-LOCK###StepPLock", step_idx + 1);
    if (ImGui::CollapsingHeader(st_hdr, ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::SmallButton(st.note_off ? "OFF [ON]" : "Set OFF")) {
            if (st.note_off) pat.clear_step(static_cast<size_t>(step_idx));
            else pat.set_note_off(static_cast<size_t>(step_idx));
        }
        ImGui::SameLine();
        bool rev = st.reverse;
        if (ImGui::Checkbox("Rev (0B)", &rev)) st.reverse = rev;
        ImGui::SameLine();
        int rat = static_cast<int>(st.ratchet_count);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##srat", &rat, 1, 8, "Ratchet x%d")) {
            st.ratchet_count = static_cast<uint8_t>(std::clamp(rat, 1, 8));
        }

        int midi_note = pitch_ratio_to_midi(st.pitch_ratio);
        const std::string note_fmt = "Note " + midi_to_note_name(midi_note);
        ImGui::SetNextItemWidth(138.0f);
        if (ImGui::SliderInt("##snote", &midi_note, 24, 84, note_fmt.c_str())) st.pitch_ratio = midi_to_pitch_ratio(midi_note);
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##svel", &st.velocity, 0.05f, 1.0f, "Vel %.2f");

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##scut", &st.filter_cutoff, 80.0f, 20000.0f, "Step Cutoff (0F) %.0f Hz", ImGuiSliderFlags_Logarithmic);

        int prob = static_cast<int>(st.probability);
        ImGui::SetNextItemWidth(138.0f);
        if (ImGui::SliderInt("##sprob", &prob, 0, 100, "Prob %d%%")) st.probability = static_cast<uint8_t>(std::clamp(prob, 0, 100));
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##sdel", &st.micro_timing, -0.5f, 0.5f, "Delay %+.2f");
        ImGui::Spacing();
    }

    // ========================================================================
    // 05 // MASTER & CAD OSCILLOSCOPE
    // ========================================================================
    if (ImGui::CollapsingHeader("05 // MASTER & SCOPE", ImGuiTreeNodeFlags_DefaultOpen)) {
        static std::array<float, MasterChainInsert::kScopeSize> scope_buf{};
        app.master_chain->copy_scope(scope_buf);
        int trig = 0;
        for (int i = 1; i < 256; ++i) {
            if (scope_buf[i - 1] <= 0.0f && scope_buf[i] > 0.0f) { trig = i; break; }
        }

        // Crisp Light CAD Oscilloscope Canvas
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float sw = ImGui::GetContentRegionAvail().x;
        const float sh = 64.0f;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + sw, p0.y + sh);
        ImGui::InvisibleButton("##CadMasterScope", ImVec2(sw, sh));
        draw_cad_paper_grid(dl, p0, p1, 4.0f, true);

        constexpr int kDraw = 180;
        std::array<ImVec2, kDraw> spts{};
        for (int i = 0; i < kDraw; ++i) {
            const float x = p0.x + 4.0f + (static_cast<float>(i) / static_cast<float>(kDraw - 1)) * (sw - 8.0f);
            const float v = std::clamp(scope_buf[trig + i], -1.0f, 1.0f);
            const float y = (p0.y + sh * 0.5f) - v * (sh * 0.44f);
            spts[i] = ImVec2(x, y);
        }
        dl->AddPolyline(spts.data(), kDraw, cad_col::kCobalt, ImDrawFlags_None, 1.6f);

        float mvol = app.mixer.master_volume();
        ImGui::SetNextItemWidth(142.0f);
        if (ImGui::SliderFloat("##mvol", &mvol, 0.0f, 1.5f, "Master %.2f")) app.mixer.set_master_volume(mvol);
        ImGui::SameLine(0.0f, 4.0f);
        float comp_pct = app.master_chain->comp_amount() * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##mcomp", &comp_pct, 0.0f, 100.0f, "Comp %.0f%%")) {
            app.master_chain->set_comp_amount(comp_pct * 0.01f);
        }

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
        }
    }

    ImGui::EndChild();
}

} // namespace aethel_groove

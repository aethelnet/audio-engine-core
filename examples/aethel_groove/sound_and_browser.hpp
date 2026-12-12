#pragma once

#include "groove_state.hpp"
#include "mod_tab_view.hpp"
#include "pattern_matrix_view.hpp"
#include "universal_midi_host.hpp"
#include "imgui.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace aethel_groove {

inline void render_sample_browser(GrooveApp& app) {
    const float vp_w = ImGui::GetMainViewport()->Size.x;
    const float br_w = std::clamp(app.sc(274.0f), 220.0f, vp_w * 0.25f);
    ImGui::BeginChild("##SampleBrowser", ImVec2(br_w, 0.0f), true);

    const float sh = app.sm_btn_h();
    ImGui::Text("SAMPLES -> CH%d", app.selected_ch + 1);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - app.sc(24.0f));
    if (ImGui::Button("X##close_br", ImVec2(app.sc(24.0f), sh))) app.show_browser = false;
    ImGui::Separator();

    if (ImGui::Button(".. Up", ImVec2(0.0f, sh))) {
        std::filesystem::path p(app.browser_dir);
        if (p.has_parent_path()) {
            app.browser_dir = p.parent_path().string();
            app.refresh_browser();
        }
    }
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Home", ImVec2(0.0f, sh))) {
        app.init_browser_directory();
    }
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Refresh", ImVec2(0.0f, sh))) app.refresh_browser();
    ImGui::SameLine(0.0f, app.sc(3.0f));
    if (ImGui::Button("Stop", ImVec2(0.0f, sh))) app.panic_stop_all_voices(false);
    {
        const std::filesystem::path home = app.user_home_dir();
        const std::array<std::filesystem::path, 3> vault_candidates = {
            std::filesystem::path("/run/media/nhrlyn/Travel/Input/Samples/04_SFZ_Instruments"),
            home / "Music" / "Samples" / "04_SFZ_Instruments",
            home / "Music" / "SFZ_Instruments",
        };
        const std::array<std::filesystem::path, 2> root_candidates = {
            std::filesystem::path("/run/media/nhrlyn/Travel/Input/Samples"),
            home / "Music" / "Samples",
        };
        const std::array<std::filesystem::path, 2> rns_candidates = {
            home / "Music" / "Renoise",
            home / "Documents" / "Renoise",
        };
        std::error_code ec;
        std::filesystem::path sfz_vault_path;
        for (const auto& c : vault_candidates) {
            if (std::filesystem::is_directory(c, ec)) { sfz_vault_path = c; break; }
        }
        std::filesystem::path samples_root;
        for (const auto& c : root_candidates) {
            if (std::filesystem::is_directory(c, ec)) { samples_root = c; break; }
        }
        std::filesystem::path renoise_root;
        for (const auto& c : rns_candidates) {
            if (std::filesystem::is_directory(c, ec)) { renoise_root = c; break; }
        }
        const bool has_vault = !sfz_vault_path.empty();
        const bool has_root  = !samples_root.empty();
        const bool has_rns   = !renoise_root.empty();
        if (has_vault || has_root || has_rns) {
            if (has_vault) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.54f, 0.50f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                if (ImGui::Button("SFZ Vault", ImVec2(0.0f, sh))) {
                    app.browser_dir = sfz_vault_path.string();
                    app.refresh_browser();
                }
                ImGui::PopStyleColor(2);
                if (has_root || has_rns) ImGui::SameLine(0.0f, app.sc(3.0f));
            }
            if (has_root) {
                if (ImGui::Button("Samples", ImVec2(0.0f, sh))) {
                    app.browser_dir = samples_root.string();
                    app.refresh_browser();
                }
                if (has_rns) ImGui::SameLine(0.0f, app.sc(3.0f));
            }
            if (has_rns) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.76f, 0.44f, 0.12f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                if (ImGui::Button("Renoise", ImVec2(0.0f, sh))) {
                    app.browser_dir = renoise_root.string();
                    app.refresh_browser();
                }
                ImGui::PopStyleColor(2);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Browse synced .xrns Renoise songs & .xrni instruments");
            }
        }
    }
    ImGui::Checkbox("Auto-Beatmatch Loops (WSOLA)", &app.auto_beatmatch_loops);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("ON: Loops automatically detect BPM (ACID/Filename/Bars), enable pitch-preserving WSOLA time-stretch, seamless crossfade loop, and lock on Bar 1!");
    }

    // Live recursive search across current folder + symlinks (e.g. "808", "303", "oberheim")!
    {
        const bool has_q = (app.browser_search[0] != '\0');
        ImGui::SetNextItemWidth(has_q ? (ImGui::GetContentRegionAvail().x - app.sc(26.0f)) : -1.0f);
        if (ImGui::InputTextWithHint("##BrSearch", "Search SFZ / WAV (e.g. 808, 303)...", app.browser_search, sizeof(app.browser_search))) {
            app.run_browser_search();
        }
        if (has_q) {
            ImGui::SameLine(0.0f, app.sc(3.0f));
            if (ImGui::Button("x##clr_brs", ImVec2(app.sc(22.0f), sh))) {
                app.browser_search[0] = '\0';
                app.browser_last_query.clear();
                app.browser_search_results.clear();
            }
        }
        app.run_browser_search();
    }
    ImGui::TextWrapped("%s", app.browser_dir.c_str());
    ImGui::Separator();

    ImGui::BeginChild("##BrowserList", ImVec2(0, 0), false);
    const bool searching = (std::strlen(app.browser_search) >= 2);
    if (searching) {
        ImGui::TextDisabled("Matches (%zu):", app.browser_search_results.size());
        for (const auto& w : app.browser_search_results) {
            std::string ext = w.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            const bool is_sfz = (ext == ".sfz");
            const bool is_xrns = (ext == ".xrns");
            const bool is_xrni = (ext == ".xrni");
            const char* badge = is_sfz ? "SFZ  "
                              : is_xrns ? "XRNS "
                              : is_xrni ? "XRNI "
                              : (ext == ".flac") ? "FLAC "
                              : (ext == ".mp3")  ? "MP3  "
                              : (ext == ".aif" || ext == ".aiff") ? "AIFF "
                              : "WAV  ";
            std::string lbl = std::string(badge) + w.filename().string() + "##srch_" + w.string();
            const bool colored = is_sfz || is_xrns || is_xrni;
            if (is_sfz) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.52f, 0.48f, 1.0f));
            else if (is_xrns || is_xrni) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.42f, 0.08f, 1.0f));
            if (ImGui::Selectable(lbl.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, app.sc(22.0f)))) {
                if (is_xrns) {
                    if (app.import_renoise_xrns(w.string())) {
                        app.view = Perspective::RenoiseTracker;
                        app.last_seq_view = Perspective::RenoiseTracker;
                    }
                } else if (is_xrni) {
                    app.import_renoise_xrni(app.selected_ch, w.string());
                } else {
                    app.load_sample_into_channel(app.selected_ch, w.string());
                }
            }
            if (colored) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", w.string().c_str());
        }
        if (app.browser_search_results.empty()) {
            ImGui::TextDisabled("No matches for '%s'.", app.browser_search);
        }
    } else {
        for (const auto& d : app.browser_dirs) {
            std::string lbl = "[DIR] " + d.filename().string();
            if (ImGui::Selectable(lbl.c_str(), false, 0, ImVec2(0.0f, app.sc(22.0f)))) {
                app.browser_dir = d.string();
                app.refresh_browser();
                break;
            }
        }
        for (const auto& w : app.browser_wavs) {
            std::string ext = w.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            const bool is_sfz = (ext == ".sfz");
            const bool is_xrns = (ext == ".xrns");
            const bool is_xrni = (ext == ".xrni");
            const char* badge = is_sfz ? "SFZ  "
                              : is_xrns ? "XRNS "
                              : is_xrni ? "XRNI "
                              : (ext == ".flac") ? "FLAC "
                              : (ext == ".mp3")  ? "MP3  "
                              : (ext == ".aif" || ext == ".aiff") ? "AIFF "
                              : "WAV  ";
            std::string lbl = std::string(badge) + w.filename().string();
            const bool colored = is_sfz || is_xrns || is_xrni;
            if (is_sfz) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.52f, 0.48f, 1.0f));
            else if (is_xrns || is_xrni) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.42f, 0.08f, 1.0f));
            if (ImGui::Selectable(lbl.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, app.sc(22.0f)))) {
                if (is_xrns) {
                    if (app.import_renoise_xrns(w.string())) {
                        app.view = Perspective::RenoiseTracker;
                        app.last_seq_view = Perspective::RenoiseTracker;
                    }
                } else if (is_xrni) {
                    app.import_renoise_xrni(app.selected_ch, w.string());
                } else {
                    app.load_sample_into_channel(app.selected_ch, w.string());
                }
            }
            if (colored) ImGui::PopStyleColor();
        }
        if (app.browser_dirs.empty() && app.browser_wavs.empty()) {
            ImGui::TextDisabled("No .sfz/.wav/.flac/.mp3/.aif files here.\nDrop audio or .sfz files onto the window.");
        }
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// ============================================================================
// RIGHT VERTICAL CHANNEL INSPECTOR (Responsive Scaled Properties Panel)
// ============================================================================
inline void render_right_inspector(GrooveApp& app, UniversalMidiHost* midi_host = nullptr) {
    ImGui::BeginChild("##CadRightInspector", ImVec2(0.0f, 0.0f), true);

    auto& ch = app.channels[app.selected_ch];
    auto& pat = app.effective_pattern_for_edit(app.selected_ch, app.active_pattern);
    const int max_s = std::max(1, std::max(app.num_steps, static_cast<int>(pat.num_steps)));
    const int step_idx = std::clamp(app.selected_step, 0, max_s - 1);
    auto& st = pat.steps[step_idx];
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();

    // Inspector Header with clickable CAD color swatch (Rename & Color-Code Track!)
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ch.accent_rgb[0], ch.accent_rgb[1], ch.accent_rgb[2], 0.94f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(
        std::min(1.0f, ch.accent_rgb[0] + 0.10f), std::min(1.0f, ch.accent_rgb[1] + 0.10f),
        std::min(1.0f, ch.accent_rgb[2] + 0.10f), 1.0f));
    if (ImGui::Button("##insp_ch_col", ImVec2(app.sc(18.0f), sh))) {
        ImGui::OpenPopup("##InspChCustomize");
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: Rename & Color-Code Track");
    ImGui::SameLine(0.0f, app.sc(6.0f));
    ImGui::Text("%s", app.channel_display_name(app.selected_ch, true, false, 22).c_str());
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) || ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        ImGui::OpenPopup("##InspChCustomize");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click or Right-Click to Rename & Color-Code Track");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - app.sc(24.0f));
    if (ImGui::Button("X##close_insp", ImVec2(app.sc(24.0f), sh))) {
        app.show_inspector = false;
        app.save_ui_prefs();
    }
    render_channel_customize_popup(app, app.selected_ch, "##InspChCustomize");
    ImGui::Separator();

    // ========================================================================
    // 01 // CHANNEL SOURCE
    // ========================================================================
    if (ImGui::CollapsingHeader("01 // SOURCE", ImGuiTreeNodeFlags_DefaultOpen)) {
        const float half_w = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
        const bool is_sample = (ch.kind == ChannelKind::SampleSlot);
        if (is_sample) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Sample (.WAV)", ImVec2(half_w, bh))) {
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
        if (ImGui::Button("Synth Engine", ImVec2(half_w, bh))) {
            app.set_synth_waveform(app.selected_ch, ch.synth_waveform);
        }
        if (!is_sample) ImGui::PopStyleColor(2);

        if (ch.kind == ChannelKind::SampleSlot) {
            ImGui::TextWrapped("%s", ch.wav_filename.empty() ? "(empty slot — drop .sfz/.wav/.flac/.mp3 or Browse)" : ch.wav_filename.c_str());
            if (ImGui::Button("Browse Audio/SFZ...", ImVec2(ch.seq->clip() ? half_w : -1.0f, bh))) {
                app.show_browser = true;
                app.show_matrix = false;
            }
            if (ch.seq->clip()) {
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button("Edit Sample ->", ImVec2(half_w, bh))) {
                    if (app.view == Perspective::FlRack || app.view == Perspective::RenoiseTracker) {
                        app.last_seq_view = app.view;
                    }
                    app.view = Perspective::SampleEditor;
                    app.last_inst_view = Perspective::SampleEditor;
                }
            }
        } else {
            const bool is_sfz_sy  = (ch.synth && ch.synth->is_sfz_active());
            const bool is_wasm_sy = (!is_sfz_sy && ch.synth && ch.synth->engine_mode() == SynthEngineMode::WasmSynth && ch.synth->has_wasm_synth());
            if (is_sfz_sy) {
                auto inst = ch.synth->sfz().instrument();
                ImGui::TextColored(ImVec4(0.08f, 0.56f, 0.50f, 1.0f), "SFZ (%s): %s",
                                   (inst && inst->is_drum_kit) ? "DRUM KIT" : "SYNTH",
                                   ch.synth->sfz_name().c_str());
                if (inst) {
                    ImGui::TextDisabled("%zu regions · %zu samples", inst->regions.size(), inst->unique_samples_loaded);
                }
                if (ImGui::Button("Edit SFZ Regions (F2) ->", ImVec2(-1.0f, bh))) {
                    if (app.view == Perspective::FlRack || app.view == Perspective::RenoiseTracker) {
                        app.last_seq_view = app.view;
                    }
                    app.view = Perspective::SampleEditor;
                    app.last_inst_view = Perspective::SampleEditor;
                }
                if (ImGui::Button("Browse .SFZ / Audio...", ImVec2(-1.0f, sh))) {
                    app.show_browser = true;
                    app.show_matrix = false;
                }
            } else if (is_wasm_sy) {
                ImGui::TextColored(ImVec4(0.85f, 0.36f, 0.09f, 1.0f), "WASM3 Synth: %s.wasm", ch.synth->wasm_name().c_str());
                if (ImGui::Button("Edit Synth / WASM Synths ->", ImVec2(-1.0f, bh))) {
                    if (app.view == Perspective::FlRack || app.view == Perspective::RenoiseTracker) {
                        app.last_seq_view = app.view;
                    }
                    app.view = Perspective::SynthEditor;
                    app.last_inst_view = Perspective::SynthEditor;
                }
            } else {
                const audio_core::dsp::Waveform wfs[4] = {
                    audio_core::dsp::Waveform::Saw, audio_core::dsp::Waveform::Square,
                    audio_core::dsp::Waveform::Triangle, audio_core::dsp::Waveform::Sine
                };
                const float bw = (ImGui::GetContentRegionAvail().x - 12.0f) * 0.25f;
                const int cur_w1 = ch.synth ? ch.synth->osc1_wave.load(std::memory_order_relaxed) : static_cast<int>(ch.synth_waveform);
                for (int i = 0; i < 4; ++i) {
                    if (i > 0) ImGui::SameLine(0.0f, 4.0f);
                    const bool active_wf = (cur_w1 == static_cast<int>(wfs[i]));
                    if (active_wf) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                    }
                    if (ImGui::Button(waveform_label(wfs[i]), ImVec2(bw, bh))) {
                        app.set_synth_waveform(app.selected_ch, wfs[i]);
                        app.audition_channel(app.selected_ch);
                    }
                    if (active_wf) ImGui::PopStyleColor(2);
                }
                if (ImGui::Button("Edit Synth / WASM Synths ->", ImVec2(-1.0f, bh))) {
                    if (app.view == Perspective::FlRack || app.view == Perspective::RenoiseTracker) {
                        app.last_seq_view = app.view;
                    }
                    app.view = Perspective::SynthEditor;
                    app.last_inst_view = Perspective::SynthEditor;
                }
            }
        }

        bool env_on = ch.seq->is_amp_env_enabled();
        if (ImGui::Checkbox("Amp ADSR", &env_on)) ch.seq->set_amp_env_enabled(env_on);
        ImGui::SameLine();
        if (ImGui::Button("Edit in Mod ->", ImVec2(0.0f, sh))) {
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
            if (ImGui::Button(ode_modes[m], ImVec2(mbw, bh))) ch.ode_lpg->set_mode(m);
            if (sel) ImGui::PopStyleColor(2);
        }

        ImGui::TextDisabled("Cutoff / LPG Strike (R-click -> Auto / Mod / Pin)");
        float fc = ch.ode_lpg->cutoff_hz();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_cut", &fc, 40.0f, 16000.0f, "%.0f Hz", ImGuiSliderFlags_Logarithmic)) {
            ch.ode_lpg->set_cutoff_hz(fc);
        }
        if (ImGui::IsItemHovered()) {
            const int target_ch = app.selected_ch;
            app.set_hover_dial("ODE Cutoff", [target_ch](GrooveApp& a, int d) -> std::string {
                auto& c = a.channels[target_ch];
                const float cur = std::clamp(c.ode_lpg->cutoff_hz(), 40.0f, 16000.0f);
                float norm = std::log(cur / 40.0f) / std::log(16000.0f / 40.0f);
                norm = std::clamp(norm + 0.025f * static_cast<float>(d), 0.0f, 1.0f);
                const float nxt = 40.0f * std::pow(16000.0f / 40.0f, norm);
                c.ode_lpg->set_cutoff_hz(nxt);
                char b[48]; std::snprintf(b, sizeof(b), "Cutoff %.0f Hz", nxt); return b;
            });
        }
        const float fc_bn = std::log(std::max(40.0f, fc) / 40.0f) / std::log(16000.0f / 40.0f);
        const float fc_en = std::log(std::max(40.0f, ch.ode_lpg->eff_cutoff_hz()) / 40.0f) / std::log(16000.0f / 40.0f);
        if (midi_host) midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::SelOdeCutoff, 0}, "cut", false);
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::OdeCutoff), fc_bn, fc_en, "##mod_cut");

        ImGui::TextDisabled("ODE Drive / Resonance");
        float ode_drv = ch.ode_lpg->drive();
        float ode_drv_pct = ode_drv * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_drv", &ode_drv_pct, 0.0f, 100.0f, "%.0f%%")) {
            ode_drv = ode_drv_pct * 0.01f;
            ch.ode_lpg->set_drive(ode_drv);
        }
        if (ImGui::IsItemHovered()) {
            const int target_ch = app.selected_ch;
            app.set_hover_dial("ODE Drive", [target_ch](GrooveApp& a, int d) -> std::string {
                auto& c = a.channels[target_ch];
                const float v = std::clamp(c.ode_lpg->drive() + 0.025f * static_cast<float>(d), 0.0f, 1.0f);
                c.ode_lpg->set_drive(v);
                char b[48]; std::snprintf(b, sizeof(b), "ODE Drive %.0f%%", v * 100.0f); return b;
            });
        }
        if (midi_host) midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::SelOdeDrive, 0}, "drv", false);
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::OdeDrive), ode_drv, ch.ode_lpg->eff_drive(), "##mod_drv");

        ImGui::TextDisabled("Buchla Vactrol Dark Memory");
        float mem = ch.ode_lpg->memory_depth();
        float mem_pct = mem * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##insp_mem", &mem_pct, 0.0f, 100.0f, "%.0f%%")) {
            mem = mem_pct * 0.01f;
            ch.ode_lpg->set_memory_depth(mem);
        }
        if (ImGui::IsItemHovered()) {
            const int target_ch = app.selected_ch;
            app.set_hover_dial("Dark Memory", [target_ch](GrooveApp& a, int d) -> std::string {
                auto& c = a.channels[target_ch];
                const float v = std::clamp(c.ode_lpg->memory_depth() + 0.025f * static_cast<float>(d), 0.0f, 1.0f);
                c.ode_lpg->set_memory_depth(v);
                char b[48]; std::snprintf(b, sizeof(b), "Dark Memory %.0f%%", v * 100.0f); return b;
            });
        }
        if (midi_host) midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::SelDarkMemory, 0}, "mem", false);
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::DarkMemory), mem, ch.ode_lpg->eff_memory(), "##mod_mem");

        if (cur_mode == 4) {
            ImGui::TextDisabled("Buchla 292 LPG: Strike=%.0fHz | CdS %.2f | Q(t) %.2f",
                                ch.ode_lpg->cutoff_hz(), ch.ode_lpg->vactrol_conductance(), ch.ode_lpg->vactrol_trap_charge());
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
        if (ImGui::IsItemHovered()) {
            const int target_ch = app.selected_ch;
            app.set_hover_dial("PurestDrive", [target_ch](GrooveApp& a, int d) -> std::string {
                auto& c = a.channels[target_ch];
                const float v = std::clamp(c.ode_lpg->purest_drive() + 0.025f * static_cast<float>(d), 0.0f, 1.0f);
                c.ode_lpg->set_purest_drive(v);
                char b[48]; std::snprintf(b, sizeof(b), "PurestDrive %.0f%%", v * 100.0f); return b;
            });
        }
        if (midi_host) midi_host->attach_slider_learn(app, MidiTarget{MidiTargetKind::SelPurestDrive, 0}, "pdrv", false);
        attach_cross_mod_overlay(app, *ch.ode_lpg, static_cast<int>(ModDst::PurestDrive), pdrv, ch.ode_lpg->eff_purest_drive(), "##mod_pdrv");
        ImGui::Spacing();
    }

    // ========================================================================
    // 04 // FX 3: SOVEREIGN & AIRWINDOWS WASM3 PLUGIN SLOT + SERIAL RACK
    // ========================================================================
    const size_t rack_n = ch.wasm_fx_rack ? ch.wasm_fx_rack->count() : 0u;
    char wasm_hdr[96];
    if (ch.wasm_fx && rack_n > 0u) {
        std::snprintf(wasm_hdr, sizeof(wasm_hdr), "04 // WASM FX: %s (+%zu)###WasmFxHdr",
                      ch.wasm_fx->plugin_name().c_str(), rack_n);
    } else if (ch.wasm_fx) {
        std::snprintf(wasm_hdr, sizeof(wasm_hdr), "04 // WASM FX: %s###WasmFxHdr", ch.wasm_fx->plugin_name().c_str());
    } else if (rack_n > 0u) {
        std::snprintf(wasm_hdr, sizeof(wasm_hdr), "04 // WASM FX RACK (%zu)###WasmFxHdr", rack_n);
    } else {
        std::snprintf(wasm_hdr, sizeof(wasm_hdr), "04 // WASM FX SLOT (%zu)###WasmFxHdr", app.wasm_fx_entries.size());
    }
    if (ImGui::CollapsingHeader(wasm_hdr, ImGuiTreeNodeFlags_DefaultOpen)) {
        const std::string cur_wasm_lbl = ch.wasm_fx
            ? ch.wasm_fx->plugin_name()
            : ("Load WASM / Airwindows (" + std::to_string(app.wasm_fx_entries.size()) + ")...");
        const float pick_w = std::max(app.sc(120.0f), ImGui::GetContentRegionAvail().x - app.sc(52.0f));
        if (ImGui::Button((cur_wasm_lbl + "##WasmFxPickBtn").c_str(), ImVec2(pick_w, sh))) {
            app.wasm_fx_browser_mode = 0;
            ImGui::OpenPopup("##WasmFxBrowserPopup");
        }
        if (ImGui::IsItemHovered()) {
            if (const auto* meta = app.find_wasm_fx_entry(ch.wasm_fx_path)) {
                ImGui::SetTooltip("%s [%s]\n%s", meta->name.c_str(), meta->category.c_str(), meta->description.c_str());
            } else {
                ImGui::SetTooltip("Open searchable Sovereign & Airwindows WASM3 FX browser (519+ plugins)");
            }
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Scan", ImVec2(-1.0f, sh))) app.refresh_wasm_catalog();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Rescans ./plugins/wasm/, ./plugins/wasm/airwindows/ and ~/.config/aethel_groove/plugins/");
        }

        // Calm searchable & categorized Popup Browser (handles 500+ Airwindows + Sovereign WASM FX effortlessly)
        ImGui::SetNextWindowSize(ImVec2(app.sc(430.0f), app.sc(450.0f)), ImGuiCond_Appearing);
        if (ImGui::BeginPopup("##WasmFxBrowserPopup")) {
            static constexpr const char* kWasmCats[] = {
                "All", "Sovereign", "Tape", "Console", "Reverb", "Delay",
                "Comp", "Drive", "EQ", "Filter", "Mod", "LoFi", "Utility"
            };
            static constexpr int kNumWasmCats = static_cast<int>(sizeof(kWasmCats) / sizeof(kWasmCats[0]));

            if (ImGui::IsWindowAppearing()) {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - app.sc(118.0f));
            ImGui::InputTextWithHint("##WasmSearch", "Search Galactic, ToTape, Console, Density...",
                                     app.wasm_fx_search, sizeof(app.wasm_fx_search));
            ImGui::SameLine(0.0f, 4.0f);
            if (app.wasm_fx_only_recommended) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.36f, 0.78f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button("Top", ImVec2(app.sc(44.0f), sh))) {
                app.wasm_fx_only_recommended = !app.wasm_fx_only_recommended;
            }
            if (app.wasm_fx_only_recommended) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Filter to Sovereign + Chris Johnson's Recommended/Basic Airwindows picks");

            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::Button("None", ImVec2(-1.0f, sh))) {
                app.unload_wasm_fx(app.selected_ch);
                ImGui::CloseCurrentPopup();
            }

            // Compact wrapped category pills
            const float avail_x = ImGui::GetContentRegionAvail().x;
            float row_x = 0.0f;
            for (int ci = 0; ci < kNumWasmCats; ++ci) {
                const float bw = ImGui::CalcTextSize(kWasmCats[ci]).x + app.sc(12.0f);
                if (ci > 0 && (row_x + bw) <= avail_x) {
                    ImGui::SameLine(0.0f, 3.0f);
                    row_x += bw + 3.0f;
                } else {
                    row_x = bw;
                }
                const bool sel = (app.wasm_fx_cat_idx == ci);
                if (sel) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.24f, 0.36f, 0.95f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                if (ImGui::SmallButton(kWasmCats[ci])) app.wasm_fx_cat_idx = ci;
                if (sel) ImGui::PopStyleColor(2);
            }

            // Build filtered index list (fast string match)
            std::string q(app.wasm_fx_search);
            std::transform(q.begin(), q.end(), q.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const char* want_cat = kWasmCats[std::clamp(app.wasm_fx_cat_idx, 0, kNumWasmCats - 1)];
            std::vector<size_t> filtered;
            filtered.reserve(app.wasm_fx_entries.size());
            for (size_t i = 0; i < app.wasm_fx_entries.size(); ++i) {
                const auto& e = app.wasm_fx_entries[i];
                if (app.wasm_fx_only_recommended && !e.recommended) continue;
                if (app.wasm_fx_cat_idx > 0 && e.category != want_cat) continue;
                if (!q.empty()) {
                    std::string hay = e.name + " " + e.category + " " + e.description;
                    std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (hay.find(q) == std::string::npos) continue;
                }
                filtered.push_back(i);
            }

            ImGui::TextDisabled("%zu / %zu plugins  (Airwindows MIT + Sovereign WASM3)", filtered.size(), app.wasm_fx_entries.size());
            ImGui::Separator();

            if (ImGui::BeginChild("##WasmFxList", ImVec2(0.0f, -1.0f), false)) {
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(filtered.size()));
                while (clipper.Step()) {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                        const auto& e = app.wasm_fx_entries[filtered[static_cast<size_t>(row)]];
                        const bool is_cur = (ch.wasm_fx && ch.wasm_fx_path == e.path.string());
                        char rlbl[160];
                        if (e.num_params >= 0) {
                            std::snprintf(rlbl, sizeof(rlbl), "%s  [%s · %dp]%s##wrow%d",
                                          e.name.c_str(), e.category.c_str(), e.num_params,
                                          e.recommended ? " · Top" : "", row);
                        } else {
                            std::snprintf(rlbl, sizeof(rlbl), "%s  [%s]%s##wrow%d",
                                          e.name.c_str(), e.category.c_str(),
                                          e.recommended ? " · Top" : "", row);
                        }
                        if (ImGui::Selectable(rlbl, is_cur)) {
                            if (app.wasm_fx_browser_mode == 1) {
                                app.add_wasm_fx_rack_stage(app.selected_ch, e.path.string());
                            } else {
                                app.load_wasm_fx(app.selected_ch, e.path.string());
                            }
                            ImGui::CloseCurrentPopup();
                        }
                        if (ImGui::IsItemHovered() && !e.description.empty()) {
                            ImGui::SetTooltip("%s [%s]\n%s", e.name.c_str(), e.category.c_str(), e.description.c_str());
                        }
                    }
                }
                clipper.End();
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        }

        if (ch.wasm_fx) {
            const bool byp = ch.wasm_fx->is_bypassed();
            if (byp) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.45f, 0.05f, 0.88f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(byp ? "Bypassed" : "Active", ImVec2(0.0f, sh))) {
                ch.wasm_fx->set_bypassed(!byp);
            }
            if (byp) ImGui::PopStyleColor(2);

            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::Button("Unload", ImVec2(0.0f, sh))) {
                app.unload_wasm_fx(app.selected_ch);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::Button("+Chain", ImVec2(0.0f, sh))) {
                app.wasm_fx_browser_mode = 1;
                ImGui::OpenPopup("##WasmFxBrowserPopup");
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Append another Airwindows / WASM3 FX in series on this track (up to 8 chained)");
            }
            if (ch.wasm_fx) {
                ImGui::SameLine(0.0f, 8.0f);
                if (ch.wasm_fx->has_fault()) {
                    ImGui::TextColored(ImVec4(0.84f, 0.20f, 0.20f, 1.0f), "WASM3 TRAP (%llu)",
                                       static_cast<unsigned long long>(ch.wasm_fx->trap_count()));
                } else {
                    ImGui::TextDisabled("WASM3 OK");
                }

                if (const auto* meta = app.find_wasm_fx_entry(ch.wasm_fx_path); meta && !meta->description.empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.48f, 0.54f, 1.0f));
                    ImGui::TextWrapped("%s", meta->description.c_str());
                    ImGui::PopStyleColor();
                }

                const int np = ch.wasm_fx->num_params();
                const bool use_scroll = (np > 8);
                if (use_scroll) {
                    ImGui::BeginChild("##WasmParamsScroll", ImVec2(0.0f, app.sc(230.0f)), true);
                }
                if (np == 0) {
                    ImGui::TextDisabled("Zero-knob transparent processor (active in chain)");
                }
                for (int p = 0; p < np; ++p) {
                    float v = ch.wasm_fx->get_parameter(static_cast<uint32_t>(p));
                    float v_pct = v * 100.0f;
                    char s_id[24];
                    char fmt[64];
                    std::snprintf(s_id, sizeof(s_id), "##wasm_p%d", p);
                    std::snprintf(fmt, sizeof(fmt), "%s  %%.0f%%%%", ch.wasm_fx->param_label(p).c_str());
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::SliderFloat(s_id, &v_pct, 0.0f, 100.0f, fmt)) {
                        v = v_pct * 0.01f;
                        ch.wasm_fx->set_parameter(static_cast<uint32_t>(p), v);
                    }
                    if (ImGui::IsItemHovered()) {
                        const int target_ch = app.selected_ch;
                        const int target_p = p;
                        app.set_hover_dial(ch.wasm_fx->param_label(p), [target_ch, target_p](GrooveApp& a, int d) -> std::string {
                            auto& c = a.channels[target_ch];
                            if (!c.wasm_fx || target_p >= c.wasm_fx->num_params()) return "WASM FX";
                            const float cur = c.wasm_fx->get_parameter(static_cast<uint32_t>(target_p));
                            const float nxt = std::clamp(cur + 0.025f * static_cast<float>(d), 0.0f, 1.0f);
                            c.wasm_fx->set_parameter(static_cast<uint32_t>(target_p), nxt);
                            char b[80];
                            std::snprintf(b, sizeof(b), "%s: %s %.0f%%",
                                          c.wasm_fx->plugin_name().c_str(), c.wasm_fx->param_label(target_p).c_str(), nxt * 100.0f);
                            return b;
                        });
                    }
                    if (p < 4) {
                        if (midi_host) {
                            const auto wk = static_cast<MidiTargetKind>(static_cast<int>(MidiTargetKind::SelWasmP1) + p);
                            char ml_id[16];
                            std::snprintf(ml_id, sizeof(ml_id), "wp%d", p);
                            midi_host->attach_slider_learn(app, MidiTarget{wk, 0}, ml_id, false);
                        }
                        char m_id[24];
                        std::snprintf(m_id, sizeof(m_id), "##mod_wp%d", p);
                        attach_cross_mod_overlay(app, *ch.ode_lpg,
                                                 static_cast<int>(ModDst::WasmP0) + p,
                                                 v, ch.wasm_fx->eff_parameter(p), m_id);
                    }
                }
                if (use_scroll) ImGui::EndChild();
            }
        } else {
            ImGui::TextDisabled("Pick above, drop .wasm/.xrns/.xrni, or add to ~/.config/aethel_groove/plugins/");
        }

        // Serial Multi-Stage WASM3 / Airwindows FX Rack (Slot 3: #2 .. #9 in Renoise order!)
        if (ch.wasm_fx_rack && ch.wasm_fx_rack->count() > 0u) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextDisabled("SERIAL FX CHAIN (+%zu)", ch.wasm_fx_rack->count());
            int remove_idx = -1;
            const size_t n_stg = ch.wasm_fx_rack->count();
            for (size_t si = 0; si < n_stg; ++si) {
                auto stg = ch.wasm_fx_rack->stage(si);
                if (!stg) continue;
                ImGui::PushID(static_cast<int>(si + 200));
                const bool sbyp = stg->is_bypassed();
                if (sbyp) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.45f, 0.05f, 0.88f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                if (ImGui::SmallButton(sbyp ? "BYP" : "ON ")) {
                    stg->set_bypassed(!sbyp);
                }
                if (sbyp) ImGui::PopStyleColor(2);
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::SmallButton("x")) remove_idx = static_cast<int>(si);
                ImGui::SameLine(0.0f, 6.0f);
                char tn[96];
                std::snprintf(tn, sizeof(tn), "#%zu %s (%dp)###rack_stg",
                              si + (ch.wasm_fx ? 2u : 1u), stg->plugin_name().c_str(), stg->num_params());
                if (ImGui::TreeNode(tn)) {
                    const int np = stg->num_params();
                    for (int p = 0; p < np; ++p) {
                        float v = stg->get_parameter(static_cast<uint32_t>(p));
                        float vp = v * 100.0f;
                        char sid[24], sfmt[64];
                        std::snprintf(sid, sizeof(sid), "##rp%d", p);
                        std::snprintf(sfmt, sizeof(sfmt), "%s  %%.0f%%%%", stg->param_label(p).c_str());
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::SliderFloat(sid, &vp, 0.0f, 100.0f, sfmt)) {
                            stg->set_parameter(static_cast<uint32_t>(p), vp * 0.01f);
                        }
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (remove_idx >= 0) {
                app.remove_wasm_fx_rack_stage(app.selected_ch, static_cast<size_t>(remove_idx));
            }
        }
        ImGui::Spacing();
    }

    // ========================================================================
    // 05 // SELECTED STEP P-LOCK
    // ========================================================================
    char st_hdr[48];
    std::snprintf(st_hdr, sizeof(st_hdr), "05 // STEP %02d P-LOCK###StepPLock", step_idx + 1);
    if (ImGui::CollapsingHeader(st_hdr, ImGuiTreeNodeFlags_None)) {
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
    // 06 // MASTER & CAD OSCILLOSCOPE + WAV EXPORT
    // ========================================================================
    if (ImGui::CollapsingHeader("06 // MASTER & EXPORT", ImGuiTreeNodeFlags_DefaultOpen)) {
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
        ImGui::SetNextItemWidth(136.0f);
        if (ImGui::SliderFloat("##mvol", &mvol, 0.0f, 1.4f, "Master %.2f")) app.mixer.set_master_volume(mvol);
        ImGui::SameLine(0.0f, 4.0f);
        float morph_pct = app.two_bus_morph * 100.0f;
        const int mz = std::clamp(static_cast<int>(std::lround(app.two_bus_morph * 3.0f)), 0, 3);
        char mfmt[32];
        std::snprintf(mfmt, sizeof(mfmt), "2-Bus %c %%.0f%%%%", 'A' + mz);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##mmorph", &morph_pct, 0.0f, 100.0f, mfmt)) {
            app.apply_two_bus_morph(morph_pct * 0.01f);
        }

        const bool bus_byp = app.master_chain->chain_bypass();
        if (ImGui::SmallButton(bus_byp ? "2-Bus BYP" : "2-Bus ON")) app.set_two_bus_bypass(!bus_byp);
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::SmallButton("F4 2-Bus ->")) app.view = Perspective::Mixer;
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
        if (ImGui::Button("Bounce / Export .WAV (TPDF 16-bit)", ImVec2(-1.0f, bh))) {
            app.export_song_wav();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Offline 16-bit 48kHz Stereo WAV bounce of Song Sequence (or 2x Active Pattern) -> ~/Music/AethelExports/");
        }
    }

    ImGui::EndChild();
}

} // namespace aethel_groove

#pragma once

#include "groove_state.hpp"
#include "mod_tab_view.hpp"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace aethel_groove {

// ============================================================================
// SYNTH ENGINE TAB (Architectural CAD-Light Look)
// Dual-Mode Channel Synthesizer Workbench:
//   - Mode 0: Native 8-Voice Multi-Oscillator Synthesizer (OSC 1/SuperSaw,
//             OSC 2 + FM + Hard Sync, Sub, Noise, 1..3x Unison, Glide, Punch Env)
//   - Mode 1: Sovereign WASM3 Sandboxed Instrument (.wasm with sov_note_on/off)
// Includes Hero Live CAD Oscilloscope + Right-Click Cross-Mod/Auto/Mixer-Pin +
// Interactive 2-Octave Scale-Locked Audition Keyboard!
// ============================================================================
inline void render_synth_editor_view(GrooveApp& app) {
    auto& ch = app.channels[app.selected_ch];
    auto& dsp = *ch.ode_lpg;
    auto& sy = *ch.synth;

    ImGui::BeginChild("##CadSynthEditorRoot", ImVec2(0.0f, 0.0f), true);

    // ========================================================================
    // HEADER: CHANNEL SELECTOR PILLS + ENGINE MODE + PRESETS + PANIC
    // ========================================================================
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();
    // Instrument Sub-Tab Switcher: [ SAMPLE | SYNTH ] (remembers last choice for F2!)
    if (ImGui::Button("SAMPLE", ImVec2(0.0f, sh))) {
        app.view = Perspective::SampleEditor;
        app.last_inst_view = Perspective::SampleEditor;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Switch to Sample Editor (F2 toggles Sample <-> Synth)");
    ImGui::SameLine(0.0f, app.sc(2.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::Button("SYNTH", ImVec2(0.0f, sh));
    ImGui::PopStyleColor(2);
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::TextDisabled("//");
    ImGui::SameLine(0.0f, app.sc(6.0f));
    for (int c = 0; c < app.num_channels; ++c) {
        if (c > 0) ImGui::SameLine(0.0f, app.sc(4.0f));
        const auto& pch = app.channels[c];
        const bool sel = (app.selected_ch == c);
        const bool is_sy = (pch.kind == ChannelKind::SynthVoice);
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        if (sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pch.accent_rgb[0], pch.accent_rgb[1], pch.accent_rgb[2], 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (!is_sy) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.48f, 0.52f, 0.58f, 0.85f));
        }
        const std::string clbl = app.channel_short_pill(c);
        ImGui::PushID(500 + c);
        if (ImGui::Button(clbl.c_str(), ImVec2(0.0f, sh))) {
            app.selected_ch = c;
            app.tracker_ch = c;
        }
        ImGui::PopID();
        if (sel) ImGui::PopStyleColor(2);
        else if (!is_sy) ImGui::PopStyleColor();
        const ImVec2 bsz = ImGui::GetItemRectSize();
        if (!sel) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(bp0.x + 2.0f, bp0.y + bsz.y - 3.0f),
                ImVec2(bp0.x + bsz.x - 2.0f, bp0.y + bsz.y),
                ImGui::ColorConvertFloat4ToU32(ImVec4(pch.accent_rgb[0], pch.accent_rgb[1], pch.accent_rgb[2], 0.85f)), 1.0f);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", app.channel_display_name(c, true, true).c_str());
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    const bool drone_on = sy.drone_hold.load(std::memory_order_relaxed);
    if (drone_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.44f, 0.08f, 0.95f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    char drn_lbl[32];
    if (drone_on) {
        std::snprintf(drn_lbl, sizeof(drn_lbl), "DRONE [ESC]: %s", midi_to_note_name(sy.drone_midi.load(std::memory_order_relaxed)).c_str());
    } else {
        std::snprintf(drn_lbl, sizeof(drn_lbl), "DRONE [ESC]");
    }
    if (ImGui::Button(drn_lbl, ImVec2(0.0f, sh))) {
        app.toggle_synth_drone(app.selected_ch);
    }
    if (drone_on) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Modular Drone / Hold Mode (ESC in Synth Tab)\nON: Latches voice indefinitely (even across tab switches!). Playing keys smoothly shifts base note.\nOFF: Normal envelope-triggered playing.");
    }

    ImGui::SameLine(0.0f, app.sc(5.0f));
    const bool active_voice = sy.is_active();
    if (active_voice) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.24f, 0.16f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("Stop [S-ESC]", ImVec2(0.0f, sh))) {
        app.stop_channel_voices(app.selected_ch);
    }
    if (active_voice) ImGui::PopStyleColor(2);

    ImGui::Separator();

    // If selected channel is currently a Sample Slot, offer crisp 1-click conversion!
    if (ch.kind != ChannelKind::SynthVoice) {
        ImGui::Spacing();
        ImGui::Text("CH%d is currently a Sample Slot (%s).",
                    app.selected_ch + 1,
                    ch.wav_filename.empty() ? "empty" : ch.wav_filename.c_str());
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button("Switch CH to Native Multi-Osc Synth", ImVec2(0.0f, app.hero_btn_h()))) {
            app.set_synth_waveform(app.selected_ch, ch.synth_waveform);
            ch.synth->apply_preset(0, ch.seq.get());
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, app.sc(8.0f));
        if (!app.wasm_synth_catalog.empty()) {
            if (ImGui::Button("Load WASM3 Synth (.wasm)...", ImVec2(0.0f, app.hero_btn_h()))) {
                app.load_wasm_synth(app.selected_ch, app.wasm_synth_catalog[0].string());
            }
            ImGui::SameLine(0.0f, app.sc(8.0f));
        }
        if (ImGui::Button("Open Sample Editor ->", ImVec2(0.0f, app.hero_btn_h()))) {
            app.view = Perspective::SampleEditor;
            app.last_inst_view = Perspective::SampleEditor;
        }
        ImGui::EndChild();
        return;
    }

    // ========================================================================
    // ENGINE SWITCHER: [ NATIVE MULTI-OSC ] | [ WASM3 SYNTH ] | [ SFZ ] + PRESETS
    // ========================================================================
    const bool is_wasm = (sy.engine_mode() == SynthEngineMode::WasmSynth);
    const bool is_sfz  = (sy.engine_mode() == SynthEngineMode::SfzInstrument);
    const bool is_native = (!is_wasm && !is_sfz);
    if (is_native) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button("NATIVE MULTI-OSC", ImVec2(0.0f, bh))) {
        app.with_audio_paused([&]() {
            sy.set_engine_mode(SynthEngineMode::NativeMultiOsc);
        });
    }
    if (is_native) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (is_wasm) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    char wbtn[48];
    if (sy.has_wasm_synth()) {
        std::snprintf(wbtn, sizeof(wbtn), "WASM3: %.14s", sy.wasm_name().c_str());
    } else {
        std::snprintf(wbtn, sizeof(wbtn), "WASM3 SYNTH (.wasm)");
    }
    if (ImGui::Button(wbtn, ImVec2(0.0f, bh))) {
        if (sy.has_wasm_synth()) {
            app.with_audio_paused([&]() { sy.set_engine_mode(SynthEngineMode::WasmSynth); });
        } else if (!app.wasm_synth_catalog.empty()) {
            app.load_wasm_synth(app.selected_ch, app.wasm_synth_catalog[0].string());
        } else {
            sy.set_engine_mode(SynthEngineMode::WasmSynth);
        }
    }
    if (is_wasm) ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (is_sfz) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.94f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    char sbtn[52];
    if (sy.has_sfz()) {
        std::snprintf(sbtn, sizeof(sbtn), "SFZ: %.16s", sy.sfz_name().c_str());
    } else {
        std::snprintf(sbtn, sizeof(sbtn), "SFZ (.sfz)");
    }
    if (ImGui::Button(sbtn, ImVec2(0.0f, bh))) {
        if (sy.has_sfz()) {
            app.with_audio_paused([&]() { sy.set_engine_mode(SynthEngineMode::SfzInstrument); });
        } else {
            app.show_browser = true;
            app.show_matrix = false;
        }
    }
    if (is_sfz) ImGui::PopStyleColor(2);

    if (is_native) {
        // Factory Preset Picker
        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::SetNextItemWidth(app.sc(168.0f));
        if (ImGui::BeginCombo("##SynthPreset", synth_preset_name(ch.synth_preset_idx))) {
            for (int pr = 0; pr < kNumSynthPresets; ++pr) {
                if (ImGui::Selectable(synth_preset_name(pr), ch.synth_preset_idx == pr, 0, ImVec2(0.0f, sh))) {
                    ch.synth_preset_idx = pr;
                    sy.apply_preset(pr, ch.seq.get());
                    const int w1 = sy.osc1_wave.load(std::memory_order_relaxed);
                    if (w1 >= 0 && w1 <= 3) ch.synth_waveform = static_cast<audio_core::dsp::Waveform>(w1);
                    app.audition_channel(app.selected_ch);
                    app.status_banner = std::string("Loaded Synth Preset [") + synth_preset_name(pr) + "] -> CH" + std::to_string(app.selected_ch + 1);
                }
            }
            ImGui::EndCombo();
        }

        // Voice Mode Pills (Mono | Legato | Poly 8v)
        ImGui::SameLine(0.0f, app.sc(10.0f));
        int vm = std::clamp(sy.voice_mode.load(std::memory_order_relaxed), 0, 2);
        const char* vm_lbls[3] = {"Mono", "Legato", "Poly 8v"};
        for (int i = 0; i < 3; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, app.sc(3.0f));
            const bool act = (vm == i);
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(vm_lbls[i], ImVec2(0.0f, bh))) {
                sy.voice_mode.store(i, std::memory_order_relaxed);
            }
            if (act) ImGui::PopStyleColor(2);
        }
        ImGui::SameLine(0.0f, app.sc(10.0f));
        ImGui::TextDisabled("Voices: %d/8", sy.active_voices());
    } else if (is_sfz) {
        ImGui::SameLine(0.0f, app.sc(10.0f));
        if (ImGui::Button("Edit SFZ Regions in SAMPLE ->", ImVec2(0.0f, bh))) {
            app.view = Perspective::SampleEditor;
            app.last_inst_view = Perspective::SampleEditor;
        }
        ImGui::SameLine(0.0f, app.sc(8.0f));
        ImGui::TextDisabled("Voices: %d/32", sy.active_voices());
    } else {
        ImGui::SameLine(0.0f, app.sc(10.0f));
        if (ImGui::Button("Scan .wasm", ImVec2(0.0f, bh))) app.refresh_wasm_catalog();
        ImGui::SameLine(0.0f, app.sc(10.0f));
        if (sy.has_wasm_synth()) {
            if (sy.wasm_has_fault()) {
                ImGui::TextColored(ImVec4(0.84f, 0.20f, 0.20f, 1.0f), "WASM3 TRAP (%llu)",
                                   static_cast<unsigned long long>(sy.wasm_trap_count()));
            } else {
                ImGui::TextColored(ImVec4(0.14f, 0.56f, 0.30f, 1.0f), "WASM3 SANDBOX OK (%d params)", sy.wasm_num_params());
            }
        } else {
            ImGui::TextDisabled("Pick a .wasm synth below or drop onto window");
        }
    }

    // ========================================================================
    // HERO LIVE CAD SYNTH OSCILLOSCOPE (Pre-FX Tap on Millimeter Paper)
    // ========================================================================
    {
        static std::array<float, ChannelSynthEngine::kScopeSize> scope_buf{};
        sy.copy_scope(scope_buf);

        // Rising zero-crossing trigger for rock-solid harmonic waveform visualization
        int trig = 0;
        for (int i = 1; i < 240; ++i) {
            if (scope_buf[i - 1] <= 0.0f && scope_buf[i] > 0.0f) { trig = i; break; }
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float sw = ImGui::GetContentRegionAvail().x;
        const float sh = 128.0f;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + sw, p0.y + sh);
        ImGui::InvisibleButton("##CadSynthScope", ImVec2(sw, sh));
        draw_cad_paper_grid(dl, p0, p1, 10.0f, true);

        constexpr int kPts = 220;
        std::array<ImVec2, kPts> pts{};
        const float y_mid = p0.y + sh * 0.5f;
        for (int i = 0; i < kPts; ++i) {
            const float x = p0.x + 10.0f + (static_cast<float>(i) / static_cast<float>(kPts - 1)) * (sw - 20.0f);
            const float v = std::clamp(scope_buf[trig + i], -1.0f, 1.0f);
            pts[i] = ImVec2(x, y_mid - v * (sh * 0.42f));
        }
        const ImU32 trace_col = is_wasm ? cad_col::kSignal : cad_col::kCobalt;
        const ImU32 fill_col  = is_wasm ? IM_COL32(217, 91, 22, 24) : cad_col::kCobaltFill;
        for (int i = 1; i < kPts; ++i) {
            dl->AddQuadFilled(pts[i - 1], pts[i], ImVec2(pts[i].x, y_mid), ImVec2(pts[i - 1].x, y_mid), fill_col);
        }
        dl->AddPolyline(pts.data(), kPts, trace_col, ImDrawFlags_None, 2.0f);

        char hud[192];
        const std::string drn_tag = drone_on
            ? ("  |  DRONE HOLD: " + midi_to_note_name(sy.drone_midi.load(std::memory_order_relaxed)))
            : "";
        if (is_wasm) {
            std::snprintf(hud, sizeof(hud), "CH%d WASM3 SYNTH  |  %s%s  |  Feeds -> ODE/292 LPG -> PurestDrive -> WASM FX",
                          app.selected_ch + 1,
                          sy.has_wasm_synth() ? (sy.wasm_name() + ".wasm").c_str() : "(empty)",
                          drn_tag.c_str());
        } else {
            const int w1 = sy.osc1_wave.load(std::memory_order_relaxed);
            const int w2 = sy.osc2_wave.load(std::memory_order_relaxed);
            std::snprintf(hud, sizeof(hud), "CH%d NATIVE  |  OSC1 %s (%+d Oct) + OSC2 %s (%+d st)  |  FM %.0f%%  |  UNI %dx%s",
                          app.selected_ch + 1,
                          osc_wave_label(w1), sy.osc1_oct.load(std::memory_order_relaxed),
                          osc_wave_label(w2), sy.osc2_semi.load(std::memory_order_relaxed),
                          sy.eff_param(1) * 100.0f,
                          sy.unison_voices.load(std::memory_order_relaxed),
                          drn_tag.c_str());
        }
        dl->AddText(ImVec2(p0.x + 12.0f, p0.y + 5.0f), cad_col::kInkDark, hud);
        dl->AddText(ImVec2(p0.x + 12.0f, p1.y - 16.0f), cad_col::kAxisLabel,
                    "Right-click modulatable sliders (Shape / FM / Osc2 Mix / Noise / WASM P1..P4) -> Automate, Modulate or Pin to Mixer");
    }

    ImGui::Spacing();

    // ========================================================================
    // 3-COLUMN RESPONSIVE WORKBENCH (leaves clean space for bottom 2-Octave Keyboard!)
    // ========================================================================
    const float kbd_h = app.sc(74.0f);
    const float body_h = std::max(app.sc(220.0f), ImGui::GetContentRegionAvail().y - kbd_h - app.sc(6.0f));
    ImGui::BeginChild("##SynthColsScroll", ImVec2(0.0f, body_h), false, ImGuiWindowFlags_HorizontalScrollbar);
    const float inner_bh = std::max(app.sc(200.0f), ImGui::GetContentRegionAvail().y - 2.0f);

    if (is_sfz) {
        auto inst = sy.sfz().instrument();
        ImGui::BeginChild("##SfzSynthOverview", ImVec2(0.0f, inner_bh), true);
        if (!inst) {
            ImGui::Text("No .sfz instrument loaded on CH%d.", app.selected_ch + 1);
            ImGui::TextDisabled("Open the Browser (or drop any .sfz file onto the window) to load Drum Kits or Chromatic Synths.");
            if (ImGui::Button("Browse .SFZ Vault...", ImVec2(0.0f, bh))) {
                app.show_browser = true;
                app.show_matrix = false;
            }
        } else {
            ImGui::TextColored(ImVec4(0.08f, 0.56f, 0.50f, 1.0f), "SFZ INSTRUMENT: %s  [%s | %zu regions | %zu audio files]",
                               inst->name.c_str(), inst->is_drum_kit ? "GM DRUM KIT" : "CHROMATIC SYNTH",
                               inst->regions.size(), inst->unique_samples_loaded);
            ImGui::SameLine(0.0f, app.sc(12.0f));
            if (ImGui::Button("Deep-Edit Regions & Waveforms (F2 SAMPLE) ->", ImVec2(0.0f, sh))) {
                app.view = Perspective::SampleEditor;
                app.last_inst_view = Perspective::SampleEditor;
            }
            ImGui::Separator();
            ImGui::TextDisabled("SFZ <control> Live CC Macros (First 4 also routed to Mod Matrix / Automation / BeatStep! Right-click resets):");
            const float mw = std::max(app.sc(200.0f), (ImGui::GetContentRegionAvail().x - app.sc(12.0f)) * 0.5f);
            for (size_t mi = 0; mi < inst->cc_macros.size(); ++mi) {
                const auto& m = inst->cc_macros[mi];
                if (mi % 2 == 1) ImGui::SameLine(0.0f, app.sc(12.0f));
                ImGui::BeginGroup();
                float v = sy.sfz_cc_base(m.cc_num) * 100.0f;
                char clbl[96];
                std::snprintf(clbl, sizeof(clbl), "CC%d %s: %%.0f%%%%", m.cc_num, m.label.c_str());
                char cid[32];
                std::snprintf(cid, sizeof(cid), "##sfzsycc%zu", mi);
                ImGui::SetNextItemWidth(mw);
                if (ImGui::SliderFloat(cid, &v, 0.0f, 100.0f, clbl)) {
                    sy.set_sfz_cc_base(m.cc_num, v * 0.01f);
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    sy.set_sfz_cc_base(m.cc_num, m.default_val);
                }
                ImGui::EndGroup();
            }
            if (inst->cc_macros.empty()) {
                ImGui::TextDisabled("This SFZ has no <control> CC macros. Use F2 SAMPLE for region loops, trims, pitch, pan & DSP!");
            }
        }
        ImGui::EndChild();
    } else if (is_native) {
        const float col_w = std::max(app.sc(245.0f), (ImGui::GetContentRegionAvail().x - app.sc(12.0f)) / 3.0f);

        // --- COLUMN 1: OSC 1, SUB & NOISE ---
        ImGui::BeginChild("##SynthCol1", ImVec2(col_w, inner_bh), true);
        ImGui::TextDisabled("01 // OSC 1, SUB & NOISE");
        ImGui::Separator();

        int w1 = std::clamp(sy.osc1_wave.load(std::memory_order_relaxed), 0, kNumOsc1Waves - 1);
        const float w1_bw = (ImGui::GetContentRegionAvail().x - 12.0f) / 5.0f;
        for (int i = 0; i < kNumOsc1Waves; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool act = (w1 == i);
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            char id[20];
            std::snprintf(id, sizeof(id), "%s##o1w%d", osc_wave_label(i), i);
            if (ImGui::Button(id, ImVec2(w1_bw, bh))) {
                sy.osc1_wave.store(i, std::memory_order_relaxed);
                if (i <= 3) ch.synth_waveform = static_cast<audio_core::dsp::Waveform>(i);
            }
            if (act) ImGui::PopStyleColor(2);
        }

        int oct1 = sy.osc1_oct.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##o1oct", &oct1, -2, 2, "OSC 1 Octave: %+d")) {
            sy.osc1_oct.store(oct1, std::memory_order_relaxed);
        }

        const char* shape_lbl = (w1 == 2) ? "Pulse Width  %.0f%%"
                              : (w1 == 4) ? "Super Detune  %.0f%%"
                                          : "Shape / Fold  %.0f%%";
        float sh1 = sy.osc1_shape.load(std::memory_order_relaxed);
        float sh1_pct = sh1 * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##o1sh", &sh1_pct, 0.0f, 100.0f, shape_lbl)) {
            sh1 = sh1_pct * 0.01f;
            sy.osc1_shape.store(sh1, std::memory_order_relaxed);
        }
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::SynthP0), sh1, sy.eff_param(0), "##cm_sp0");

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("SUB OSCILLATOR & NOISE");

        float sub_l = sy.sub_level.load(std::memory_order_relaxed);
        float sub_pct = sub_l * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##sublvl", &sub_pct, 0.0f, 100.0f, "Sub Level  %.0f%%")) {
            sy.sub_level.store(sub_pct * 0.01f, std::memory_order_relaxed);
        }

        int sub_o = sy.sub_oct.load(std::memory_order_relaxed);
        bool sub_sq = sy.sub_square.load(std::memory_order_relaxed);
        const float sbw = (ImGui::GetContentRegionAvail().x - 9.0f) * 0.25f;
        auto sub_btn = [&](const char* l, bool active, auto on_click) {
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(l, ImVec2(sbw, sh))) on_click();
            if (active) ImGui::PopStyleColor(2);
        };
        sub_btn("-1 Oct", sub_o == 1, [&]() { sy.sub_oct.store(1, std::memory_order_relaxed); });
        ImGui::SameLine(0.0f, 3.0f);
        sub_btn("-2 Oct", sub_o == 2, [&]() { sy.sub_oct.store(2, std::memory_order_relaxed); });
        ImGui::SameLine(0.0f, 3.0f);
        sub_btn("Sub Sin", !sub_sq, [&]() { sy.sub_square.store(false, std::memory_order_relaxed); });
        ImGui::SameLine(0.0f, 3.0f);
        sub_btn("Sub Sqr", sub_sq, [&]() { sy.sub_square.store(true, std::memory_order_relaxed); });

        ImGui::Spacing();
        float n_l = sy.noise_level.load(std::memory_order_relaxed);
        float n_pct = n_l * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##noiselvl", &n_pct, 0.0f, 100.0f, "Noise Layer  %.0f%%")) {
            n_l = n_pct * 0.01f;
            sy.noise_level.store(n_l, std::memory_order_relaxed);
        }
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::SynthP3), n_l, sy.eff_param(3), "##cm_sp3");
        ImGui::EndChild();

        ImGui::SameLine(0.0f, app.sc(6.0f));

        // --- COLUMN 2: OSC 2, FM, HARD SYNC, UNISON & GLIDE ---
        ImGui::BeginChild("##SynthCol2", ImVec2(col_w, inner_bh), true);
        ImGui::TextDisabled("02 // OSC 2, FM, UNISON & GLIDE");
        ImGui::Separator();

        int w2 = std::clamp(sy.osc2_wave.load(std::memory_order_relaxed), 0, kNumOsc2Waves - 1);
        const float w2_bw = (ImGui::GetContentRegionAvail().x - 9.0f) * 0.25f;
        for (int i = 0; i < kNumOsc2Waves; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 3.0f);
            const bool act = (w2 == i);
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            char id[20];
            std::snprintf(id, sizeof(id), "%s##o2w%d", osc_wave_label(i), i);
            if (ImGui::Button(id, ImVec2(w2_bw, bh))) {
                sy.osc2_wave.store(i, std::memory_order_relaxed);
            }
            if (act) ImGui::PopStyleColor(2);
        }

        const float hw2 = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
        int semi2 = sy.osc2_semi.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(hw2);
        if (ImGui::SliderInt("##o2semi", &semi2, -24, 24, "Semi %+d")) {
            sy.osc2_semi.store(semi2, std::memory_order_relaxed);
        }
        ImGui::SameLine(0.0f, 4.0f);
        float fine2 = sy.osc2_fine.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(hw2);
        if (ImGui::SliderFloat("##o2fine", &fine2, -50.0f, 50.0f, "Fine %+.0f ct")) {
            sy.osc2_fine.store(fine2, std::memory_order_relaxed);
        }

        float m2 = sy.osc2_mix.load(std::memory_order_relaxed);
        float m2_pct = m2 * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##o2mix", &m2_pct, 0.0f, 100.0f, "OSC 2 Mix  %.0f%%")) {
            m2 = m2_pct * 0.01f;
            sy.osc2_mix.store(m2, std::memory_order_relaxed);
        }
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::SynthP2), m2, sy.eff_param(2), "##cm_sp2");

        float fm = sy.fm_amount.load(std::memory_order_relaxed);
        float fm_pct = fm * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##o2fm", &fm_pct, 0.0f, 100.0f, "FM (2 -> 1)  %.0f%%")) {
            fm = fm_pct * 0.01f;
            sy.fm_amount.store(fm, std::memory_order_relaxed);
        }
        attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::SynthP1), fm, sy.eff_param(1), "##cm_sp1");

        bool hsync = sy.hard_sync.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Hard Sync (OSC 1 -> OSC 2)", &hsync)) {
            sy.hard_sync.store(hsync, std::memory_order_relaxed);
        }

        ImGui::Separator();
        ImGui::TextDisabled("UNISON & PORTAMENTO");

        int uni = std::clamp(sy.unison_voices.load(std::memory_order_relaxed), 1, 3);
        const char* ulbls[3] = {"1x Uni", "2x Uni", "3x Uni"};
        const float ubw = (ImGui::GetContentRegionAvail().x - 6.0f) / 3.0f;
        for (int u = 1; u <= 3; ++u) {
            if (u > 1) ImGui::SameLine(0.0f, 3.0f);
            const bool act = (uni == u);
            if (act) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.25f, 0.33f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(ulbls[u - 1], ImVec2(ubw, sh))) {
                sy.unison_voices.store(u, std::memory_order_relaxed);
            }
            if (act) ImGui::PopStyleColor(2);
        }

        float udet = sy.unison_detune.load(std::memory_order_relaxed) * 100.0f;
        ImGui::SetNextItemWidth(hw2);
        if (ImGui::SliderFloat("##udet", &udet, 0.0f, 100.0f, "Detune %.0f%%")) {
            sy.unison_detune.store(udet * 0.01f, std::memory_order_relaxed);
        }
        ImGui::SameLine(0.0f, 4.0f);
        float stw = sy.stereo_width.load(std::memory_order_relaxed) * 100.0f;
        ImGui::SetNextItemWidth(hw2);
        if (ImGui::SliderFloat("##stw", &stw, 0.0f, 100.0f, "Width %.0f%%")) {
            sy.stereo_width.store(stw * 0.01f, std::memory_order_relaxed);
        }

        float gl = sy.glide_ms.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##glide", &gl, 0.0f, 500.0f, "Glide  %.0f ms", ImGuiSliderFlags_Logarithmic)) {
            sy.glide_ms.store(gl, std::memory_order_relaxed);
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, app.sc(6.0f));

        // --- COLUMN 3: AMP ADSR & PUNCH / PITCH-FM MOD ENVELOPE ---
        ImGui::BeginChild("##SynthCol3", ImVec2(col_w, inner_bh), true);
        ImGui::TextDisabled("03 // AMP ADSR & PUNCH");
        ImGui::SameLine(0.0f, app.sc(8.0f));
        if (ImGui::Button("MOD ->", ImVec2(0.0f, sh))) {
            app.view = Perspective::Modulation;
            app.mod_tab_submode = 0;
        }
        ImGui::Separator();

        float a = ch.seq->env_attack_ms();
        float d = ch.seq->env_decay_ms();
        float s = ch.seq->env_sustain();
        float r = ch.seq->env_release_ms();
        draw_big_adsr_canvas("##SynthMiniAdsr", a, d, s, r, sy.amp_env_level(), app.sc(64.0f));

        bool adsr_chg = false;
        const float aw2 = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
        ImGui::SetNextItemWidth(aw2);
        adsr_chg |= ImGui::SliderFloat("##sa", &a, 0.0f, 1500.0f, "A %.0fms", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetNextItemWidth(aw2);
        adsr_chg |= ImGui::SliderFloat("##sd", &d, 5.0f, 2000.0f, "D %.0fms", ImGuiSliderFlags_Logarithmic);

        float s_pct = s * 100.0f;
        ImGui::SetNextItemWidth(aw2);
        if (ImGui::SliderFloat("##ss", &s_pct, 0.0f, 100.0f, "S %.0f%%")) { s = s_pct * 0.01f; adsr_chg = true; }
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetNextItemWidth(aw2);
        adsr_chg |= ImGui::SliderFloat("##sr", &r, 5.0f, 2500.0f, "R %.0fms", ImGuiSliderFlags_Logarithmic);
        if (adsr_chg) {
            ch.seq->set_amp_env_enabled(true);
            ch.seq->set_amp_adsr(a, d, s, r);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("PUNCH / MOD ENVELOPE");

        float mdec = sy.mod_env_decay_ms.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##mdec", &mdec, 8.0f, 1500.0f, "Mod Decay  %.0f ms", ImGuiSliderFlags_Logarithmic)) {
            sy.mod_env_decay_ms.store(mdec, std::memory_order_relaxed);
        }

        float penv = sy.pitch_env_semi.load(std::memory_order_relaxed);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##penv", &penv, -24.0f, 24.0f, "Pitch Punch  %+.1f st")) {
            sy.pitch_env_semi.store(penv, std::memory_order_relaxed);
        }

        float fmenv = sy.fm_env_amt.load(std::memory_order_relaxed) * 100.0f;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##fmenv", &fmenv, 0.0f, 100.0f, "FM Punch  %.0f%%")) {
            sy.fm_env_amt.store(fmenv * 0.01f, std::memory_order_relaxed);
        }
        ImGui::EndChild();

    } else {
        // ====================================================================
        // SOVEREIGN WASM3 SYNTH MODE: PLUGIN CATALOG (LEFT) + PARAMS (RIGHT)
        // ====================================================================
        const float left_w = std::clamp(app.sc(268.0f), 220.0f, ImGui::GetContentRegionAvail().x * 0.42f);
        ImGui::BeginChild("##WasmSynthCatalog", ImVec2(left_w, inner_bh), true);
        ImGui::TextDisabled("01 // WASM3 SYNTH INSTRUMENTS");
        ImGui::Separator();

        for (const auto& wp : app.wasm_synth_catalog) {
            const std::string fn = wp.filename().string();
            const bool is_cur = (sy.has_wasm_synth() && sy.wasm_path() == wp.string());
            if (is_cur) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.36f, 0.09f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(fn.c_str(), ImVec2(-1.0f, app.hero_btn_h()))) {
                if (is_cur) {
                    // Already loaded -> audition cleanly WITHOUT resetting tweaked parameters!
                    app.audition_channel(app.selected_ch);
                } else if (app.load_wasm_synth(app.selected_ch, wp.string())) {
                    app.audition_channel(app.selected_ch);
                }
            }
            if (is_cur) ImGui::PopStyleColor(2);
        }
        if (app.wasm_synth_catalog.empty()) {
            ImGui::TextWrapped("No .wasm synth instruments found in ./plugins/wasm_synths/ or ~/.config/aethel_groove/plugins/.");
        }
        ImGui::Spacing();
        ImGui::Separator();
        const float half_lw = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
        if (ImGui::Button("Scan", ImVec2(half_lw, bh))) app.refresh_wasm_catalog();
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Native", ImVec2(half_lw, bh))) {
            app.with_audio_paused([&]() { sy.set_engine_mode(SynthEngineMode::NativeMultiOsc); });
        }
        ImGui::Spacing();
        ImGui::TextDisabled("Tip: Drop any .wasm synth onto\nthe window (ABI: sov_note_on).");
        ImGui::EndChild();

        ImGui::SameLine(0.0f, app.sc(6.0f));

        ImGui::BeginChild("##WasmSynthParams", ImVec2(std::max(app.sc(320.0f), ImGui::GetContentRegionAvail().x), inner_bh), true);
        if (sy.has_wasm_synth()) {
            ImGui::Text("02 // %s.wasm  (%d Parameters)", sy.wasm_name().c_str(), sy.wasm_num_params());
            ImGui::SameLine(0.0f, app.sc(12.0f));
            ImGui::TextDisabled("Right-click P1..P4 -> Automate / Modulate / Pin to Mixer");
            ImGui::Separator();

            const int np = sy.wasm_num_params();
            for (int p = 0; p < np; ++p) {
                float v = sy.wasm_param(p);
                float pct = v * 100.0f;
                char sid[24];
                char fmt[64];
                std::snprintf(sid, sizeof(sid), "##wsyn_p%d", p);
                std::snprintf(fmt, sizeof(fmt), "%s  %%.0f%%%%", sy.wasm_param_label(p).c_str());
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::SliderFloat(sid, &pct, 0.0f, 100.0f, fmt)) {
                    v = pct * 0.01f;
                    sy.set_wasm_param(p, v);
                }
                if (p < 4) {
                    char mid[24];
                    std::snprintf(mid, sizeof(mid), "##cm_wsp%d", p);
                    attach_cross_mod_overlay(app, dsp, static_cast<int>(ModDst::SynthP0) + p, v, sy.eff_param(p), mid);
                }
                ImGui::Spacing();
            }
        } else {
            ImGui::TextDisabled("Select a WASM3 Synth plugin on the left (e.g. fm_dx_bell.wasm, karplus_pluck.wasm, acid_303.wasm).");
        }
        ImGui::EndChild();
    }
    ImGui::EndChild(); // ##SynthColsScroll

    // ========================================================================
    // BOTTOM INTERACTIVE 2-OCTAVE CAD AUDITION KEYBOARD (Scale-Locked!)
    // ========================================================================
    ImGui::BeginChild("##SynthKbdStrip", ImVec2(0.0f, 0.0f), true, ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::BeginGroup();
        ImGui::TextDisabled("OCT %d", app.tracker_octave);
        if (ImGui::Button("-##soct", ImVec2(app.sc(28.0f), sh))) app.tracker_octave = std::clamp(app.tracker_octave - 1, 1, 5);
        ImGui::SameLine(0.0f, app.sc(3.0f));
        if (ImGui::Button("+##soct", ImVec2(app.sc(28.0f), sh))) app.tracker_octave = std::clamp(app.tracker_octave + 1, 1, 5);
        ImGui::EndGroup();

        ImGui::SameLine(0.0f, 10.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 k0 = ImGui::GetCursorScreenPos();
        const float kw_tot = std::max(240.0f, ImGui::GetContentRegionAvail().x);
        const float kh = std::max(40.0f, ImGui::GetContentRegionAvail().y - 2.0f);
        ImGui::InvisibleButton("##CadSynthPiano", ImVec2(kw_tot, kh));

        static constexpr int kWhiteOffs[14] = {0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 23};
        static constexpr int kBlackOffs[10] = {1, 3, 6, 8, 10, 13, 15, 18, 20, 22};
        static constexpr float kBlackPos[10] = {0.66f, 1.72f, 3.64f, 4.68f, 5.74f, 7.66f, 8.72f, 10.64f, 11.68f, 12.74f};

        const int base_midi = std::clamp((app.tracker_octave + 1) * 12, 12, 84);
        const float ww = kw_tot / 14.0f;
        const float bw = ww * 0.62f;
        const float bh = kh * 0.58f;

        static int s_mouse_midi = -1;
        const ImVec2 mp = ImGui::GetMousePos();
        int hover_midi = -1;
        if (ImGui::IsItemHovered()) {
            // Check black keys first (front layer)
            for (int i = 0; i < 10; ++i) {
                const float bx0 = k0.x + kBlackPos[i] * ww;
                if (mp.x >= bx0 && mp.x <= bx0 + bw && mp.y >= k0.y && mp.y <= k0.y + bh) {
                    hover_midi = base_midi + kBlackOffs[i];
                    break;
                }
            }
            if (hover_midi < 0) {
                const int wi = std::clamp(static_cast<int>((mp.x - k0.x) / ww), 0, 13);
                hover_midi = base_midi + kWhiteOffs[wi];
            }
        }

        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hover_midi >= 0) {
            s_mouse_midi = hover_midi;
            app.set_brush_midi(s_mouse_midi);
            app.audition_channel(app.selected_ch, s_mouse_midi, 0.90f, true);
        }
        if (s_mouse_midi >= 0) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                if (hover_midi >= 0 && hover_midi != s_mouse_midi) {
                    s_mouse_midi = hover_midi;
                    app.set_brush_midi(s_mouse_midi);
                    app.audition_channel(app.selected_ch, s_mouse_midi, 0.88f, true);
                }
            } else {
                if (!sy.drone_hold.load(std::memory_order_relaxed)) {
                    app.release_channel(app.selected_ch);
                }
                s_mouse_midi = -1;
            }
        }

        const int latched_midi = drone_on ? sy.drone_midi.load(std::memory_order_relaxed) : -1;
        // Draw White Keys
        for (int i = 0; i < 14; ++i) {
            const int m = base_midi + kWhiteOffs[i];
            const bool is_down = (m == s_mouse_midi || m == app.held_key_midi || m == latched_midi);
            const bool in_scl = (app.scale_type > 0 && is_note_in_scale(m, app.scale_root, app.scale_type));
            const ImVec2 a(k0.x + i * ww, k0.y);
            const ImVec2 b(a.x + ww - 1.0f, k0.y + kh);
            const ImU32 bg = is_down ? cad_col::kSignal
                           : in_scl  ? IM_COL32(228, 238, 252, 255)
                                     : IM_COL32(250, 251, 253, 255);
            dl->AddRectFilled(a, b, bg, 2.0f);
            dl->AddRect(a, b, cad_col::kPaperBorder, 2.0f);
            if (i == 0 || i == 7) {
                dl->AddText(ImVec2(a.x + 3.0f, b.y - 14.0f),
                            is_down ? IM_COL32(255, 255, 255, 255) : cad_col::kAxisLabel,
                            midi_to_note_name(m).c_str());
            }
        }
        // Draw Black Keys
        for (int i = 0; i < 10; ++i) {
            const int m = base_midi + kBlackOffs[i];
            const bool is_down = (m == s_mouse_midi || m == app.held_key_midi || m == latched_midi);
            const bool in_scl = (app.scale_type > 0 && is_note_in_scale(m, app.scale_root, app.scale_type));
            const ImVec2 a(k0.x + kBlackPos[i] * ww, k0.y);
            const ImVec2 b(a.x + bw, k0.y + bh);
            const ImU32 bg = is_down ? cad_col::kSignal
                           : in_scl  ? IM_COL32(42, 74, 134, 255)
                                     : IM_COL32(42, 48, 60, 255);
            dl->AddRectFilled(a, b, bg, 2.0f);
            dl->AddRect(a, b, IM_COL32(22, 26, 34, 255), 2.0f);
        }
    }
    ImGui::EndChild();

    ImGui::EndChild();
}

} // namespace aethel_groove

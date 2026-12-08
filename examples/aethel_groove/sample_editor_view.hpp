#pragma once

#include "groove_state.hpp"
#include "mod_tab_view.hpp"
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

inline void render_sample_editor_view(GrooveApp& app) {
    ImGui::BeginChild("##CadSampleEditorRoot", ImVec2(0, 0), true);

    auto& ch = app.channels[app.selected_ch];

    // ========================================================================
    // TOP HEADER: CHANNEL PICKER + CLIP METADATA + QUICK BROWSE
    // ========================================================================
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();
    // Instrument Sub-Tab Switcher: [ SAMPLE | SYNTH ] (remembers last choice for F2!)
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::Button("SAMPLE", ImVec2(0.0f, sh));
    ImGui::PopStyleColor(2);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("SYNTH", ImVec2(0.0f, sh))) {
        app.view = Perspective::SynthEditor;
        app.last_inst_view = Perspective::SynthEditor;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Switch to Synth Engine (F2 toggles Sample <-> Synth)");
    ImGui::SameLine(0.0f, app.sc(8.0f));
    ImGui::TextDisabled("//");
    for (int c = 0; c < app.num_channels; ++c) {
        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool sel = (app.selected_ch == c);
        const bool has_wav = (app.channels[c].kind == ChannelKind::SampleSlot && app.channels[c].seq->clip() != nullptr);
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
        if (has_wav) {
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(bp0.x + bsz.x - 3.5f, bp0.y + 3.5f), 2.5f,
                sel ? IM_COL32(255, 255, 255, 235) : cad_col::kSignal);
        }
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    if (ImGui::Button("Browse .WAV...", ImVec2(0.0f, sh))) {
        app.show_browser = true;
        app.show_matrix = false;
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

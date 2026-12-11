#pragma once

#include "groove_state.hpp"
#include "phrase_editor_view.hpp"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace aethel_groove {

// ============================================================================
// DEDICATED LONG-SAMPLE & LOOP DECK ("Beat-Anchored Timeline Loop + Slice Re-Arranger")
// - Continuous Playhead-Follow / Seek-Anywhere (start at ANY bar/beat, never silent!)
// - Non-Destructive Slice Re-Arranger: swap, drag-reorder, mute, reverse, pitch, stutter
// - Live Octatrack-Style Phase Slip-Shift (rotate Beat 1 in real time)
// - 1-Click Bridge: Export Rearranged Slices -> Renoise Phrase Z01!
// ============================================================================
inline void render_loop_deck_view(GrooveApp& app) {
    using namespace audio_core::sequencer;

    ImGui::BeginChild("##CadLoopDeckRoot", ImVec2(0, 0), true);
    auto& ch = app.channels[app.selected_ch];
    auto& ld = ch.seq->loop_deck();
    const float sh = app.sm_btn_h();
    const float bh = app.btn_h();

    // Shared F2 Header Bar
    render_instrument_subtab_bar(app, Perspective::LoopDeck);
    render_instrument_channel_pills(app);
    ImGui::Separator();

    auto clip = ch.seq->clip();
    const bool has_audio = (ch.kind == ChannelKind::SampleSlot && clip && clip->num_frames() > 0);
    if (!has_audio) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.12f, 0.38f, 0.85f, 1.0f), "DEDICATED LONG-SAMPLE & LOOP DECK");
        ImGui::Spacing();
        ImGui::TextWrapped(
            "Load any long sample, drum break, vocal stem, guitar take or field recording into this channel to unlock:\n"
            "  - Timeline-Locked Playhead-Follow (jump to Bar 3 and the loop enters right on beat, never silent!)\n"
            "  - Non-Destructive Slice Re-Arranger (drag & reorder slices, reverse, pitch, mute & stutter per slot)\n"
            "  - Live Phase Slip-Shift (rotate Beat 1 by 1/16, 1/8 or 1 Beat in real time)\n"
            "  - 1-Click Export into Renoise Phrase Z01");
        ImGui::Spacing();
        if (ImGui::Button("Open Sample Browser", ImVec2(app.sc(190.0f), bh))) {
            app.show_browser = true;
            app.show_matrix = false;
        }
        ImGui::SameLine(0.0f, app.sc(8.0f));
        if (ImGui::Button("Go to Sample Editor", ImVec2(app.sc(170.0f), bh))) {
            app.view = Perspective::SampleEditor;
            app.last_inst_view = Perspective::SampleEditor;
        }
        ImGui::EndChild();
        return;
    }

    // ------------------------------------------------------------------------
    // ROW 1: MASTER LOOP DECK TOGGLE + AUTO-DETECT + WARP MODE + BRIDGE TO PHRASE
    // ------------------------------------------------------------------------
    if (ld.enabled) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.96f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(ld.enabled ? "LOOP DECK: ON (TIMELINE LOCKED)" : "ENABLE LOOP DECK (PLAYHEAD-FOLLOW)", ImVec2(0.0f, bh))) {
        ch.seq->set_loop_deck_enabled(!ld.enabled);
        if (ld.enabled) {
            app.status_banner = "Loop Deck ON: beat-locked playhead-follow active (press Play anywhere!)";
        }
    }
    if (ld.enabled) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("ON: Sample stays locked to Song Playhead across %.1f bars (no Step-1 trigger needed — enters at exact beat anywhere in the song!)",
                          ld.loop_bars);
    }

    ImGui::SameLine(0.0f, app.sc(6.0f));
    if (ImGui::Button("Auto-Detect Bars & WSOLA", ImVec2(0.0f, bh))) {
        const auto info = audio_core::sampling::analyze_sample_loop(*clip, ch.wav_path, app.bpm);
        double bars = (info.snapped_bars > 0.25f)
            ? static_cast<double>(info.snapped_bars)
            : ((static_cast<double>(clip->num_frames()) / static_cast<double>(std::max(1u, clip->sample_rate()))) *
               static_cast<double>(std::max(40.0f, info.detected_bpm)) / 240.0);
        // Snap to clean musical bar counts: 0.5, 1, 2, 4, 8, 16, 32
        const float std_bars[7] = {0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f};
        float best_b = 4.0f;
        float best_d = 1e9f;
        for (float sb : std_bars) {
            const float d = std::abs(sb - static_cast<float>(bars));
            if (d < best_d) { best_d = d; best_b = sb; }
        }
        ld.loop_bars = best_b;
        ch.seq->set_warp_mode(WarpMode::WsolaStretch);
        ch.seq->set_loop_deck_enabled(true);
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Loop Deck locked: %.1g Bars (%s) · WSOLA Stretch ON",
                      ld.loop_bars, ch.wav_filename.c_str());
        app.status_banner = msg;
    }

    ImGui::SameLine(0.0f, app.sc(6.0f));
    const bool is_wsola = (ch.seq->warp_mode() == WarpMode::WsolaStretch);
    if (is_wsola) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    if (ImGui::Button(is_wsola ? "Warp: WSOLA (Pitch-Safe)" : "Warp: Tape Repitch", ImVec2(0.0f, bh))) {
        ch.seq->set_warp_mode(is_wsola ? WarpMode::Repitch : WarpMode::WsolaStretch);
    }
    if (is_wsola) ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Toggle between Pitch-Preserving WSOLA Time-Stretch and classic Tape/MPC Vari-Speed Repitch");
    }

    ImGui::SameLine(0.0f, app.sc(6.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.32f, 0.78f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    if (ImGui::Button("Export -> Phrase Z01", ImVec2(0.0f, bh))) {
        // Materialize exact slice ranges onto AudioClip so Phrase Z01 plays the exact same chops!
        const uint8_t n = std::clamp<uint8_t>(ld.num_slices, 1, LoopDeckConfig::kMaxSlots);
        if (!ld.use_clip_transients) {
            std::vector<audio_core::sampling::AudioSlice> sls;
            sls.reserve(n);
            for (uint8_t i = 0; i < n; ++i) {
                uint32_t s0 = 0, e0 = 0;
                ch.seq->resolve_loop_deck_slice_range(i, s0, e0);
                sls.push_back({static_cast<uint32_t>(i), s0, e0, 1.0f, 1});
            }
            clip->slices() = std::move(sls);
            ch.slice_bands.assign(clip->slices().size(), 0);
        }
        ld.export_to_phrase(ch.seq->phrase(0));
        app.phrase_edit_slot = 0;
        app.status_banner = "Exported Loop Deck arrangement -> Phrase Z01 (switch off Loop Deck to trigger Z01 in Tracker!)";
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Copies your rearranged Loop Deck slices straight into Renoise Phrase Z01!");
    }

    // ------------------------------------------------------------------------
    // HERO LIVE WAVEFORM + SLICE GRID + TIMELINE PLAYHEAD
    // ------------------------------------------------------------------------
    ImGui::Spacing();
    const uint32_t total_nf = clip->num_frames();
    const uint32_t rs = std::min(ch.seq->sample_start_frame(), total_nf > 1u ? total_nf - 1u : 0u);
    const uint32_t re_raw = ch.seq->sample_end_frame();
    const uint32_t re = (re_raw > rs && re_raw <= total_nf) ? re_raw : total_nf;
    const uint32_t span_nf = std::max(1u, re - rs);
    const uint8_t n_slices = std::clamp<uint8_t>(ld.num_slices, 1, LoopDeckConfig::kMaxSlots);
    const int32_t live_slot = ch.seq->loop_deck_live_slot();
    const float live_phase = ch.seq->loop_deck_live_phase();

    const float wf_h = app.sc(118.0f);
    const float wf_w = std::max(app.sc(320.0f), ImGui::GetContentRegionAvail().x);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + wf_w, p0.y + wf_h);
    ImGui::InvisibleButton("##LoopDeckWave", ImVec2(wf_w, wf_h));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // CAD paper background + center zero line
    dl->AddRectFilled(p0, p1, IM_COL32(246, 248, 251, 255), 4.0f);
    dl->AddRect(p0, p1, IM_COL32(190, 198, 212, 255), 4.0f);
    const float mid_y = p0.y + wf_h * 0.5f;
    dl->AddLine(ImVec2(p0.x, mid_y), ImVec2(p1.x, mid_y), IM_COL32(205, 212, 224, 180));

    // Highlight active source slice & draw numbered slice boundaries
    int active_src_slice = -1;
    if (live_slot >= 0 && live_slot < static_cast<int>(n_slices)) {
        const auto& lsl = ld.slots[static_cast<size_t>(live_slot)];
        if (!lsl.muted) active_src_slice = lsl.source_slice;
    }

    for (uint8_t i = 0; i < n_slices; ++i) {
        uint32_t s0 = 0, e0 = 0;
        ch.seq->resolve_loop_deck_slice_range(i, s0, e0);
        const float x0 = p0.x + (static_cast<float>(s0 > rs ? s0 - rs : 0u) / static_cast<float>(span_nf)) * wf_w;
        const float x1 = p0.x + (static_cast<float>(e0 > rs ? e0 - rs : 0u) / static_cast<float>(span_nf)) * wf_w;
        const auto& pal = kCadPalette[i % kNumCadColors];
        const bool is_src_now = (static_cast<int>(i) == active_src_slice);
        dl->AddRectFilled(ImVec2(x0, p0.y + 1.0f), ImVec2(x1, p1.y - 1.0f),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(pal.r, pal.g, pal.b, is_src_now ? 0.24f : 0.055f)));
        if (i > 0) {
            dl->AddLine(ImVec2(x0, p0.y), ImVec2(x0, p1.y), IM_COL32(150, 162, 182, 160), 1.0f);
        }
        char sl_tag[8];
        std::snprintf(sl_tag, sizeof(sl_tag), "%u", static_cast<unsigned>(i + 1u));
        dl->AddText(ImVec2(x0 + 3.0f, p0.y + 3.0f),
                    is_src_now ? IM_COL32(20, 30, 46, 255) : IM_COL32(95, 108, 128, 210), sl_tag);
    }

    // Draw real-time peak waveform directly from AudioClip buffer
    const float* ch0 = clip->channel(0);
    const float* ch1 = (clip->num_channels() > 1) ? clip->channel(1) : ch0;
    if (ch0) {
        const int cols = std::max(64, std::min(720, static_cast<int>(wf_w)));
        const ImU32 wave_col = IM_COL32(31, 97, 217, 225);
        for (int x = 0; x < cols; ++x) {
            const uint32_t f0 = rs + static_cast<uint32_t>((static_cast<uint64_t>(x) * span_nf) / static_cast<uint64_t>(cols));
            const uint32_t f1 = std::min(re, rs + static_cast<uint32_t>((static_cast<uint64_t>(x + 1) * span_nf) / static_cast<uint64_t>(cols)));
            const uint32_t step = std::max<uint32_t>(1u, (f1 > f0 ? (f1 - f0) : 1u) / 32u);
            float pk = 0.0f;
            for (uint32_t f = f0; f < f1; f += step) {
                const float v = std::max(std::abs(ch0[f]), std::abs(ch1[f]));
                if (v > pk) pk = v;
            }
            const float px = p0.x + (static_cast<float>(x) / static_cast<float>(cols)) * wf_w;
            const float hh = std::clamp(pk, 0.0f, 1.0f) * (wf_h * 0.44f);
            dl->AddLine(ImVec2(px, mid_y - hh), ImVec2(px, mid_y + hh), wave_col, 1.1f);
        }
    }

    // Live audio playhead inside waveform
    const float live_ph_norm = ch.seq->live_playhead_norm();
    if (live_ph_norm >= 0.0f && live_ph_norm <= 1.0f) {
        const float abs_f = live_ph_norm * static_cast<float>(total_nf);
        const float rel = std::clamp((abs_f - static_cast<float>(rs)) / static_cast<float>(span_nf), 0.0f, 1.0f);
        const float px = p0.x + rel * wf_w;
        dl->AddLine(ImVec2(px, p0.y), ImVec2(px, p1.y), IM_COL32(224, 96, 20, 255), 2.2f);
    }

    // Click waveform to audition exact source slice!
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const float rel = std::clamp((ImGui::GetMousePos().x - p0.x) / std::max(1.0f, wf_w), 0.0f, 0.999f);
        const uint8_t hit = std::min<uint8_t>(n_slices - 1u, static_cast<uint8_t>(rel * static_cast<float>(n_slices)));
        uint32_t s0 = 0, e0 = 0;
        ch.seq->resolve_loop_deck_slice_range(hit, s0, e0);
        ch.seq->trigger_manual_raw(hit, 0.95f, 1.0f, false, s0, e0);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s (%.2fs) · Click any slice to audition raw audio",
                          ch.wav_filename.c_str(),
                          static_cast<double>(span_nf) / static_cast<double>(std::max(1u, clip->sample_rate())));
    }

    // ------------------------------------------------------------------------
    // ROW 2: LOOP BARS + SLICE COUNT + GRID/TRANSIENTS + PHASE SLIP-SHIFT
    // ------------------------------------------------------------------------
    ImGui::Spacing();
    ImGui::TextDisabled("Bars:");
    const float bar_opts[7] = {0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f};
    for (float bo : bar_opts) {
        ImGui::SameLine(0.0f, app.sc(2.0f));
        const bool act = (std::abs(ld.loop_bars - bo) < 0.05f);
        if (act) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char bl[16];
        std::snprintf(bl, sizeof(bl), "%.1gB##ldb%.1f", bo, bo);
        if (ImGui::Button(bl, ImVec2(0.0f, sh))) ld.loop_bars = bo;
        if (act) ImGui::PopStyleColor(2);
    }

    ImGui::SameLine(0.0f, app.sc(10.0f));
    ImGui::TextDisabled("Slices:");
    const uint8_t sl_opts[4] = {4, 8, 16, 32};
    for (uint8_t so : sl_opts) {
        ImGui::SameLine(0.0f, app.sc(2.0f));
        const bool act = (ld.num_slices == so);
        if (act) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.56f, 0.50f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char slb[16];
        std::snprintf(slb, sizeof(slb), "%u##lds%u", static_cast<unsigned>(so), static_cast<unsigned>(so));
        if (ImGui::Button(slb, ImVec2(app.sc(26.0f), sh))) {
            ld.reset_linear(so);
        }
        if (act) ImGui::PopStyleColor(2);
    }

    ImGui::SameLine(0.0f, app.sc(6.0f));
    if (ImGui::Button(ld.use_clip_transients ? "Cut: Transients" : "Cut: Beat Grid", ImVec2(0.0f, sh))) {
        ld.use_clip_transients = !ld.use_clip_transients;
        if (ld.use_clip_transients && clip->slices().size() < 2) {
            app.auto_chop_channel(app.selected_ch);
        }
    }

    // Phase Slip-Shift bar
    ImGui::TextDisabled("Phase Slip:");
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("<< -1B", ImVec2(0.0f, sh))) ld.slip_beats = std::clamp(ld.slip_beats - 1.0f, -32.0f, 32.0f);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("-1/8", ImVec2(0.0f, sh))) ld.slip_beats = std::clamp(ld.slip_beats - 0.5f, -32.0f, 32.0f);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("-1/16", ImVec2(0.0f, sh))) ld.slip_beats = std::clamp(ld.slip_beats - 0.25f, -32.0f, 32.0f);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    ImGui::SetNextItemWidth(app.sc(104.0f));
    ImGui::DragFloat("##ld_slip", &ld.slip_beats, 0.05f, -32.0f, 32.0f, "%+.2f B");
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("+1/16", ImVec2(0.0f, sh))) ld.slip_beats = std::clamp(ld.slip_beats + 0.25f, -32.0f, 32.0f);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("+1/8", ImVec2(0.0f, sh))) ld.slip_beats = std::clamp(ld.slip_beats + 0.5f, -32.0f, 32.0f);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("+1B >>", ImVec2(0.0f, sh))) ld.slip_beats = std::clamp(ld.slip_beats + 1.0f, -32.0f, 32.0f);
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("0##slip0", ImVec2(app.sc(24.0f), sh))) ld.slip_beats = 0.0f;

    ImGui::SameLine(0.0f, app.sc(12.0f));
    ImGui::TextDisabled("Rearrange:");
    ImGui::SameLine(0.0f, app.sc(4.0f));
    if (ImGui::Button("1..N", ImVec2(0.0f, sh))) ld.reset_linear(n_slices);
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("Shuffle", ImVec2(0.0f, sh))) {
        static uint32_t s_ld_seed = 0x51F2A9u;
        s_ld_seed = s_ld_seed * 1664525u + 1013904223u;
        ld.shuffle(s_ld_seed);
    }
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("Rev Order", ImVec2(0.0f, sh))) ld.reverse_order();
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("Mirror", ImVec2(0.0f, sh))) ld.mirror_half();
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("Half-Time", ImVec2(0.0f, sh))) ld.half_time_chop();
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("Drop Odd", ImVec2(0.0f, sh))) ld.drop_odd_slots();
    ImGui::SameLine(0.0f, app.sc(2.0f));
    if (ImGui::Button("Unmute", ImVec2(0.0f, sh))) {
        for (uint8_t i = 0; i < n_slices; ++i) ld.slots[i].muted = false;
    }

    ImGui::Separator();

    // ------------------------------------------------------------------------
    // NON-DESTRUCTIVE SLICE RE-ARRANGER DECK (DRAG-SWAP + MUTE/REV/STUTTER/PITCH)
    // ------------------------------------------------------------------------
    ImGui::BeginChild("##LoopDeckSlotGrid", ImVec2(0.0f, 0.0f), false);
    const int cols_per_row = (n_slices <= 4) ? 4 : 8;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float gap = app.sc(5.0f);
    const float card_w = std::max(app.sc(92.0f), (avail_w - gap * static_cast<float>(cols_per_row - 1)) / static_cast<float>(cols_per_row));
    const float card_h = app.sc(118.0f);

    for (uint8_t i = 0; i < n_slices; ++i) {
        if (i % cols_per_row != 0) ImGui::SameLine(0.0f, gap);
        auto& sl = ld.slots[i];
        const bool is_live = (live_slot == static_cast<int32_t>(i));
        const auto& pal = kCadPalette[sl.source_slice % kNumCadColors];

        ImGui::PushID(4000 + i);
        if (is_live) {
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.92f, 0.48f, 0.06f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.2f);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(pal.r, pal.g, pal.b, sl.muted ? 0.25f : 0.72f));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.2f);
        }
        ImGui::PushStyleColor(ImGuiCol_ChildBg,
            sl.muted ? ImVec4(0.91f, 0.92f, 0.94f, 0.85f)
                     : (is_live ? ImVec4(pal.r, pal.g, pal.b, 0.16f)
                                : ImVec4(0.98f, 0.99f, 1.0f, 1.0f)));

        ImGui::BeginChild("##ldslot", ImVec2(card_w, card_h), true, ImGuiWindowFlags_NoScrollbar);

        // Top row: Slot # -> Source Slice badge (Drag-and-Drop to swap!)
        char hdr[24];
        std::snprintf(hdr, sizeof(hdr), "%02u -> S%02u",
                      static_cast<unsigned>(i + 1u), static_cast<unsigned>(sl.source_slice + 1u));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pal.r, pal.g, pal.b, sl.muted ? 0.28f : 0.88f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button(hdr, ImVec2(-1.0f, app.sc(22.0f)))) {
            uint32_t s0 = 0, e0 = 0;
            ch.seq->resolve_loop_deck_slice_range(sl.source_slice, s0, e0);
            const float pr = std::pow(2.0f, static_cast<float>(sl.pitch_semi) / 12.0f);
            ch.seq->trigger_manual_raw(sl.source_slice, std::clamp(sl.gain, 0.05f, 1.5f), pr, sl.reverse, s0, e0);
        }
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Click: Audition slice\nDrag onto another slot: Swap slices\nMouse Wheel: Pick source slice");
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel > 0.1f) sl.source_slice = static_cast<uint8_t>((sl.source_slice + 1u) % n_slices);
            else if (wheel < -0.1f) sl.source_slice = static_cast<uint8_t>((sl.source_slice + n_slices - 1u) % n_slices);
        }
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            uint8_t payload = i;
            ImGui::SetDragDropPayload("LOOPDECK_SLOT", &payload, sizeof(payload));
            ImGui::Text("Swap Slot %02u (S%02u)", static_cast<unsigned>(i + 1u), static_cast<unsigned>(sl.source_slice + 1u));
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("LOOPDECK_SLOT")) {
                const uint8_t src_i = *static_cast<const uint8_t*>(pl->Data);
                if (src_i < n_slices && src_i != i) {
                    std::swap(ld.slots[src_i], ld.slots[i]);
                }
            }
            ImGui::EndDragDropTarget();
        }

        // Source quick -/+ & Mute / Rev / Stutter toggles
        const float bw3 = (ImGui::GetContentRegionAvail().x - app.sc(4.0f)) / 3.0f;
        if (sl.muted) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.24f, 0.20f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("M", ImVec2(bw3, app.sc(20.0f)))) sl.muted = !sl.muted;
        if (sl.muted) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(2.0f));
        if (sl.reverse) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.50f, 0.10f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("R", ImVec2(bw3, app.sc(20.0f)))) sl.reverse = !sl.reverse;
        if (sl.reverse) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(2.0f));
        if (sl.stutter > 1) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.48f, 0.32f, 0.78f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char stlbl[8];
        std::snprintf(stlbl, sizeof(stlbl), "%ux", static_cast<unsigned>(sl.stutter));
        if (ImGui::Button(stlbl, ImVec2(bw3, app.sc(20.0f)))) {
            sl.stutter = (sl.stutter == 1) ? 2 : ((sl.stutter == 2) ? 4 : 1);
        }
        if (sl.stutter > 1) ImGui::PopStyleColor(2);

        // Source slice selector, Pitch & Gain
        int src_v = static_cast<int>(sl.source_slice) + 1;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragInt("##src", &src_v, 0.15f, 1, static_cast<int>(n_slices), "Src %d")) {
            sl.source_slice = static_cast<uint8_t>(std::clamp(src_v - 1, 0, static_cast<int>(n_slices) - 1));
        }
        int pit_v = static_cast<int>(sl.pitch_semi);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragInt("##pit", &pit_v, 0.2f, -12, 12, "%+d st")) {
            sl.pitch_semi = static_cast<int8_t>(std::clamp(pit_v, -12, 12));
        }
        int gn_pct = static_cast<int>(std::lround(sl.gain * 100.0f));
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::DragInt("##gn", &gn_pct, 1.5f, 0, 150, "%d%%")) {
            sl.gain = std::clamp(static_cast<float>(gn_pct) * 0.01f, 0.0f, 1.5f);
        }

        ImGui::EndChild();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
        ImGui::PopID();
    }

    // Live phase progress bar at bottom
    if (ld.enabled && live_slot >= 0) {
        ImGui::Spacing();
        char ptxt[48];
        std::snprintf(ptxt, sizeof(ptxt), "Timeline Sync: Slot %d / %u (%.0f%%)",
                      live_slot + 1, static_cast<unsigned>(n_slices), live_phase * 100.0f);
        ImGui::ProgressBar(live_phase, ImVec2(-1.0f, app.sc(16.0f)), ptxt);
    }

    ImGui::EndChild();
    ImGui::EndChild();
}

} // namespace aethel_groove

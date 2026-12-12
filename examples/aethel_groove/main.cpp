#include "beatstep_hw_lab.hpp"
#include "faderport2_hw.hpp"
#include "fl_rack_view.hpp"
#include "groove_state.hpp"
#include "loop_deck_view.hpp"
#include "mixer_view.hpp"
#include "mod_tab_view.hpp"
#include "pattern_matrix_view.hpp"
#include "phrase_editor_view.hpp"
#include "sample_editor_view.hpp"
#include "sound_and_browser.hpp"
#include "synth_view.hpp"
#include "tracker_view.hpp"
#include "universal_midi_host.hpp"

#include "audio_core/ui/theme.hpp"
#include "backends/desktop/desktop_backend.hpp"
#if defined(AUDIO_CORE_HAS_PIPEWIRE)
#include "backends/pipewire/pipewire_backend.hpp"
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

namespace {

aethel_groove::GrooveApp* g_drop_app = nullptr;

void on_files_dropped(GLFWwindow* /*window*/, int count, const char** paths) {
    if (!g_drop_app || count <= 0 || !paths) return;
    int target_ch = g_drop_app->selected_ch;
    for (int i = 0; i < count; ++i) {
        if (!paths[i]) continue;
        std::string p(paths[i]);
        std::string ext = std::filesystem::path(p).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        if (ext == ".wasm") {
            g_drop_app->load_wasm_auto(g_drop_app->selected_ch, p);
        } else if (ext == ".xrns") {
            if (g_drop_app->import_renoise_xrns(p)) {
                g_drop_app->view = aethel_groove::Perspective::RenoiseTracker;
                g_drop_app->last_seq_view = aethel_groove::Perspective::RenoiseTracker;
            }
        } else if (ext == ".xrni") {
            if (g_drop_app->import_renoise_xrni(g_drop_app->selected_ch, p)) {
                g_drop_app->view = aethel_groove::Perspective::SampleEditor;
                g_drop_app->last_inst_view = aethel_groove::Perspective::SampleEditor;
            }
        } else if (ext == ".mid" || ext == ".midi" || ext == ".xrnp") {
            if (g_drop_app->import_phrase_file(g_drop_app->selected_ch, g_drop_app->phrase_edit_slot, p, true)) {
                g_drop_app->view = aethel_groove::Perspective::PhraseEditor;
                g_drop_app->last_inst_view = aethel_groove::Perspective::PhraseEditor;
            }
        } else {
            if (target_ch >= g_drop_app->num_channels) target_ch = 0;
            g_drop_app->load_sample_into_channel(target_ch, p);
            ++target_ch;
        }
    }
}

// Global Computer MIDI Keyboard (Active in BOTH FL Rack AND Renoise Tracker!)
// Key-Down = Note-On (with real sustain), Key-Up = Note-Off (real ADSR release)
// - Tracker Mode: enters note at cursor row & advances by edit_step
// - FL Rack Mode:
//     * REC armed + playing -> live records quantized Note-On & OFF into pattern
//     * Alt + Key -> sets pitch of currently selected FL step
//     * Otherwise -> live jam over beat!
void handle_global_piano_keyboard(aethel_groove::GrooveApp& app) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || io.KeyCtrl || io.KeyShift) return;

    if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket) || ImGui::IsKeyPressed(ImGuiKey_KeypadDivide)) {
        app.tracker_octave = std::clamp(app.tracker_octave - 1, 1, 6);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightBracket) || ImGui::IsKeyPressed(ImGuiKey_KeypadMultiply)) {
        app.tracker_octave = std::clamp(app.tracker_octave + 1, 1, 6);
    }

    struct KeyNote { ImGuiKey key; int semitone_offset; };
    static constexpr KeyNote kPianoKeys[] = {
        {ImGuiKey_Z,  0}, {ImGuiKey_S,  1}, {ImGuiKey_X,  2}, {ImGuiKey_D,  3},
        {ImGuiKey_C,  4}, {ImGuiKey_V,  5}, {ImGuiKey_G,  6}, {ImGuiKey_B,  7},
        {ImGuiKey_H,  8}, {ImGuiKey_N,  9}, {ImGuiKey_J, 10}, {ImGuiKey_M, 11},
        {ImGuiKey_Q, 12}, {ImGuiKey_2, 13}, {ImGuiKey_W, 14}, {ImGuiKey_3, 15},
        {ImGuiKey_E, 16}, {ImGuiKey_R, 17}, {ImGuiKey_5, 18}, {ImGuiKey_T, 19},
        {ImGuiKey_6, 20}, {ImGuiKey_Y, 21}, {ImGuiKey_7, 22}, {ImGuiKey_U, 23},
    };
    static constexpr int kKeyCount = static_cast<int>(sizeof(kPianoKeys) / sizeof(kPianoKeys[0]));

    const int active_ch = (app.view == aethel_groove::Perspective::RenoiseTracker)
        ? app.tracker_ch : app.selected_ch;
    auto& ch = app.channels[active_ch];
    auto& pat = app.effective_pattern_for_edit(active_ch, app.active_pattern);
    const bool use_slice_keys =
        (ch.kind == aethel_groove::ChannelKind::SampleSlot &&
         ch.seq->clip() && ch.seq->clip()->slices().size() > 1 &&
         (app.view == aethel_groove::Perspective::SampleEditor || ch.sample_keys_as_slices));

    int held_count = 0;
    for (int i = 0; i < kKeyCount; ++i) {
        if (app.held_keys_midi[i] >= 0) ++held_count;
    }

    // 1. Key-Down -> Polyphonic Note-On & Multi-Key Chord Recording (or direct MPC/Renoise Slice-to-Keys!)
    for (int k = 0; k < kKeyCount; ++k) {
        if (ImGui::IsKeyPressed(kPianoKeys[k].key, false)) {
            if (use_slice_keys) {
                const int n_sl = static_cast<int>(ch.seq->clip()->slices().size());
                const int max_bank = std::max(0, (n_sl - 1) / 16);
                app.sample_pad_bank = std::clamp(app.sample_pad_bank, 0, max_bank);
                const int sl_idx = (app.sample_pad_bank * 16) + k;
                if (sl_idx < n_sl) {
                    app.sample_sel_slice = sl_idx;
                    app.audition_slice(active_ch, sl_idx, 0.92f);
                    if (app.rec_armed) {
                        if (app.is_playing) {
                            const int live_s = static_cast<int>(app.live_step_index());
                            pat.set_step(static_cast<size_t>(live_s), static_cast<uint32_t>(sl_idx), 0.92f, 1.0f);
                            app.selected_step = live_s;
                            app.tracker_row = live_s;
                        } else if (app.view == aethel_groove::Perspective::RenoiseTracker) {
                            app.push_undo("Enter Slice");
                            const int r = app.tracker_row;
                            const size_t nc = static_cast<size_t>(std::clamp(app.tracker_note_col, 0, static_cast<int>(ch.seq->note_cols()) - 1));
                            pat.set_note_col(static_cast<size_t>(r), nc, static_cast<uint32_t>(sl_idx), 0.92f, 1.0f);
                            app.selected_ch = active_ch;
                            app.selected_step = r;
                            app.tracker_row = (r + app.tracker_edit_step) % app.num_steps;
                        } else if (app.view == aethel_groove::Perspective::PhraseEditor) {
                            auto& ph = ch.seq->phrase(static_cast<size_t>(std::clamp(app.phrase_edit_slot, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1)));
                            const int nl = std::clamp(static_cast<int>(ph.num_lines), 1, static_cast<int>(audio_core::sequencer::RtPhrase::kMaxLines));
                            const int r = std::clamp(app.phrase_cursor_row, 0, nl - 1);
                            const int c = std::clamp(app.phrase_cursor_col, 0, 3);
                            ph.set_slice(static_cast<uint32_t>(r), static_cast<size_t>(c), static_cast<uint16_t>(sl_idx), 0.92f);
                            app.phrase_cursor_row = (r + 1) % nl;
                        } else if (app.view == aethel_groove::Perspective::FlRack) {
                            app.push_undo("Enter Slice");
                            const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
                            pat.set_step(static_cast<size_t>(s), static_cast<uint32_t>(sl_idx), 0.92f, 1.0f);
                            app.selected_step = (s + 1) % app.num_steps;
                            app.tracker_row = app.selected_step;
                        }
                    } else if (app.view == aethel_groove::Perspective::FlRack && io.KeyAlt) {
                        const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
                        pat.set_step(static_cast<size_t>(s), static_cast<uint32_t>(sl_idx), 0.92f, 1.0f);
                    }
                }
                continue;
            }
            int midi = 48;
            if (app.is_sfz_drum_kit(active_ch)) {
                auto inst = ch.synth->sfz().instrument();
                if (inst && !inst->drum_keys.empty()) {
                    midi = inst->drum_keys[static_cast<size_t>(k) % inst->drum_keys.size()];
                }
            } else {
                const int raw_midi = std::clamp((app.tracker_octave + 1) * 12 + kPianoKeys[k].semitone_offset, 12, 96);
                midi = aethel_groove::quantize_midi_to_scale(raw_midi, app.scale_root, app.scale_type);
            }
            // If user holds a second key simultaneously, auto-enable polyphony on this channel so chords ring out!
            if (held_count > 0) {
                if (ch.kind == aethel_groove::ChannelKind::SynthVoice && ch.synth &&
                    ch.synth->voice_mode.load(std::memory_order_relaxed) != static_cast<int>(aethel_groove::SynthVoiceMode::Poly)) {
                    ch.synth->voice_mode.store(static_cast<int>(aethel_groove::SynthVoiceMode::Poly), std::memory_order_relaxed);
                } else if (ch.seq->voice_mode() == audio_core::sequencer::VoiceMode::Monophonic) {
                    ch.seq->set_voice_mode(audio_core::sequencer::VoiceMode::Polyphonic);
                }
            }
            app.held_key_index = k;
            app.held_key_midi = midi;
            app.held_keys_midi[k] = midi;
            app.set_brush_midi(midi);
            app.audition_channel(active_ch, midi, 0.90f, true);

            if (app.rec_armed) {
                const int max_cols = static_cast<int>(audio_core::sequencer::StepTrigger::kMaxNoteCols);
                if (app.is_playing) {
                    // Polyphonic Live Quantized Recording (simultaneous keys fill Columns 0..3!)
                    const int live_s = static_cast<int>(app.live_step_index());
                    int target_row = live_s;
                    int target_col = (app.view == aethel_groove::Perspective::RenoiseTracker)
                        ? std::clamp(app.tracker_note_col, 0, static_cast<int>(ch.seq->note_cols()) - 1) : 0;
                    if (held_count > 0 && app.chord_entry_row >= 0 && app.chord_entry_col_next < max_cols) {
                        target_row = app.chord_entry_row;
                        target_col = app.chord_entry_col_next;
                        if (target_col >= static_cast<int>(ch.seq->note_cols())) {
                            app.set_track_note_cols(active_ch, target_col + 1);
                        }
                        app.chord_entry_col_next = std::min(max_cols, target_col + 1);
                    } else {
                        app.chord_entry_row = live_s;
                        app.chord_entry_col_next = std::min(max_cols, target_col + 1);
                    }
                    pat.set_note_col(static_cast<size_t>(target_row), static_cast<size_t>(target_col),
                                     0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                    app.rec_note_on_step = live_s;
                    app.selected_step = live_s;
                    app.tracker_row = live_s;
                } else if (app.view == aethel_groove::Perspective::RenoiseTracker) {
                    // Renoise Polyphonic Step-Entry: holding multiple keys writes a chord across Columns 0..3 on the SAME row!
                    const int cur_cols = static_cast<int>(ch.seq->note_cols());
                    if (held_count == 0 || app.chord_entry_row < 0) {
                        app.push_undo("Enter Note");
                        const int r = app.tracker_row;
                        const int nc = std::clamp(app.tracker_note_col, 0, cur_cols - 1);
                        if (nc == 0) {
                            auto& st = pat.steps[r];
                            const uint8_t prev_rat = st.active ? st.ratchet_count : 1;
                            const float prev_cut = st.active ? st.filter_cutoff : 20000.0f;
                            pat.set_step(static_cast<size_t>(r), 0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi),
                                         100, false, 0.0f, 0.0f, 0.0f, 0,
                                         prev_cut, 0.707f, audio_core::dsp::FilterType::Lowpass,
                                         0.0f, 0.0f, 0.0f, 0.0f, prev_rat, 0.82f);
                        } else {
                            pat.set_note_col(static_cast<size_t>(r), static_cast<size_t>(nc),
                                             0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                        }
                        app.chord_entry_row = r;
                        app.chord_entry_col_next = nc + 1;
                        app.selected_ch = active_ch;
                        app.selected_step = r;
                        app.tracker_row = (r + app.tracker_edit_step) % app.num_steps;
                    } else if (app.chord_entry_col_next < max_cols) {
                        const int r = std::clamp(app.chord_entry_row, 0, app.num_steps - 1);
                        const int nc = app.chord_entry_col_next;
                        if (nc >= cur_cols) {
                            app.set_track_note_cols(active_ch, nc + 1);
                        }
                        pat.set_note_col(static_cast<size_t>(r), static_cast<size_t>(nc),
                                         0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                        app.chord_entry_col_next = nc + 1;
                    }
                } else if (app.view == aethel_groove::Perspective::PhraseEditor) {
                    // Enter note offset (or slice in Slices mode) right into the active Phrase cell!
                    auto& ph = ch.seq->phrase(static_cast<size_t>(std::clamp(app.phrase_edit_slot, 0, static_cast<int>(audio_core::sequencer::StepSequencer::kMaxPhrases) - 1)));
                    const int nl = std::clamp(static_cast<int>(ph.num_lines), 1, static_cast<int>(audio_core::sequencer::RtPhrase::kMaxLines));
                    const int r = std::clamp(app.phrase_cursor_row, 0, nl - 1);
                    const int c = std::clamp(app.phrase_cursor_col, 0, 3);
                    if (ph.mode == audio_core::sequencer::PhraseMode::Slices) {
                        ph.set_slice(static_cast<uint32_t>(r), static_cast<size_t>(c), static_cast<uint16_t>(k % 16), 0.90f);
                    } else {
                        const int off = std::clamp(midi - aethel_groove::kRootMidiNote, -36, 36);
                        ph.set_note(static_cast<uint32_t>(r), static_cast<size_t>(c), static_cast<int8_t>(off), 0.90f);
                    }
                    app.phrase_cursor_row = (r + 1) % nl;
                } else if (app.view == aethel_groove::Perspective::FlRack) {
                    // FL Rack Keyboard Step-Entry (also supports polyphonic chord hits on the same step!)
                    if (held_count == 0 || app.chord_entry_row < 0) {
                        app.push_undo("Enter FL Step");
                        const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
                        auto& st = pat.steps[s];
                        const uint8_t prev_rat = st.active ? st.ratchet_count : 1;
                        const float prev_cut = st.active ? st.filter_cutoff : 20000.0f;
                        pat.set_step(static_cast<size_t>(s), 0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi),
                                     100, false, 0.0f, 0.0f, 0.0f, 0,
                                     prev_cut, 0.707f, audio_core::dsp::FilterType::Lowpass,
                                     0.0f, 0.0f, 0.0f, 0.0f, prev_rat, 0.82f);
                        app.chord_entry_row = s;
                        app.chord_entry_col_next = 1;
                        app.selected_step = (s + 1) % app.num_steps;
                        app.tracker_row = app.selected_step;
                    } else if (app.chord_entry_col_next < max_cols) {
                        const int s = std::clamp(app.chord_entry_row, 0, app.num_steps - 1);
                        const int nc = app.chord_entry_col_next;
                        if (nc >= static_cast<int>(ch.seq->note_cols())) {
                            app.set_track_note_cols(active_ch, nc + 1);
                        }
                        pat.set_note_col(static_cast<size_t>(s), static_cast<size_t>(nc),
                                         0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                        app.chord_entry_col_next = nc + 1;
                    }
                }
            } else if (app.view == aethel_groove::Perspective::FlRack && io.KeyAlt) {
                // Alt + Key in FL Rack -> directly pitch-lock the selected step even in Jam mode!
                const int s = std::clamp(app.selected_step, 0, app.num_steps - 1);
                if (!pat.steps[s].active) {
                    pat.set_step(static_cast<size_t>(s), 0, 0.90f, aethel_groove::midi_to_pitch_ratio(midi));
                } else {
                    pat.steps[s].pitch_ratio = aethel_groove::midi_to_pitch_ratio(midi);
                }
            }
            ++held_count;
        }
    }

    // 2. Per-Key Polyphonic Key-Up -> Releases ONLY the released note's voice while other chord keys keep sustaining!
    bool any_still_held = false;
    for (int k = 0; k < kKeyCount; ++k) {
        if (app.held_keys_midi[k] < 0) continue;
        if (ImGui::IsKeyReleased(kPianoKeys[k].key)) {
            const int rel_midi = app.held_keys_midi[k];
            app.held_keys_midi[k] = -1;
            const bool is_synth_drone = (ch.kind == aethel_groove::ChannelKind::SynthVoice &&
                                         ch.synth && ch.synth->drone_hold.load(std::memory_order_relaxed));
            const bool is_drum_sfz = app.is_sfz_drum_kit(active_ch);
            const bool gated_voice = !is_synth_drone && !is_drum_sfz &&
                                     ((ch.kind == aethel_groove::ChannelKind::SynthVoice) ||
                                      ch.seq->is_amp_env_enabled() ||
                                      ch.seq->is_loop_clip() ||
                                      ch.seq->active_phrase_id() > 0);
            if (gated_voice) {
                app.release_channel_note(active_ch, rel_midi);
                if ((app.view == aethel_groove::Perspective::FlRack ||
                     app.view == aethel_groove::Perspective::RenoiseTracker ||
                     app.view == aethel_groove::Perspective::SynthEditor) &&
                    app.rec_armed && app.is_playing) {
                    const int live_s = static_cast<int>(app.live_step_index());
                    if (live_s != app.rec_note_on_step && !pat.steps[live_s].active && held_count <= 1) {
                        pat.set_note_off(static_cast<size_t>(live_s));
                    }
                }
            }
        } else {
            any_still_held = true;
        }
    }
    if (!any_still_held) {
        app.held_key_index = -1;
        app.held_key_midi = -1;
        app.chord_entry_row = -1;
        app.chord_entry_col_next = 0;
        app.rec_note_on_step = -1;
    }
}

std::filesystem::path get_executable_dir(const char* argv0) {
    std::error_code ec;
#if defined(_WIN32)
    char buf[MAX_PATH * 4]{};
    DWORD len = GetModuleFileNameA(nullptr, buf, static_cast<DWORD>(sizeof(buf) - 1));
    if (len > 0 && len < sizeof(buf)) {
        return std::filesystem::path(buf).parent_path();
    }
#elif defined(__linux__)
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !exe.empty()) return exe.parent_path();
#endif
    if (argv0 && *argv0) {
        auto p = std::filesystem::weakly_canonical(std::filesystem::path(argv0), ec);
        if (!ec && !p.empty()) return p.parent_path();
    }
    return std::filesystem::current_path(ec);
}

std::string resolve_font_path(const std::filesystem::path& exe_dir, const char* filename) {
    std::error_code ec;
    const std::filesystem::path candidates[] = {
        exe_dir / "fonts" / filename,
        std::filesystem::path("fonts") / filename,
        std::filesystem::path("third_party/imgui/misc/fonts") / filename,
        exe_dir / "third_party/imgui/misc/fonts" / filename,
    };
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c, ec)) return c.string();
    }
    return {};
}

std::string resolve_preferred_ui_font(const std::filesystem::path& exe_dir) {
    std::error_code ec;
    // Prefer calm, crisp modern Regular sans-serif (Inter / Adwaita Sans / Cantarell) before heavy Roboto-Medium!
    const char* sys_candidates[] = {
        "/usr/share/fonts/adwaita-sans-fonts/AdwaitaSans-Regular.ttf",
        "/usr/share/fonts/inter/Inter-Regular.ttf",
        "/usr/share/fonts/google-inter/Inter-Regular.ttf",
        "/usr/share/fonts/abattis-cantarell-fonts/Cantarell-Regular.otf",
    };
    for (const char* p : sys_candidates) {
        if (std::filesystem::is_regular_file(p, ec)) return std::string(p);
    }
    std::string karla = resolve_font_path(exe_dir, "Karla-Regular.ttf");
    if (!karla.empty()) return karla;
    return resolve_font_path(exe_dir, "Roboto-Medium.ttf");
}

std::string resolve_preferred_mono_font(const std::filesystem::path& exe_dir) {
    std::error_code ec;
    const char* sys_candidates[] = {
        "/usr/share/fonts/adwaita-mono-fonts/AdwaitaMono-Regular.ttf",
        "/usr/share/fonts/jetbrains-mono-fonts/JetBrainsMono-Regular.ttf",
    };
    for (const char* p : sys_candidates) {
        if (std::filesystem::is_regular_file(p, ec)) return std::string(p);
    }
    return resolve_font_path(exe_dir, "Cousine-Regular.ttf");
}

} // namespace

int main(int argc, char** argv) {
    // Ensure portable releases (e.g., Windows ZIP) always resolve ./plugins and ./fonts next to the .exe
    const std::filesystem::path exe_dir = get_executable_dir(argc > 0 ? argv[0] : nullptr);
    {
        std::error_code ec;
        if (!std::filesystem::is_directory("plugins/wasm", ec) &&
            std::filesystem::is_directory(exe_dir / "plugins/wasm", ec)) {
            std::filesystem::current_path(exe_dir, ec);
        }
    }

    // Headless self-test mode: verify all compiled Sovereign .wasm plugins inside wasm3!
    if (argc > 1 && std::string(argv[1]) == "--verify-wasm") {
        const char* plugins[4] = {
            "plugins/wasm/dub_delay.wasm",
            "plugins/wasm/plate_reverb.wasm",
            "plugins/wasm/stereo_chorus.wasm",
            "plugins/wasm/wavefolder.wasm"
        };
        int ok_count = 0;
        std::array<float, 512> buf_l{}, buf_r{};
        for (const char* path : plugins) {
            aethel_groove::WasmFxBridge fx;
            if (!fx.load_plugin(path, 48000)) {
                std::cerr << "[FAIL] Could not load " << path << "\n";
                return 1;
            }
            for (size_t i = 0; i < 512; ++i) {
                const float v = (i < 64) ? std::sin(static_cast<float>(i) * 0.15f) * 0.5f : 0.0f;
                buf_l[i] = v; buf_r[i] = v;
            }
            for (int blk = 0; blk < 4; ++blk) fx.process_stereo(buf_l.data(), buf_r.data(), 512);
            if (fx.has_fault()) {
                std::cerr << "[FAIL] Trap in " << path << " (traps=" << fx.trap_count() << ")\n";
                return 1;
            }
            std::cout << "[OK] " << path << " (" << fx.num_params() << " params:";
            for (int p = 0; p < fx.num_params(); ++p) std::cout << " " << fx.param_label(p);
            std::cout << ", traps=0)\n";
            ++ok_count;
        }
        const char* synths[3] = {
            "plugins/wasm_synths/fm_dx_bell.wasm",
            "plugins/wasm_synths/karplus_pluck.wasm",
            "plugins/wasm_synths/acid_303.wasm"
        };
        int synth_ok = 0;
        for (const char* spath : synths) {
            aethel_groove::ChannelSynthEngine eng;
            eng.init(48000);
            if (!eng.load_wasm_synth(spath, 48000)) {
                std::cerr << "[FAIL] Could not load synth " << spath << "\n";
                return 1;
            }
            eng.note_on(220.0f, 0.92f, 0.0f, 20000.0f, 0.707f, audio_core::dsp::FilterType::Lowpass, 0.0f, 0.0f, 48000);
            float peak = 0.0f;
            for (int blk = 0; blk < 6; ++blk) {
                if (blk == 4) eng.note_off();
                eng.render_stereo(buf_l.data(), buf_r.data(), 512);
                for (size_t i = 0; i < 512; ++i) {
                    if (!std::isfinite(buf_l[i]) || !std::isfinite(buf_r[i])) {
                        std::cerr << "[FAIL] Non-finite sample in " << spath << "\n";
                        return 1;
                    }
                    peak = std::max(peak, std::max(std::abs(buf_l[i]), std::abs(buf_r[i])));
                }
            }
            if (eng.wasm_has_fault() || peak < 0.01f) {
                std::cerr << "[FAIL] Synth " << spath << " fault=" << eng.wasm_has_fault() << " peak=" << peak << "\n";
                return 1;
            }
            std::cout << "[OK] " << spath << " (" << eng.wasm_num_params() << " params:";
            for (int p = 0; p < eng.wasm_num_params(); ++p) std::cout << " " << eng.wasm_param_label(p);
            std::cout << ", peak=" << peak << ", traps=0)\n";
            ++synth_ok;
        }
        std::cout << "[SUCCESS] Verified " << ok_count << "/4 WASM3 FX + " << synth_ok << "/3 WASM3 Synths!\n";
        return 0;
    }

    // Headless Airwindows MIT WASM3 Suite Verification (loads & runs EVERY plugin in plugins/wasm/airwindows/)
    if (argc > 1 && std::string(argv[1]) == "--verify-airwindows") {
        std::filesystem::path aw_dir = (argc > 2) ? std::filesystem::path(argv[2]) : std::filesystem::path("plugins/wasm/airwindows");
        std::error_code ec;
        if (!std::filesystem::is_directory(aw_dir, ec)) {
            std::cerr << "[FAIL] Airwindows WASM dir not found: " << aw_dir << "\n";
            return 1;
        }
        std::vector<std::filesystem::path> files;
        for (const auto& e : std::filesystem::directory_iterator(aw_dir, ec)) {
            if (e.is_regular_file(ec) && e.path().extension() == ".wasm") files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
        if (files.empty()) {
            std::cerr << "[FAIL] No .wasm files in " << aw_dir << "\n";
            return 1;
        }

        std::vector<float> in_l(512, 0.0f), in_r(512, 0.0f), out_l(512, 0.0f), out_r(512, 0.0f);
        for (size_t i = 0; i < 512; ++i) {
            const float env = (i == 0) ? 0.5f : 0.25f;
            in_l[i] = env * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / 48000.0f);
            in_r[i] = env * std::sin(2.0f * 3.14159265f * 330.0f * static_cast<float>(i) / 48000.0f);
        }

        int ok_cnt = 0;
        int fail_cnt = 0;
        int total_params = 0;
        for (const auto& fp : files) {
            audio_core::WasmDspPlugin plug;
            if (!plug.load_from_file(fp.string())) {
                std::cerr << "[FAIL] Load: " << fp.filename().string() << "\n";
                ++fail_cnt;
                continue;
            }
            plug.set_gas_limit_per_frame(12000.0);
            if (!plug.init(48000)) {
                std::cerr << "[FAIL] Init: " << fp.filename().string() << "\n";
                ++fail_cnt;
                continue;
            }
            const uint32_t np = plug.get_num_parameters();
            total_params += static_cast<int>(np);
            for (uint32_t p = 0; p < np; ++p) {
                (void)plug.get_parameter_name(p);
                const float cur = plug.get_parameter(p);
                plug.set_parameter(p, std::clamp(cur, 0.0f, 1.0f));
            }
            bool bad_sample = false;
            for (int blk = 0; blk < 2; ++blk) {
                plug.process_stereo(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 512);
                if (plug.has_fault() || plug.trap_count() > 0) break;
                for (size_t i = 0; i < 512; ++i) {
                    if (!std::isfinite(out_l[i]) || !std::isfinite(out_r[i])) {
                        bad_sample = true;
                        break;
                    }
                }
                if (bad_sample) break;
            }
            if (plug.has_fault() || plug.trap_count() > 0 || bad_sample) {
                std::cerr << "[FAIL] DSP: " << fp.filename().string()
                          << " fault=" << plug.has_fault()
                          << " traps=" << plug.trap_count()
                          << " err=" << (plug.last_error() ? plug.last_error() : "")
                          << " bad_sample=" << bad_sample << "\n";
                ++fail_cnt;
                continue;
            }
            ++ok_cnt;
        }
        std::cout << "[AIRWINDOWS WASM3] Verified " << ok_cnt << "/" << files.size()
                  << " plugins (" << total_params << " total params, failures=" << fail_cnt << ")\n";
        return (fail_cnt == 0) ? 0 : 1;
    }

    // Headless GrooveApp verification: Universal Auto-Diff Undo, Matrix Copy/Drag/Alias, Polyphony & Kit Roundtrip!
    if (argc > 1 && std::string(argv[1]) == "--verify-groove") {
        auto check = [](bool cond, const char* msg) -> bool {
            if (!cond) {
                std::cerr << "[FAIL] " << msg << "\n";
                return false;
            }
            return true;
        };

        aethel_groove::GrooveApp app;
        app.init();
        // Start clean in memory so user's saved kit never skews assertions
        app.num_patterns = 2;
        app.bpm = 124.0f;
        app.mixer.clock().set_bpm(124.0f);
        app.swing = 0.0f;
        app.channels[4].track->set_gain(0.85f);
        app.channels[4].track->set_mute(false);
        app.channels[4].ode_lpg->set_cutoff_hz(1800.0f);
        app.channels[4].synth->fm_amount.store(0.10f, std::memory_order_relaxed);
        app.master_chain->set_tube_drive(0.0f);
        app.channels[4].seq->set_note_cols(1);
        for (int p = 0; p < 4; ++p) app.channels[4].seq->pattern(p).clear();
        app.init_undo_baseline();

        // 1. Auto-diff parameter logging (ZERO explicit push_undo calls!)
        app.bpm = 136.0f;
        app.mixer.clock().set_bpm(136.0f);
        app.poll_auto_undo(false, true, false);
        if (!check(app.undo_stack.size() == 1, "BPM auto-logged")) return 1;

        app.channels[4].track->set_gain(0.42f);
        app.poll_auto_undo(false, true, false);
        app.channels[4].ode_lpg->set_cutoff_hz(420.0f);
        app.poll_auto_undo(false, true, false);
        app.channels[4].synth->fm_amount.store(0.75f, std::memory_order_relaxed);
        app.poll_auto_undo(false, true, false);
        app.master_chain->set_tube_drive(0.60f);
        app.poll_auto_undo(false, true, false);
        app.channels[4].track->set_mute(true);
        app.poll_auto_undo(false, true, false);
        if (!check(app.undo_stack.size() == 6, "All 6 diverse parameter changes logged")) return 1;

        // Gesture coalescing: dragging slider for 5 frames -> commits ONLY 1 entry on release!
        for (int f = 0; f < 5; ++f) {
            app.channels[4].ode_lpg->set_cutoff_hz(500.0f + f * 200.0f);
            app.poll_auto_undo(true, false, false);
        }
        if (!check(app.undo_stack.size() == 6, "Mid-drag must not spam undo stack")) return 1;
        app.poll_auto_undo(false, true, false);
        if (!check(app.undo_stack.size() == 7, "Drag release commits exactly 1 undo step")) return 1;

        // Undo back through ALL 7 steps & Redo forward!
        if (!check(app.undo() && std::abs(app.channels[4].ode_lpg->cutoff_hz() - 420.0f) < 1.0f, "Undo coalesced drag")) return 1;
        if (!check(app.undo() && !app.channels[4].track->is_muted(), "Undo mute")) return 1;
        if (!check(app.undo() && std::abs(app.master_chain->tube_drive() - 0.0f) < 1e-3f, "Undo 2-Bus tube")) return 1;
        if (!check(app.undo() && std::abs(app.channels[4].synth->fm_amount.load() - 0.10f) < 1e-3f, "Undo synth FM")) return 1;
        if (!check(app.undo() && std::abs(app.channels[4].ode_lpg->cutoff_hz() - 1800.0f) < 1.0f, "Undo ODE cutoff")) return 1;
        if (!check(app.undo() && std::abs(app.channels[4].track->gain() - 0.85f) < 1e-3f, "Undo mixer gain")) return 1;
        if (!check(app.undo() && std::abs(app.bpm - 124.0f) < 1e-2f, "Undo BPM")) return 1;
        if (!check(app.redo() && std::abs(app.bpm - 136.0f) < 1e-2f, "Redo BPM")) return 1;

        // 2. Track Polyphony + Matrix Copy/Paste/Alias + Vertical Drag-Fill + Auto-Expand Patterns + Delete Promotion!
        app.set_track_note_cols(4, 3);
        app.channels[4].seq->pattern(0).set_note_col(0, 0, 0, 0.9f, 1.0f);
        app.channels[4].seq->pattern(0).set_note_col(0, 1, 0, 0.85f, std::pow(2.0f, 3.0f / 12.0f));
        app.channels[4].seq->pattern(0).set_note_col(0, 2, 0, 0.80f, std::pow(2.0f, 7.0f / 12.0f));
        app.poll_auto_undo(false, true, false);

        // Matrix Copy & Paste as Alias into P2 (index 1)
        app.copy_matrix_range(0, 0, 4, 4);
        app.paste_matrix_at(1, 4, true);
        app.poll_auto_undo(false, true, false);
        if (!check(app.channels[4].seq->pattern_alias_source(1) == 0, "Matrix Paste as Alias -> P1")) return 1;
        if (!check(app.effective_pattern_for_view(4, 1).steps[0].active_note_count() == 3, "Alias mirrors 3-note chord")) return 1;

        // Vertical Drag-Down Copy past end of patterns (P1 -> P4, auto-creating P3 & P4!)
        app.fill_matrix_block_vertical(0, 0, 4, 4, 3, false);
        app.poll_auto_undo(false, true, false);
        if (!check(app.num_patterns == 4, "Drag-Down auto-expanded to 4 patterns")) return 1;
        if (!check(!app.channels[4].seq->is_pattern_aliased(3), "Drag-Down Copy created independent P4")) return 1;
        if (!check(app.channels[4].seq->pattern(3).steps[0].active_note_count() == 3, "Drag-Down copied 3-note chord into P4")) return 1;

        // Vertical Drag-Down Alias on P1 -> P2..P3
        app.fill_matrix_block_vertical(0, 0, 4, 4, 2, true);
        app.poll_auto_undo(false, true, false);
        if (!check(app.channels[4].seq->pattern_alias_source(2) == 0, "Drag-Down Alias linked P3 = P1")) return 1;

        // Delete Master P1 -> MUST promote P2 to new master (index 0) and repoint P3 (now index 1) to it!
        app.delete_pattern(0);
        app.poll_auto_undo(false, true, false);
        if (!check(app.num_patterns == 3, "Delete pattern decremented count")) return 1;
        if (!check(!app.channels[4].seq->is_pattern_aliased(0), "Promoted alias is now unique master")) return 1;
        if (!check(app.channels[4].seq->pattern(0).steps[0].active_note_count() == 3, "Promoted master kept chord")) return 1;
        if (!check(app.channels[4].seq->pattern_alias_source(1) == 0, "Remaining alias repointed to promoted master")) return 1;

        // Undo Delete Pattern -> restores all 4 patterns & original aliases!
        if (!check(app.undo() && app.num_patterns == 4 && app.channels[4].seq->pattern_alias_source(2) == 0, "Undo Delete Pattern restored aliases")) return 1;

        // 3. Kit Save / Load Roundtrip preserving PAT_ALIAS, CH_COLS & POLYSTEP chords!
        const std::string tmp_kit = "/tmp/aethel_groove_verify_kit.txt";
        if (!check(app.save_kit(tmp_kit), "Save kit roundtrip")) return 1;
        aethel_groove::GrooveApp app2;
        app2.init();
        if (!check(app2.load_kit(tmp_kit), "Load kit roundtrip")) return 1;
        std::error_code ec;
        std::filesystem::remove(tmp_kit, ec);
        if (!check(app2.channels[4].seq->note_cols() == 3, "Roundtrip preserved 3 poly note columns")) return 1;
        if (!check(app2.channels[4].seq->pattern(0).steps[0].active_note_count() == 3, "Roundtrip preserved 3-note chord")) return 1;
        if (!check(app2.channels[4].seq->pattern_alias_source(2) == 0, "Roundtrip preserved PAT_ALIAS")) return 1;

        // 4. Phrase Library Archive (104+ Presets), Scale-Fit, Stamp-to-Pattern, Grab/Mutate, .mid & .xrnp Roundtrip!
        const auto& lib = aethel_groove::get_phrase_library();
        if (!check(lib.size() >= 104, "Phrase library has >= 104 curated presets")) return 1;
        size_t amen_gm_idx = lib.size();
        size_t dub_chord_idx = lib.size();
        size_t melody_idx = lib.size();
        bool found_bristol = false;
        bool found_gamelan = false;
        bool found_reich = false;
        for (size_t i = 0; i < lib.size(); ++i) {
            audio_core::sequencer::RtPhrase ph{};
            lib[i].build(ph, 16);
            if (!check(ph.has_any_active(), lib[i].name)) return 1;
            if (!check(ph.num_lines >= 1 && ph.num_lines <= audio_core::sequencer::RtPhrase::kMaxLines, "Phrase num_lines in range")) return 1;
            if (!check(ph.lpb >= 1 && ph.lpb <= 16, "Phrase LPB in range")) return 1;
            if (!check(ph.num_cols >= 1 && ph.num_cols <= 4, "Phrase num_cols in range")) return 1;
            const std::string nm(lib[i].name);
            if (amen_gm_idx == lib.size() && nm.find("Amen Break") != std::string::npos && lib[i].is_drum_gm) amen_gm_idx = i;
            if (dub_chord_idx == lib.size() && nm.find("Dub Techno Min9") != std::string::npos) dub_chord_idx = i;
            if (melody_idx == lib.size() && lib[i].category == aethel_groove::PhraseCat::Melody) melody_idx = i;
            if (nm.find("Bristol UK Bass") != std::string::npos) found_bristol = true;
            if (nm.find("Gamelan Kotekan") != std::string::npos) found_gamelan = true;
            if (nm.find("Steve Reich") != std::string::npos) found_reich = true;
        }
        if (!check(amen_gm_idx < lib.size() && dub_chord_idx < lib.size() && melody_idx < lib.size(), "Found Amen GM, Dub Chord & Melody presets")) return 1;
        if (!check(found_bristol && found_gamelan && found_reich, "Found new deep bangers (Bristol UK Bass, Gamelan Kotekan, Steve Reich)")) return 1;

        // Apply Melody with Scale-Fit ON (D Minor = root 2, type 1) -> verify all active notes quantize cleanly to D Minor!
        app2.scale_root = 2;
        app2.scale_type = 1;
        app2.phrase_lib_fit_scale = true;
        app2.apply_phrase_preset(4, 0, melody_idx, true, false);
        {
            const auto& ph = app2.channels[4].seq->phrase(0);
            for (uint32_t li = 0; li < ph.num_lines; ++li) {
                for (size_t ci = 0; ci < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++ci) {
                    const auto& n = ph.lines[li].cols[ci];
                    if (!n.active || n.is_slice) continue;
                    const int midi = aethel_groove::kRootMidiNote + static_cast<int>(n.note_offset);
                    const int q = aethel_groove::quantize_midi_to_scale(midi, app2.scale_root, app2.scale_type);
                    if (!check(midi == q, "Scale-fit locked melodic phrase note to active scale")) return 1;
                }
            }
        }

        // Apply GM Amen Break & Stamp -> Pattern + verify Undo restores pre-stamp state!
        app2.active_pattern = 0;
        app2.init_undo_baseline();
        app2.channels[0].seq->pattern(0).clear();
        app2.channels[0].seq->set_note_cols(1);
        app2.init_undo_baseline();
        app2.apply_phrase_preset(0, 1, amen_gm_idx, true, false);
        if (!check(app2.channels[0].seq->active_phrase_id() == 2, "Apply phrase armed Z02")) return 1;
        app2.stamp_phrase_to_pattern(0, 1, aethel_groove::kRootMidiNote);
        if (!check(app2.channels[0].seq->active_phrase_id() == 0, "Stamp unarmed phrase to prevent double-trigger")) return 1;
        if (!check(app2.channels[0].seq->note_cols() >= 2, "Stamp expanded GM Amen drum track to poly cols")) return 1;
        if (!check(app2.channels[0].seq->pattern(0).steps[0].active_note_count() >= 2, "Stamped Amen step 0 has multi-hit drums")) return 1;
        if (!check(app2.undo() && app2.channels[0].seq->active_phrase_id() == 2, "Undo Stamp restored armed Z02")) return 1;

        // Apply 4-note Dub Techno Min9 Chord & Stamp -> CH4
        app2.scale_type = 0;
        app2.apply_phrase_preset(4, 2, dub_chord_idx, true, false);
        app2.stamp_phrase_to_pattern(4, 2, aethel_groove::kRootMidiNote);
        if (!check(app2.channels[4].seq->note_cols() == 4, "Stamped Dub Techno Min9 expanded to 4 poly cols")) return 1;
        if (!check(app2.channels[4].seq->pattern(0).steps[0].active_note_count() == 4, "Stamped Min9 step 0 holds 4-voice chord")) return 1;

        // Native SMF Type 0 .mid Importer Verification (synthetic 3-note C minor chord at tick 0 + note at tick 240)
        {
            const std::string tmp_mid = "/tmp/aethel_groove_verify.mid";
            const std::vector<uint8_t> smf = {
                'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0x01,0xE0, // Format 0, 1 track, 480 TPQ
                'M','T','r','k', 0,0,0,25,
                0x00, 0x90, 48, 110, // tick 0: C-3 vel 110
                0x00, 0x90, 51, 100, // tick 0: D#3 vel 100
                0x00, 0x90, 55,  96, // tick 0: G-3 vel 96
                0x81, 0x70, 0x90, 60, 104, // +240 ticks (line 2 at 4LPB): C-4 vel 104
                0x00, 0x80, 48, 0,
                0x00, 0xFF, 0x2F, 0x00 // End of track
            };
            {
                std::ofstream out(tmp_mid, std::ios::binary);
                out.write(reinterpret_cast<const char*>(smf.data()), static_cast<std::streamsize>(smf.size()));
            }
            audio_core::sequencer::RtPhrase mph{};
            const bool mid_ok = aethel_groove::import_midi_file_to_phrase(tmp_mid, mph, false);
            std::filesystem::remove(tmp_mid, ec);
            if (!check(mid_ok, "Native .mid importer parsed SMF Type 0")) return 1;
            if (!check(mph.num_cols == 3, "MIDI importer captured 3-note chord columns")) return 1;
            if (!check(mph.lines[0].cols[0].active && mph.lines[0].cols[0].note_offset == 0, "MIDI chord root == 0")) return 1;
            if (!check(mph.lines[0].cols[1].active && mph.lines[0].cols[1].note_offset == 3, "MIDI chord minor 3rd == +3")) return 1;
            if (!check(mph.lines[0].cols[2].active && mph.lines[0].cols[2].note_offset == 7, "MIDI chord 5th == +7")) return 1;
            if (!check(mph.lines[2].cols[0].active && mph.lines[2].cols[0].note_offset == 12, "MIDI beat-and-a-half note at line 2 == +12")) return 1;
        }

        // Native Renoise .xrnp Phrase XML Importer Verification
        {
            const std::string tmp_xrnp = "/tmp/aethel_groove_verify.xrnp";
            {
                std::ofstream out(tmp_xrnp);
                out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    << "<InstrumentPhrase doc_version=\"0\">\n"
                    << "  <Name>RenoiseTestPhrase</Name>\n"
                    << "  <NumberOfLines>16</NumberOfLines>\n"
                    << "  <LPB>4</LPB>\n"
                    << "  <Looping>true</Looping>\n"
                    << "  <BaseNote>48</BaseNote>\n"
                    << "  <KeyTracking>Transpose</KeyTracking>\n"
                    << "  <VisibleNoteColumns>2</VisibleNoteColumns>\n"
                    << "  <Lines>\n"
                    << "    <Line index=\"0\"><NoteColumns>"
                    << "<NoteColumn><Note>C-4</Note><Volume>60</Volume><Delay>40</Delay></NoteColumn>"
                    << "<NoteColumn><Note>G-4</Note><Volume>50</Volume></NoteColumn>"
                    << "</NoteColumns></Line>\n"
                    << "    <Line index=\"4\"><NoteColumns>"
                    << "<NoteColumn><Note>OFF</Note></NoteColumn>"
                    << "</NoteColumns></Line>\n"
                    << "  </Lines>\n"
                    << "</InstrumentPhrase>\n";
            }
            audio_core::sequencer::RtPhrase xph{};
            const bool xrnp_ok = aethel_groove::import_xrnp_file_to_phrase(tmp_xrnp, xph);
            std::filesystem::remove(tmp_xrnp, ec);
            if (!check(xrnp_ok, "Native .xrnp importer parsed Renoise XML")) return 1;
            if (!check(xph.num_lines == 16 && xph.lpb == 4 && xph.num_cols == 2, "XRNP metadata (16L, 4LPB, 2 cols)")) return 1;
            if (!check(xph.lines[0].cols[0].active && xph.lines[0].cols[0].note_offset == 0, "XRNP C-4 with BaseNote 48 == offset 0")) return 1;
            if (!check(std::abs(xph.lines[0].cols[0].delay - 0.25f) < 0.02f, "XRNP hex delay 0x40 == 0.25")) return 1;
            if (!check(xph.lines[0].cols[1].active && xph.lines[0].cols[1].note_offset == 7, "XRNP G-4 == offset +7")) return 1;
            if (!check(xph.lines[4].cols[0].note_off, "XRNP line 4 OFF preserved")) return 1;
        }

        // Lossless .xrnp Export -> Import Roundtrip (including Aethel slice, ratchet, prob, reverse, cutoff, mode, swing, gate)
        {
            audio_core::sequencer::RtPhrase src{};
            src.clear();
            src.num_lines = 16;
            src.lpb = 4;
            src.set_name("VaultTest_v1");
            src.num_cols = 2;
            src.mode = audio_core::sequencer::PhraseMode::Slices;
            src.swing = 0.24f;
            src.gate = 0.72f;
            src.loop = true;

            src.set_slice(0, 0, 5, 0.88f, 75, 3, true, 0.125f, 1450.0f);
            src.set_note(0, 1, 7, 0.64f, 100, 1, false, 0.0f, 20000.0f);
            src.set_off(8, 0);

            const std::string tmp_rt = "/tmp/aethel_groove_verify_roundtrip.xrnp";
            const bool exp_ok = aethel_groove::export_phrase_to_xrnp(src, tmp_rt);
            audio_core::sequencer::RtPhrase dst{};
            const bool imp_ok = exp_ok && aethel_groove::import_xrnp_file_to_phrase(tmp_rt, dst);
            std::filesystem::remove(tmp_rt, ec);

            if (!check(exp_ok && imp_ok, "Lossless .xrnp export -> import roundtrip")) return 1;
            if (!check(std::string(dst.name) == "VaultTest_v1", "XRNP roundtrip preserved phrase name")) return 1;
            if (!check(dst.mode == audio_core::sequencer::PhraseMode::Slices, "XRNP roundtrip preserved Slices mode")) return 1;
            if (!check(std::abs(dst.swing - 0.24f) < 0.02f && std::abs(dst.gate - 0.72f) < 0.02f, "XRNP roundtrip preserved swing & gate")) return 1;
            if (!check(dst.lines[0].cols[0].is_slice && dst.lines[0].cols[0].slice_id == 5, "XRNP roundtrip preserved slice_id")) return 1;
            if (!check(dst.lines[0].cols[0].ratchet == 3 && dst.lines[0].cols[0].reverse, "XRNP roundtrip preserved ratchet & reverse")) return 1;
            if (!check(dst.lines[0].cols[0].probability == 75 && std::abs(dst.lines[0].cols[0].cutoff - 1450.0f) < 1.0f,
                       "XRNP roundtrip preserved probability & cutoff")) return 1;
            if (!check(dst.lines[0].cols[1].active && dst.lines[0].cols[1].note_offset == 7, "XRNP roundtrip preserved col 1 chord interval")) return 1;
            if (!check(dst.lines[8].cols[0].note_off, "XRNP roundtrip preserved OFF")) return 1;
        }

        // Grab Pattern -> Phrase Slot + Clone -> Next Free Z + Musical Variation Mutators
        {
            // CH4 pattern 0 currently holds the stamped 4-voice Dub Techno Min9 chord from step 724 above!
            const bool grab_ok = app2.capture_pattern_to_phrase(4, 3); // Z04
            if (!check(grab_ok, "Grab Pattern -> Phrase Slot Z04 succeeded")) return 1;
            const auto& grabbed = app2.channels[4].seq->phrase(3);
            if (!check(grabbed.has_any_active() && grabbed.num_cols == 4, "Grabbed phrase preserved 4-voice chord columns")) return 1;

            const int cloned_slot = app2.clone_phrase_to_next_slot(4, 3);
            if (!check(cloned_slot >= 0 && cloned_slot != 3, "Clone Phrase -> Next Free Slot allocated distinct Z slot")) return 1;
            if (!check(app2.channels[4].seq->phrase(cloned_slot).has_any_active(), "Cloned Z slot holds active notes")) return 1;

            const int8_t orig_note = app2.channels[4].seq->phrase(cloned_slot).lines[0].cols[0].note_offset;
            const int mut_slot = app2.mutate_phrase_slot(4, cloned_slot, "oct_up", false);
            if (!check(mut_slot == cloned_slot, "In-place oct_up mutation kept target slot")) return 1;
            if (!check(app2.channels[4].seq->phrase(mut_slot).lines[0].cols[0].note_offset == orig_note + 12,
                       "oct_up transposed phrase note +12 semitones")) return 1;

            const int rot_slot = app2.mutate_phrase_slot(4, mut_slot, "rotate_right", true);
            if (!check(rot_slot >= 0 && rot_slot != mut_slot, "clone_first mutation allocated fresh variation slot")) return 1;
            if (!check(app2.channels[4].seq->phrase(rot_slot).lines[1].cols[0].active,
                       "rotate_right shifted line 0 hit to line 1")) return 1;

            const int rev_slot = app2.mutate_phrase_slot(4, rot_slot, "reverse_lines", false);
            if (!check(rev_slot == rot_slot && app2.channels[4].seq->phrase(rev_slot).has_any_active(),
                       "reverse_lines preserved active notes")) return 1;
            const int ghost_slot = app2.mutate_phrase_slot(4, rev_slot, "ghost_notes", false);
            if (!check(ghost_slot == rev_slot && app2.channels[4].seq->phrase(ghost_slot).has_any_active(),
                       "ghost_notes mutation succeeded")) return 1;
            const int ratch_slot = app2.mutate_phrase_slot(4, ghost_slot, "ratchet_fill", false);
            if (!check(ratch_slot == ghost_slot && app2.channels[4].seq->phrase(ratch_slot).has_any_active(),
                       "ratchet_fill mutation succeeded")) return 1;

            if (!check(aethel_groove::GrooveApp::sanitize_vault_name("../My Clip: Test! ") == "My Clip Test" &&
                       aethel_groove::GrooveApp::sanitize_vault_name("../..") == "Clip",
                       "sanitize_vault_name stripped path traversal & unsafe chars")) return 1;

            // Phrase Switching & Pattern Gate Isolation Verification (RT audio thread render!)
            {
                auto& seq = *app2.channels[4].seq;
                seq.stop();
                seq.pattern(0).clear();
                seq.pattern(0).num_steps = 16;
                seq.pattern(0).gate = 0.50f; // Short pattern gate MUST NOT kill an armed Phrase mid-bar!
                seq.pattern(0).set_step(0, 0, 0.95f, 1.0f);
                seq.phrase(0).clear();
                seq.phrase(0).num_lines = 16;
                seq.phrase(0).lpb = 4;
                seq.phrase(0).loop = true;
                seq.phrase(0).set_note(0, 0, 0, 0.9f);
                seq.phrase(0).set_note(4, 0, 7, 0.9f);
                seq.phrase(1).clear();
                seq.phrase(1).num_lines = 8;
                seq.phrase(1).lpb = 8;
                seq.phrase(1).loop = true;
                seq.phrase(1).set_note(0, 0, 12, 0.9f);
                seq.set_active_phrase_id(1);

                audio_core::clock::TimelineClock clk(48000, 120.0);
                clk.set_playing(true);
                std::array<audio_core::Sample, 512> out_l{}, out_r{};
                // Render ~0.6s (more than 1 beat at 120 BPM = 4 sixteenth steps, well past pattern gate 0.50!)
                for (int b = 0; b < 56; ++b) {
                    seq.render(out_l.data(), out_r.data(), 512, clk);
                    clk.set_sample_position(clk.sample_position() + 512);
                }
                if (!check(seq.is_phrase_playing(), "Short pattern gate (50%) did NOT kill armed Phrase Z01")) return 1;
                if (!check(seq.phrase_live_line() >= 3, "Phrase Z01 advanced smoothly past pattern step 0")) return 1;

                // Switch Z01 -> Z02 mid-loop: must cleanly reset to line 0 without jumping to random mid-bar step!
                seq.set_active_phrase_id(2);
                seq.render(out_l.data(), out_r.data(), 512, clk);
                clk.set_sample_position(clk.sample_position() + 512);
                if (!check(seq.is_phrase_playing() && seq.phrase_live_line() == 0,
                           "Switching Z01 -> Z02 mid-loop cleanly reset playhead to line 0")) return 1;

                // Switch to OFF (0): must stop cleanly on audio thread!
                seq.set_active_phrase_id(0);
                seq.render(out_l.data(), out_r.data(), 512, clk);
                if (!check(!seq.is_phrase_playing() && seq.phrase_live_line() == -1,
                           "Switching Phrase to OFF cleanly stopped playback")) return 1;
            }

            // 6. Internal SFZ FX Chains (output=0..4) + Zero-Latency ENV Modulation & Per-Bus Trigger Isolation!
            {
                auto clip_kick = std::make_shared<audio_core::sampling::AudioClip>("kick", 48000u, 1u, 4800u);
                auto clip_snare = std::make_shared<audio_core::sampling::AudioClip>("snare", 48000u, 1u, 4800u);
                for (uint32_t i = 0; i < 4800; ++i) {
                    const float env = std::exp(-static_cast<float>(i) / 900.0f);
                    clip_kick->channel(0)[i]  = 0.75f * env * std::sin(2.0f * 3.1415926f * 80.0f * static_cast<float>(i) / 48000.0f);
                    clip_snare->channel(0)[i] = 0.75f * env * ((i & 1u) ? 0.8f : -0.8f);
                }

                auto inst = std::make_shared<audio_core::sampling::SfzInstrument>();
                inst->name = "VerifyKit";
                inst->is_drum_kit = true;
                audio_core::sampling::SfzRegion r_kick{};
                r_kick.lokey = r_kick.hikey = r_kick.pitch_keycenter = 36;
                r_kick.loop_mode = audio_core::sampling::SfzLoopMode::OneShot;
                r_kick.output = 0; // Main (Dry)
                r_kick.sample_rel_path = "kick.wav";
                r_kick.clip = clip_kick;
                audio_core::sampling::SfzRegion r_snare{};
                r_snare.lokey = r_snare.hikey = r_snare.pitch_keycenter = 38;
                r_snare.loop_mode = audio_core::sampling::SfzLoopMode::OneShot;
                r_snare.output = 1; // Internal FX Chain 1
                r_snare.sample_rel_path = "snare.wav";
                r_snare.clip = clip_snare;
                inst->regions.push_back(r_kick);
                inst->regions.push_back(r_snare);

                // Verify SFZ v2 output=0..4 save -> load roundtrip
                const std::string tmp_sfz = "/tmp/aethel_sfz_fx_verify.sfz";
                const bool sfz_saved = inst->save_to_file(tmp_sfz);
                audio_core::sampling::SfzInstrument reloaded{};
                const bool sfz_loaded = sfz_saved && reloaded.load_from_file(tmp_sfz, false);
                std::filesystem::remove(tmp_sfz, ec);
                if (!check(sfz_loaded && reloaded.regions.size() == 2 &&
                           reloaded.regions[0].output == 0 && reloaded.regions[1].output == 1,
                           "SFZ v2 output=0..4 opcode roundtrip")) return 1;

                // Mount on CH4, wire ENV A (Pluck, Trig = FX 1 ONLY!) -> FX 1 Cutoff!
                auto& ch4 = app2.channels[4];
                ch4.synth->install_sfz_instrument(inst, 48000);
                auto& dsp4 = *ch4.ode_lpg;
                dsp4.env_a().load_preset(0); // Pluck: peaks at 1.0 on trigger, decays to 0.0
                dsp4.env_a().sync.store(false, std::memory_order_relaxed);
                dsp4.env_a().loop.store(false, std::memory_order_relaxed);
                dsp4.env_a().length_ms.store(90.0f, std::memory_order_relaxed);
                dsp4.set_env_a_trig_bus(1); // ONLY retrigger on FX 1 (Snare)!
                for (size_t ri = 0; ri < aethel_groove::kMaxModRoutes; ++ri) dsp4.route(ri).active.store(false, std::memory_order_relaxed);
                dsp4.set_route(0, true, static_cast<int>(aethel_groove::ModSrc::EnvA),
                               aethel_groove::sfz_fx_mod_dst(0, 0), 1.0f, 0);

                auto& fx1 = ch4.synth->sfz_chain(0);
                fx1.reset_defaults(1);
                fx1.filter_mode.store(1, std::memory_order_relaxed); // LP
                fx1.cutoff_hz.store(250.0f, std::memory_order_relaxed);
                fx1.drive.store(0.25f, std::memory_order_relaxed);

                std::array<audio_core::Sample, 512> bl{}, br{};
                // Let ENV A settle completely to 0.0 first (~200 ms)
                for (int k = 0; k < 20; ++k) {
                    ch4.synth->render_stereo(bl.data(), br.data(), 512);
                    dsp4.process_stereo(bl.data(), br.data(), 512);
                }

                // Trigger KICK (MIDI 36 -> Bus 0 Main): must produce audio WITHOUT triggering ENV A (locked to FX 1)!
                const float kick_hz = 440.0f * std::pow(2.0f, (36.0f - 69.0f) / 12.0f);
                ch4.synth->note_on_col(kick_hz, 0.95f, 0.0f, 20000.0f, 0.707f, audio_core::dsp::FilterType::Lowpass, 0.0f, 0.0f, 48000, 0);
                ch4.synth->render_stereo(bl.data(), br.data(), 512);
                dsp4.process_stereo(bl.data(), br.data(), 512);
                float kick_pk = 0.0f;
                for (float s : bl) kick_pk = std::max(kick_pk, std::abs(s));
                if (!check(kick_pk > 0.05f, "SFZ Main bus rendered Kick cleanly")) return 1;
                if (!check(fx1.tel_eff_cutoff.load(std::memory_order_relaxed) < 500.0f,
                           "Kick on Main did NOT trigger ENV A locked to FX 1")) return 1;

                // Trigger SNARE (MIDI 38 -> Bus 1 FX 1): must trigger ENV A at 0ms latency inside the SAME block!
                // At 128 samples (2.67 ms = phase 0.03 of 90ms Pluck), ENV A hits its cusp peak (~1.0 -> ~4000 Hz)!
                const float snare_hz = 440.0f * std::pow(2.0f, (38.0f - 69.0f) / 12.0f);
                ch4.synth->note_on_col(snare_hz, 0.95f, 0.0f, 20000.0f, 0.707f, audio_core::dsp::FilterType::Lowpass, 0.0f, 0.0f, 48000, 0);
                ch4.synth->render_stereo(bl.data(), br.data(), 128);
                dsp4.process_stereo(bl.data(), br.data(), 128);
                const float peak_fc = fx1.tel_eff_cutoff.load(std::memory_order_relaxed);
                if (!check(peak_fc > 2500.0f,
                           "Snare on FX 1 fired ENV A at 0ms latency (peaked > 2500 Hz within 2.7ms!)")) {
                    std::cerr << "  actual peak_fc=" << peak_fc << " Hz\n";
                    return 1;
                }
                ch4.synth->render_stereo(bl.data(), br.data(), 384);
                dsp4.process_stereo(bl.data(), br.data(), 384);
                if (!check(fx1.tel_peak.load(std::memory_order_relaxed) > 0.01f,
                           "SFZ FX 1 rendered Snare with live peak telemetry")) return 1;

                // Optional WASM FX inside SFZ FX Chain 1 + LFO Modulation
                if (std::filesystem::exists("plugins/wasm/airwindows/Galactic.wasm", ec)) {
                    if (!check(ch4.synth->load_sfz_chain_wasm(0, "plugins/wasm/airwindows/Galactic.wasm"),
                               "Loaded Airwindows Galactic.wasm into SFZ FX 1")) return 1;
                    dsp4.set_route(1, true, static_cast<int>(aethel_groove::ModSrc::ClockLfo),
                                   aethel_groove::sfz_fx_mod_dst(0, 3), 0.35f, 0);
                    ch4.synth->render_stereo(bl.data(), br.data(), 512);
                    dsp4.process_stereo(bl.data(), br.data(), 512);
                    bool all_fin = true;
                    for (uint32_t i = 0; i < 512; ++i) {
                        if (!std::isfinite(bl[i]) || !std::isfinite(br[i])) { all_fin = false; break; }
                    }
                    if (!check(all_fin && !fx1.wasm_fx->has_fault(),
                               "SFZ FX 1 WASM3 + LFO modulation rendered finite & fault-free")) return 1;
                }
            }
        }

        // 5. Airwindows MIT WASM3 Suite Integration (Fast Catalog Scan + 37-Param ConsoleXChannel Load!)
        if (std::filesystem::is_directory("plugins/wasm/airwindows", ec)) {
            app2.refresh_wasm_catalog();
            if (!check(app2.wasm_fx_entries.size() >= 505, "Catalog discovered >= 505 Airwindows + Sovereign WASM FX")) return 1;
            if (!check(app2.load_wasm_fx(3, "plugins/wasm/airwindows/Galactic.wasm") && app2.channels[3].wasm_fx && app2.channels[3].wasm_fx->num_params() == 5,
                       "Loaded Airwindows Galactic.wasm (5 params)")) return 1;
            if (!check(app2.load_wasm_fx(4, "plugins/wasm/airwindows/ConsoleXChannel.wasm") && app2.channels[4].wasm_fx && app2.channels[4].wasm_fx->num_params() == 37,
                       "Loaded Airwindows ConsoleXChannel.wasm (37 params)")) return 1;
            if (!check(app2.add_wasm_fx_rack_stage(4, "plugins/wasm/airwindows/ToTape6.wasm", {0.45f, 0.5f, 0.5f, 0.5f, 0.5f, 0.9f}, false) &&
                       app2.channels[4].wasm_fx_rack && app2.channels[4].wasm_fx_rack->count() == 1,
                       "Chained Airwindows ToTape6.wasm into serial WASM FX Rack")) return 1;
            // Verify WASMFX_RACK save/load roundtrip
            const std::string tmp_rack_kit = "/tmp/aethel_groove_verify_rack.txt";
            if (!check(app2.save_kit(tmp_rack_kit), "Save kit with WASMFX_RACK")) return 1;
            aethel_groove::GrooveApp app3;
            app3.init();
            if (!check(app3.load_kit(tmp_rack_kit), "Load kit with WASMFX_RACK")) return 1;
            std::filesystem::remove(tmp_rack_kit, ec);
            if (!check(app3.channels[4].wasm_fx_rack && app3.channels[4].wasm_fx_rack->count() == 1 &&
                       app3.channels[4].wasm_fx_rack->stage(0)->plugin_name() == "ToTape6",
                       "Roundtrip preserved WASMFX_RACK stage")) return 1;
        }

        // 7. Universal Plug-and-Play MIDI Host (90% Auto-Profiles, Firmware-Safe Encoders, 1-Click Learn & Gesture-Grids!)
        {
            using aethel_groove::UniversalMidiHost;
            using aethel_groove::MidiProfileKind;
            using aethel_groove::MidiTarget;
            using aethel_groove::MidiTargetKind;
            using aethel_groove::ConnectedMidiDevice;
            using aethel_groove::GridMode;

            // 7a. Device-name profile auto-detection across major controller families & firmware revisions
            if (!check(UniversalMidiHost::detect_profile_from_name("Launchpad Mini MK3 LPMiniMK3 MIDI") == MidiProfileKind::LaunchpadMk23, "Detect Launchpad Mini MK3")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("Launchpad S MIDI 1") == MidiProfileKind::LaunchpadClassic, "Detect Launchpad Classic/S")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("APC mini mk2 Control") == MidiProfileKind::AkaiApcMini, "Detect Akai APC Mini MK2")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("Ableton Push 2 User Port") == MidiProfileKind::GridGeneric8x8, "Detect Push/8x8 Grid")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("MPK mini 3 MIDI 1") == MidiProfileKind::AkaiMpkMini, "Detect Akai MPK Mini 3")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("Arturia MiniLab 3 MIDI") == MidiProfileKind::ArturiaKeys, "Detect Arturia MiniLab 3")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("Launchkey Mini MK3 MIDI 1") == MidiProfileKind::NovationLaunchkey, "Detect Novation Launchkey")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("nanoKONTROL2 SLIDER/KNOB") == MidiProfileKind::KorgNanoKontrol, "Detect Korg nanoKONTROL2")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("MIDI Mix MIDI 1") == MidiProfileKind::AkaiMidiMix, "Detect Akai MIDIMix")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("Launch Control XL MIDI 1") == MidiProfileKind::LaunchControlXL, "Detect Launch Control XL")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("X-Touch Mini MCU") == MidiProfileKind::MackieMcu, "Detect Mackie MCU / X-Touch")) return 1;
            if (!check(UniversalMidiHost::detect_profile_from_name("Generic USB MIDI Keyboard") == MidiProfileKind::GenericMidi, "Detect Generic MIDI fallback")) return 1;

            // 7b. Built-in profile dispatch via inject_midi_message (zero dialogs!)
            const std::string tmp_midi_cfg = "/tmp/aethel_verify_midi_cfg";
            std::filesystem::remove_all(tmp_midi_cfg, ec);
            UniversalMidiHost host;
            host.init(tmp_midi_cfg);

            auto add_mock = [&](const std::string& nm) -> int {
                ConnectedMidiDevice d;
                d.name = nm;
                d.slug = UniversalMidiHost::make_slug(nm);
                d.detected_profile = UniversalMidiHost::detect_profile_from_name(nm);
                d.enabled = true;
                host.devices.push_back(d);
                return static_cast<int>(host.devices.size()) - 1;
            };

            const int i_lp   = add_mock("Launchpad Mini MK3");
            const int i_apc  = add_mock("APC mini mk2");
            const int i_mpk  = add_mock("MPK mini 3");
            const int i_nk2  = add_mock("nanoKONTROL2");
            const int i_mmix = add_mock("MIDI Mix");
            const int i_mcu  = add_mock("X-Touch MCU");

            app2.selected_ch = 0;
            app2.active_pattern = 0;
            app2.seq_page = 0;
            const bool step0_before = app2.effective_pattern_for_view(0, 0).steps[0].active;
            host.inject_midi_message(i_lp, 0x90, 81, 100, app2); // Launchpad MK3 top-left (row 0, col 0) -> toggles Step 0!
            if (!check(app2.effective_pattern_for_view(0, 0).steps[0].active != step0_before, "Launchpad MK3 toggled Step 0")) return 1;
            host.inject_midi_message(i_lp, 0xB0, 94, 127, app2); // Top-row CC 94 -> Gesture-Grids Conductor mode
            if (!check(host.devices[i_lp].grid_mode == GridMode::GestureGrids && host.conductor_enabled, "Launchpad MK3 switched to Gesture-Grids")) return 1;

            host.inject_midi_message(i_apc, 0xB0, 48, 64, app2); // APC Mini fader 1 -> CH1 Vol (~50% of 1.5 = 0.756)
            host.inject_midi_message(i_apc, 0xB0, 56, 127, app2); // APC Mini master fader -> Master Vol (1.5)
            if (!check(std::abs(app2.channels[0].track->gain() - (64.0f / 127.0f) * 1.5f) < 0.03f &&
                       std::abs(app2.mixer.master_volume() - 1.5f) < 0.03f, "APC Mini faders controlled CH1 & Master Vol")) return 1;

            host.inject_midi_message(i_mpk, 0xB0, 70, 120, app2); // MPK Mini Knob 1 -> Selected ODE Cutoff
            if (!check(app2.channels[0].ode_lpg->cutoff_hz() > 10000.0f, "MPK Mini Knob 1 swept ODE Cutoff")) return 1;

            const bool nk_mute_before = app2.channels[0].track->is_muted();
            host.inject_midi_message(i_nk2, 0xB0, 0, 100, app2);   // nanoKONTROL2 Fader 1
            host.inject_midi_message(i_nk2, 0xB0, 48, 127, app2);  // nanoKONTROL2 Mute 1
            if (!check(app2.channels[0].track->is_muted() != nk_mute_before, "nanoKONTROL2 Mute 1 toggled CH1")) return 1;
            host.inject_midi_message(i_nk2, 0xB0, 48, 127, app2);  // restore mute

            host.inject_midi_message(i_mmix, 0xB0, 19, 85, app2);  // MIDIMix Fader 1
            host.inject_midi_message(i_mmix, 0xB0, 62, 64, app2);  // MIDIMix Master Fader
            if (!check(std::abs(app2.mixer.master_volume() - (64.0f / 127.0f) * 1.5f) < 0.03f, "MIDIMix Master Fader worked")) return 1;

            const bool mcu_mute_before = app2.channels[0].track->is_muted();
            host.inject_midi_message(i_mcu, 0xE0, 0x00, 0x40, app2); // MCU 14-bit PitchBend Ch0 (8192/16383 = 0.5 -> 0.75)
            host.inject_midi_message(i_mcu, 0x90, 0x10, 127, app2);  // MCU Mute Ch0
            if (!check(std::abs(app2.channels[0].track->gain() - 0.75f) < 0.03f &&
                       app2.channels[0].track->is_muted() != mcu_mute_before, "Mackie MCU 14-bit Fader & Mute worked")) return 1;
            host.inject_midi_message(i_mcu, 0x90, 0x10, 127, app2);  // restore mute

            // 7c. 1-Click MIDI Learn capture + Save/Load persistence roundtrip + Firmware-Safe Auto Relative Encoder detection!
            host.arm_learn(MidiTarget{MidiTargetKind::SelOdeDrive, 0});
            host.inject_midi_message(i_mpk, 0xB0, 77, 10, app2); // Learns MPK CC 77 -> SelOdeDrive!
            if (!check(!host.learn_armed_target.valid() && host.bindings.size() == 1, "1-Click MIDI Learn captured CC 77")) return 1;

            // Test Auto Relative 63/65 detection: starting from 0.10, 5 ticks of '65' must smoothly climb to ~0.16 (NOT jump to 0.51!)
            app2.channels[0].ode_lpg->set_drive(0.10f);
            for (int t = 0; t < 5; ++t) host.inject_midi_message(i_mpk, 0xB0, 77, 65, app2);
            const float drv_after_rel64 = app2.channels[0].ode_lpg->drive();
            if (!check(drv_after_rel64 > 0.14f && drv_after_rel64 < 0.22f,
                       "Auto-Encoder classified Rel 63/65 without jumping to 51%")) {
                std::cerr << "  drv_after_rel64=" << drv_after_rel64 << "\n";
                return 1;
            }

            // Test Auto Relative 1/127 detection on a newly learned CC 76 -> SelDarkMemory
            host.arm_learn(MidiTarget{MidiTargetKind::SelDarkMemory, 0});
            host.inject_midi_message(i_mpk, 0xB0, 76, 1, app2);
            app2.channels[0].ode_lpg->set_memory_depth(0.50f);
            for (int t = 0; t < 4; ++t) host.inject_midi_message(i_mpk, 0xB0, 76, 1, app2);
            const float mem_after_rel01 = app2.channels[0].ode_lpg->memory_depth();
            if (!check(mem_after_rel01 > 0.53f && mem_after_rel01 < 0.62f,
                       "Auto-Encoder classified Rel 1/127 without jumping to 0%")) {
                std::cerr << "  mem_after_rel01=" << mem_after_rel01 << "\n";
                return 1;
            }

            // Persistence roundtrip: fresh UniversalMidiHost must auto-reload saved bindings from disk!
            UniversalMidiHost host_reload;
            host_reload.init(tmp_midi_cfg);
            if (!check(host_reload.bindings.size() == 2 &&
                       host_reload.bindings[0].target.kind == MidiTargetKind::SelOdeDrive,
                       "Saved MIDI Learn map persisted & reloaded cleanly")) return 1;
            host.shutdown();
            host_reload.shutdown();
            std::filesystem::remove_all(tmp_midi_cfg, ec);

            // 7d. RT-Safe Mutable-Grids-Style Phrase Density Gate verification!
            {
                struct CountingSynth final : audio_core::sequencer::ISynthEngine {
                    int hits{0};
                    void init(uint32_t) noexcept override {}
                    void note_on(float, float, float, float, float, audio_core::dsp::FilterType,
                                 float, float, uint32_t) noexcept override { ++hits; }
                    void note_off() noexcept override {}
                    void panic() noexcept override {}
                    void render_stereo(audio_core::Sample*, audio_core::Sample*, uint32_t) noexcept override {}
                    [[nodiscard]] float amp_env_level() const noexcept override { return 0.0f; }
                    [[nodiscard]] bool is_active() const noexcept override { return false; }
                };

                auto counter = std::make_shared<CountingSynth>();
                audio_core::sequencer::StepSequencer gseq;
                gseq.set_live_synth(true);
                gseq.set_synth_engine(counter);
                gseq.pattern(0).clear();
                gseq.pattern(0).num_steps = 16;
                gseq.pattern(0).set_step(0, 0, 0.95f, 1.0f); // Launches armed Phrase Z01 on Beat 1!
                gseq.phrase(0).load_preset_acid_303();       // 8 active notes across 16 lines!
                gseq.set_active_phrase_id(1);

                auto count_hits_at_density = [&](float dens) -> int {
                    counter->hits = 0;
                    gseq.stop();
                    gseq.set_phrase_density(dens);
                    audio_core::clock::TimelineClock clk(48000, 120.0);
                    clk.set_playing(true);
                    std::array<audio_core::Sample, 256> dl{}, dr{};
                    // 1 bar @ 120 BPM = 2.0 s = 96000 samples = 375 blocks of 256
                    for (int b = 0; b < 375; ++b) {
                        gseq.render(dl.data(), dr.data(), 256, clk);
                        clk.set_sample_position(clk.sample_position() + 256);
                    }
                    return counter->hits;
                };

                const int h_zero = count_hits_at_density(0.0f);
                const int h_mid  = count_hits_at_density(0.45f);
                const int h_full = count_hits_at_density(1.0f);
                if (!check(h_zero == 0 && h_mid > 0 && h_mid < h_full && h_full >= 8,
                           "RT-safe Grids Density Gate scales Phrase smoothly (0 < sparse < full)")) {
                    std::cerr << "  hits: zero=" << h_zero << " mid=" << h_mid << " full=" << h_full << "\n";
                    return 1;
                }
            }
        }

        // 8. Named Multi-Project Save / Open / New & Cross-Device Portable Path Resolution
        {
            const std::string home_str = aethel_groove::GrooveApp::user_home_dir().generic_string();
            const std::string port_sample = aethel_groove::GrooveApp::to_portable_path(home_str + "/Music/Samples/kick.wav");
            const std::string port_wasm   = aethel_groove::GrooveApp::to_portable_path(home_str + "/.local/share/aethel-groove/plugins/wasm/airwindows/Galactic.wasm");
            if (!check(port_sample == "~/Music/Samples/kick.wav", "Portable path collapses HOME -> ~/")) return 1;
            if (!check(port_wasm == "plugins/wasm/airwindows/Galactic.wasm", "Portable path collapses bundled WASM -> plugins/wasm/...")) return 1;

            if (std::filesystem::exists("plugins/wasm/dub_delay.wasm", ec)) {
                const std::string res_w = app2.resolve_portable_path("plugins/wasm/dub_delay.wasm", true);
                if (!check(!res_w.empty() && std::filesystem::exists(res_w, ec), "Resolved portable WASM plugin path")) return 1;
            }

            // Roundtrip: Save Named Project -> New Clean Project -> Open Named Project -> Delete temporary test project!
            const std::string tmp_proj_name = "_verify_cross_device_proj_tmp";
            app2.bpm = 133.5f;
            app2.mixer.clock().set_bpm(app2.bpm);
            if (!check(app2.save_named_project(tmp_proj_name), "Save named .aethel project")) return 1;
            const std::string saved_proj_path = app2.active_project_path;
            app2.new_clean_project();
            if (!check(std::abs(app2.bpm - 124.0f) < 0.01f && app2.active_project_name.empty(), "New Clean Project reset state cleanly")) return 1;
            if (!check(app2.open_named_project(saved_proj_path), "Open named .aethel project")) return 1;
            if (!check(std::abs(app2.bpm - 133.5f) < 0.01f && app2.active_project_name == tmp_proj_name,
                       "Opened named project restored BPM & project name")) return 1;
            if (!check(app2.delete_named_project(saved_proj_path), "Cleaned up temporary test project")) return 1;
        }

        std::cout << "[SUCCESS] Verified Universal Undo/Redo, Matrix Copy/Drag-Down/Aliases, Polyphony, Kit Roundtrip, "
                  << lib.size() << "-Preset Phrase Library, Scale-Fit, Stamp-to-Pattern, .mid/.xrnp Importers, Airwindows WASM3 Suite, "
                  << "Serial FX Rack, Universal MIDI Auto-Profiles, 1-Click Learn, Gesture-Grids Density Gate & Cross-Device Projects!\n";
        return 0;
    }

    // Headless Real Renoise (.xrns) Song Importer & Live Audio Render Verification!
    if (argc > 2 && std::string(argv[1]) == "--verify-renoise") {
        aethel_groove::GrooveApp app;
        app.init();
        int ok_songs = 0;
        for (int ai = 2; ai < argc; ++ai) {
            const std::string fp = argv[ai];
            if (!app.import_renoise_xrns(fp)) {
                std::cerr << "[FAIL] Renoise import failed: " << fp << " -> " << app.status_banner << "\n";
                return 1;
            }
            std::cout << "[RENOISE] " << app.status_banner << "\n";
            for (int c = 0; c < app.num_channels; ++c) {
                const auto& ch = app.channels[c];
                std::cout << "  CH" << (c + 1) << " [" << ch.custom_name << "] cols=" << static_cast<int>(ch.seq->note_cols())
                          << " sfz=" << (ch.synth && ch.synth->has_sfz() ? ch.synth->sfz().instrument()->regions.size() : 0)
                          << " fx1=" << (ch.wasm_fx ? ch.wasm_fx->plugin_name() : "-")
                          << " rack=" << (ch.wasm_fx_rack ? ch.wasm_fx_rack->count() : 0) << "\n";
            }
            // Actually play & render 48 blocks (~0.51s) of stereo audio through MixerGraph + SFZ + Airwindows WASM3!
            app.set_playing(true);
            audio_core::AudioBuffer buf(2, aethel_groove::GrooveApp::kBlockFrames);
            float peak = 0.0f;
            for (int blk = 0; blk < 48; ++blk) {
                auto view = buf.view();
                app.mixer.render(view);
                for (uint32_t i = 0; i < aethel_groove::GrooveApp::kBlockFrames; ++i) {
                    const float l = view.channel(0)[i];
                    const float r = view.channel(1)[i];
                    if (!std::isfinite(l) || !std::isfinite(r)) {
                        std::cerr << "[FAIL] Non-finite audio rendering " << fp << "\n";
                        return 1;
                    }
                    peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
                }
            }
            app.set_playing(false);
            for (int c = 0; c < app.num_channels; ++c) {
                if (app.channels[c].wasm_fx && app.channels[c].wasm_fx->has_fault()) {
                    std::cerr << "[FAIL] WASM fault on CH" << (c + 1) << " in " << fp << "\n";
                    return 1;
                }
                if (app.channels[c].wasm_fx_rack) {
                    for (size_t s = 0; s < app.channels[c].wasm_fx_rack->count(); ++s) {
                        if (app.channels[c].wasm_fx_rack->stage(s)->has_fault()) {
                            std::cerr << "[FAIL] WASM rack fault on CH" << (c + 1) << " stage " << s << " in " << fp << "\n";
                            return 1;
                        }
                    }
                }
            }
            if (peak < 1e-4f) {
                std::cerr << "[FAIL] Silent render (peak=" << peak << ") for " << fp << "\n";
                return 1;
            }
            std::cout << "  -> Rendered 0.51s stereo audio OK (peak=" << peak << ", traps=0, NaNs=0)\n";
            ++ok_songs;
        }
        std::cout << "[SUCCESS] Verified " << ok_songs << " real Renoise .xrns song(s) end-to-end (samples + Airwindows chains + audio)!\n";
        return 0;
    }

    if (!glfwInit()) {
        std::cerr << "[Aethel Groove] Failed to initialize GLFW.\n";
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);

    // Responsive initial window sizing: automatically fits smaller laptops & 4K screens!
    int init_w = 1520;
    int init_h = 920;
    float monitor_dpi = 1.0f;
    if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) {
        int wx = 0, wy = 0, ww = 0, wh = 0;
        glfwGetMonitorWorkarea(mon, &wx, &wy, &ww, &wh);
        if (ww >= 800 && wh >= 600) {
            init_w = std::clamp(ww - 40, 960, 1680);
            init_h = std::clamp(wh - 64, 660, 1020);
        }
        float sx = 1.0f, sy = 1.0f;
        glfwGetMonitorContentScale(mon, &sx, &sy);
        if (sx > 0.5f && sx < 4.0f) monitor_dpi = sx;
    }

    GLFWwindow* window = glfwCreateWindow(
        init_w, init_h, "AETHEL GROOVE // FL Channel Rack <-> Renoise Tracker", nullptr, nullptr);
    if (!window) {
        std::cerr << "[Aethel Groove] Failed to create GLFW window.\n";
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    // Also query window-level content scale, ALL connected monitors, & physical framebuffer ratio (Wayland / Retina HiDPI)
    float fb_scale = 1.0f;
    float max_monitor_dpi = monitor_dpi;
    {
        int mon_count = 0;
        if (GLFWmonitor** mons = glfwGetMonitors(&mon_count)) {
            for (int m = 0; m < mon_count; ++m) {
                float msx = 1.0f, msy = 1.0f;
                glfwGetMonitorContentScale(mons[m], &msx, &msy);
                if (msx > 0.5f && msx < 4.0f) max_monitor_dpi = std::max(max_monitor_dpi, msx);
            }
        }
        float wx_s = 1.0f, wy_s = 1.0f;
        glfwGetWindowContentScale(window, &wx_s, &wy_s);
        if (wx_s > 0.5f && wx_s < 4.0f) {
            monitor_dpi = std::max(monitor_dpi, wx_s);
            max_monitor_dpi = std::max(max_monitor_dpi, wx_s);
        }
        int ww = 0, wh = 0, fbw = 0, fbh = 0;
        glfwGetWindowSize(window, &ww, &wh);
        glfwGetFramebufferSize(window, &fbw, &fbh);
        if (ww > 0 && fbw > ww) {
            fb_scale = std::clamp(static_cast<float>(fbw) / static_cast<float>(ww), 1.0f, 3.0f);
        }
    }
    const bool is_wayland_session = (std::getenv("WAYLAND_DISPLAY") != nullptr && std::getenv("WAYLAND_DISPLAY")[0] != '\0');
    // Bake TrueType glyphs at native physical pixel density (2x when ANY monitor uses HiDPI / Wayland fractional scale)
    // so dragging between 1x external and 1.25x/2x laptop displays stays razor-sharp with zero blur!
    const float font_raster_scale = std::clamp(std::ceil(std::max(fb_scale, max_monitor_dpi)), 1.0f, 2.0f);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // NOTE: Do NOT enable ImGuiConfigFlags_NavEnableKeyboard in a DAW!
    // Otherwise pressing SPACE (Play/Stop) or Enter re-clicks the last focused button
    // (e.g. reloading a .wasm synth and wiping parameters!). InputText works natively without it.

    // Pre-bake 6 razor-sharp HiDPI TrueType font tiers (80% / 90% / 100% / 115% / 130% / 150%)
    // Calm studio baseline: 14.0px Regular sans + 13.5px crisp monospace (matches Bitwig/Ableton/Renoise!)
    std::array<ImFont*, aethel_groove::GrooveApp::kNumUiScales> ui_fonts{};
    std::array<ImFont*, aethel_groove::GrooveApp::kNumUiScales> mono_fonts{};
    const std::string ui_font_path = resolve_preferred_ui_font(exe_dir);
    const std::string mono_font_path = resolve_preferred_mono_font(exe_dir);
    const bool has_ui_ttf = !ui_font_path.empty();
    const bool has_mono_ttf = !mono_font_path.empty();
    static constexpr ImWchar kUiGlyphRanges[] = {
        0x0020, 0x00FF, // Basic Latin + Latin-1 Supplement (includes middle dot '·' & umlauts)
        0x2013, 0x2022, // En-dash, Em-dash ('—'), Quotes, Bullet
        0,
    };
    for (int t = 0; t < aethel_groove::GrooveApp::kNumUiScales; ++t) {
        const float sc_val = aethel_groove::GrooveApp::kUiScaleValues[t];
        ImFontConfig cfg{};
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        if (has_ui_ttf) {
            ui_fonts[t] = io.Fonts->AddFontFromFileTTF(
                ui_font_path.c_str(), std::round(14.0f * sc_val * font_raster_scale), &cfg, kUiGlyphRanges);
        } else {
            ui_fonts[t] = io.Fonts->AddFontDefault();
        }
        if (has_mono_ttf) {
            mono_fonts[t] = io.Fonts->AddFontFromFileTTF(
                mono_font_path.c_str(), std::round(13.5f * sc_val * font_raster_scale), &cfg, kUiGlyphRanges);
        } else {
            mono_fonts[t] = ui_fonts[t];
        }
    }
    io.FontGlobalScale = 1.0f / font_raster_scale;

    aethel_groove::GrooveApp app;
    app.apply_ui_scale_cb = [&io, &ui_fonts, &mono_fonts, &app, font_raster_scale](int tier) {
        const int idx = std::clamp(tier, 0, aethel_groove::GrooveApp::kNumUiScales - 1);
        const float sc_val = aethel_groove::GrooveApp::kUiScaleValues[idx];
        audio_core::ui::apply_architect_desk_theme(sc_val);
        if (ui_fonts[idx]) io.FontDefault = ui_fonts[idx];
        app.mono_font = mono_fonts[idx];
        io.FontGlobalScale = 1.0f / font_raster_scale;
    };

    // Load saved UI zoom tier OR auto-select comfortable tier (NEVER double-scale on Wayland!)
    if (!app.load_ui_prefs()) {
        int auto_tier = aethel_groove::GrooveApp::kDefaultUiScaleIdx; // 100% crisp 14px studio baseline
        if (!is_wayland_session && fb_scale <= 1.05f) {
            if (monitor_dpi >= 1.75f) auto_tier = 5;      // 150%
            else if (monitor_dpi >= 1.35f) auto_tier = 4; // 130%
            else if (monitor_dpi >= 1.12f) auto_tier = 3; // 115%
        }
        app.ui_scale_idx = auto_tier;
        app.ui_scale = aethel_groove::GrooveApp::kUiScaleValues[auto_tier];
        // On compact screens (< 1280px), start with Matrix tucked so the stage is immediately wide
        if (init_w < 1260) app.show_matrix = false;
    }
    app.apply_ui_scale_cb(app.ui_scale_idx);

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    app.init();
    g_drop_app = &app;
    glfwSetDropCallback(window, on_files_dropped);

    bool pw_online = false;
#if defined(AUDIO_CORE_HAS_PIPEWIRE)
    audio_core::PipeWireBackend pw(app.mixer);
    if (pw.init("Aethel Groove", aethel_groove::GrooveApp::kSampleRate) && pw.start()) {
        pw_online = true;
        app.audio_driver_label = "PipeWire RT";
        app.list_output_sinks = [&pw]() {
            pw.refresh_discovery();
            std::vector<std::pair<std::string, std::string>> out;
            for (const auto& s : pw.get_available_sinks()) {
                out.emplace_back(s.node_name, s.display_name.empty() ? s.node_name : s.display_name);
            }
            return out;
        };
        app.get_active_sink_display = [&pw]() {
            std::string d = pw.active_master_sink_display_name();
            return d.empty() ? std::string("Connecting...") : d;
        };
        app.set_output_sink = [&pw, &app](const std::string& node_name) {
            bool ok = pw.connect_master_to_sink(node_name);
            if (ok) app.status_banner = "Audio Output -> " + pw.active_master_sink_display_name();
            return ok;
        };
        app.get_active_cue_sink_display = [&pw]() {
            std::string d = pw.active_cue_sink_display_name();
            return d.empty() ? std::string("Cue: Off") : d;
        };
        app.set_cue_output_sink = [&pw, &app](const std::string& node_name) {
            if (node_name.empty()) {
                pw.disconnect_cue_output();
                app.status_banner = "Cue / Monitor Output -> OFF";
                return true;
            }
            bool ok = pw.connect_cue_to_sink(node_name);
            if (ok) app.status_banner = "Cue / Monitor Output -> " + pw.active_cue_sink_display_name();
            return ok;
        };
        app.set_audio_render_paused = [&pw](bool paused) {
            pw.set_render_paused(paused);
        };
        std::cout << "[Aethel Groove] Audio active: Native PipeWire 0.3 stream running!" << std::endl;
    }
#endif

    std::unique_ptr<audio_core::DesktopBackend> desktop_backend;
    // Cap desktop scratch buffer strictly to MixerGraph's kBlockFrames (512):
    // MixerGraph::render() clamps internally to m_buffer_frames (512), so Windows WASAPI
    // callbacks requesting 960/1024+ frames MUST be chunked in <=512-frame slices!
    audio_core::AudioBuffer desktop_buf(2, aethel_groove::GrooveApp::kBlockFrames);
    std::atomic<bool> desktop_paused{false};
    if (!pw_online) {
        desktop_backend = std::make_unique<audio_core::DesktopBackend>();
        app.set_audio_render_paused = [&desktop_paused](bool paused) {
            desktop_paused.store(paused, std::memory_order_release);
        };
        desktop_backend->set_callback([&app, &desktop_buf, &desktop_paused](audio_core::Sample* out, uint32_t frames, uint32_t chs) {
            if (!out || frames == 0 || chs == 0) return;
            if (desktop_paused.load(std::memory_order_acquire)) {
                std::fill(out, out + static_cast<size_t>(frames) * chs, 0.0f);
                return;
            }
            uint32_t offset = 0;
            while (offset < frames) {
                const uint32_t chunk = std::min<uint32_t>(frames - offset, aethel_groove::GrooveApp::kBlockFrames);
                auto view = desktop_buf.view_frames(chunk);
                app.mixer.render(view);
                for (uint32_t f = 0; f < chunk; ++f) {
                    const size_t dst = static_cast<size_t>(offset + f) * chs;
                    for (uint32_t ch = 0; ch < chs; ++ch) {
                        out[dst + ch] = (ch < 2) ? view.channel(ch)[f] : 0.0f;
                    }
                }
                offset += chunk;
            }
        });
        if (desktop_backend->init(aethel_groove::GrooveApp::kSampleRate, 2, aethel_groove::GrooveApp::kBlockFrames) &&
            desktop_backend->start()) {
#if defined(_WIN32)
            app.audio_driver_label = "Windows WASAPI";
#elif defined(__APPLE__)
            app.audio_driver_label = "macOS CoreAudio";
#else
            app.audio_driver_label = "Desktop ALSA/PA";
#endif
            std::cout << "[Aethel Groove] Audio active: DesktopBackend running (" << app.audio_driver_label << ")!" << std::endl;
        } else {
            app.audio_driver_label = "No Audio Device";
        }
    }

    aethel_groove::BeatStepHwLab hw_lab;
    if (hw_lab.connect(true)) {
        hw_lab.show_panel = true;
        std::cout << "[Aethel Groove] BeatStep HW Lab connected: " << hw_lab.device_name << std::endl;
    }

    aethel_groove::FaderPort2Controller fp2;
    if (fp2.connect()) {
        fp2.show_panel = true;
        std::cout << "[Aethel Groove] PreSonus FaderPort V2 connected: " << fp2.device_name << std::endl;
    }

    aethel_groove::UniversalMidiHost midi_host;
    midi_host.init(aethel_groove::GrooveApp::config_dir_path());
    app.refresh_project_list();
    bool open_projects_popup_req = false;
    bool focus_project_name_req = false;

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        // Advance bar-quantized Song Sequence Chain when Song Mode is ON + crash-safe autosave tick
        app.tick_song_sequencer();
        app.tick_autosave();
        hw_lab.poll_and_sync(app);
        fp2.poll_and_sync(app);
        midi_host.poll_and_sync(app, hw_lab.is_connected(), fp2.is_connected());
        app.clear_hover_dial();

        // Global shortcuts (SPACE, ESC Panic, Renoise Transpose Ctrl/Shift/Alt+F1/F2/F11/F12, F1-F5 Views, F9 REC, Ctrl+Z/Y/S/M)
        if (!io.WantTextInput) {
            const int active_ch = (app.view == aethel_groove::Perspective::RenoiseTracker)
                ? app.tracker_ch : app.selected_ch;

            // Authentic Renoise ESC = Edit/Rec Mode in Tracker & FL Rack;
            // in Synth Tab ESC = Toggle Modular DRONE / HOLD (keeps ringing across tabs; keys retune base note)!
            // Shift+ESC or Ctrl+Space = Universal Click-Free Audio Panic (kills drones & tails everywhere)!
            if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
                if (io.KeyShift) {
                    app.panic_stop_all_voices(io.KeyCtrl);
                } else if (midi_host.learn_mode) {
                    midi_host.cancel_learn();
                    app.status_banner = "MIDI Learn mode exited [ESC]";
                } else if (app.selection.active || app.sample_has_sel || app.matrix_sel.active) {
                    app.selection.clear();
                    app.matrix_sel.clear();
                    app.sample_has_sel = false;
                } else if (app.view == aethel_groove::Perspective::SynthEditor &&
                           app.channels[app.selected_ch].kind == aethel_groove::ChannelKind::SynthVoice) {
                    app.toggle_synth_drone(app.selected_ch);
                } else {
                    app.rec_armed = !app.rec_armed;
                    app.status_banner = app.rec_armed
                        ? "EDIT / REC ARMED [ESC] — Keys enter notes/slices into Tracker & FL slots"
                        : "JAM / PREVIEW MODE [ESC] — Keys play freely without editing pattern";
                }
            }

            // Renoise-style Transpose Shortcuts:
            //   Ctrl + F1/F2   : Selection (or active Track) -1 / +1 semitone (or scale step)
            //   Ctrl + F11/F12 : Selection (or active Track) -1 / +1 Octave
            //   Shift+ F1/F2   : Active Track -1 / +1
            //   Shift+ F11/F12 : Active Track -1 / +1 Octave
            //   Alt  + F1/F2   : Entire Pattern (all tracks) -1 / +1
            //   Alt  + F11/F12 : Entire Pattern (all tracks) -1 / +1 Octave
            if (io.KeyCtrl && !io.KeyAlt) {
                if (ImGui::IsKeyPressed(ImGuiKey_Z)) {
                    if (io.KeyShift) app.redo();
                    else app.undo();
                } else if (ImGui::IsKeyPressed(ImGuiKey_Y)) {
                    app.redo();
                } else if (ImGui::IsKeyPressed(ImGuiKey_S)) {
                    if (io.KeyShift) {
                        app.refresh_project_list();
                        open_projects_popup_req = true;
                        focus_project_name_req = true;
                    } else {
                        app.save_current_project();
                    }
                } else if (ImGui::IsKeyPressed(ImGuiKey_O) && !io.KeyShift) {
                    app.refresh_project_list();
                    open_projects_popup_req = true;
                    focus_project_name_req = false;
                } else if (ImGui::IsKeyPressed(ImGuiKey_L) && !io.KeyShift) {
                    midi_host.learn_mode = !midi_host.learn_mode;
                    if (!midi_host.learn_mode) midi_host.learn_armed_target = aethel_groove::MidiTarget{};
                    else midi_host.show_panel = true;
                    app.status_banner = midi_host.learn_mode
                        ? "MIDI LEARN ON [Ctrl+L] — Click any highlighted slider, then move hardware (ESC to exit)"
                        : "MIDI Learn OFF";
                } else if (ImGui::IsKeyPressed(ImGuiKey_M)) {
                    auto* trk = app.channels[active_ch].track;
                    if (io.KeyShift) {
                        trk->set_solo(!trk->is_solo());
                        app.status_banner = "CH" + std::to_string(active_ch + 1) + (trk->is_solo() ? " Solo ON" : " Solo OFF");
                    } else {
                        trk->set_mute(!trk->is_muted());
                        app.status_banner = "CH" + std::to_string(active_ch + 1) + (trk->is_muted() ? " Muted" : " Unmuted");
                    }
                } else if (ImGui::IsKeyPressed(ImGuiKey_F1)) {
                    app.transpose_scope(active_ch, -1, false, false, false);
                } else if (ImGui::IsKeyPressed(ImGuiKey_F2)) {
                    app.transpose_scope(active_ch, +1, false, false, false);
                } else if (ImGui::IsKeyPressed(ImGuiKey_F11)) {
                    app.transpose_scope(active_ch, -1, true, false, false);
                } else if (ImGui::IsKeyPressed(ImGuiKey_F12)) {
                    app.transpose_scope(active_ch, +1, true, false, false);
                } else if (ImGui::IsKeyPressed(ImGuiKey_Equal) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd)) {
                    app.set_ui_scale_index(app.ui_scale_idx + 1);
                } else if (ImGui::IsKeyPressed(ImGuiKey_Minus) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract)) {
                    app.set_ui_scale_index(app.ui_scale_idx - 1);
                } else if (ImGui::IsKeyPressed(ImGuiKey_0) || ImGui::IsKeyPressed(ImGuiKey_Keypad0)) {
                    app.set_ui_scale_index(aethel_groove::GrooveApp::kDefaultUiScaleIdx);
                }
            } else if (io.KeyShift && !io.KeyCtrl && !io.KeyAlt) {
                if (ImGui::IsKeyPressed(ImGuiKey_F1))       app.transpose_scope(active_ch, -1, false, false, true);
                else if (ImGui::IsKeyPressed(ImGuiKey_F2))  app.transpose_scope(active_ch, +1, false, false, true);
                else if (ImGui::IsKeyPressed(ImGuiKey_F11)) app.transpose_scope(active_ch, -1, true,  false, true);
                else if (ImGui::IsKeyPressed(ImGuiKey_F12)) app.transpose_scope(active_ch, +1, true,  false, true);
            } else if (io.KeyAlt && !io.KeyCtrl && !io.KeyShift) {
                if (ImGui::IsKeyPressed(ImGuiKey_F1))       app.transpose_scope(active_ch, -1, false, true, false);
                else if (ImGui::IsKeyPressed(ImGuiKey_F2))  app.transpose_scope(active_ch, +1, false, true, false);
                else if (ImGui::IsKeyPressed(ImGuiKey_F11)) app.transpose_scope(active_ch, -1, true,  true, false);
                else if (ImGui::IsKeyPressed(ImGuiKey_F12)) app.transpose_scope(active_ch, +1, true,  true, false);
                else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                    const int np = app.active_track_num_pages(active_ch);
                    if (np > 1) {
                        app.seq_page = (app.seq_page + np - 1) % np;
                        app.status_banner = "BeatStep Page " + std::to_string(app.seq_page + 1) + "/" + std::to_string(np);
                    }
                } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                    const int np = app.active_track_num_pages(active_ch);
                    if (np > 1) {
                        app.seq_page = (app.seq_page + 1) % np;
                        app.status_banner = "BeatStep Page " + std::to_string(app.seq_page + 1) + "/" + std::to_string(np);
                    }
                }
            } else if (!io.KeyCtrl && !io.KeyShift && !io.KeyAlt) {
                // Clean 4-Group Hero Navigation (F1 Sequencer | F2 Instrument | F3 Mod/Auto | F4 Mixer)
                // Remembers last sub-view when returning; pressing again toggles sub-view!
                if (ImGui::IsKeyPressed(ImGuiKey_F1))      app.switch_to_tab_group(0);
                else if (ImGui::IsKeyPressed(ImGuiKey_F2)) app.switch_to_tab_group(1);
                else if (ImGui::IsKeyPressed(ImGuiKey_F3)) app.switch_to_tab_group(2);
                else if (ImGui::IsKeyPressed(ImGuiKey_F4)) app.switch_to_tab_group(3);
            }

            if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
                if (io.KeyCtrl) app.panic_stop_all_voices(false);
                else app.set_playing(!app.is_playing);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Tab)) {
                if (app.view == aethel_groove::Perspective::Modulation ||
                    app.view == aethel_groove::Perspective::Mixer ||
                    app.view == aethel_groove::Perspective::SampleEditor ||
                    app.view == aethel_groove::Perspective::LoopDeck ||
                    app.view == aethel_groove::Perspective::SynthEditor ||
                    app.view == aethel_groove::Perspective::PhraseEditor) {
                    app.view = app.last_seq_view;
                } else {
                    app.view = (app.view == aethel_groove::Perspective::FlRack)
                        ? aethel_groove::Perspective::RenoiseTracker
                        : aethel_groove::Perspective::FlRack;
                    app.last_seq_view = app.view;
                }
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F9)) app.rec_armed = !app.rec_armed;
        }
        handle_global_piano_keyboard(app);

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        const ImGuiWindowFlags root_flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus;

        ImGui::Begin("##AethelGrooveRoot", nullptr, root_flags);

        // ====================================================================
        // CALM 2-ROW ARCHITECTURAL TOP BAR (Clean Labels, Right-Aligned Utility & Panels)
        // ====================================================================
        const float hh = app.hero_btn_h();
        const float rh = app.btn_h();
        const float win_w = ImGui::GetContentRegionAvail().x;
        const bool compact_w = (win_w < app.sc(980.0f));
        const float pad_x = ImGui::GetStyle().FramePadding.x;
        const float win_pad_x = ImGui::GetStyle().WindowPadding.x;
        auto measure_btn = [&](const char* txt) -> float {
            return ImGui::CalcTextSize(txt).x + pad_x * 2.0f;
        };

        // --- TOP BAR ROW 1: TRANSPORT & TEMPO (left) | ZOOM / SAVE / LOAD / ? (right) ---
        const bool was_playing = app.is_playing;
        if (was_playing) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.34f, 0.96f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.20f, 0.27f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(was_playing ? "Stop" : "Play", ImVec2(app.sc(64.0f), hh))) {
            app.set_playing(!was_playing);
        }
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play / Stop Transport [Space]");

        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool was_rec = app.rec_armed;
        if (was_rec) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.22f, 0.24f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(was_rec ? "Edit · Rec" : "Edit", ImVec2(was_rec ? 0.0f : app.sc(58.0f), hh))) {
            app.rec_armed = !was_rec;
        }
        if (was_rec) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Renoise Edit / Rec Mode [ESC or F9]\nON: Keyboard writes notes/slices (live rec when playing)\nOFF: Jam freely without modifying pattern");

        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (ImGui::Button("Panic", ImVec2(0.0f, hh))) {
            app.panic_stop_all_voices(false);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click-free Audio Panic [Shift+ESC or Ctrl+Space]: stop all ringing voices & tails");

        // Match vertical FramePadding of DragFloat / SliderFloat to exact Row 1 button height `hh`!
        const float row1_pad_y = std::max(2.0f, std::floor((hh - ImGui::GetFontSize()) * 0.5f));

        ImGui::SameLine(0.0f, app.sc(14.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad_x, row1_pad_y));
        ImGui::SetNextItemWidth(app.sc(96.0f));
        if (ImGui::DragFloat("##bpm", &app.bpm, 0.25f, 40.0f, 240.0f, "%.1f BPM")) {
            app.bpm = std::clamp(app.bpm, 40.0f, 240.0f);
            app.mixer.clock().set_bpm(app.bpm);
        }
        ImGui::PopStyleVar();
        if (ImGui::IsItemHovered() && (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
            ImGui::OpenPopup("##BpmTypePopup");
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Drag to adjust BPM | Double-Click, Right-Click or Ctrl+Click to type exact BPM + Tap Tempo");
        }
        if (ImGui::BeginPopup("##BpmTypePopup")) {
            static float s_bpm_edit = 124.0f;
            static std::chrono::steady_clock::time_point s_last_tap{};
            static bool s_has_tap = false;
            if (ImGui::IsWindowAppearing()) {
                s_bpm_edit = app.bpm;
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::TextDisabled("SET TEMPO (BPM)");
            ImGui::SetNextItemWidth(app.sc(110.0f));
            if (ImGui::InputFloat("##bpm_in", &s_bpm_edit, 0.0f, 0.0f, "%.1f", ImGuiInputTextFlags_EnterReturnsTrue)) {
                app.bpm = std::clamp(s_bpm_edit, 40.0f, 240.0f);
                app.mixer.clock().set_bpm(app.bpm);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0.0f, app.sc(4.0f));
            if (ImGui::Button("OK", ImVec2(0.0f, app.sm_btn_h()))) {
                app.bpm = std::clamp(s_bpm_edit, 40.0f, 240.0f);
                app.mixer.clock().set_bpm(app.bpm);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::Button("-1##bm", ImVec2(app.sc(34.0f), app.sm_btn_h()))) {
                app.bpm = std::clamp(app.bpm - 1.0f, 40.0f, 240.0f);
                s_bpm_edit = app.bpm;
                app.mixer.clock().set_bpm(app.bpm);
            }
            ImGui::SameLine(0.0f, app.sc(3.0f));
            if (ImGui::Button("+1##bp", ImVec2(app.sc(34.0f), app.sm_btn_h()))) {
                app.bpm = std::clamp(app.bpm + 1.0f, 40.0f, 240.0f);
                s_bpm_edit = app.bpm;
                app.mixer.clock().set_bpm(app.bpm);
            }
            ImGui::SameLine(0.0f, app.sc(6.0f));
            if (ImGui::Button("TAP", ImVec2(app.sc(52.0f), app.sm_btn_h()))) {
                const auto now = std::chrono::steady_clock::now();
                if (s_has_tap) {
                    const double dt = std::chrono::duration<double>(now - s_last_tap).count();
                    if (dt > 0.22 && dt < 1.8) {
                        const float tap_bpm = static_cast<float>(std::round((60.0 / dt) * 10.0) * 0.1);
                        app.bpm = std::clamp(tap_bpm, 40.0f, 240.0f);
                        s_bpm_edit = app.bpm;
                        app.mixer.clock().set_bpm(app.bpm);
                    }
                }
                s_last_tap = now;
                s_has_tap = true;
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, app.sc(6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad_x, row1_pad_y));
        ImGui::SetNextItemWidth(app.sc(78.0f));
        float swing_pct = app.swing * 100.0f;
        if (ImGui::SliderFloat("##swg", &swing_pct, 0.0f, 75.0f, "Swg %.0f%%")) {
            app.swing = swing_pct * 0.01f;
            app.sync_swing_meta();
        }
        ImGui::PopStyleVar();
        if (ImGui::IsItemHovered()) {
            app.set_hover_dial("Swing", [](aethel_groove::GrooveApp& a, int d) -> std::string {
                a.swing = std::clamp(a.swing + 0.02f * static_cast<float>(d), 0.0f, 0.75f);
                a.sync_swing_meta();
                char b[32]; std::snprintf(b, sizeof(b), "Swing %.0f%%", a.swing * 100.0f); return b;
            });
        }

        // Unified Musical Key, Base Note Octave & Scale Lock Pill -> CAD Popup
        ImGui::SameLine(0.0f, app.sc(6.0f));
        const bool scale_on = (app.scale_type > 0);
        if (scale_on) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        char scl_lbl[44];
        if (scale_on) {
            std::snprintf(scl_lbl, sizeof(scl_lbl), "%s%d · %s",
                          aethel_groove::kRootNames[app.scale_root],
                          app.tracker_octave,
                          aethel_groove::kScaleNames[app.scale_type]);
        } else {
            std::snprintf(scl_lbl, sizeof(scl_lbl), "Oct %d · Chrom", app.tracker_octave);
        }
        if (ImGui::Button(scl_lbl, ImVec2(0.0f, hh))) ImGui::OpenPopup("##ScalePopup");
        if (scale_on) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel > 0.1f) {
                app.tracker_octave = std::clamp(app.tracker_octave + 1, 1, 6);
            } else if (wheel < -0.1f) {
                app.tracker_octave = std::clamp(app.tracker_octave - 1, 1, 6);
            }
            app.set_hover_dial("Base Octave", [](aethel_groove::GrooveApp& a, int d) -> std::string {
                a.tracker_octave = std::clamp(a.tracker_octave + d, 1, 6);
                char b[36];
                std::snprintf(b, sizeof(b), "Base Octave %d (%s%d)",
                              a.tracker_octave, aethel_groove::kRootNames[a.scale_root], a.tracker_octave);
                return b;
            });
            ImGui::SetTooltip("Global Base Octave (%s%d) & Scale Lock\nClick: Octave (1..6), Root & Scale\nScroll / [ ] / BeatStep Dial: Octave -1 / +1",
                              aethel_groove::kRootNames[app.scale_root], app.tracker_octave);
        }
        if (ImGui::BeginPopup("##ScalePopup")) {
            ImGui::TextDisabled("BASE OCTAVE & SCALE LOCK");
            ImGui::Separator();
            ImGui::TextDisabled("Base Octave (Keys & Pads · Base %s%d):",
                                aethel_groove::kRootNames[scale_on ? app.scale_root : 0], app.tracker_octave);
            for (int oc = 1; oc <= 6; ++oc) {
                if (oc > 1) ImGui::SameLine(0.0f, app.sc(4.0f));
                const bool is_oc = (app.tracker_octave == oc);
                if (is_oc) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                char olbl[16];
                std::snprintf(olbl, sizeof(olbl), "C%d##boct_%d", oc, oc);
                if (ImGui::Button(olbl, ImVec2(app.sc(38.0f), app.btn_h()))) {
                    app.tracker_octave = oc;
                }
                if (is_oc) ImGui::PopStyleColor(2);
            }
            ImGui::Separator();
            ImGui::TextDisabled("Root Note:");
            for (int r = 0; r < 12; ++r) {
                if (r % 6 != 0) ImGui::SameLine(0.0f, app.sc(4.0f));
                const bool is_r = (app.scale_root == r);
                if (is_r) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.38f, 0.85f, 0.92f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                }
                if (ImGui::Button(aethel_groove::kRootNames[r], ImVec2(app.sc(38.0f), app.btn_h()))) {
                    app.scale_root = r;
                    if (app.scale_type == 0) app.scale_type = 1;
                }
                if (is_r) ImGui::PopStyleColor(2);
            }
            ImGui::Separator();
            ImGui::TextDisabled("Scale:");
            for (int t = 0; t < aethel_groove::kNumScaleTypes; ++t) {
                if (ImGui::Selectable(aethel_groove::kScaleNames[t], app.scale_type == t, 0, ImVec2(0.0f, app.sm_btn_h()))) {
                    app.scale_type = t;
                }
            }
            if (app.scale_type > 0) {
                ImGui::Separator();
                if (ImGui::Button("Fit Active Track / Selection to Scale", ImVec2(-1.0f, app.btn_h()))) {
                    app.quantize_selection_to_scale();
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }

        // Right-aligned utility cluster on Row 1: [100%] [Save] [Projects] [?]
        {
            const char* zoom_lbl = aethel_groove::GrooveApp::kUiScaleLabels[app.ui_scale_idx];
            char proj_btn_lbl[40];
            if (!app.active_project_name.empty()) {
                std::string short_pn = app.active_project_name;
                if (short_pn.size() > 14) short_pn = short_pn.substr(0, 13) + ".";
                std::snprintf(proj_btn_lbl, sizeof(proj_btn_lbl), "Proj · %s", short_pn.c_str());
            } else {
                std::snprintf(proj_btn_lbl, sizeof(proj_btn_lbl), "Projects");
            }
            const float util_w = measure_btn(zoom_lbl) + measure_btn("Save") + measure_btn(proj_btn_lbl) +
                                 app.sc(28.0f) + app.sc(4.0f) * 3.0f;
            const float target_x = win_pad_x + win_w - util_w;
            if (!compact_w && target_x > ImGui::GetCursorPosX() + app.sc(14.0f)) {
                ImGui::SameLine(target_x);
            } else {
                ImGui::SameLine(0.0f, app.sc(10.0f));
            }
            if (ImGui::Button(zoom_lbl, ImVec2(0.0f, hh))) {
                ImGui::OpenPopup("##UiScalePopup");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("UI Scale (Ctrl+ / Ctrl- / Ctrl+0)");
            if (ImGui::BeginPopup("##UiScalePopup")) {
                ImGui::TextDisabled("UI SCALE");
                ImGui::Separator();
                if (ImGui::Button("A-  Smaller", ImVec2(app.sc(92.0f), app.sm_btn_h()))) {
                    app.set_ui_scale_index(app.ui_scale_idx - 1);
                }
                ImGui::SameLine(0.0f, app.sc(4.0f));
                if (ImGui::Button("A+  Larger", ImVec2(app.sc(92.0f), app.sm_btn_h()))) {
                    app.set_ui_scale_index(app.ui_scale_idx + 1);
                }
                ImGui::Separator();
                const char* tier_desc[6] = {
                    "80%  - Studio Compact (Wayland 1.25x)",
                    "90%  - Crisp Laptop",
                    "100% - Standard Studio",
                    "115% - Comfort",
                    "130% - Large / Relaxed",
                    "150% - Touch / 4K"
                };
                for (int t = 0; t < aethel_groove::GrooveApp::kNumUiScales; ++t) {
                    if (ImGui::Selectable(tier_desc[t], app.ui_scale_idx == t, 0, ImVec2(0.0f, app.sm_btn_h()))) {
                        app.set_ui_scale_index(t);
                    }
                }
                ImGui::EndPopup();
            }

            ImGui::SameLine(0.0f, app.sc(4.0f));
            if (ImGui::Button("Save", ImVec2(0.0f, hh))) {
                if (!app.active_project_path.empty()) {
                    app.save_current_project();
                } else {
                    app.refresh_project_list();
                    open_projects_popup_req = true;
                    focus_project_name_req = true;
                }
            }
            if (ImGui::IsItemHovered()) {
                if (!app.active_project_name.empty()) {
                    ImGui::SetTooltip("Save [%s] (Ctrl+S) | Ctrl+Shift+S: Save As...", app.active_project_name.c_str());
                } else {
                    ImGui::SetTooltip("Save Project As... (Ctrl+S quick-saves kit, Ctrl+Shift+S names a project)");
                }
            }

            ImGui::SameLine(0.0f, app.sc(4.0f));
            if (!app.active_project_name.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.25f, 0.36f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(proj_btn_lbl, ImVec2(0.0f, hh))) {
                app.refresh_project_list();
                open_projects_popup_req = true;
                focus_project_name_req = false;
            }
            if (!app.active_project_name.empty()) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Save As, Open & Manage Synced Projects (Ctrl+O)\nFolder: %s",
                                  aethel_groove::GrooveApp::projects_dir_path().c_str());
            }

            if (open_projects_popup_req) {
                ImGui::OpenPopup("##ProjectsPopup");
                open_projects_popup_req = false;
            }
            ImGui::SetNextWindowSize(ImVec2(app.sc(430.0f), app.sc(430.0f)), ImGuiCond_Appearing);
            if (ImGui::BeginPopup("##ProjectsPopup")) {
                const float sh = app.sm_btn_h();
                ImGui::TextDisabled("AETHEL GROOVE PROJECTS  (%zu)", app.project_entries.size());
                ImGui::TextDisabled("Synced folder: %s", aethel_groove::GrooveApp::to_portable_path(
                    aethel_groove::GrooveApp::projects_dir_path()).c_str());
                ImGui::Separator();

                if (focus_project_name_req && ImGui::IsWindowAppearing()) {
                    ImGui::SetKeyboardFocusHere();
                    focus_project_name_req = false;
                }
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - app.sc(84.0f));
                const bool enter_save = ImGui::InputTextWithHint(
                    "##ProjSaveName", "Project name (e.g. Dub_Session_01)...",
                    app.project_save_name, sizeof(app.project_save_name),
                    ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine(0.0f, 4.0f);
                if ((ImGui::Button("Save As", ImVec2(-1.0f, sh)) || enter_save) && app.project_save_name[0] != '\0') {
                    if (app.save_named_project(app.project_save_name)) {
                        ImGui::CloseCurrentPopup();
                    }
                }

                if (ImGui::Button("Save Now [Ctrl+S]", ImVec2(0.0f, sh))) {
                    app.save_current_project();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button("New Project", ImVec2(0.0f, sh))) {
                    app.new_clean_project();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button("Renoise .xrns", ImVec2(0.0f, sh))) {
                    std::error_code rec;
                    const auto rdir = aethel_groove::GrooveApp::user_home_dir() / "Music" / "Renoise";
                    if (std::filesystem::is_directory(rdir, rec)) {
                        app.browser_dir = rdir.string();
                        app.refresh_browser();
                    }
                    app.show_browser = true;
                    app.show_matrix = false;
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open Sample/Renoise Browser directly in ~/Music/Renoise");
                ImGui::SameLine(0.0f, 4.0f);
                if (ImGui::Button("Refresh", ImVec2(-1.0f, sh))) {
                    app.refresh_project_list();
                }

                ImGui::Spacing();
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputTextWithHint("##ProjSearch", "Filter saved projects...", app.project_search, sizeof(app.project_search));
                ImGui::Separator();

                std::string pq(app.project_search);
                std::transform(pq.begin(), pq.end(), pq.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

                if (ImGui::BeginChild("##ProjListScroll", ImVec2(0.0f, -1.0f), false)) {
                    if (app.project_entries.empty()) {
                        ImGui::TextDisabled("No named projects saved yet. Enter a name above and click Save As.");
                    } else {
                        std::string delete_req;
                        for (size_t i = 0; i < app.project_entries.size(); ++i) {
                            const auto& pe = app.project_entries[i];
                            if (!pq.empty()) {
                                std::string hay = pe.name;
                                std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                                if (hay.find(pq) == std::string::npos) continue;
                            }
                            const bool is_cur = (!app.active_project_path.empty() && pe.path == app.active_project_path);
                            char row_lbl[196];
                            std::snprintf(row_lbl, sizeof(row_lbl), "%s%s   [%s · %.1f KB]##pr_%zu",
                                          is_cur ? "* " : "", pe.name.c_str(), pe.mtime_str.c_str(),
                                          static_cast<double>(pe.bytes) / 1024.0, i);
                            if (ImGui::Selectable(row_lbl, is_cur)) {
                                if (app.open_named_project(pe.path)) {
                                    ImGui::CloseCurrentPopup();
                                }
                            }
                            if (ImGui::BeginPopupContextItem()) {
                                if (ImGui::MenuItem("Open Project")) {
                                    if (app.open_named_project(pe.path)) ImGui::CloseCurrentPopup();
                                }
                                if (ImGui::MenuItem("Load Name into Save As")) {
                                    std::snprintf(app.project_save_name, sizeof(app.project_save_name), "%s_v2", pe.name.c_str());
                                }
                                ImGui::Separator();
                                if (ImGui::MenuItem("Delete Project")) {
                                    delete_req = pe.path;
                                }
                                ImGui::EndPopup();
                            }
                        }
                        if (!delete_req.empty()) {
                            app.delete_named_project(delete_req);
                        }
                    }
                    ImGui::EndChild();
                }
                ImGui::EndPopup();
            }

            ImGui::SameLine(0.0f, app.sc(4.0f));
            if (ImGui::Button("?", ImVec2(app.sc(28.0f), hh))) ImGui::OpenPopup("##ShortcutsPopup");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keyboard Shortcuts (Renoise-Style)");
        }
        if (ImGui::BeginPopup("##ShortcutsPopup")) {
            ImGui::TextDisabled("AETHEL GROOVE // KEYBOARD SHORTCUTS (RENOISE-STYLE)");
            ImGui::Separator();
            ImGui::BulletText("SPACE             : Play / Stop Transport (Ctrl+Space = Audio Panic)");
            ImGui::BulletText("ESC / F9          : Renoise Edit/Rec Mode (Tracker/FL) | Synth Tab: Drone/Hold ON/OFF");
            ImGui::BulletText("Shift + ESC       : Click-free Audio Panic (stop drones, samples & synth tails)");
            ImGui::BulletText("F1 .. F4 / TAB    : Sequencer (FL<->TRK) | Instrument (SMP<->SYN) | Mod/Auto | Mixer");
            ImGui::BulletText("Ctrl + / - / 0    : UI Zoom Larger / Smaller / Reset 100%%");
            ImGui::Separator();
            ImGui::BulletText("Ctrl + F1 / F2    : Transpose Selection (or Track) -1 / +1");
            ImGui::BulletText("Ctrl + F11 / F12  : Transpose Selection (or Track) -1 / +1 Octave");
            ImGui::BulletText("Shift + F1 / F2   : Transpose Whole Track -1 / +1");
            ImGui::BulletText("Shift + F11 / F12 : Transpose Whole Track -1 / +1 Octave");
            ImGui::BulletText("Alt + F1 / F2     : Transpose Entire Pattern -1 / +1");
            ImGui::BulletText("Alt + F11 / F12   : Transpose Entire Pattern -1 / +1 Octave");
            ImGui::BulletText("Alt + Up / Down   : Transpose Step/Selection (+Shift = Octave)");
            ImGui::Separator();
            ImGui::BulletText("Z..M / Q..U       : Play Polyphonic Chords & Notes (hold keys to record chord columns!)");
            ImGui::BulletText("Pattern Matrix    : Drag Down = Copy (+Alt = Alias) | Shift+Drag = Select | Ctrl+C/V/Shift+V");
            ImGui::BulletText("Ctrl + Z / Y      : Universal Undo / Redo (logs EVERY action & parameter change!)");
            ImGui::BulletText("Ctrl + C / X / V / D / A : Copy / Cut / Paste / Duplicate / Select All");
            ImGui::BulletText("Ctrl + M / +Shift : Mute / Solo Active Track");
            ImGui::BulletText("Ctrl + L          : Toggle 1-Click MIDI Learn Mode (click any slider -> move knob/fader)");
            ImGui::BulletText("Ctrl + S / Shift+S: Save Project / Save Project As...  (Ctrl+O: Open Projects)");
            ImGui::BulletText("Right-Click Track / P# : Rename, Color-Code & Pattern Sections");
            ImGui::EndPopup();
        }

        // --- TOP BAR ROW 2: CLEAN 4-GROUP HERO NAVIGATION (F1..F4) + DOCK PANELS ---
        const bool is_fl   = (app.view == aethel_groove::Perspective::FlRack);
        const bool is_trk  = (app.view == aethel_groove::Perspective::RenoiseTracker);
        const bool is_seq  = (is_fl || is_trk);
        const bool is_smp  = (app.view == aethel_groove::Perspective::SampleEditor);
        const bool is_ld   = (app.view == aethel_groove::Perspective::LoopDeck);
        const bool is_syn  = (app.view == aethel_groove::Perspective::SynthEditor);
        const bool is_phr  = (app.view == aethel_groove::Perspective::PhraseEditor);
        const bool is_inst = (is_smp || is_ld || is_syn || is_phr);
        const bool is_mod  = (app.view == aethel_groove::Perspective::Modulation);
        const bool is_mix  = (app.view == aethel_groove::Perspective::Mixer);

        auto grp_btn = [&](const char* label, bool active, int group, const char* tip) {
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.19f, 0.26f, 0.96f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button(label, ImVec2(0.0f, rh))) {
                app.switch_to_tab_group(group);
            }
            if (active) ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        };

        const bool last_was_trk = (is_seq ? is_trk : (app.last_seq_view == aethel_groove::Perspective::RenoiseTracker));
        const auto eff_inst = is_inst ? app.view : app.last_inst_view;

        const char* seq_lbl = compact_w
            ? (last_was_trk ? "Seq · TRK" : "Seq · FL")
            : (last_was_trk ? "Sequencer · Tracker" : "Sequencer · FL Rack");
        const char* inst_lbl = compact_w
            ? (eff_inst == aethel_groove::Perspective::LoopDeck ? "Inst · Loop"
               : (eff_inst == aethel_groove::Perspective::PhraseEditor ? "Inst · Phrases"
                  : (eff_inst == aethel_groove::Perspective::SynthEditor ? "Inst · Synth" : "Inst · Sample")))
            : (eff_inst == aethel_groove::Perspective::LoopDeck ? "Instrument · Loop Deck"
               : (eff_inst == aethel_groove::Perspective::PhraseEditor ? "Instrument · Phrases"
                  : (eff_inst == aethel_groove::Perspective::SynthEditor ? "Instrument · Synth" : "Instrument · Sample")));
        const char* mod_lbl = compact_w ? "Mod" : "Mod / Auto";
        const char* mix_lbl = "Mixer";

        grp_btn(seq_lbl,  is_seq,  0, "F1: Sequencer (remembers FL Rack or Tracker; press again or TAB to toggle)");
        ImGui::SameLine(0.0f, app.sc(4.0f));
        grp_btn(inst_lbl, is_inst, 1, "F2: Instrument (cycles Sample / Loop Deck / Synth / Renoise Phrases)");
        ImGui::SameLine(0.0f, app.sc(4.0f));
        grp_btn(mod_lbl,  is_mod,  2, "F3: Modulators & Per-Pattern Automation (press again to toggle)");
        ImGui::SameLine(0.0f, app.sc(4.0f));
        grp_btn(mix_lbl,  is_mix,  3, "F4: Architectural CAD Mixer & Master Output");

        // Right-aligned Dock & Hardware toggles (clear visual separation from primary navigation!)
        const bool was_mx = app.show_matrix;
        const int live_p = app.live_pattern_index();
        const bool has_qp = app.has_queued_pattern_any();
        char mx_lbl[48];
        if (has_qp) {
            std::snprintf(mx_lbl, sizeof(mx_lbl), "Matrix P%d>P%u",
                          live_p + 1, app.queued_pattern_any() + 1);
        } else {
            const std::string lp_nm = app.pattern_display_name(live_p, true, 10);
            std::snprintf(mx_lbl, sizeof(mx_lbl), "Matrix · %s", lp_nm.c_str());
        }
        const bool hw_open = hw_lab.show_panel;
        const bool hw_conn = hw_lab.is_connected();
        const bool fp2_open = fp2.show_panel;
        const bool fp2_conn = fp2.is_connected();
        const bool midi_open = midi_host.show_panel;
        const bool midi_learn = midi_host.learn_mode;
        const size_t midi_cnt = midi_host.devices.size();
        const char* hw_lbl = hw_conn ? "HW · On" : "HW";
        const char* fp_lbl = fp2_conn ? "FP2 · On" : "FP2";
        char midi_lbl[32];
        if (midi_learn) std::snprintf(midi_lbl, sizeof(midi_lbl), "MIDI · Learn");
        else if (midi_cnt > 0) std::snprintf(midi_lbl, sizeof(midi_lbl), "MIDI · %zu", midi_cnt);
        else std::snprintf(midi_lbl, sizeof(midi_lbl), "MIDI");

        {
            float dock_w = measure_btn(mx_lbl) + measure_btn("Samples") + measure_btn("Inspector") +
                           measure_btn(midi_lbl) + measure_btn(hw_lbl) + measure_btn(fp_lbl) + app.sc(4.0f) * 5.0f;
            if (is_fl) dock_w += measure_btn("Graph") + app.sc(8.0f);
            const float target_x = win_pad_x + win_w - dock_w;
            if (!compact_w && target_x > ImGui::GetCursorPosX() + app.sc(16.0f)) {
                ImGui::SameLine(target_x);
            } else {
                ImGui::SameLine(0.0f, app.sc(12.0f));
            }
        }

        if (is_fl) {
            const bool was_graph = app.show_graph_editor;
            if (was_graph) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            }
            if (ImGui::Button("Graph", ImVec2(0.0f, rh))) {
                app.show_graph_editor = !was_graph;
                app.save_ui_prefs();
            }
            if (was_graph) ImGui::PopStyleColor(2);
            ImGui::SameLine(0.0f, app.sc(8.0f));
        }
        if (was_mx) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        const ImVec2 mx_p0 = ImGui::GetCursorScreenPos();
        if (ImGui::Button(mx_lbl, ImVec2(0.0f, rh))) {
            app.show_matrix = !was_mx;
            if (app.show_matrix) app.show_browser = false;
            app.save_ui_prefs();
        }
        if (was_mx) ImGui::PopStyleColor(2);
        const int live_pcol = app.pattern_meta[std::clamp(live_p, 0, aethel_groove::kMaxPatterns - 1)].color_idx;
        if (live_pcol >= 0 && live_pcol < aethel_groove::kNumCadColors) {
            const auto& pc = aethel_groove::kCadPalette[live_pcol];
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(mx_p0.x + 1.0f, mx_p0.y + 3.0f),
                ImVec2(mx_p0.x + app.sc(3.5f), mx_p0.y + rh - 3.0f),
                ImGui::ColorConvertFloat4ToU32(ImVec4(pc.r, pc.g, pc.b, 0.95f)), 1.5f);
        }

        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool was_browser = app.show_browser;
        if (was_browser) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Samples", ImVec2(0.0f, rh))) {
            app.show_browser = !was_browser;
            if (app.show_browser) app.show_matrix = false;
        }
        if (was_browser) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool was_insp = app.show_inspector;
        if (was_insp) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button("Inspector", ImVec2(0.0f, rh))) {
            app.show_inspector = !was_insp;
            app.save_ui_prefs();
        }
        if (was_insp) ImGui::PopStyleColor(2);

        ImGui::SameLine(0.0f, app.sc(4.0f));
        const bool midi_styled = (midi_learn || midi_cnt > 0 || midi_open);
        if (midi_learn) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.54f, 0.24f, 0.82f, 0.94f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (midi_cnt > 0) {
            ImGui::PushStyleColor(ImGuiCol_Button, midi_open ? ImVec4(0.16f, 0.44f, 0.72f, 0.94f) : ImVec4(0.18f, 0.36f, 0.58f, 0.86f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (midi_open) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(midi_lbl, ImVec2(0.0f, rh))) {
            midi_host.show_panel = !midi_open;
        }
        if (midi_styled) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Universal MIDI Controllers, 1-Click Learn (Ctrl+L) & Gesture-Grids Conductor\nAuto-connects Launchpad, APC, MPK, KeyStep/MiniLab, Launchkey, nanoKONTROL2, MIDIMix, MCU & Keyboards");
        }

        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (hw_conn) {
            ImGui::PushStyleColor(ImGuiCol_Button, hw_open ? ImVec4(0.14f, 0.54f, 0.34f, 0.94f) : ImVec4(0.16f, 0.44f, 0.29f, 0.84f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (hw_open) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(hw_lbl, ImVec2(0.0f, rh))) {
            hw_lab.show_panel = !hw_open;
        }
        if (hw_conn || hw_open) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Bidirectional BeatStep & Hardware Prototype Lab");
        }

        ImGui::SameLine(0.0f, app.sc(4.0f));
        if (fp2_conn) {
            ImGui::PushStyleColor(ImGuiCol_Button, fp2_open ? ImVec4(0.10f, 0.52f, 0.48f, 0.94f) : ImVec4(0.12f, 0.42f, 0.39f, 0.84f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else if (fp2_open) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.27f, 0.35f, 0.90f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(fp_lbl, ImVec2(0.0f, rh))) {
            fp2.show_panel = !fp2_open;
        }
        if (fp2_conn || fp2_open) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Native Bidirectional PreSonus FaderPort V2");
        }

        ImGui::Separator();

        // ====================================================================
        // MAIN FULL-HEIGHT WORKSPACE + RESPONSIVE LEFT DOCK & RIGHT INSPECTOR
        // ====================================================================
        const float hw_h = (hw_lab.show_panel ? app.sc(112.0f) : 0.0f)
                         + (fp2.show_panel ? app.sc(68.0f) : 0.0f);
        const float status_h = ImGui::GetTextLineHeightWithSpacing() + 4.0f + hw_h;
        const float work_h = std::max(240.0f, ImGui::GetContentRegionAvail().y - status_h);
        ImGui::BeginChild("##MainWorkspaceRow", ImVec2(0.0f, work_h), false);

        if (app.show_matrix) {
            aethel_groove::render_pattern_matrix(app);
            ImGui::SameLine();
        } else if (app.show_browser) {
            aethel_groove::render_sample_browser(app);
            ImGui::SameLine();
        }

        const float insp_w = std::clamp(app.sc(326.0f), 260.0f, vp->Size.x * 0.28f);
        const float main_w = app.show_inspector
            ? std::max(360.0f, ImGui::GetContentRegionAvail().x - insp_w - app.sc(8.0f))
            : 0.0f;
        ImGui::BeginChild("##PrimaryStage", ImVec2(main_w, 0.0f), false);
        if (app.view == aethel_groove::Perspective::FlRack) {
            aethel_groove::render_fl_rack_view(app);
        } else if (app.view == aethel_groove::Perspective::RenoiseTracker) {
            aethel_groove::render_tracker_view(app);
        } else if (app.view == aethel_groove::Perspective::SampleEditor) {
            aethel_groove::render_sample_editor_view(app);
        } else if (app.view == aethel_groove::Perspective::LoopDeck) {
            aethel_groove::render_loop_deck_view(app);
        } else if (app.view == aethel_groove::Perspective::SynthEditor) {
            aethel_groove::render_synth_editor_view(app);
        } else if (app.view == aethel_groove::Perspective::PhraseEditor) {
            aethel_groove::render_phrase_editor_view(app);
        } else if (app.view == aethel_groove::Perspective::Modulation) {
            aethel_groove::render_modulation_tab(app);
        } else {
            aethel_groove::render_mixer_view(app, &midi_host);
        }
        ImGui::EndChild();

        if (app.show_inspector) {
            ImGui::SameLine();
            aethel_groove::render_right_inspector(app, &midi_host);
        }

        ImGui::EndChild();

        hw_lab.render_hw_lab_panel(app);
        fp2.render_panel(app);
        midi_host.render_panel(app);

        // Quiet Status Bar + Clickable Undo/Redo History Log Pill
        {
            char undo_pill[32];
            std::snprintf(undo_pill, sizeof(undo_pill), "Undo (%zu)", app.undo_stack.size());
            if (ImGui::SmallButton(undo_pill)) {
                ImGui::OpenPopup("##UndoHistoryPopup");
            }
            if (ImGui::IsItemHovered()) {
                const char* last_act = app.undo_stack.empty() ? "None yet" : app.undo_stack.back().label.c_str();
                ImGui::SetTooltip("Universal Undo History (%zu actions, %zu redo)\nLast: %s\nClick: Inspect / Jump | Ctrl+Z: Undo | Ctrl+Y: Redo",
                                  app.undo_stack.size(), app.redo_stack.size(), last_act);
            }
            if (ImGui::BeginPopup("##UndoHistoryPopup")) {
                ImGui::TextDisabled("UNDO HISTORY (%zu / %zu)", app.undo_stack.size(), aethel_groove::GrooveApp::kMaxUndo);
                ImGui::Separator();
                if (ImGui::Button("Undo [Ctrl+Z]", ImVec2(app.sc(105.0f), app.sm_btn_h()))) {
                    app.undo();
                }
                ImGui::SameLine(0.0f, app.sc(4.0f));
                if (ImGui::Button("Redo [Ctrl+Y]", ImVec2(app.sc(105.0f), app.sm_btn_h()))) {
                    app.redo();
                }
                ImGui::Separator();
                ImGui::BeginChild("##UndoLogList", ImVec2(app.sc(230.0f), app.sc(210.0f)), false);
                if (app.undo_stack.empty()) {
                    ImGui::TextDisabled("No recorded actions yet.");
                } else {
                    for (int idx = static_cast<int>(app.undo_stack.size()) - 1; idx >= 0; --idx) {
                        char row_b[96];
                        std::snprintf(row_b, sizeof(row_b), "%02d. %s##uh_%d",
                                      idx + 1, app.undo_stack[static_cast<size_t>(idx)].label.c_str(), idx);
                        if (ImGui::Selectable(row_b, false)) {
                            app.jump_to_undo_index(static_cast<size_t>(idx));
                            ImGui::CloseCurrentPopup();
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::EndPopup();
            }
            ImGui::SameLine(0.0f, app.sc(8.0f));
            ImGui::TextDisabled("%s  |  %s",
                                app.autosave_badge.c_str(), app.status_banner.c_str());
        }

        ImGui::End();

        // Universal Auto-Diff Undo Logger: commits EVERY discrete action & coalesces drags/encoders!
        {
            const bool gesture_active = ImGui::IsAnyItemActive() ||
                                        ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                                        ImGui::IsMouseDown(ImGuiMouseButton_Right);
            const bool discrete_input = ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
                                        ImGui::IsMouseReleased(ImGuiMouseButton_Right) ||
                                        io.InputQueueCharacters.Size > 0;
            const bool continuous_input = (std::abs(io.MouseWheel) > 0.01f);
            app.poll_auto_undo(gesture_active, discrete_input, continuous_input);
        }

        ImGui::Render();
        int fb_w = 0, fb_h = 0;
        glfwGetFramebufferSize(window, &fb_w, &fb_h);
        glViewport(0, 0, fb_w, fb_h);
        glClearColor(0.94f, 0.95f, 0.96f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    midi_host.shutdown();
    fp2.disconnect();
    hw_lab.disconnect();
    app.save_autosave(true);
    app.set_playing(false);
    if (desktop_backend) desktop_backend->stop();
#if defined(AUDIO_CORE_HAS_PIPEWIRE)
    if (pw_online) pw.stop();
#endif

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    std::cout << "[Aethel Groove] Terminated cleanly." << std::endl;
    return 0;
}

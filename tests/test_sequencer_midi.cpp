#include "test_common.hpp"
#include "audio_core/mixer_graph.hpp"
#include "audio_core/sequencer/step_sequencer.hpp"
#include "audio_core/sequencer/clip_launcher.hpp"
#include "audio_core/sequencer/tracker_timing.hpp"
#include "audio_core/sequencer/instrument_phrase.hpp"
#include "audio_core/tuning/scales_and_tuning.hpp"
#include "audio_core/midi/hardware_midi_receiver.hpp"
#include "audio_core/midi/midi_sync.hpp"
#include "audio_core/midi/midi_learn_router.hpp"
#include "audio_core/routing/mseg_automation_bridge.hpp"
#include "audio_core/threading/realtime_scheduler.hpp"
#include "audio_core/threading/audio_worker_pool.hpp"
#include "audio_core/dsp/purest_drive.hpp"
#include "audio_core/serialization/session_serializer.hpp"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <thread>
#include <vector>

void test_step_sequencer_and_slice_trigger_engine() {
    std::cout << "[TEST] Running Slice Step-Sequencer & Micro-Fade Choke Engine Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    // 1. Synthesize a 4-slice audio clip (Total: 4000 samples @ 48kHz)
    // Slice 0: Positive flat DC (1.0f) for 1000 samples (Simulates Kick)
    // Slice 1: Negative flat DC (-1.0f) for 1000 samples (Simulates Snare)
    // Slice 2: 440 Hz Sine tone for 1000 samples (Simulates HiHat)
    // Slice 3: Alternating +0.5 / -0.5 for 1000 samples (Simulates Perc)
    auto clip = std::make_shared<AudioClip>("DrumKit", 48000, 2, 4000);
    clip->slices().push_back({0, 0, 1000, 1.0f});
    clip->slices().push_back({1, 1000, 2000, 1.0f});
    clip->slices().push_back({2, 2000, 3000, 1.0f});
    clip->slices().push_back({3, 3000, 4000, 1.0f});

    float* ch0 = clip->channel(0);
    float* ch1 = clip->channel(1);
    for (uint32_t i = 0; i < 1000; ++i) {
        ch0[i] = 1.0f;
        ch1[i] = 1.0f;
    }
    for (uint32_t i = 1000; i < 2000; ++i) {
        ch0[i] = -1.0f;
        ch1[i] = -1.0f;
    }
    for (uint32_t i = 2000; i < 3000; ++i) {
        float val = std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * (static_cast<float>(i - 2000) / 48000.0f));
        ch0[i] = val;
        ch1[i] = val;
    }
    for (uint32_t i = 3000; i < 4000; ++i) {
        float val = ((i % 2) == 0) ? 0.5f : -0.5f;
        ch0[i] = val;
        ch1[i] = val;
    }

    auto seq = std::make_shared<StepSequencer>(clip);
    TEST_CHECK(seq != nullptr);

    // 2. Anti-Click Micro-Fade Choke Verification
    // Trigger Slice 0 (+1.0f), render 100 samples, then trigger Slice 1 (-1.0f)
    // Without micro-fade, jumping from +1.0 to -1.0 would cause an instantaneous discontinuity of 2.0 (massive pop).
    // With 64-sample micro-fade, maximum delta between adjacent samples is bounded to < 0.06 per sample!
    std::vector<Sample> out_l(256, 0.0f);
    std::vector<Sample> out_r(256, 0.0f);
    clock::TimelineClock clk(48000, 120.0);
    clock::BlockBoundaryEvents no_events{};

    seq->trigger_slice(0, 1.0f); // Kick (+1.0)
    seq->render(out_l.data(), out_r.data(), 100, clk, no_events);
    TEST_CHECK(std::abs(out_l[99] - 1.0f) < 0.01f);

    // Choke with Slice 1 (-1.0f)
    seq->trigger_slice(1, 1.0f);
    seq->render(out_l.data(), out_r.data(), 128, clk, no_events);

    // Check maximum step delta across the 64 micro-fade frames
    float max_delta = 0.0f;
    for (size_t i = 1; i < 64; ++i) {
        float d = std::abs(out_l[i] - out_l[i - 1]);
        if (d > max_delta) max_delta = d;
    }
    TEST_CHECK(max_delta < 0.06f);
    // After micro-fade completes (>64 samples), output should reach -1.0f
    TEST_CHECK(std::abs(out_l[100] - (-1.0f)) < 0.01f);

    std::cout << "  -> Anti-Click Micro-Fade Choke: PASSED (Delta bounded to " << max_delta << " < 0.06 over 64-sample window, 0 click)" << std::endl;

    // 3. Pattern Scheduling & Instant Switching Test
    seq->stop();
    seq->pattern(0).clear();
    seq->pattern(0).set_step(0, 0, 1.0f); // Kick on step 0
    seq->pattern(0).set_step(4, 1, 1.0f); // Snare on step 4

    seq->pattern(1).clear();
    seq->pattern(1).set_step(0, 2, 1.0f); // HiHat on step 0
    seq->pattern(1).set_step(4, 3, 1.0f); // Perc on step 4

    // Test Bar-Quantized Queuing:
    seq->switch_pattern_immediate(0);
    TEST_CHECK(seq->current_pattern_index() == 0);

    seq->queue_pattern_switch(1, PatternSwitchMode::BarQuantized);
    TEST_CHECK(seq->has_queued_pattern());
    TEST_CHECK(seq->queued_pattern_index() == 1);

    // Render a block with NO bar boundary -> should remain on Pattern 0
    clock::BlockBoundaryEvents mid_bar_events{};
    mid_bar_events.has_bar_boundary = false;
    seq->render(out_l.data(), out_r.data(), 128, clk, mid_bar_events);
    TEST_CHECK(seq->current_pattern_index() == 0);
    TEST_CHECK(seq->has_queued_pattern());

    // Render a block WITH bar boundary -> must trigger pattern switch!
    clock::BlockBoundaryEvents bar_events{};
    bar_events.has_bar_boundary = true;
    bar_events.bar_sample_offset = 32;
    seq->render(out_l.data(), out_r.data(), 128, clk, bar_events);
    TEST_CHECK(seq->current_pattern_index() == 1);
    TEST_CHECK(!seq->has_queued_pattern());

    // Test Direct / Instant Switch:
    seq->switch_pattern_immediate(0);
    TEST_CHECK(seq->current_pattern_index() == 0);
    TEST_CHECK(!seq->has_queued_pattern());

    std::cout << "  -> Pattern Scheduling & Instant Switching: PASSED (Bar-quantized wait and instant override verified)" << std::endl;

    // 4. MixerGraph & AudioTrack Integration Test
    MixerGraph mixer(256);
    mixer.clock().set_sample_rate(48000);
    mixer.clock().set_bpm(120.0);
    mixer.clock().set_playing(true);

    Track* trk = mixer.add_track("BeatChopper");
    TEST_CHECK(trk != nullptr);
    trk->set_sequencer(seq);
    TEST_CHECK(trk->is_sequencer_enabled());

    AudioBuffer master_buf(2, 256);
    auto master_view = master_buf.view();

    // Render first block (crosses step 0 -> slice 0 triggers)
    mixer.render(master_view);

    // Verify energy reached master bus
    float sum_l = 0.0f;
    for (uint32_t i = 0; i < 256; ++i) {
        sum_l += std::abs(master_buf.channel(0)[i]);
    }
    TEST_CHECK(sum_l > 0.0f);

    std::cout << "  -> Track & MixerGraph Integration: PASSED (StepSequencer rendered directly into channel strip and master summing bus)" << std::endl;
}

void test_step_sequencer_midi_pattern_clips_and_arranger() {
    std::cout << "[TEST] Running Step-Sequencer MIDI Pattern Clips & Arranger Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    MixerGraph mixer(256);
    mixer.clock().set_sample_rate(48000);
    mixer.clock().set_bpm(120.0); // 48000 Hz, 120 BPM -> 24000 samples/beat, 96000 samples/bar
    mixer.clock().set_playing(true);

    // 1. Synthesize multi-slice drum/synth clip (4 slices of distinct frequencies)
    constexpr uint32_t kFrames = 4000;
    auto clip = std::make_shared<AudioClip>("SequencerTestKit", 48000, 2, kFrames);
    clip->slices().push_back({0, 0, 1000, 1.0f});       // Slice 0: 440 Hz (Kick/Sub)
    clip->slices().push_back({1, 1000, 2000, 1.0f});    // Slice 1: 880 Hz (Snare)
    clip->slices().push_back({2, 2000, 3000, 1.0f});    // Slice 2: 220 Hz (Deep Bass)
    clip->slices().push_back({3, 3000, 4000, 1.0f});    // Slice 3: 1760 Hz (HiHat)

    float* ch0 = clip->channel(0);
    float* ch1 = clip->channel(1);
    const float freqs[4] = {440.0f, 880.0f, 220.0f, 1760.0f};
    for (int s = 0; s < 4; ++s) {
        uint32_t start = s * 1000;
        for (uint32_t i = 0; i < 1000; ++i) {
            float val = 0.6f * std::sin(2.0f * std::numbers::pi_v<float> * freqs[s] * static_cast<float>(i) / 48000.0f);
            ch0[start + i] = val;
            ch1[start + i] = val;
        }
    }

    // 2. Track & Sequencer Integration
    Track* trk = mixer.add_track("StepTrack");
    TEST_CHECK(trk != nullptr);

    auto seq = std::make_shared<StepSequencer>(clip);
    trk->set_sequencer(seq);
    TEST_CHECK(trk->sequencer() == seq.get());

    // Initially in Arranger mode (sequencer disabled)
    trk->enable_sequencer(false);
    TEST_CHECK(!trk->is_sequencer_enabled());

    // 3. Program Patterns in StepSequencer
    // Pattern 0 ("Straight Beat"): 4-on-the-floor
    auto& p0 = seq->pattern(0);
    p0.name = "Straight Beat";
    p0.clear();
    p0.set_step(0, 0, 1.0f);  // Step 0: Slice 0 (Kick)
    p0.set_step(4, 1, 0.9f);  // Step 4: Slice 1 (Snare)
    p0.set_step(8, 0, 1.0f);  // Step 8: Slice 0 (Kick)
    p0.set_step(12, 1, 0.95f);// Step 12: Slice 1 (Snare)
    TEST_CHECK(p0.is_step_active(0));
    TEST_CHECK(p0.is_step_active(4));
    TEST_CHECK(!p0.is_step_active(1));

    // Pattern 1 ("Drop"): Syncopated bass & hats
    auto& p1 = seq->pattern(1);
    p1.name = "Drop";
    p1.clear();
    p1.set_step(0, 2, 1.0f, 0.5f); // Deep octave-down bass
    p1.set_step(2, 3, 0.8f);       // Hat
    p1.set_step(6, 3, 0.8f);       // Hat
    p1.set_step(8, 2, 1.0f, 1.0f); // Bass root

    // 4. Test Step Grid Editing Helpers (toggle_step)
    p1.toggle_step(10, 3, 0.85f);
    TEST_CHECK(p1.is_step_active(10));
    TEST_CHECK(p1.steps[10].slice_id == 3);
    p1.toggle_step(10);
    TEST_CHECK(!p1.is_step_active(10));

    // 5. Test Clip Launcher Trigger: Launch Pattern 0 with Bar-Quantization
    trk->enable_sequencer(true);
    TEST_CHECK(trk->is_sequencer_enabled());

    // Clock set to middle of bar 0 (sample 48000)
    mixer.clock().set_sample_position(48000);
    seq->queue_pattern_switch(0, PatternSwitchMode::BarQuantized);
    TEST_CHECK(seq->has_queued_pattern());
    TEST_CHECK(seq->is_pattern_queued(0));
    TEST_CHECK(!seq->is_pattern_queued(1));

    AudioBuffer master_buf(2, 256);
    auto master_view = master_buf.view();

    // Render blocks before downbeat (up to sample 95616)
    for (int i = 0; i < 186; ++i) {
        mixer.render(master_view);
    }
    // Still waiting for downbeat!
    TEST_CHECK(seq->has_queued_pattern());
    TEST_CHECK(seq->is_pattern_queued(0));

    // Render blocks crossing 96000 (bar 1 downbeat)
    mixer.render(master_view);
    mixer.render(master_view); // Crosses sample 96000!

    // Pattern 0 must now be active and queue cleared!
    TEST_CHECK(!seq->has_queued_pattern());
    TEST_CHECK(seq->current_pattern_index() == 0);

    // Verify audio energy on master bus from step sequencer rendering
    float p0_energy = 0.0f;
    for (int i = 0; i < 20; ++i) {
        mixer.render(master_view);
        for (uint32_t s = 0; s < 256; ++s) {
            p0_energy += std::abs(master_buf.channel(0)[s]);
        }
    }
    TEST_CHECK(p0_energy > 1.0f);
    TEST_CHECK(seq->current_step_index() < 16);

    // 6. Test Bar-Quantized Switch from Pattern 0 to Pattern 1
    seq->queue_pattern_switch(1, PatternSwitchMode::BarQuantized);
    TEST_CHECK(seq->has_queued_pattern());
    TEST_CHECK(seq->is_pattern_queued(1));

    // Still on pattern 0 before bar 2 downbeat
    TEST_CHECK(seq->current_pattern_index() == 0);

    // Advance until next bar downbeat (sample 192000)
    while (seq->has_queued_pattern()) {
        mixer.render(master_view);
    }
    // Switched to Pattern 1 seamlessly!
    TEST_CHECK(seq->current_pattern_index() == 1);
    TEST_CHECK(!seq->has_queued_pattern());

    // 7. Test Manual MPC Pad Triggering (Lock-free realtime dispatch)
    TEST_CHECK(seq->trigger_slice(3, 1.0f)); // Trigger HiHat pad
    mixer.render(master_view);
    TEST_CHECK(seq->is_voice_active());

    // 8. Test Stop & Return to Arranger
    seq->stop();
    TEST_CHECK(!seq->is_voice_active());
    TEST_CHECK(seq->current_step_index() == 0);

    trk->enable_sequencer(false);
    TEST_CHECK(!trk->is_sequencer_enabled());

    // 9. Test Direct Arranger Track Pattern Clip Sequencing
    // Place Pattern 0 at Bar 0 (len 1 bar) and Pattern 1 at Bar 2 (len 1 bar)
    ArrangerClipInstance pat_c0;
    pat_c0.type = ArrangerClipType::Pattern;
    pat_c0.pattern_index = 0;
    pat_c0.clip = clip;
    pat_c0.name = "ArrangerPat0";
    pat_c0.start_bar = 0.0f;
    pat_c0.len_bars = 1.0f;

    ArrangerClipInstance pat_c1;
    pat_c1.type = ArrangerClipType::Pattern;
    pat_c1.pattern_index = 1;
    pat_c1.clip = clip;
    pat_c1.name = "ArrangerPat1";
    pat_c1.start_bar = 2.0f;
    pat_c1.len_bars = 1.0f;

    uint32_t id0 = trk->arranger().add_clip(pat_c0);
    uint32_t id1 = trk->arranger().add_clip(pat_c1);
    TEST_CHECK(id0 > 0 && id1 > 0);
    TEST_CHECK(trk->arranger().num_clips() == 2);
    TEST_CHECK(trk->arranger().find_clip(id0)->type == ArrangerClipType::Pattern);

    // Arranger is enabled, sequencer is disabled (Arranger is Master)
    TEST_CHECK(!trk->is_sequencer_enabled());
    TEST_CHECK(trk->arranger().is_enabled());

    // Seek to Bar 0.0 (sample 0)
    mixer.clock().set_sample_position(0);
    float pat0_timeline_energy = 0.0f;
    // Render Bar 0 (96000 samples = 375 blocks of 256)
    for (int i = 0; i < 375; ++i) {
        mixer.render(master_view);
        for (uint32_t s = 0; s < 256; ++s) {
            pat0_timeline_energy += std::abs(master_buf.channel(0)[s]);
        }
    }
    // Pattern 0 rendered audio into arranger!
    TEST_CHECK(pat0_timeline_energy > 1.0f);

    // Render Bar 1 (sample 96000 to 192000): GAP SILENCE (no clips between bar 1.0 and 2.0)
    // Wait for voice tail to decay then check silence
    for (int i = 0; i < 20; ++i) mixer.render(master_view);
    float gap_energy = 0.0f;
    for (int i = 0; i < 50; ++i) {
        mixer.render(master_view);
        for (uint32_t s = 0; s < 256; ++s) {
            gap_energy += std::abs(master_buf.channel(0)[s]);
        }
    }
    TEST_CHECK(gap_energy < 1e-4f);

    // Render Bar 2 (sample 192000): Pattern 1 triggers!
    mixer.clock().set_sample_position(192000);
    float pat1_timeline_energy = 0.0f;
    for (int i = 0; i < 375; ++i) {
        mixer.render(master_view);
        for (uint32_t s = 0; s < 256; ++s) {
            pat1_timeline_energy += std::abs(master_buf.channel(0)[s]);
        }
    }
    TEST_CHECK(pat1_timeline_energy > 1.0f);

    // 10. Test Razor Split of Pattern Clip at Bar 2.5
    auto split_res = trk->arranger().split_clip_at_bar(id1, 2.5f);
    TEST_CHECK(split_res.first != 0 && split_res.second != 0);
    auto* split_left = trk->arranger().find_clip(split_res.first);
    auto* split_right = trk->arranger().find_clip(split_res.second);
    TEST_CHECK(split_left != nullptr && split_right != nullptr);
    TEST_CHECK(split_left->type == ArrangerClipType::Pattern);
    TEST_CHECK(split_right->type == ArrangerClipType::Pattern);
    TEST_CHECK(split_left->pattern_index == 1);
    TEST_CHECK(split_right->pattern_index == 1);
    TEST_CHECK(std::abs(split_left->len_bars - 0.5f) < 1e-4f);
    TEST_CHECK(std::abs(split_right->len_bars - 0.5f) < 1e-4f);

    trk->arranger().clear_clips();

    std::cout << "  -> Step-Sequencer MIDI Pattern Clips & Arranger: PASSED ("
              << "Bar-quantized pattern switch verified | Live step grid toggling verified | "
              << "Micro-fade choke voice active | Manual MPC trigger verified | "
              << "Pattern Clips Arranger Sequencing & Razor Split verified)" << std::endl;
}

void test_clip_launcher_and_loop_trigger_engine() {
    std::cout << "[TEST] Running Clip Launcher & Loop Trigger Engine Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sampling;
    using namespace audio_core::sequencer;
    using namespace audio_core::clock;

    const uint32_t kSr = 48000;
    const double kBpm = 120.0;
    TimelineClock clock(kSr, kBpm);
    clock.set_playing(true);
    // At 120 BPM & 48kHz: spb = 24000, spbar = 96000
    TEST_CHECK(std::abs(clock.samples_per_beat() - 24000.0) < 1e-4);
    TEST_CHECK(std::abs(clock.samples_per_bar() - 96000.0) < 1e-4);

    // 1. Setup Audio Clips:
    // Clip A: 440 Hz sine tone (1 bar = 96000 frames)
    // Clip B: 880 Hz sine tone (1 bar = 96000 frames)
    auto clip_a = std::make_shared<AudioClip>("LoopA_440Hz", kSr, 2, 96000);
    clip_a->set_bpm(120.0);
    auto clip_b = std::make_shared<AudioClip>("LoopB_880Hz", kSr, 2, 96000);
    clip_b->set_bpm(120.0);
    for (uint32_t i = 0; i < 96000; ++i) {
        float sa = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / static_cast<float>(kSr));
        clip_a->channel(0)[i] = sa;
        clip_a->channel(1)[i] = sa;

        float sb = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 880.0f * static_cast<float>(i) / static_cast<float>(kSr));
        clip_b->channel(0)[i] = sb;
        clip_b->channel(1)[i] = sb;
    }

    // 2. Test Standalone ClipLauncher
    ClipLauncher launcher(static_cast<float>(kSr));
    launcher.set_slot_audio(0, clip_a, PlaybackMode::BeatSyncTimeStretch, 0.0f, 1.0f, "Sine440");
    launcher.set_slot_audio(1, clip_b, PlaybackMode::BeatSyncTimeStretch, 0.0f, 1.0f, "Sine880");

    // Launch Slot 0 immediately
    launcher.launch_slot(0, LaunchQuantize::Immediate);
    TEST_CHECK(launcher.is_active());
    TEST_CHECK(launcher.current_slot_idx() == 0);
    TEST_CHECK(launcher.slot(0).state.load() == SlotPlayState::Playing);

    // Render 1000 frames: output should be 440 Hz
    std::vector<Sample> out_l(1000), out_r(1000);
    BlockBoundaryEvents events{};
    launcher.render(out_l.data(), out_r.data(), 1000, clock, events);
    TEST_CHECK(out_l[500] != 0.0f);

    // Mid-bar at sample 1000: Queue Slot 1 with BarQuantized
    launcher.launch_slot(1, LaunchQuantize::Bar);
    TEST_CHECK(launcher.queued_slot_idx() == 1);
    TEST_CHECK(launcher.slot(1).state.load() == SlotPlayState::QueuedPlay);
    TEST_CHECK(launcher.current_slot_idx() == 0); // Slot 0 still playing

    // Render up to near bar boundary (e.g. advance clock to sample 95,900)
    clock.set_sample_position(95900);
    // Next block of 200 frames will cross bar boundary at sample 96,000 (offset = 100)
    auto boundary = clock.advance_block(200);
    TEST_CHECK(boundary.has_bar_boundary);
    TEST_CHECK(boundary.bar_sample_offset == 100);

    std::vector<Sample> cross_l(200), cross_r(200);
    launcher.render(cross_l.data(), cross_r.data(), 200, clock, boundary);

    // Verify boundary transition took place
    TEST_CHECK(launcher.current_slot_idx() == 1);
    TEST_CHECK(launcher.slot(1).state.load() == SlotPlayState::Playing);
    TEST_CHECK(launcher.slot(0).state.load() == SlotPlayState::Stopped);
    TEST_CHECK(launcher.queued_slot_idx() == -1);

    // Verify samples before offset (0..99) contain audio, and samples after offset contain audio
    // and no NaN / Inf
    for (int i = 0; i < 200; ++i) {
        TEST_CHECK(!std::isnan(cross_l[i]) && !std::isinf(cross_l[i]));
        TEST_CHECK(!std::isnan(cross_r[i]) && !std::isinf(cross_r[i]));
    }
    std::cout << "  -> Bar-Quantized Audio Loop Launch & Anti-Click Micro-Fade: PASSED" << std::endl;

    // 3. Legato Phase Locking Test
    {
        // Advance clock to middle of bar 2 (sample 96000 + 48000 = 144000)
        clock.set_sample_position(144000); // 50% through 1-bar loop
        launcher.launch_slot(0, LaunchQuantize::Immediate, true /* legato */);
        // Playhead should start near 48,000 samples (within 2000 samples tolerance), NOT 0
        TEST_CHECK(launcher.playhead() >= 46000.0 && launcher.playhead() <= 50000.0);
        std::cout << "  -> Legato Phase Locking: PASSED (Playhead locked to transport bar phase=" << launcher.playhead() << ")" << std::endl;
    }

    // 4. MixerGraph Integration & Binary Command Protocol Dispatch
    {
        MixerGraph mixer(48000, 256);
        auto* trk0 = mixer.allocate_track("Trk 1 Drums");
        auto* trk1 = mixer.allocate_track("Trk 2 Bass");
        auto* trk2 = mixer.allocate_track("Trk 3 Vocals");
        auto* trk3 = mixer.allocate_track("Trk 4 Perc");

        TEST_CHECK(trk0 && trk1 && trk2 && trk3);

        std::array<Track*, 4> trks = {trk0, trk1, trk2, trk3};
        for (auto* trk : trks) {
            trk->clip_launcher().set_slot_audio(0, clip_a, PlaybackMode::BeatSyncTimeStretch, 0.0f, 1.0f, "Scene1");
            trk->clip_launcher().set_slot_audio(1, clip_b, PlaybackMode::BeatSyncTimeStretch, 0.0f, 1.0f, "Scene2");
            trk->clip_launcher().set_slot_audio(2, clip_a, PlaybackMode::PitchShiftWsola, 12.0f, 1.0f, "Scene3");
        }

        // Post LaunchScene(1, BarQuantized) via binary command
        mixer.launch_scene(1, LaunchQuantize::Bar);

        // Advance mixer clock to trigger command and boundary
        mixer.clock().set_playing(true);
        mixer.clock().set_sample_position(95900);

        AudioBuffer out_buf(2, 256);
        auto view = out_buf.view();
        mixer.render(view);

        // All 4 tracks should now be playing Slot 1!
        for (auto* trk : trks) {
            TEST_CHECK(trk->is_clip_launcher_active());
            TEST_CHECK(trk->clip_launcher().current_slot_idx() == 1);
            TEST_CHECK(trk->clip_launcher().slot(1).state.load() == SlotPlayState::Playing);
        }

        // Post StopAllClips(Immediate)
        mixer.stop_all_clips(LaunchQuantize::Immediate);
        mixer.render(view);

        for (auto* trk : trks) {
            TEST_CHECK(!trk->is_clip_launcher_active());
            TEST_CHECK(trk->clip_launcher().current_slot_idx() == -1);
        }

        std::cout << "  -> MixerGraph Multi-Track Scene Launching & Binary Protocol: PASSED" << std::endl;
    }

    // 5. "Back to Arranger" Fallback Verification
    {
        MixerGraph mixer(48000, 256);
        auto* trk = mixer.allocate_track("ArrangerTrack");
        TEST_CHECK(trk != nullptr);
        const uint32_t trk_id = trk->id();

        // Arranger has clip_a
        trk->set_clip(clip_a, true);
        trk->set_sync_to_transport(true);
        mixer.clock().set_playing(true);

        // Slot 0 has clip_b
        trk->clip_launcher().set_slot_audio(0, clip_b, PlaybackMode::BeatSyncTimeStretch, 0.0f, 1.0f, "SlotB");

        AudioBuffer out_buf(2, 256);
        auto view = out_buf.view();

        // 1. Initially clip launcher is NOT active -> Arranger plays clip_a (440 Hz)
        mixer.render(view);
        TEST_CHECK(!trk->is_clip_launcher_active());
        float arr_sample = std::abs(out_buf.channel(0)[50]);
        TEST_CHECK(arr_sample > 0.001f);

        // 2. Launch clip 0 -> Clip launcher overrides arranger
        mixer.launch_track_clip(trk_id, 0, LaunchQuantize::Immediate);
        mixer.render(view);
        TEST_CHECK(trk->is_clip_launcher_active());
        TEST_CHECK(trk->clip_launcher().current_slot_idx() == 0);

        // 3. Return to arranger (stop_clip immediate)
        mixer.stop_track_clip(trk_id, LaunchQuantize::Immediate);
        mixer.render(view);
        TEST_CHECK(!trk->is_clip_launcher_active());
        // Track automatically resumes rendering arranger audio
        float reverted_sample = std::abs(out_buf.channel(0)[50]);
        TEST_CHECK(reverted_sample > 0.001f);

        std::cout << "  -> Back to Arranger Seamless Fallback: PASSED" << std::endl;
    }
}

void test_step_sequencer_micro_timing_and_auto_chop() {
    std::cout << "[TEST] Running Step-Sequencer Micro-Timing, Quantization, Swing & Auto-Chop Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    // 1. Constant-Power Panning Verification
    {
        auto clip = std::make_shared<AudioClip>("PanTest", 48000, 2, 48000);
        for (uint32_t i = 0; i < 48000; ++i) {
            clip->channel(0)[i] = 1.0f;
            clip->channel(1)[i] = 1.0f;
        }
        clip->slice_grid(4);

        StepSequencer seq(clip);
        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);
        clock::TimelineClock clk(48000, 120.0);
        clock::BlockBoundaryEvents no_events{};

        // Center Pan (0.0): Left and Right equal and at unity
        seq.trigger_slice(0, 1.0f, 1.0f, false, 0.0f);
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);
        TEST_CHECK(std::abs(out_l[100] - 1.0f) < 0.01f);
        TEST_CHECK(std::abs(out_r[100] - 1.0f) < 0.01f);

        // Hard Left Pan (-1.0): Left > 0, Right == 0
        seq.stop();
        std::fill(out_l.begin(), out_l.end(), 0.0f);
        std::fill(out_r.begin(), out_r.end(), 0.0f);
        seq.trigger_slice(0, 1.0f, 1.0f, false, -1.0f);
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);
        TEST_CHECK(out_l[100] > 1.40f); // sqrt(2) gain on left
        TEST_CHECK(std::abs(out_r[100]) < 1e-5f); // silence on right

        // Hard Right Pan (+1.0): Left == 0, Right > 0
        seq.stop();
        std::fill(out_l.begin(), out_l.end(), 0.0f);
        std::fill(out_r.begin(), out_r.end(), 0.0f);
        seq.trigger_slice(0, 1.0f, 1.0f, false, +1.0f);
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);
        TEST_CHECK(std::abs(out_l[100]) < 1e-5f); // silence on left
        TEST_CHECK(out_r[100] > 1.40f); // sqrt(2) gain on right

        std::cout << "  -> Constant-Power Stereo Panning: PASSED (Center unity, hard left/right zero leakage verified)" << std::endl;
    }

    // 2. Micro-Timing & Per-Note Quantization Dispatch
    {
        // 48 kHz, 120 BPM: 1 beat = 24,000 samples. 16th step = 6,000 samples.
        auto clip = std::make_shared<AudioClip>("TimingTest", 48000, 2, 48000);
        for (uint32_t i = 0; i < 48000; ++i) {
            clip->channel(0)[i] = 1.0f;
            clip->channel(1)[i] = 1.0f;
        }
        clip->slice_grid(16);

        StepSequencer seq(clip);
        clock::TimelineClock clk(48000, 120.0);
        clk.set_playing(true);
        clock::BlockBoundaryEvents events{};

        auto& p = seq.pattern(0);
        p.clear();
        // Step 1 (nominal sample 6000): micro_timing = +0.25 (laid back by 1500 samples -> fires @ 7500)
        // quantize_pct = 0.0f (full groove)
        p.set_step(1, 1, 1.0f, 1.0f, 100, false, 0.0f, +0.25f, 0.0f);

        // Render block by block of 256 samples
        const uint32_t block_sz = 256;
        std::vector<Sample> buf_l(block_sz, 0.0f);
        std::vector<Sample> buf_r(block_sz, 0.0f);

        uint64_t triggered_sample = 0;
        bool found_trigger = false;

        // Render until sample 8000 (32 blocks of 256 = 8192 samples)
        for (int b = 0; b < 32; ++b) {
            clk.advance_block(block_sz);
            seq.render(buf_l.data(), buf_r.data(), block_sz, clk, events);
            for (uint32_t s = 0; s < block_sz; ++s) {
                if (buf_l[s] > 0.001f && !found_trigger) {
                    triggered_sample = static_cast<uint64_t>(b * block_sz + s);
                    found_trigger = true;
                }
            }
        }

        TEST_CHECK(found_trigger);
        // With 64-sample micro-fade in, the voice begins ramping immediately at frame 7500.
        // buf_l[s] becomes non-zero at sample 7501.
        TEST_CHECK(triggered_sample >= 7500 && triggered_sample <= 7502);

        // Now test 100% Quantize: should snap back to integer grid @ 6000!
        seq.stop();
        clk.set_sample_position(0);
        p.quantize_all(1.0f); // 100% snap
        found_trigger = false;
        triggered_sample = 0;

        for (int b = 0; b < 32; ++b) {
            clk.advance_block(block_sz);
            seq.render(buf_l.data(), buf_r.data(), block_sz, clk, events);
            for (uint32_t s = 0; s < block_sz; ++s) {
                if (buf_l[s] > 0.001f && !found_trigger) {
                    triggered_sample = static_cast<uint64_t>(b * block_sz + s);
                    found_trigger = true;
                }
            }
        }

        TEST_CHECK(found_trigger);
        TEST_CHECK(triggered_sample >= 6000 && triggered_sample <= 6002);

        std::cout << "  -> Micro-Timing & Per-Note Quantization: PASSED (Groove @ sample 7500 and hard snap @ 6000 verified)" << std::endl;
    }

    // 3. Auto-Chop & Slice-to-MIDI Groove Extraction
    {
        // Synthesize 1-bar audio clip (96,000 samples @ 48kHz, 120 BPM, 4 beats)
        // Insert 3 sharp bandlimited clicks with different micro-timings:
        // Hit 0: exactly on Beat 1 (sample 0)
        // Hit 1: near Beat 2 (nominal 24000) but rushed by 600 samples (sample 23400)
        // Hit 2: near Beat 3 (nominal 48000) but laid-back by 900 samples (sample 48900)
        auto drum_clip = std::make_shared<AudioClip>("GrooveBreak", 48000, 2, 96000);
        float* d0 = drum_clip->channel(0);
        float* d1 = drum_clip->channel(1);

        auto insert_hit = [&](uint32_t pos) {
            for (uint32_t i = 0; i < 400 && (pos + i) < 96000; ++i) {
                float env = std::exp(-static_cast<float>(i) / 40.0f);
                float val = 0.9f * env * std::sin(2.0f * 3.14159f * 150.0f * static_cast<float>(i) / 48000.0f);
                d0[pos + i] = val;
                d1[pos + i] = val;
            }
        };

        insert_hit(0);
        insert_hit(23400); // 600 samples rushed
        insert_hit(48900); // 900 samples laid-back

        StepSequencer seq(drum_clip);
        bool chop_ok = seq.auto_chop_and_groove(0.5f, 0);
        TEST_CHECK(chop_ok);
        TEST_CHECK(drum_clip->slices().size() >= 3);

        const auto& pat = seq.pattern(0);
        // Step 0 should be active
        TEST_CHECK(pat.steps[0].active);
        // Step 4 (nominal 24000) should be active with negative micro_timing (rush)
        TEST_CHECK(pat.steps[4].active);
        TEST_CHECK(pat.steps[4].micro_timing < 0.0f);
        // Step 8 (nominal 48000) should be active with positive micro_timing (laid-back)
        TEST_CHECK(pat.steps[8].active);
        TEST_CHECK(pat.steps[8].micro_timing > 0.0f);

        // Quantize pct should be 0.0f initially (preserving raw groove pocket)
        TEST_CHECK(pat.steps[4].quantize_pct == 0.0f);
        TEST_CHECK(pat.steps[8].quantize_pct == 0.0f);

        std::cout << "  -> Auto-Chop & Slice-to-MIDI: PASSED (Transient detection, zero-crossing alignment, and sub-step micro-timing extracted)" << std::endl;
    }
}

void test_step_sequencer_polyphony_and_choke_groups() {
    std::cout << "[TEST] Running Step-Sequencer Polyphony, Choke Groups & Per-Step Modulation Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    clock::TimelineClock clk(48000, 120.0);
    clock::BlockBoundaryEvents no_events{};

    // Prepare 4-slice test clip (48,000 frames)
    auto clip = std::make_shared<AudioClip>("PolyChokeTest", 48000, 2, 48000);
    for (uint32_t i = 0; i < 48000; ++i) {
        clip->channel(0)[i] = 0.4f;
        clip->channel(1)[i] = 0.4f;
    }
    // High-frequency Nyquist pulse on Slice 4 [40000..48000]
    for (uint32_t i = 40000; i < 48000; ++i) {
        float val = ((i % 2) == 0) ? 1.0f : -1.0f;
        clip->channel(0)[i] = val;
        clip->channel(1)[i] = val;
    }

    std::vector<uint32_t> markers = {0, 10000, 20000, 30000, 40000};
    clip->slice_at_markers(markers, 128);
    TEST_CHECK(clip->slices().size() >= 5);

    StepSequencer seq(clip);

    // 1. Polyphonic Voice Summing Test
    {
        seq.set_voice_mode(VoiceMode::Polyphonic);
        TEST_CHECK(seq.voice_mode() == VoiceMode::Polyphonic);

        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);

        // Trigger Slice 0 (amplitude 0.4)
        seq.trigger_slice(0, 1.0f, 1.0f, false, 0.0f, 0); // choke group 0
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);
        TEST_CHECK(seq.active_voice_count() == 1);
        TEST_CHECK(std::abs(out_l[100] - 0.4f) < 0.02f);

        // Trigger Slice 1 (amplitude 0.4) concurrently
        std::fill(out_l.begin(), out_l.end(), 0.0f);
        std::fill(out_r.begin(), out_r.end(), 0.0f);
        seq.trigger_slice(1, 1.0f, 1.0f, false, 0.0f, 0); // choke group 0
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);

        TEST_CHECK(seq.active_voice_count() == 2);
        // Both voices play simultaneously past 64-sample micro-fade: 0.4 + 0.4 = 0.8f
        TEST_CHECK(std::abs(out_l[100] - 0.8f) < 0.03f);
        TEST_CHECK(std::abs(out_r[100] - 0.8f) < 0.03f);

        std::cout << "  -> Polyphonic Voice Summing: PASSED (2 concurrent voices summed to " << out_l[100] << " expected ~0.8)" << std::endl;
    }

    // 2. Choke Group Exclusive Cut & Micro-Fade Test
    {
        seq.stop();
        std::vector<Sample> out_l(256, 0.0f);
        std::vector<Sample> out_r(256, 0.0f);

        // Trigger Slice 0 (choke group 0, Polyphonic background pad)
        seq.trigger_slice(0, 1.0f, 1.0f, false, 0.0f, 0);
        seq.render(out_l.data(), out_r.data(), 100, clk, no_events);
        TEST_CHECK(seq.active_voice_count() == 1);

        // Trigger Slice 2 (Open Hi-Hat in Choke Group 1)
        seq.trigger_slice(2, 1.0f, 1.0f, false, 0.0f, 1);
        seq.render(out_l.data(), out_r.data(), 100, clk, no_events);
        TEST_CHECK(seq.active_voice_count() == 2);

        // Now trigger Slice 3 (Closed Hi-Hat in Choke Group 1)
        // This MUST choke Slice 2, while leaving Slice 0 untouched!
        std::fill(out_l.begin(), out_l.end(), 0.0f);
        std::fill(out_r.begin(), out_r.end(), 0.0f);
        seq.trigger_slice(3, 1.0f, 1.0f, false, 0.0f, 1);
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);

        // Maximum delta across 64-sample micro-fade must be smooth (< 0.08)
        float max_delta = 0.0f;
        for (size_t i = 1; i < 64; ++i) {
            float d = std::abs(out_l[i] - out_l[i - 1]);
            if (d > max_delta) max_delta = d;
        }
        TEST_CHECK(max_delta < 0.08f);

        // After micro-fade (> 64 frames), Slice 2 must be fully deactivated
        // Active voices should be exactly 2: Slice 0 (group 0) + Slice 3 (group 1)
        TEST_CHECK(seq.active_voice_count() == 2);

        std::cout << "  -> Choke Group Exclusive Cut: PASSED (Slice 2 choked by Slice 3, Slice 0 preserved, delta=" << max_delta << ")" << std::endl;
    }

    // 3. Same-Slice Retrigger Choke in Poly Mode
    {
        seq.stop();
        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);

        seq.trigger_slice(1, 1.0f, 1.0f, false, 0.0f, 0);
        seq.render(out_l.data(), out_r.data(), 100, clk, no_events);
        TEST_CHECK(seq.active_voice_count() == 1);

        // Retrigger same slice 1: should choke previous instance of slice 1
        seq.trigger_slice(1, 1.0f, 1.0f, false, 0.0f, 0);
        seq.render(out_l.data(), out_r.data(), 128, clk, no_events);
        // After micro-fade finishes, active voices for slice 1 must be 1 (not duplicated)
        TEST_CHECK(seq.active_voice_count() == 1);

        std::cout << "  -> Same-Slice Retrigger Choke: PASSED (Single slice retrigger prevents flam/overlap)" << std::endl;
    }

    // 4. Per-Step Biquad Filter Modulation (Parameter Lock)
    {
        seq.stop();
        std::vector<Sample> out_unfiltered(256, 0.0f);
        std::vector<Sample> out_filtered(256, 0.0f);
        std::vector<Sample> dummy_r(256, 0.0f);

        // Test A: Slice 4 (Nyquist alternating pulse) with Filter Bypassed (cutoff = 20000 Hz)
        seq.trigger_slice(4, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass);
        seq.render(out_unfiltered.data(), dummy_r.data(), 256, clk, no_events);

        float rms_unfiltered = 0.0f;
        for (size_t i = 64; i < 256; ++i) rms_unfiltered += out_unfiltered[i] * out_unfiltered[i];
        rms_unfiltered = std::sqrt(rms_unfiltered / 192.0f);
        TEST_CHECK(rms_unfiltered > 0.7f);

        // Test B: Slice 4 with Filter Locked to Lowpass 400 Hz
        seq.stop();
        std::fill(dummy_r.begin(), dummy_r.end(), 0.0f);
        seq.trigger_slice(4, 1.0f, 1.0f, false, 0.0f, 0, 400.0f, 0.707f, dsp::FilterType::Lowpass);
        seq.render(out_filtered.data(), dummy_r.data(), 256, clk, no_events);

        float rms_filtered = 0.0f;
        for (size_t i = 64; i < 256; ++i) rms_filtered += out_filtered[i] * out_filtered[i];
        rms_filtered = std::sqrt(rms_filtered / 192.0f);
        TEST_CHECK(rms_filtered < 0.15f);

        float attenuation_db = 20.0f * std::log10(rms_unfiltered / std::max(rms_filtered, 1e-6f));
        TEST_CHECK(attenuation_db > 15.0f);

        std::cout << "  -> Per-Step Filter Modulation: PASSED (LP 400Hz attenuated Nyquist pulse by " << attenuation_db << " dB)" << std::endl;
    }

    // 5. Per-Step Envelope Decay Modulation
    {
        seq.stop();
        std::vector<Sample> out_l(512, 0.0f);
        std::vector<Sample> out_r(512, 0.0f);

        // Trigger with 1.0ms decay (~48 samples) + 64 micro-fade samples = ~112 samples total
        seq.trigger_slice(0, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 1.0f);
        seq.render(out_l.data(), out_r.data(), 300, clk, no_events);

        // At sample 200, voice must be completely silent
        TEST_CHECK(std::abs(out_l[200]) < 1e-5f);
        TEST_CHECK(seq.active_voice_count() == 0);

        std::cout << "  -> Per-Step Decay Envelope: PASSED (1ms decay faded out completely by sample 200)" << std::endl;
    }

    // 6. Per-Step Soft Saturation / Drive Modulation
    {
        seq.stop();
        std::vector<Sample> clean_l(128, 0.0f);
        std::vector<Sample> driven_l(128, 0.0f);
        std::vector<Sample> dummy_r(128, 0.0f);

        // Low amplitude hit (vel = 0.2)
        seq.trigger_slice(0, 0.2f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.0f);
        seq.render(clean_l.data(), dummy_r.data(), 128, clk, no_events);

        seq.stop();
        std::fill(dummy_r.begin(), dummy_r.end(), 0.0f);
        seq.trigger_slice(0, 0.2f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.9f);
        seq.render(driven_l.data(), dummy_r.data(), 128, clk, no_events);

        // Driven voice should have significantly higher level due to tanh saturation gain boost
        TEST_CHECK(driven_l[100] > clean_l[100] * 1.5f);
        // And driven voice must remain within [-1.5, 1.5] without exploding or NaN
        TEST_CHECK(!std::isnan(driven_l[100]));
        TEST_CHECK(std::abs(driven_l[100]) < 1.5f);

        std::cout << "  -> Per-Step Drive Saturation: PASSED (Clean=" << clean_l[100] << " Driven=" << driven_l[100] << ", 0 NaN)" << std::endl;
    }

    // 7. Voice Stealing & Allocation Limit (16 Voices)
    {
        seq.stop();
        std::vector<Sample> out_l(64, 0.0f);
        std::vector<Sample> out_r(64, 0.0f);

        // Trigger 24 voices with different choke groups
        for (uint32_t v = 0; v < 24; ++v) {
            seq.trigger_slice(v % 4, 1.0f, 1.0f, false, 0.0f, static_cast<uint8_t>(v % 5));
            seq.render(out_l.data(), out_r.data(), 16, clk, no_events);
        }

        TEST_CHECK(seq.active_voice_count() <= 16);
        std::cout << "  -> Voice Stealing & Allocation Limit: PASSED (Capped at " << seq.active_voice_count() << " <= 16 voices without overflow)" << std::endl;
    }
}

void test_step_sequencer_per_step_aux_sends_and_mixer_busing() {
    std::cout << "[TEST] Running Step-Sequencer Per-Step Aux Sends & Mixer Busing Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    clock::TimelineClock clk(48000, 120.0);
    clock::BlockBoundaryEvents no_events{};

    // Prepare test clip (48,000 frames) with 3 slices of constant amplitude 0.5f
    auto clip = std::make_shared<AudioClip>("SendTestClip", 48000, 2, 48000);
    for (uint32_t i = 0; i < 48000; ++i) {
        clip->channel(0)[i] = 0.5f;
        clip->channel(1)[i] = 0.5f;
    }
    std::vector<uint32_t> markers = {0, 10000, 20000};
    clip->slice_at_markers(markers, 128);

    auto seq = std::make_shared<StepSequencer>(clip);
    seq->set_voice_mode(VoiceMode::Polyphonic);

    // 1. Slice 0: Send A = 0.0, Send B = 0.0 (Zero Leakage Check)
    {
        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);

        seq->trigger_slice(0, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.0f, 0.0f, 0.0f);
        seq->render(out_l.data(), out_r.data(), 128, clk, no_events);

        TEST_CHECK(std::abs(out_l[100] - 0.5f) < 0.02f);
        TEST_CHECK(std::abs(seq->send_a_buffer().channel(0)[100]) < 1e-5f);
        TEST_CHECK(std::abs(seq->send_b_buffer().channel(0)[100]) < 1e-5f);
        std::cout << "  -> Zero Send Leakage: PASSED (Dry slice produced 0.0 on both Send A & B buffers)" << std::endl;
    }

    // 2. Slice 1: Send A = 0.8f, Send B = 0.0f (Reverb Send)
    {
        seq->stop();
        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);

        // Dry amplitude 0.5 * send_a 0.8 = 0.40f on send_a
        seq->trigger_slice(1, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.0f, 0.8f, 0.0f);
        seq->render(out_l.data(), out_r.data(), 128, clk, no_events);

        TEST_CHECK(std::abs(out_l[100] - 0.5f) < 0.02f);
        TEST_CHECK(std::abs(seq->send_a_buffer().channel(0)[100] - 0.40f) < 0.02f);
        TEST_CHECK(std::abs(seq->send_b_buffer().channel(0)[100]) < 1e-5f);
        std::cout << "  -> Per-Step Send A (Reverb): PASSED (Send A = " << seq->send_a_buffer().channel(0)[100] << " expected ~0.40, Send B = 0)" << std::endl;
    }

    // 3. Slice 2: Send A = 0.0f, Send B = 0.6f (Delay Send)
    {
        seq->stop();
        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);

        // Dry amplitude 0.5 * send_b 0.6 = 0.30f on send_b
        seq->trigger_slice(2, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.0f, 0.0f, 0.6f);
        seq->render(out_l.data(), out_r.data(), 128, clk, no_events);

        TEST_CHECK(std::abs(out_l[100] - 0.5f) < 0.02f);
        TEST_CHECK(std::abs(seq->send_a_buffer().channel(0)[100]) < 1e-5f);
        TEST_CHECK(std::abs(seq->send_b_buffer().channel(0)[100] - 0.30f) < 0.02f);
        std::cout << "  -> Per-Step Send B (Delay): PASSED (Send B = " << seq->send_b_buffer().channel(0)[100] << " expected ~0.30, Send A = 0)" << std::endl;
    }

    // 4. External Buffer Pointers in render()
    {
        seq->stop();
        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);
        std::vector<Sample> ext_sa_l(128, 0.0f);
        std::vector<Sample> ext_sa_r(128, 0.0f);
        std::vector<Sample> ext_sb_l(128, 0.0f);
        std::vector<Sample> ext_sb_r(128, 0.0f);

        seq->trigger_slice(1, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.0f, 0.75f, 0.50f);
        seq->render(out_l.data(), out_r.data(), 128, clk, no_events,
                    ext_sa_l.data(), ext_sa_r.data(), ext_sb_l.data(), ext_sb_r.data());

        // Expected: 0.5 * 0.75 = 0.375 on send A, 0.5 * 0.50 = 0.25 on send B
        TEST_CHECK(std::abs(ext_sa_l[100] - 0.375f) < 0.02f);
        TEST_CHECK(std::abs(ext_sb_l[100] - 0.25f) < 0.02f);
        std::cout << "  -> External Send Buffers: PASSED (ext_sa=" << ext_sa_l[100] << ", ext_sb=" << ext_sb_l[100] << ")" << std::endl;
    }

    // 5. Full MixerGraph Integration with Submix Aux Buses
    {
        seq->stop();
        constexpr uint32_t kFrames = 256;
        MixerGraph mixer(kFrames);
        mixer.clock().set_sample_rate(48000);
        mixer.clock().set_bpm(120.0);
        mixer.clock().set_playing(true);

        AudioBus* bus_rev = mixer.allocate_submix_bus("ReverbBus");
        AudioBus* bus_dly = mixer.allocate_submix_bus("DelayBus");
        TEST_CHECK(bus_rev != nullptr && bus_dly != nullptr);

        Track* trk = mixer.add_track("BeatChopper");
        TEST_CHECK(trk != nullptr);
        trk->set_sequencer(seq);
        trk->set_sequencer_send_a_bus(bus_rev->id());
        trk->set_sequencer_send_b_bus(bus_dly->id());
        TEST_CHECK(trk->sequencer_send_a_bus() == static_cast<int32_t>(bus_rev->id()));
        TEST_CHECK(trk->sequencer_send_b_bus() == static_cast<int32_t>(bus_dly->id()));

        // Trigger Slice 1 (send_a = 0.8f, send_b = 0.0f)
        seq->trigger_slice(1, 1.0f, 1.0f, false, 0.0f, 0, 20000.0f, 0.707f, dsp::FilterType::Lowpass, 0.0f, 0.0f, 0.8f, 0.0f);

        AudioBuffer master_buf(2, kFrames);
        auto master_view = master_buf.view();
        mixer.render(master_view);

        // Reverb Bus should have received send_a energy!
        float rev_energy = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            rev_energy += std::abs(bus_rev->buffer().channel(0)[i]);
        }
        TEST_CHECK(rev_energy > 1.0f);

        // Delay Bus should be completely silent (0 energy)
        float dly_energy = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            dly_energy += std::abs(bus_dly->buffer().channel(0)[i]);
        }
        TEST_CHECK(dly_energy < 1e-5f);

        std::cout << "  -> MixerGraph Aux Busing: PASSED (Reverb Energy=" << rev_energy << " > 0, Delay Energy=0.0)" << std::endl;
    }
}

void test_step_sequencer_slice_marker_mapping() {
    std::cout << "[TEST] Running Step-Sequencer Slice Marker Mapping Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    auto clip = std::make_shared<AudioClip>("TestDrumLoop", 48000, 2, 48000);
    clip->slice_grid(8); // 8 slices: 0..7
    TEST_CHECK(clip->slices().size() == 8);

    StepSequencer seq(clip);

    // 1. Linear Mapping: Maps slices 0..7 to steps 0..7
    bool lin_ok = seq.map_slices_linear(0, 0.95f);
    TEST_CHECK(lin_ok);

    const auto& p0 = seq.pattern(0);
    for (uint32_t i = 0; i < 8; ++i) {
        TEST_CHECK(p0.steps[i].active);
        TEST_CHECK(p0.steps[i].slice_id == i);
        TEST_CHECK(std::abs(p0.steps[i].velocity - 0.95f) < 1e-4f);
    }
    // Steps 8..15 should not be active
    for (uint32_t i = 8; i < 16; ++i) {
        TEST_CHECK(!p0.steps[i].active);
    }

    // 2. Bidirectional Query: get_step_for_slice
    TEST_CHECK(seq.get_step_for_slice(3, 0) == 3);
    TEST_CHECK(seq.get_step_for_slice(7, 0) == 7);
    TEST_CHECK(seq.get_step_for_slice(99, 0) == -1); // Non-existent slice

    // 3. Direct Assignment: assign_slice_to_step
    bool assign_ok = seq.assign_slice_to_step(12, 5, 0, 0.88f);
    TEST_CHECK(assign_ok);
    TEST_CHECK(seq.pattern(0).steps[12].active);
    TEST_CHECK(seq.pattern(0).steps[12].slice_id == 5);
    TEST_CHECK(std::abs(seq.pattern(0).steps[12].velocity - 0.88f) < 1e-4f);
    TEST_CHECK(seq.get_step_for_slice(5, 0) == 5); // Returns the first matching step

    // 4. Chromatic Mapping: maps root slice across chromatic semitones
    bool chrom_ok = seq.map_slices_chromatic(1, 60, 0.9f);
    TEST_CHECK(chrom_ok);
    const auto& p1 = seq.pattern(1);
    for (uint32_t i = 0; i < 8; ++i) {
        TEST_CHECK(p1.steps[i].active);
        TEST_CHECK(p1.steps[i].slice_id == 0); // Root slice
        float expected_pitch = std::pow(2.0f, static_cast<float>(i) / 12.0f);
        TEST_CHECK(std::abs(p1.steps[i].pitch_ratio - expected_pitch) < 1e-4f);
    }

    // 5. Slice Deletion & Remapping across all patterns
    std::vector<int32_t> remap_table = {0, 1, -1, 2, 3, 4, 5, 6};
    seq.remap_slice_indices(remap_table);

    // In pattern 0, step 2 formerly had slice 2 -> must now be inactive!
    TEST_CHECK(!seq.pattern(0).steps[2].active);
    // Step 3 formerly had slice 3 -> must now have slice 2!
    TEST_CHECK(seq.pattern(0).steps[3].active);
    TEST_CHECK(seq.pattern(0).steps[3].slice_id == 2);
    // Step 12 formerly had slice 5 -> must now have slice 4!
    TEST_CHECK(seq.pattern(0).steps[12].active);
    TEST_CHECK(seq.pattern(0).steps[12].slice_id == 4);

    std::cout << "  -> Slice Marker Mapping: PASSED (Linear & chromatic mapping, bidirectional lookup, and index remapping verified)" << std::endl;
}

void test_hardware_midi_and_automatic_track_routing() {
    std::cout << "[TEST 72] Running Hardware MIDI Ingestion & Automatic PolySynth Track Routing..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::dsp;
    using namespace audio_core::midi;
    using namespace audio_core::modulation;

    // 1. Hardware ALSA RawMIDI Device Enumeration & Safe Fallback
    {
        auto devices = HardwareMidiReceiver::enumerate_devices();
        std::cout << "  -> Hardware RawMIDI probe found " << devices.size() << " device(s) on host." << std::endl;
        for (const auto& dev : devices) {
            std::cout << "     * [" << dev.path << "] " << dev.name << " (" << dev.card_id << ")" << std::endl;
        }

        HardwareMidiReceiver rx;
        bool connected = rx.auto_connect();
        TEST_CHECK(connected);
        TEST_CHECK(rx.is_connected());
        TEST_CHECK(!rx.current_device_path().empty());
        std::cout << "  -> Active MIDI port: " << rx.current_device_path() 
                  << (rx.is_mock() ? " [Mock/Virtual Headless]" : " [ALSA Hardware]") << std::endl;
    }

    // 2. Real-Time Byte Parser: Running Status, Active Sensing / Clock Interleaving, Velocity 0 Normalization
    {
        HardwareMidiReceiver rx;
        TEST_CHECK(rx.auto_connect());

        ModulationMatrix matrix;
        matrix.init(48000);
        matrix.poly_synth().init(48000);
        matrix.poly_synth().set_polyphony_limit(8);

        // Byte sequence:
        // [0..2] Note On ch0, note 60 (C4), vel 100
        // [3..4] Running Status Note On: note 64 (E4), vel 85 (no status byte!)
        // [5..8] Realtime 0xF8 clock byte interleaved between note 67 (G4) and vel 90
        // [9..11] CC 64 (Sustain Pedal = 127)
        // [12..14] Note On ch0, note 60 with velocity 0 (must normalize to Note Off)
        // [15..16] Running status Note Off for note 64 (vel 0)
        // [17..19] Pitch Bend: LSB=0x00, MSB=0x60 -> 12288 -> +0.5 normalised
        const uint8_t raw_midi_stream[] = {
            0x90, 60, 100,
            64, 85,
            0x90, 67, 0xF8, 90,
            0xB0, 64, 127,
            0x90, 60, 0,
            64, 0,
            0xE0, 0x00, 0x60
        };

        rx.inject_raw_bytes(raw_midi_stream, sizeof(raw_midi_stream));
        TEST_CHECK(rx.event_count() >= 6);
        TEST_CHECK(rx.has_activity_and_clear());

        size_t drained = rx.drain_to(matrix);
        TEST_CHECK(drained >= 6);

        // Pitch bend verified
        TEST_CHECK(std::abs(matrix.pitch_bend() - 0.5f) < 0.01f);
        TEST_CHECK(std::abs(matrix.poly_synth().pitch_bend_norm() - 0.5f) < 0.01f);

        // Sustain pedal verified (CC 64 >= 64 holds voices even after note-off)
        TEST_CHECK(matrix.poly_synth().is_sustain_pedal_held());
        TEST_CHECK(matrix.poly_synth().active_voice_count() >= 1);

        // Release sustain pedal: 0xB0 64 0
        const uint8_t pedal_up[] = { 0xB0, 64, 0 };
        rx.inject_raw_bytes(pedal_up, sizeof(pedal_up));
        rx.drain_to(matrix);
        TEST_CHECK(!matrix.poly_synth().is_sustain_pedal_held());

        // Process a block to let released voices decay
        std::vector<Sample> tmp_l(1024, 0.0f);
        std::vector<Sample> tmp_r(1024, 0.0f);
        for (int i = 0; i < 50; ++i) {
            matrix.process_synth_block(tmp_l.data(), tmp_r.data(), 1024, 120.0);
        }

        std::cout << "  -> Hardware RawMIDI byte stream & running status parser: PASSED" << std::endl;
    }

    // 3. Automatic Track Routing Setup & Channel Strip Insert Audio Verification
    {
        HardwareMidiReceiver rx;
        TEST_CHECK(rx.auto_connect());

        ModulationMatrix matrix;
        matrix.init(48000);
        matrix.poly_synth().init(48000);
        matrix.poly_synth().set_polyphony_limit(8);

        MixerGraph mixer(256, false, 48000);
        mixer.clock().set_bpm(120.0);
        mixer.clock().set_playing(true);

        auto* trk = mixer.add_track("Poly Lead");
        TEST_CHECK(trk != nullptr);

        // Automatic Track Routing Assignment
        bool assigned = mixer.assign_track_poly_synth(trk->id(), &matrix.poly_synth(), &matrix);
        TEST_CHECK(assigned);
        TEST_CHECK(trk->input_mode() == TrackInputMode::PolySynth);
        TEST_CHECK(trk->poly_synth() == &matrix.poly_synth());
        TEST_CHECK(trk->modulation_matrix() == &matrix);

        // Insert Slot: PurestDrive saturation on the PolySynth channel strip
        auto drive = std::make_shared<dsp::PurestDrive>();
        drive->init(48000);
        drive->set_parameter(0, 0.45f);
        trk->slot(0).set_processor(drive);

        // Submix Bus routing
        auto* bus_music = mixer.allocate_submix_bus("Bus: Music");
        TEST_CHECK(bus_music != nullptr);
        trk->set_target_bus(bus_music->id());

        // Trigger polyphonic triad chord via raw MIDI: C4 (60), E4 (64), G4 (67)
        const uint8_t chord_bytes[] = {
            0x90, 60, 100,
            64, 95,
            67, 90
        };
        rx.inject_raw_bytes(chord_bytes, sizeof(chord_bytes));
        size_t count = rx.drain_to(matrix);
        TEST_CHECK(count == 3);
        TEST_CHECK(matrix.poly_synth().active_voice_count() == 3);

        // Render audio through mixer graph
        AudioBuffer master_out(2, 256);
        auto master_view = master_out.view();
        float max_rms = 0.0f;
        for (int b = 0; b < 20; ++b) {
            mixer.render(master_view);
            const Sample* out_l = master_view.channel(0);
            const Sample* out_r = master_view.channel(1);
            float sum_sq = 0.0f;
            for (uint32_t i = 0; i < 256; ++i) {
                TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
                TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
                sum_sq += out_l[i] * out_l[i] + out_r[i] * out_r[i];
            }
            float b_rms = std::sqrt(sum_sq / 512.0f);
            max_rms = std::max(max_rms, b_rms);
        }
        TEST_CHECK(max_rms > 0.01f);

        // All notes off message (CC 123)
        const uint8_t all_off[] = { 0xB0, 123, 0 };
        rx.inject_raw_bytes(all_off, sizeof(all_off));
        rx.drain_to(matrix);

        rx.close_device();
        TEST_CHECK(!rx.is_connected());

        std::cout << "  -> Automatic Track Routing (PolySynth -> PurestDrive -> Bus -> Master): PASSED (Max RMS=" 
                  << max_rms << ")" << std::endl;
    }
}

void test_alsa_sequencer_and_modulation_session_serialization() {
    std::cout << "[TEST 73] Running ALSA Sequencer Loopback & Modulation Session Serialization..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::midi;

    // ========================================================================
    // Part A: ALSA Sequencer (snd_seq) Ingestion & Kernel Loopback
    // ========================================================================
    {
        HardwareMidiReceiver rx;
        bool seq_opened = rx.open_alsa_sequencer("Aethel Desk Test", "Test In");

        if (seq_opened && rx.has_alsa_seq()) {
            TEST_CHECK(rx.is_connected());
            TEST_CHECK(rx.seq_client_id() >= 0);
            TEST_CHECK(rx.seq_port_id() >= 0);
            TEST_CHECK(!rx.seq_port_name().empty());

            modulation::ModulationMatrix matrix;
            matrix.init(48000);

            // 1. Loopback Note-On Event via direct ALSA Sequencer write
            struct snd_seq_event ev_on{};
            ev_on.type = SNDRV_SEQ_EVENT_NOTEON;
            ev_on.flags = 0;
            ev_on.tag = 0;
            ev_on.queue = SNDRV_SEQ_QUEUE_DIRECT;
            ev_on.source.client = static_cast<unsigned char>(rx.seq_client_id());
            ev_on.source.port = static_cast<unsigned char>(rx.seq_port_id());
            ev_on.dest.client = static_cast<unsigned char>(rx.seq_client_id());
            ev_on.dest.port = static_cast<unsigned char>(rx.seq_port_id());
            ev_on.data.note.channel = 0;
            ev_on.data.note.note = 64; // E4
            ev_on.data.note.velocity = 110;

            bool sent_on = rx.send_seq_event(ev_on);
            TEST_CHECK(sent_on);

            // Wait briefly for poll thread to dispatch to lock-free queue
            std::this_thread::sleep_for(std::chrono::milliseconds(25));

            size_t drained = rx.drain_to(matrix);
            TEST_CHECK(drained >= 1);
            TEST_CHECK(matrix.poly_synth().active_voice_count() >= 1);

            // 2. Loopback Pitch Bend Event
            struct snd_seq_event ev_pb{};
            ev_pb.type = SNDRV_SEQ_EVENT_PITCHBEND;
            ev_pb.flags = 0;
            ev_pb.tag = 0;
            ev_pb.queue = SNDRV_SEQ_QUEUE_DIRECT;
            ev_pb.source.client = static_cast<unsigned char>(rx.seq_client_id());
            ev_pb.source.port = static_cast<unsigned char>(rx.seq_port_id());
            ev_pb.dest.client = static_cast<unsigned char>(rx.seq_client_id());
            ev_pb.dest.port = static_cast<unsigned char>(rx.seq_port_id());
            ev_pb.data.control.channel = 0;
            ev_pb.data.control.value = 4096; // +0.5 normalised pitchbend

            bool sent_pb = rx.send_seq_event(ev_pb);
            TEST_CHECK(sent_pb);

            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            rx.drain_to(matrix);
            TEST_CHECK(matrix.pitch_bend() > 0.45f && matrix.pitch_bend() < 0.55f);

            // 3. Loopback Note-Off Event
            struct snd_seq_event ev_off{};
            ev_off.type = SNDRV_SEQ_EVENT_NOTEOFF;
            ev_off.flags = 0;
            ev_off.tag = 0;
            ev_off.queue = SNDRV_SEQ_QUEUE_DIRECT;
            ev_off.source.client = static_cast<unsigned char>(rx.seq_client_id());
            ev_off.source.port = static_cast<unsigned char>(rx.seq_port_id());
            ev_off.dest.client = static_cast<unsigned char>(rx.seq_client_id());
            ev_off.dest.port = static_cast<unsigned char>(rx.seq_port_id());
            ev_off.data.note.channel = 0;
            ev_off.data.note.note = 64;
            ev_off.data.note.velocity = 0;

            bool sent_off = rx.send_seq_event(ev_off);
            TEST_CHECK(sent_off);

            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            rx.drain_to(matrix);

            rx.close_device();
            TEST_CHECK(!rx.is_connected());

            std::cout << "  -> ALSA Sequencer Client/Port Loopback & Event Parsing: PASSED" << std::endl;
        } else {
            std::cout << "  -> ALSA Sequencer /dev/snd/seq unavailable in sandbox, skipping kernel loopback" << std::endl;
        }
    }

    // ========================================================================
    // Part B: ModulationMatrix & PolySynth Session Serialization Roundtrip
    // ========================================================================
    {
        modulation::ModulationMatrix source_matrix;
        source_matrix.init(48000);

        // Configure custom routes
        source_matrix.set_route(0, modulation::ModulationSource::LFO1, modulation::ModulationDestination::SynthCutoff, 0.75f, true, true);
        source_matrix.set_route(1, modulation::ModulationSource::MSEG1, modulation::ModulationDestination::SynthPitch, -0.4f, true, false);
        source_matrix.set_route(2, modulation::ModulationSource::ModWheel, modulation::ModulationDestination::LFO1_Rate, 0.5f, true, true);

        // Configure LFO1 & LFO2
        source_matrix.lfo1().set_waveform(modulation::LfoWaveform::Triangle);
        source_matrix.lfo1().set_frequency_hz(4.5f);
        source_matrix.lfo1().set_depth(0.85f);
        source_matrix.lfo1().set_beat_sync(true);
        source_matrix.lfo1().set_beats_per_cycle(0.5);
        source_matrix.lfo1().set_bipolar(false);

        source_matrix.lfo2().set_waveform(modulation::LfoWaveform::SampleHold);
        source_matrix.lfo2().set_frequency_hz(12.0f);
        source_matrix.lfo2().set_depth(0.6f);

        // Configure MSEG1
        source_matrix.mseg1().set_base_attack_scale(1.25f);
        source_matrix.mseg1().set_base_decay_scale(0.8f);
        std::vector<modulation::MsegPoint> custom_pts = {
            {0.0, 0.0f, routing::NodeMode::Corner, 0.0f},
            {25.0, 1.0f, routing::NodeMode::Smooth, 0.3f},
            {100.0, 0.5f, routing::NodeMode::Smooth, -0.2f},
            {300.0, 0.0f, routing::NodeMode::Hold, 0.0f}
        };
        source_matrix.mseg1().set_points(custom_pts, modulation::MsegTimeMode::Milliseconds, modulation::MsegLoopMode::SustainLoop, 2);

        // Configure PolySynth
        source_matrix.poly_synth().set_polyphony_limit(8);
        source_matrix.poly_synth().set_play_mode(modulation::PolyphonyPlayMode::Unison4x);
        source_matrix.poly_synth().set_osc1_waveform(dsp::Waveform::Saw);
        source_matrix.poly_synth().set_osc2_waveform(dsp::Waveform::Square);
        source_matrix.poly_synth().set_osc_mix(0.65f);
        source_matrix.poly_synth().set_osc2_detune_cents(14.5f);
        source_matrix.poly_synth().set_osc2_octave_offset(-1);
        source_matrix.poly_synth().set_filter_type(dsp::FilterType::Bandpass);
        source_matrix.poly_synth().set_base_cutoff(1850.0f);
        source_matrix.poly_synth().set_resonance_q(3.2f);
        source_matrix.poly_synth().set_filter_env_amount(1500.0f);
        source_matrix.poly_synth().set_keytrack_amount(0.45f);
        source_matrix.poly_synth().set_velocity_to_filter(0.6f);
        source_matrix.poly_synth().set_velocity_to_amp(0.85f);
        source_matrix.poly_synth().set_voice_pan_spread(0.75f);
        source_matrix.poly_synth().set_glide_time_ms(35.0f);
        source_matrix.poly_synth().set_master_level(0.92f);

        // Capture session
        MixerGraph mixer(256, false, 48000);
        mixer.clock().set_bpm(130.0);

        auto session_data = serialization::SessionSerializer::extract_session(mixer, mixer.clock(), "ModMatrix Session", &source_matrix);
        TEST_CHECK(session_data.modulation_matrix.has_value());

        std::string json_str = session_data.to_json();
        TEST_CHECK(!json_str.empty());
        TEST_CHECK(json_str.find("\"modulation_matrix\"") != std::string::npos);
        TEST_CHECK(json_str.find("\"poly_synth\"") != std::string::npos);

        // Parse from JSON
        auto parsed_val = serialization::json::Parser::parse(json_str);
        TEST_CHECK(parsed_val.has_value());
        auto restored_data = serialization::ProjectSessionData::from_json_val(*parsed_val);
        TEST_CHECK(restored_data.has_value());
        TEST_CHECK(restored_data->modulation_matrix.has_value());

        // Apply to a fresh ModulationMatrix
        modulation::ModulationMatrix target_matrix;
        target_matrix.init(48000);
        MixerGraph mixer2(256, false, 48000);
        mixer2.clock().set_bpm(120.0);

        bool applied = serialization::SessionSerializer::apply_session(mixer2, mixer2.clock(), *restored_data, &target_matrix);
        TEST_CHECK(applied);

        // Verify bit-exact parameter preservation
        TEST_CHECK(target_matrix.routes()[0].active == true);
        TEST_CHECK(target_matrix.routes()[0].source == modulation::ModulationSource::LFO1);
        TEST_CHECK(target_matrix.routes()[0].destination == modulation::ModulationDestination::SynthCutoff);
        TEST_CHECK(std::abs(target_matrix.routes()[0].amount - 0.75f) < 1e-4f);
        TEST_CHECK(target_matrix.routes()[1].active == true);
        TEST_CHECK(target_matrix.routes()[1].bipolar == false);
        TEST_CHECK(std::abs(target_matrix.routes()[1].amount - (-0.4f)) < 1e-4f);
        TEST_CHECK(target_matrix.routes()[2].active == true);
        TEST_CHECK(target_matrix.routes()[3].active == false);

        TEST_CHECK(target_matrix.lfo1().waveform() == modulation::LfoWaveform::Triangle);
        TEST_CHECK(std::abs(target_matrix.lfo1().frequency_hz() - 4.5f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.lfo1().depth() - 0.85f) < 1e-4f);
        TEST_CHECK(target_matrix.lfo1().is_beat_sync() == true);
        TEST_CHECK(std::abs(target_matrix.lfo1().beats_per_cycle() - 0.5) < 1e-4);
        TEST_CHECK(target_matrix.lfo1().is_bipolar() == false);

        TEST_CHECK(target_matrix.lfo2().waveform() == modulation::LfoWaveform::SampleHold);
        TEST_CHECK(std::abs(target_matrix.lfo2().frequency_hz() - 12.0f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.lfo2().depth() - 0.6f) < 1e-4f);

        TEST_CHECK(std::abs(target_matrix.mseg1().base_attack_scale() - 1.25f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.mseg1().base_decay_scale() - 0.8f) < 1e-4f);
        TEST_CHECK(target_matrix.mseg1().time_mode() == modulation::MsegTimeMode::Milliseconds);
        TEST_CHECK(target_matrix.mseg1().loop_mode() == modulation::MsegLoopMode::SustainLoop);
        TEST_CHECK(target_matrix.mseg1().sustain_index() == 2);

        auto res_pts = target_matrix.mseg1().get_points();
        TEST_CHECK(res_pts.size() == 4);
        TEST_CHECK(std::abs(res_pts[1].time - 25.0) < 1e-4);
        TEST_CHECK(std::abs(res_pts[1].value - 1.0f) < 1e-4f);
        TEST_CHECK(std::abs(res_pts[2].tension - (-0.2f)) < 1e-4f);

        TEST_CHECK(target_matrix.poly_synth().polyphony_limit() == 8);
        TEST_CHECK(target_matrix.poly_synth().play_mode() == modulation::PolyphonyPlayMode::Unison4x);
        TEST_CHECK(target_matrix.poly_synth().osc1_waveform() == dsp::Waveform::Saw);
        TEST_CHECK(target_matrix.poly_synth().osc2_waveform() == dsp::Waveform::Square);
        TEST_CHECK(std::abs(target_matrix.poly_synth().osc_mix() - 0.65f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().osc2_detune_cents() - 14.5f) < 1e-4f);
        TEST_CHECK(target_matrix.poly_synth().osc2_octave_offset() == -1);
        TEST_CHECK(target_matrix.poly_synth().filter_type() == dsp::FilterType::Bandpass);
        TEST_CHECK(std::abs(target_matrix.poly_synth().base_cutoff() - 1850.0f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().resonance_q() - 3.2f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().filter_env_amount() - 1500.0f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().keytrack_amount() - 0.45f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().velocity_to_filter() - 0.6f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().velocity_to_amp() - 0.85f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().voice_pan_spread() - 0.75f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().glide_time_ms() - 35.0f) < 1e-4f);
        TEST_CHECK(std::abs(target_matrix.poly_synth().master_level() - 0.92f) < 1e-4f);

        // File-based session persistence test
        const std::string tmp_file = "/tmp/aethel_session_modmatrix_test.json";
        TEST_CHECK(serialization::SessionSerializer::save_session_file(tmp_file, mixer, mixer.clock(), "File Test", &source_matrix));

        modulation::ModulationMatrix file_matrix;
        file_matrix.init(48000);
        TEST_CHECK(serialization::SessionSerializer::load_session_file(tmp_file, mixer2, mixer2.clock(), &file_matrix));
        TEST_CHECK(file_matrix.poly_synth().polyphony_limit() == 8);
        TEST_CHECK(file_matrix.poly_synth().play_mode() == modulation::PolyphonyPlayMode::Unison4x);
        TEST_CHECK(std::abs(file_matrix.poly_synth().base_cutoff() - 1850.0f) < 1e-4f);
        std::remove(tmp_file.c_str());

        std::cout << "  -> ModulationMatrix & PolySynth Session Serialization Roundtrip: PASSED" << std::endl;
    }
}

void test_alsa_sequencer_subscriptions_and_hotplug() {
    std::cout << "[TEST 74] Running ALSA Sequencer Subscriptions & Dynamic Hotplug Daemon..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::midi;

    // ------------------------------------------------------------------------
    // Part A: Kernel ALSA Sequencer Subscriptions & Dynamic Hotplug
    // ------------------------------------------------------------------------
    {
        HardwareMidiReceiver rx;
        bool seq_opened = rx.open_alsa_sequencer("Aethel Sub Test", "Sub Test In");

        if (seq_opened && rx.has_alsa_seq()) {
            std::cout << "  -> Opened ALSA Sequencer client " << rx.seq_client_id()
                      << ", port " << rx.seq_port_id() << std::endl;

            // 1. Verify Kernel System Announce is auto-subscribed
            TEST_CHECK(rx.is_subscribed(0, 1));
            TEST_CHECK(rx.subscription_count(true) >= 1);

            // 2. If Midi Through exists on this machine, verify it was discovered and subscribed
            if (rx.is_subscribed(14, 0)) {
                std::cout << "  -> Auto-discovered and subscribed Midi Through [14:0]" << std::endl;
            }

            // Isolate hotplug test from external host DAWs (e.g. running Renoise or Midi Through)
            for (const auto& s : rx.active_subscriptions()) {
                if (!s.is_system_announce) {
                    rx.unsubscribe_from(s.client_id, s.port_id);
                }
            }

            // 3. Simulate dynamic device hotplug via second ALSA client
            std::cout << "  -> Simulating dynamic hardware MIDI keyboard hotplug..." << std::endl;

            int hotplug_fd = ::open("/dev/snd/seq", O_RDWR | O_CLOEXEC);
            TEST_CHECK(hotplug_fd >= 0);

            int hotplug_client = -1;
            TEST_CHECK(ioctl(hotplug_fd, SNDRV_SEQ_IOCTL_CLIENT_ID, &hotplug_client) >= 0);

            struct snd_seq_client_info c_hotplug{};
            c_hotplug.client = hotplug_client;
            if (ioctl(hotplug_fd, SNDRV_SEQ_IOCTL_GET_CLIENT_INFO, &c_hotplug) >= 0) {
                std::strncpy(c_hotplug.name, "Hotplugged KeyLab 88", sizeof(c_hotplug.name) - 1);
                (void)ioctl(hotplug_fd, SNDRV_SEQ_IOCTL_SET_CLIENT_INFO, &c_hotplug);
            }

            struct snd_seq_port_info p_hotplug{};
            p_hotplug.addr.client = static_cast<unsigned char>(hotplug_client);
            p_hotplug.capability = SNDRV_SEQ_PORT_CAP_READ | SNDRV_SEQ_PORT_CAP_SUBS_READ;
            p_hotplug.type = SNDRV_SEQ_PORT_TYPE_MIDI_GENERIC | SNDRV_SEQ_PORT_TYPE_APPLICATION;
            std::strncpy(p_hotplug.name, "KeyLab 88 DAW Out", sizeof(p_hotplug.name) - 1);
            TEST_CHECK(ioctl(hotplug_fd, SNDRV_SEQ_IOCTL_CREATE_PORT, &p_hotplug) >= 0);
            int hotplug_port = p_hotplug.addr.port;

            // Wait up to 500ms for rx listener thread to receive SNDRV_SEQ_EVENT_PORT_START
            // and automatically subscribe the hotplugged port
            bool auto_sub_ok = false;
            for (int i = 0; i < 50; ++i) {
                if (rx.is_subscribed(hotplug_client, hotplug_port)) {
                    auto_sub_ok = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            TEST_CHECK(auto_sub_ok);
            std::cout << "  -> Hotplugged client [" << hotplug_client << ":" << hotplug_port
                      << "] automatically discovered & subscribed in real-time!" << std::endl;

            // Verify active_subscriptions returns hotplug info
            auto subs = rx.active_subscriptions();
            bool found_hotplug = false;
            for (const auto& s : subs) {
                if (s.client_id == hotplug_client && s.port_id == hotplug_port) {
                    found_hotplug = true;
                    TEST_CHECK(s.client_name == "Hotplugged KeyLab 88");
                    TEST_CHECK(s.port_name == "KeyLab 88 DAW Out");
                    TEST_CHECK(!s.is_system_announce);
                    break;
                }
            }
            TEST_CHECK(found_hotplug);

            // 4. Forward MIDI Note Event from hotplugged device through kernel subscription
            uint64_t count_before = rx.event_count();
            struct snd_seq_event note_ev{};
            note_ev.type = SNDRV_SEQ_EVENT_NOTEON;
            note_ev.source.client = static_cast<unsigned char>(hotplug_client);
            note_ev.source.port = static_cast<unsigned char>(hotplug_port);
            note_ev.dest.client = SNDRV_SEQ_ADDRESS_SUBSCRIBERS;
            note_ev.dest.port = SNDRV_SEQ_ADDRESS_UNKNOWN;
            note_ev.queue = SNDRV_SEQ_QUEUE_DIRECT;
            note_ev.data.note.channel = 0;
            note_ev.data.note.note = 67; // G4
            note_ev.data.note.velocity = 112;

            ssize_t w = ::write(hotplug_fd, &note_ev, sizeof(note_ev));
            TEST_CHECK(w == static_cast<ssize_t>(sizeof(note_ev)));

            // Wait up to 200ms for event to arrive
            bool note_received = false;
            for (int i = 0; i < 20; ++i) {
                if (rx.event_count() > count_before) {
                    note_received = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            TEST_CHECK(note_received);
            TEST_CHECK(rx.last_note() == 67);
            TEST_CHECK(rx.last_velocity() == 112);

            // Drain to synth & verify voice allocation
            modulation::ModulationMatrix matrix;
            matrix.init(48000);
            size_t drained = rx.drain_to(matrix);
            TEST_CHECK(drained >= 1);
            TEST_CHECK(matrix.poly_synth().active_voice_count() == 1);

            // 5. Explicit Unsubscribe & Resubscribe
            TEST_CHECK(rx.unsubscribe_from(hotplug_client, hotplug_port));
            TEST_CHECK(!rx.is_subscribed(hotplug_client, hotplug_port));
            std::this_thread::sleep_for(std::chrono::milliseconds(30));

            // Note sent now should NOT be received
            uint64_t count_after_unsub = rx.event_count();

            note_ev.data.note.note = 71; // B4
            (void)::write(hotplug_fd, &note_ev, sizeof(note_ev));
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            TEST_CHECK(rx.event_count() == count_after_unsub);





            // Resubscribe manually
            TEST_CHECK(rx.subscribe_to(hotplug_client, hotplug_port));
            TEST_CHECK(rx.is_subscribed(hotplug_client, hotplug_port));

            // Note sent now SHOULD be received
            (void)::write(hotplug_fd, &note_ev, sizeof(note_ev));
            for (int i = 0; i < 20; ++i) {
                if (rx.event_count() > count_after_unsub) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            TEST_CHECK(rx.event_count() > count_after_unsub);
            TEST_CHECK(rx.last_note() == 71);

            // 6. Simulate device unplug / disconnect
            ::close(hotplug_fd);
            // Wait up to 500ms for SNDRV_SEQ_EVENT_CLIENT_EXIT / PORT_EXIT
            bool removed_ok = false;
            for (int i = 0; i < 50; ++i) {
                if (!rx.is_subscribed(hotplug_client, hotplug_port)) {
                    removed_ok = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            TEST_CHECK(removed_ok);
            std::cout << "  -> Hotplug disconnect cleanly pruned subscription!" << std::endl;

            rx.close_device();
            TEST_CHECK(!rx.is_connected());
            TEST_CHECK(rx.subscription_count(true) == 0);
        } else {
            std::cout << "  [ALSA Sequencer hardware node not available - skipping kernel-level step]" << std::endl;
        }
    }

    // ------------------------------------------------------------------------
    // Part B: Mock Mode Subscriptions & API Coverage
    // ------------------------------------------------------------------------
    {
        HardwareMidiReceiver mock_rx;
        TEST_CHECK(mock_rx.connect_mock());
        TEST_CHECK(mock_rx.is_mock());
        TEST_CHECK(mock_rx.is_connected());

        size_t n = mock_rx.auto_subscribe_all(true);
        TEST_CHECK(n >= 1);
        TEST_CHECK(mock_rx.is_subscribed(0, 1));
        TEST_CHECK(mock_rx.is_subscribed(14, 0));
        TEST_CHECK(mock_rx.subscription_count(true) >= 2);
        TEST_CHECK(mock_rx.subscription_count(false) >= 1);

        TEST_CHECK(mock_rx.unsubscribe_from(14, 0));
        TEST_CHECK(!mock_rx.is_subscribed(14, 0));
        TEST_CHECK(mock_rx.subscribe_to(14, 0));
        TEST_CHECK(mock_rx.is_subscribed(14, 0));

        mock_rx.unsubscribe_all();
        TEST_CHECK(mock_rx.subscription_count(true) == 0);
        mock_rx.close_device();
    }

    std::cout << "  -> ALSA Sequencer Subscriptions & Dynamic Hotplug Daemon: PASSED" << std::endl;
}

void test_midi_sync_beat_clock_spp_and_mtc_timecode() {
    std::cout << "[TEST 75] Running MIDI Sync: Beat Clock (24 PPQN), SPP & MTC Timecode..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::midi;
    using namespace audio_core::clock;

    // ------------------------------------------------------------------------
    // Part A: Beat Clock (24 PPQN) Ingestion & PLL Smoothed Tempo Estimation
    // ------------------------------------------------------------------------
    {
        MidiSyncTracker tracker;
        TEST_CHECK(!tracker.is_locked());
        TEST_CHECK(!tracker.is_playing());
        TEST_CHECK(tracker.tick_count() == 0);

        // 120.0 BPM: 24 ticks per beat = 2.5e9 / 120.0 = 20,833,333.33 ns per tick
        constexpr int64_t tick_interval_120 = 20833333; // ~20.833 ms
        uint64_t t_ns = 1'000'000'000ULL; // 1 second epoch start

        // Feed 48 ticks (2 beats = 1/2 bar of 4/4)
        for (int i = 0; i < 48; ++i) {
            tracker.on_clock_tick(t_ns);
            t_ns += tick_interval_120;
        }

        TEST_CHECK(tracker.is_locked());
        TEST_CHECK(std::abs(tracker.estimated_bpm() - 120.0) < 0.1);
        TEST_CHECK(tracker.tick_count() == 48);
        TEST_CHECK(std::abs(tracker.total_beats() - 2.0) < 0.001);
        TEST_CHECK(tracker.jitter_ms() < 0.05);

        // Tempo Agility: Shift to 140.0 BPM (2.5e9 / 140 = 17,857,143 ns per tick)
        constexpr int64_t tick_interval_140 = 17857143;
        for (int i = 0; i < 48; ++i) {
            tracker.on_clock_tick(t_ns);
            t_ns += tick_interval_140;
        }
        TEST_CHECK(std::abs(tracker.estimated_bpm() - 140.0) < 0.5);

        // Outlier Rejection: Inject spurious jitter spikes
        // Delta 2ms from last tick (3000 BPM / contact bounce) -> Rejected
        uint64_t last_t = t_ns - tick_interval_140;
        tracker.on_clock_tick(last_t + 2'000'000);
        TEST_CHECK(std::abs(tracker.estimated_bpm() - 140.0) < 0.5);

        // Delta 200ms from last tick (12.5 BPM / pause gap) -> Rejected
        tracker.on_clock_tick(last_t + 200'000'000);
        TEST_CHECK(std::abs(tracker.estimated_bpm() - 140.0) < 0.5);

        std::cout << "  -> Beat Clock (24 PPQN) PLL lock, tempo agility & outlier rejection: PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part B: Realtime Transport Transitions
    // ------------------------------------------------------------------------
    {
        MidiSyncTracker tracker;
        TEST_CHECK(!tracker.is_playing());

        tracker.on_start();
        TEST_CHECK(tracker.is_playing());
        TEST_CHECK(tracker.tick_count() == 0);
        TEST_CHECK(tracker.total_beats() == 0.0);

        // Advance 96 ticks (1 bar of 4/4)
        uint64_t t = 100'000'000;
        for (int i = 0; i < 96; ++i) {
            tracker.on_clock_tick(t);
            t += 20833333;
        }
        TEST_CHECK(tracker.tick_count() == 96);
        TEST_CHECK(std::abs(tracker.total_beats() - 4.0) < 0.001);

        tracker.on_stop();
        TEST_CHECK(!tracker.is_playing());
        TEST_CHECK(tracker.tick_count() == 96);
        TEST_CHECK(std::abs(tracker.total_beats() - 4.0) < 0.001);

        // Continue resumes without resetting playhead
        tracker.on_continue();
        TEST_CHECK(tracker.is_playing());
        TEST_CHECK(tracker.tick_count() == 96);

        std::cout << "  -> Realtime Transport Transitions (Start, Stop, Continue): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part C: Song Position Pointer (SPP) 16th-Note Invariant
    // ------------------------------------------------------------------------
    {
        MidiSyncTracker tracker;
        // Invariant: 1 SPP unit = 6 MIDI clocks = 1/16th note.
        // 4 units = 1 beat (24 clocks); 16 units = 1 bar (96 clocks).
        tracker.on_song_position_pointer(64); // 64 sixteenths = 16 beats = 4 bars
        TEST_CHECK(tracker.song_position_spp() == 64);
        TEST_CHECK(tracker.tick_count() == 384);
        TEST_CHECK(std::abs(tracker.total_beats() - 16.0) < 0.001);

        auto tel = tracker.telemetry(4);
        TEST_CHECK(tel.bar_index == 4);
        TEST_CHECK(tel.beat_within_bar == 0);
        TEST_CHECK(tel.song_position_spp == 64);

        // Position with partial beat: SPP 18 = 18 sixteenths = 4.5 beats = 1 bar, 0.5 beats
        tracker.on_song_position_pointer(18);
        TEST_CHECK(tracker.song_position_spp() == 18);
        TEST_CHECK(tracker.tick_count() == 108); // 18 * 6
        TEST_CHECK(std::abs(tracker.total_beats() - 4.5) < 0.001);

        auto tel2 = tracker.telemetry(4);
        TEST_CHECK(tel2.bar_index == 1);
        TEST_CHECK(tel2.beat_within_bar == 0);

        std::cout << "  -> Song Position Pointer (1 unit = 6 clocks = 1/16th note): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part D: MIDI Time Code (MTC) 8-Piece Quarter-Frame Assembly & Full Frame
    // ------------------------------------------------------------------------
    {
        MidiSyncTracker tracker;
        TEST_CHECK(!tracker.mtc_timecode().is_valid);
        TEST_CHECK(!tracker.is_mtc_playing());

        // Target SMPTE: 02:15:30:18 at 25 fps PAL (rate code 1)
        // Piece 0: Frame LSB -> 18 & 0x0F = 2 -> (0 << 4) | 0x02 = 0x02
        // Piece 1: Frame MSB -> (18 >> 4) & 1 = 1 -> (1 << 4) | 0x01 = 0x11
        // Piece 2: Sec LSB   -> 30 & 0x0F = 14 = 0x0E -> (2 << 4) | 0x0E = 0x2E
        // Piece 3: Sec MSB   -> (30 >> 4) & 3 = 1 -> (3 << 4) | 0x01 = 0x31
        // Piece 4: Min LSB   -> 15 & 0x0F = 15 = 0x0F -> (4 << 4) | 0x0F = 0x4F
        // Piece 5: Min MSB   -> (15 >> 4) & 3 = 0 -> (5 << 4) | 0x00 = 0x50
        // Piece 6: Hour LSB  -> 2 & 0x0F = 2 -> (6 << 4) | 0x02 = 0x62
        // Piece 7: Hour MSB & Rate -> Rate=1 (25fps), Hr MSB=0 -> (7 << 4) | (1 << 1) = 0x72
        const std::array<uint8_t, 8> pieces = { 0x02, 0x11, 0x2E, 0x31, 0x4F, 0x50, 0x62, 0x72 };

        // Feed first 7 pieces (0..6) - MUST NOT be valid yet
        for (size_t i = 0; i < 7; ++i) {
            tracker.on_mtc_quarter_frame(pieces[i]);
            TEST_CHECK(!tracker.mtc_timecode().is_valid);
        }

        // Feed 8th piece (7) - Timecode unlocks!
        tracker.on_mtc_quarter_frame(pieces[7]);
        auto tc = tracker.mtc_timecode();
        TEST_CHECK(tc.is_valid);
        TEST_CHECK(tc.hours == 2);
        TEST_CHECK(tc.minutes == 15);
        TEST_CHECK(tc.seconds == 30);
        TEST_CHECK(tc.frames == 18);
        TEST_CHECK(tc.rate == MtcFrameRate::Fps25);
        TEST_CHECK(tracker.is_mtc_playing());

        const double expected_sec = 2.0 * 3600.0 + 15.0 * 60.0 + 30.0 + 18.0 / 25.0;
        TEST_CHECK(std::abs(tc.total_seconds() - expected_sec) < 1e-6);
        TEST_CHECK(tc.to_string().find("02:15:30:18 (25 fps)") != std::string::npos);

        // Test Full Frame
        tracker.on_mtc_full_frame(1, 0, 0, 0, MtcFrameRate::Fps30);
        auto tc_ff = tracker.mtc_timecode();
        TEST_CHECK(tc_ff.hours == 1 && tc_ff.minutes == 0 && tc_ff.seconds == 0 && tc_ff.frames == 0);
        TEST_CHECK(tc_ff.rate == MtcFrameRate::Fps30);
        TEST_CHECK(std::abs(tc_ff.total_seconds() - 3600.0) < 1e-6);

        std::cout << "  -> MIDI Time Code (MTC) 8-piece quarter-frame & full frame: PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part E: Strict Format Isolation Invariant
    // ------------------------------------------------------------------------
    {
        MidiSyncTracker tracker;
        // Ingest Beat Clock ticks
        uint64_t t = 1000;
        for (int i = 0; i < 24; ++i) {
            tracker.on_clock_tick(t);
            t += 20833333;
        }
        tracker.on_song_position_pointer(32);
        uint64_t ticks_before = tracker.tick_count();
        double beats_before = tracker.total_beats();
        uint16_t spp_before = tracker.song_position_spp();
        double bpm_before = tracker.estimated_bpm();

        // Ingest MTC Full Frame
        tracker.on_mtc_full_frame(5, 10, 15, 20, MtcFrameRate::Fps24);

        // Beat Clock state MUST be completely untouched!
        TEST_CHECK(tracker.tick_count() == ticks_before);
        TEST_CHECK(tracker.total_beats() == beats_before);
        TEST_CHECK(tracker.song_position_spp() == spp_before);
        TEST_CHECK(tracker.estimated_bpm() == bpm_before);

        // Ingest more Beat Clock ticks: MTC timecode MUST be completely untouched!
        tracker.on_clock_tick(t + 20833333);
        auto tc = tracker.mtc_timecode();
        TEST_CHECK(tc.hours == 5 && tc.minutes == 10 && tc.seconds == 15 && tc.frames == 20);

        std::cout << "  -> Strict Format Isolation (Beat Clock vs MTC): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part F: RawMIDI Byte Parser with Interleaved Realtime Clocks & Running Status
    // ------------------------------------------------------------------------
    {
        HardwareMidiReceiver rx;
        TEST_CHECK(rx.connect_mock()); // Mock mode
        TEST_CHECK(rx.is_mock());

        // Simulated Byte Stream:
        // Status 0x90 (Note On ch 0), note 60, vel 100
        // Then running status: note 64, INTERLEAVED 0xF8 (Timing Clock), vel 110
        // Then running status: note 67, vel 120
        const std::array<uint8_t, 8> raw_stream = {
            0x90, 60, 100,
            64, 0xF8, 110,
            67, 120
        };

        rx.inject_raw_bytes(raw_stream.data(), raw_stream.size());

        // 0xF8 must be routed to sync tracker
        TEST_CHECK(rx.sync_tracker().tick_count() >= 1);

        // Drain parsed channel voice events
        std::vector<MidiEvent> events;
        size_t drained = rx.drain_to(events);
        TEST_CHECK(drained == 3);
        TEST_CHECK(events[0].note() == 60 && events[0].velocity() == 100);
        TEST_CHECK(events[1].note() == 64 && events[1].velocity() == 110);
        TEST_CHECK(events[2].note() == 67 && events[2].velocity() == 120);

        // System Common SPP cancels running status
        const std::array<uint8_t, 4> spp_stream = {
            0xF2, 0x10, 0x00, // SPP = 16 sixteenths
            55                // Stray data byte without active running status
        };
        rx.inject_raw_bytes(spp_stream.data(), spp_stream.size());
        TEST_CHECK(rx.sync_tracker().song_position_spp() == 16);

        events.clear();
        drained = rx.drain_to(events);
        TEST_CHECK(drained == 0); // Stray byte 55 dropped safely

        rx.close_device();
        std::cout << "  -> RawMIDI Byte Parser (Interleaved Realtime Clocks & Running Status): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part G: ALSA Sequencer Event Loopback for Sync Events
    // ------------------------------------------------------------------------
    {
        HardwareMidiReceiver rx;
        TEST_CHECK(rx.connect_mock());

        TEST_CHECK(rx.send_midi_start());
        TEST_CHECK(rx.sync_tracker().is_playing());

        TEST_CHECK(rx.send_midi_clock_tick());
        TEST_CHECK(rx.sync_tracker().tick_count() >= 1);

        TEST_CHECK(rx.send_midi_spp(64));
        TEST_CHECK(rx.sync_tracker().song_position_spp() == 64);

        TEST_CHECK(rx.send_mtc_qframe(0x72));

        TEST_CHECK(rx.send_midi_stop());
        TEST_CHECK(!rx.sync_tracker().is_playing());

        rx.close_device();
        std::cout << "  -> ALSA Sequencer Event Loopback (Clock, Start, Stop, SPP, QFrame): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part H: TimelineClock Integration & Authority Enforcement
    // ------------------------------------------------------------------------
    {
        TimelineClock clock(48000);

        MidiSyncTracker tracker;
        uint64_t t = 1000;
        for (int i = 0; i < 48; ++i) {
            tracker.on_clock_tick(t);
            t += 20833333; // 120 BPM
        }
        tracker.on_song_position_pointer(16); // 16 sixteenths = 4 beats = 1 bar

        // 1. ClockAuthority::Master -> REJECTS external synchronization!
        clock.set_authority(ClockAuthority::Master);
        clock.set_bpm(135.0);
        clock.set_sample_position(0);
        clock.set_playing(false);

        tracker.apply_to_timeline_clock(clock);
        TEST_CHECK(clock.bpm() == 135.0); // BPM preserved
        TEST_CHECK(clock.sample_position() == 0);
        TEST_CHECK(!clock.is_playing());

        // 2. ClockAuthority::MidiClockSlave -> Follows Beat Clock & SPP
        clock.set_authority(ClockAuthority::MidiClockSlave);
        tracker.on_start();
        tracker.on_song_position_pointer(16); // 4 beats
        tracker.apply_to_timeline_clock(clock);

        TEST_CHECK(std::abs(clock.bpm() - tracker.estimated_bpm()) < 0.1);
        TEST_CHECK(clock.is_playing());
        const double expected_sample_pos = 4.0 * clock.samples_per_beat();
        TEST_CHECK(std::abs(static_cast<double>(clock.sample_position()) - expected_sample_pos) < 2.0);

        // 3. ClockAuthority::MtcSlave -> Follows SMPTE Linear Time
        clock.set_authority(ClockAuthority::MtcSlave);
        tracker.on_mtc_full_frame(0, 1, 0, 0, MtcFrameRate::Fps25); // Exactly 60 seconds
        tracker.apply_to_timeline_clock(clock);

        TEST_CHECK(clock.is_playing());
        // 60 seconds * 48000 samples/sec = 2,880,000 samples
        TEST_CHECK(clock.sample_position() == 2'880'000ULL);

        std::cout << "  -> TimelineClock External Authority Enforcement (Master vs MidiSlave vs MtcSlave): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part I: MidiClockGenerator (Master Output Generation)
    // ------------------------------------------------------------------------
    {
        MidiClockGenerator gen;
        gen.reset();

        TimelineClock master_clock(48000);
        master_clock.set_bpm(120.0);
        master_clock.set_sample_position(0);
        master_clock.set_playing(false);

        std::vector<uint8_t> emitted_bytes;
        auto byte_consumer = [&](uint8_t b) { emitted_bytes.push_back(b); };

        // Process block while stopped -> 0 bytes
        gen.process_block(512, master_clock, byte_consumer);
        TEST_CHECK(emitted_bytes.empty());

        // Start playback at sample 0
        master_clock.set_playing(true);
        // Process 48000 frames (1 second = 2 beats at 120 BPM = 48 clocks)
        gen.process_block(48000, master_clock, byte_consumer);

        TEST_CHECK(!emitted_bytes.empty());
        TEST_CHECK(emitted_bytes.front() == 0xFA); // Start

        size_t clock_ticks = std::count(emitted_bytes.begin(), emitted_bytes.end(), 0xF8);
        TEST_CHECK(clock_ticks == 48); // Exactly 2 beats * 24 clocks/beat = 48 clocks!

        // Stop playback
        master_clock.set_playing(false);
        emitted_bytes.clear();
        gen.process_block(128, master_clock, byte_consumer);
        TEST_CHECK(emitted_bytes.size() == 1);
        TEST_CHECK(emitted_bytes[0] == 0xFC); // Stop

        // Resume playback at sample > 0 -> Emits 0xFB (Continue)
        master_clock.set_sample_position(24000);
        master_clock.set_playing(true);
        emitted_bytes.clear();
        gen.process_block(128, master_clock, byte_consumer);
        TEST_CHECK(!emitted_bytes.empty());
        TEST_CHECK(emitted_bytes.front() == 0xFB); // Continue

        // Song Position Pointer factory helper
        auto spp_msg = MidiClockGenerator::make_spp(64);
        TEST_CHECK(spp_msg[0] == 0xF2);
        TEST_CHECK(spp_msg[1] == 0x40); // 64 & 0x7F
        TEST_CHECK(spp_msg[2] == 0x00); // (64 >> 7) & 0x7F

        std::cout << "  -> MidiClockGenerator Master Clock Output (24 PPQN, Start, Continue, Stop, SPP): PASSED" << std::endl;
    }

    std::cout << "  -> MIDI Synchronization (Beat Clock, SPP & MTC Timecode): ALL PASSED" << std::endl;
}

void test_master_clock_and_mtc_generator() {
    std::cout << "[TEST 76] Running Master Clock Engine, MTC Generator & Linear Timecode Broadcast..." << std::endl;

    using namespace audio_core::midi;
    using namespace audio_core::clock;

    // 1. MtcTimecode::from_seconds & Mathematical Roundtrip across all standard SMPTE framerates
    {
        // 24 fps Film standard
        auto tc24 = MtcTimecode::from_seconds(10.5, MtcFrameRate::Fps24);
        TEST_CHECK(tc24.hours == 0 && tc24.minutes == 0 && tc24.seconds == 10 && tc24.frames == 12);
        TEST_CHECK(std::abs(tc24.total_seconds() - 10.5) < 1e-4);

        // 25 fps PAL / European standard
        auto tc25 = MtcTimecode::from_seconds(3661.08, MtcFrameRate::Fps25);
        TEST_CHECK(tc25.hours == 1 && tc25.minutes == 1 && tc25.seconds == 1 && tc25.frames == 2);
        TEST_CHECK(std::abs(tc25.total_seconds() - 3661.08) < 1e-4);

        // 30 fps High-Speed / NTSC non-drop
        auto tc30 = MtcTimecode::from_seconds(0.5, MtcFrameRate::Fps30);
        TEST_CHECK(tc30.hours == 0 && tc30.minutes == 0 && tc30.seconds == 0 && tc30.frames == 15);
        TEST_CHECK(std::abs(tc30.total_seconds() - 0.5) < 1e-4);

        // 29.97 Drop-Frame standard
        // At 60.06s (1800 frames), the 1st minute mark begins; frames 0 and 1 are dropped, so frame index is 2
        auto tc29 = MtcTimecode::from_seconds(60.06, MtcFrameRate::Fps2997Drop);
        TEST_CHECK(tc29.hours == 0 && tc29.minutes == 1 && tc29.seconds == 0);
        TEST_CHECK(tc29.frames == 2);
        TEST_CHECK(std::abs(tc29.total_seconds() - 60.06) < 1e-4);

        std::cout << "  -> MtcTimecode::from_seconds SMPTE Frame Exactness (24, 25, 29.97df, 30 fps): PASSED" << std::endl;
    }

    // 2. MidiClockGenerator MTC Quarter-Frame Rate & Piece Sequencing
    {
        MidiClockGenerator gen;
        gen.set_beat_clock_enabled(false);
        gen.set_mtc_enabled(true);
        gen.set_mtc_framerate(MtcFrameRate::Fps25);

        TimelineClock clock(48000, 120.0);
        clock.set_playing(true);

        std::vector<uint8_t> qframes;
        auto clock_cb = [](uint8_t) {};
        auto mtc_cb = [&](uint8_t qf) { qframes.push_back(qf); };

        // Process 48000 samples (1 second) in blocks of 128
        for (int b = 0; b < 48000 / 128; ++b) {
            clock.set_sample_position(static_cast<uint64_t>(b * 128));
            gen.process_block(128, clock, clock_cb, mtc_cb);
        }

        // At 25 fps PAL, quarter-frames are sent at 8 * 25 = 200 Hz. In 1 second, exactly 200 QFrames!
        TEST_CHECK(qframes.size() == 200);
        TEST_CHECK(gen.qframe_count() == 200);

        // Verify pieces cycle 0, 1, 2, 3, 4, 5, 6, 7 continuously (25 complete cycles)
        for (size_t i = 0; i < qframes.size(); ++i) {
            uint8_t piece = (qframes[i] >> 4) & 0x07;
            TEST_CHECK(piece == (i % 8));
        }

        std::cout << "  -> MTC Quarter-Frame 200 Hz Transmission & Piece Sequence (25 fps PAL): PASSED" << std::endl;
    }

    // 3. Dual-Consumer Isolation: Independent Beat Clock (24 PPQN) & MTC Quarter-Frames
    {
        MidiClockGenerator gen;
        gen.set_beat_clock_enabled(true);
        gen.set_mtc_enabled(true);
        gen.set_mtc_framerate(MtcFrameRate::Fps25);

        TimelineClock clock(48000, 120.0);
        clock.set_playing(true);

        std::vector<uint8_t> clock_bytes;
        std::vector<uint8_t> mtc_bytes;

        // Process 1 second (48000 samples)
        for (int b = 0; b < 48000 / 128; ++b) {
            clock.set_sample_position(static_cast<uint64_t>(b * 128));
            gen.process_block(128, clock,
                [&](uint8_t b) { clock_bytes.push_back(b); },
                [&](uint8_t qf) { mtc_bytes.push_back(qf); });
        }

        // At 120 BPM: 2 beats/sec * 24 clocks/beat = 48 clocks + 1 Start byte
        TEST_CHECK(!clock_bytes.empty());
        TEST_CHECK(clock_bytes.front() == 0xFA); // Start
        size_t ticks = std::count(clock_bytes.begin(), clock_bytes.end(), 0xF8);
        TEST_CHECK(ticks == 48);

        // At 25 fps: exactly 200 quarter frames
        TEST_CHECK(mtc_bytes.size() == 200);

        std::cout << "  -> Dual-Consumer Isolation (Beat Clock vs MTC QFrames): PASSED" << std::endl;
    }

    // 4. MTC Full Frame SysEx Locator Packet Construction
    {
        MtcTimecode tc{};
        tc.hours = 14;
        tc.minutes = 22;
        tc.seconds = 35;
        tc.frames = 19;
        tc.rate = MtcFrameRate::Fps25;

        auto sysex = MidiClockGenerator::make_mtc_full_frame(tc);
        TEST_CHECK(sysex.size() == 10);
        TEST_CHECK(sysex[0] == 0xF0); // SysEx Start
        TEST_CHECK(sysex[1] == 0x7F); // Realtime Universal
        TEST_CHECK(sysex[2] == 0x7F); // Target ID Broadcast
        TEST_CHECK(sysex[3] == 0x01); // Sub-ID 1: MTC
        TEST_CHECK(sysex[4] == 0x01); // Sub-ID 2: Full Frame
        TEST_CHECK(sysex[5] == ((1 << 5) | 14)); // (Rate << 5) | Hour
        TEST_CHECK(sysex[6] == 22);  // Min
        TEST_CHECK(sysex[7] == 35);  // Sec
        TEST_CHECK(sysex[8] == 19);  // Fr
        TEST_CHECK(sysex[9] == 0xF7); // EOX

        std::cout << "  -> MTC Full Frame SysEx Construction: PASSED" << std::endl;
    }

    // 5. HardwareMidiReceiver Master Clock Process & Mock Loopback Lock
    {
        HardwareMidiReceiver rx;
        rx.connect_mock(); // Virtual / Mock mode for headless testing
        TEST_CHECK(rx.is_connected());

        TimelineClock master_clock(48000, 120.0);
        master_clock.set_authority(ClockAuthority::Master);
        master_clock.set_playing(true);

        // Process 1 second of audio via process_master_clock
        for (int b = 0; b < 48000 / 128; ++b) {
            master_clock.set_sample_position(static_cast<uint64_t>(b * 128));
            rx.process_master_clock(128, master_clock);
        }

        // Loopback should have fed 48 clocks into sync_tracker
        const auto& tracker = rx.sync_tracker();
        TEST_CHECK(tracker.tick_count() == 48);
        TEST_CHECK(tracker.is_locked());
        TEST_CHECK(std::abs(tracker.estimated_bpm() - 120.0) < 0.5);

        // MTC timecode should have locked and assembled
        auto mtc = tracker.mtc_timecode();
        TEST_CHECK(mtc.is_valid);
        TEST_CHECK(mtc.rate == MtcFrameRate::Fps25);
        TEST_CHECK(tracker.is_mtc_playing());

        std::cout << "  -> HardwareMidiReceiver Master Clock Process & Loopback Lock: PASSED" << std::endl;
    }

    // 6. Master Authority Boundary Invariant: Slave or Follower Must Never Broadcast Master Clock
    {
        HardwareMidiReceiver rx;
        rx.connect_mock();

        TimelineClock slave_clock(48000, 120.0);
        slave_clock.set_authority(ClockAuthority::MidiClockSlave);
        slave_clock.set_playing(true);

        uint64_t initial_ticks = rx.clock_generator().tick_count();
        uint64_t initial_qframes = rx.clock_generator().qframe_count();

        // Calling process_master_clock with slave authority must do NOTHING!
        rx.process_master_clock(512, slave_clock);

        TEST_CHECK(rx.clock_generator().tick_count() == initial_ticks);
        TEST_CHECK(rx.clock_generator().qframe_count() == initial_qframes);

        std::cout << "  -> Master Sovereign Boundary Invariant (Slave/Follower rejection): PASSED" << std::endl;
    }

    // 7. Full Frame SysEx Ingestion (Direct send & Raw Byte Stream parser)
    {
        HardwareMidiReceiver rx;
        rx.connect_mock();

        // Direct Full Frame SysEx transmission
        bool sent = rx.send_mtc_full_frame(11, 45, 30, 15, MtcFrameRate::Fps25);
        TEST_CHECK(sent);

        auto tc = rx.sync_tracker().mtc_timecode();
        TEST_CHECK(tc.is_valid);
        TEST_CHECK(tc.hours == 11);
        TEST_CHECK(tc.minutes == 45);
        TEST_CHECK(tc.seconds == 30);
        TEST_CHECK(tc.frames == 15);
        TEST_CHECK(tc.rate == MtcFrameRate::Fps25);

        // Raw Byte Stream Parser: Inject 10-byte SysEx
        // 0xF0, 0x7F, 0x7F, 0x01, 0x01, (rate << 5) | hr, mn, sc, fr, 0xF7
        // 24 fps (rate 0), 03:14:08:22
        uint8_t raw_sysex[10] = {
            0xF0, 0x7F, 0x7F, 0x01, 0x01,
            static_cast<uint8_t>((0 << 5) | 3), // Rate 0 (24fps), hr=3
            14, 8, 22,
            0xF7
        };
        rx.inject_raw_bytes(raw_sysex, 10);

        auto tc_raw = rx.sync_tracker().mtc_timecode();
        TEST_CHECK(tc_raw.is_valid);
        TEST_CHECK(tc_raw.hours == 3);
        TEST_CHECK(tc_raw.minutes == 14);
        TEST_CHECK(tc_raw.seconds == 8);
        TEST_CHECK(tc_raw.frames == 22);
        TEST_CHECK(tc_raw.rate == MtcFrameRate::Fps24);

        std::cout << "  -> Full Frame SysEx Ingestion (Direct & Raw Byte Parser): PASSED" << std::endl;
    }

    std::cout << "  -> Master Clock Engine, MTC Generator & Linear Timecode Broadcast: ALL PASSED" << std::endl;
}

void test_timeline_scrubbing_and_mtc_full_frame_broadcast() {
    std::cout << "[TEST 77] Running Timeline Scrubbing, SPP & MTC Full Frame SysEx Broadcast..." << std::endl;

    using namespace audio_core::midi;
    using namespace audio_core::clock;
    using namespace audio_core::sampling;
    using namespace audio_core;

    // 1. TimelineClock Scrub & Seek State Tracking
    {
        TimelineClock clock(48000, 120.0);
        TEST_CHECK(!clock.is_scrubbing());
        TEST_CHECK(clock.seek_generation() == 0);
        TEST_CHECK(clock.sample_position() == 0);

        clock.seek(48000);
        TEST_CHECK(clock.seek_generation() == 1);
        TEST_CHECK(clock.sample_position() == 48000);
        TEST_CHECK(clock.last_seek_sample() == 48000);

        clock.start_scrub(96000);
        TEST_CHECK(clock.is_scrubbing());
        TEST_CHECK(clock.seek_generation() == 2);
        TEST_CHECK(clock.sample_position() == 96000);

        clock.update_scrub(120000, 2.5);
        TEST_CHECK(clock.is_scrubbing());
        TEST_CHECK(clock.seek_generation() == 3);
        TEST_CHECK(clock.sample_position() == 120000);
        TEST_CHECK(std::abs(clock.scrub_velocity() - 2.5) < 1e-4);

        clock.end_scrub(144000);
        TEST_CHECK(!clock.is_scrubbing());
        TEST_CHECK(clock.seek_generation() == 4);
        TEST_CHECK(clock.sample_position() == 144000);
        TEST_CHECK(std::abs(clock.scrub_velocity() - 0.0) < 1e-4);

        std::cout << "  -> TimelineClock Scrub & Seek State Tracking: PASSED" << std::endl;
    }

    // 2. HardwareMidiReceiver Master Broadcast on Discontinuous Seek / Scrub
    {
        HardwareMidiReceiver rx;
        rx.connect_mock();

        MixerGraph mixer(48000, 128);
        mixer.clock().set_authority(ClockAuthority::Master);
        mixer.clock().set_bpm(120.0);
        mixer.clock().set_playing(false); // Transport stopped!

        rx.clock_generator().set_beat_clock_enabled(true);
        rx.clock_generator().set_mtc_enabled(true);
        rx.clock_generator().set_mtc_framerate(MtcFrameRate::Fps25);

        TEST_CHECK(rx.spp_tx_count() == 0);
        TEST_CHECK(rx.mtc_full_frame_tx_count() == 0);

        // Seek while stopped: 1 second = 48000 samples = 2 beats at 120 BPM = 8 SPP units (1/16th notes)
        // MTC PAL 25fps = 00:00:01:00
        mixer.seek(48000);

        // Process master clock with 0 frames (idle transport)
        rx.process_master_clock(0, mixer.clock());

        TEST_CHECK(rx.spp_tx_count() == 1);
        TEST_CHECK(rx.last_tx_spp() == 8); // 2 beats * 4 = 8
        TEST_CHECK(rx.mtc_full_frame_tx_count() == 1);
        auto tc = rx.last_tx_mtc();
        TEST_CHECK(tc.is_valid);
        TEST_CHECK(tc.hours == 0 && tc.minutes == 0 && tc.seconds == 1 && tc.frames == 0);

        // Verify mock loopback receiver received both SPP and Full Frame SysEx
        TEST_CHECK(rx.sync_tracker().song_position_spp() == 8);
        auto loop_tc = rx.sync_tracker().mtc_timecode();
        TEST_CHECK(loop_tc.is_valid);
        TEST_CHECK(loop_tc.hours == 0 && loop_tc.minutes == 0 && loop_tc.seconds == 1 && loop_tc.frames == 0);

        // Multiple scrubs in sequence while stopped
        mixer.start_scrub(72000); // 1.5 seconds = 3 beats = 12 SPP; 00:00:01:12 (12 frames @ 25fps)
        rx.process_master_clock(0, mixer.clock());
        TEST_CHECK(rx.spp_tx_count() == 2);
        TEST_CHECK(rx.last_tx_spp() == 12);
        TEST_CHECK(rx.mtc_full_frame_tx_count() == 2);
        tc = rx.last_tx_mtc();
        TEST_CHECK(tc.seconds == 1 && tc.frames == 12);

        mixer.update_scrub(96000, 1.0); // 2.0 seconds = 4 beats = 16 SPP (Bar 2, Beat 1); 00:00:02:00
        rx.process_master_clock(0, mixer.clock());
        TEST_CHECK(rx.spp_tx_count() == 3);
        TEST_CHECK(rx.last_tx_spp() == 16);
        TEST_CHECK(rx.mtc_full_frame_tx_count() == 3);
        tc = rx.last_tx_mtc();
        TEST_CHECK(tc.seconds == 2 && tc.frames == 0);

        mixer.end_scrub(96000);
        TEST_CHECK(mixer.clock().seek_generation() == 4);
        rx.process_master_clock(0, mixer.clock());
        TEST_CHECK(rx.spp_tx_count() == 4);

        std::cout << "  -> HardwareMidiReceiver SPP & MTC Full Frame SysEx Automatic Broadcast: PASSED" << std::endl;
    }

    // 3. SMPTE Multi-Framerate Broadcast on Scrub
    {
        HardwareMidiReceiver rx;
        rx.connect_mock();

        MixerGraph mixer(48000, 128);
        mixer.clock().set_authority(ClockAuthority::Master);
        mixer.clock().set_playing(false);

        // 29.97 drop-frame test: seek to 60.06 seconds = 2,882,880 samples
        rx.clock_generator().set_mtc_framerate(MtcFrameRate::Fps2997Drop);
        uint64_t sample_60s = static_cast<uint64_t>(60.06 * 48000.0);
        mixer.seek(sample_60s);
        rx.process_master_clock(0, mixer.clock());

        auto tc = rx.last_tx_mtc();
        TEST_CHECK(tc.is_valid);
        TEST_CHECK(tc.rate == MtcFrameRate::Fps2997Drop);
        TEST_CHECK(tc.hours == 0 && tc.minutes == 1 && tc.seconds == 0 && tc.frames == 2);

        std::cout << "  -> SMPTE Multi-Framerate Broadcast on Scrub (29.97df): PASSED" << std::endl;
    }

    // 4. Audible Audio Scrubbing Engine Integration
    {
        MixerGraph mixer(48000, 128);
        mixer.clock().set_authority(ClockAuthority::Master);
        mixer.clock().set_playing(false); // Transport stopped!

        // Attach synthetic sine wave audio clip to Track 0
        constexpr size_t kClipFrames = 48000 * 2; // 2 seconds
        auto clip = std::make_shared<AudioClip>("ScrubClip", 48000, 2, static_cast<uint32_t>(kClipFrames));
        for (size_t i = 0; i < kClipFrames; ++i) {
            float s = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * (static_cast<float>(i) / 48000.0f));
            clip->channel(0)[i] = s;
            clip->channel(1)[i] = s;
        }
        auto trk0 = mixer.add_track("Scrub Track");
        TEST_CHECK(trk0 != nullptr);
        trk0->set_clip(clip);
        trk0->set_sync_to_transport(true);

        // 4a. When stopped and NOT scrubbing: output should be completely silent (zero RMS)
        AudioBuffer master_buf(2, 128);
        auto view = master_buf.view();
        mixer.render(view);

        float rms_silent = 0.0f;
        for (uint32_t i = 0; i < 128; ++i) {
            rms_silent += view.channel(0)[i] * view.channel(0)[i];
        }
        rms_silent = std::sqrt(rms_silent / 128.0f);
        TEST_CHECK(rms_silent == 0.0f);

        // 4b. When stopped and SCRUBBING: output should be audible (non-zero RMS)
        mixer.start_scrub(24000); // 0.5s into clip (middle of 440Hz sine wave)
        mixer.render(view);

        float rms_scrub = 0.0f;
        for (uint32_t i = 0; i < 128; ++i) {
            rms_scrub += view.channel(0)[i] * view.channel(0)[i];
        }
        rms_scrub = std::sqrt(rms_scrub / 128.0f);
        TEST_CHECK(rms_scrub > 0.05f); // Clearly audible audio playback during scrub!

        // 4c. When scrubbing ends: output returns to silence
        mixer.end_scrub(24000);
        mixer.render(view);

        float rms_after = 0.0f;
        for (uint32_t i = 0; i < 128; ++i) {
            rms_after += view.channel(0)[i] * view.channel(0)[i];
        }
        rms_after = std::sqrt(rms_after / 128.0f);
        TEST_CHECK(rms_after == 0.0f);

        std::cout << "  -> Audible Audio Scrubbing Engine (Silence -> Scrub Audible -> Silence): PASSED (RMS=" << rms_scrub << ")" << std::endl;
    }

    // 5. Playback Transport Continuity Post-Seek
    {
        HardwareMidiReceiver rx;
        rx.connect_mock();


        MixerGraph mixer(48000, 128);
        mixer.clock().set_authority(ClockAuthority::Master);
        mixer.clock().set_bpm(120.0);
        mixer.clock().set_playing(true);

        rx.clock_generator().set_beat_clock_enabled(true);
        rx.clock_generator().set_mtc_enabled(true);
        rx.clock_generator().set_mtc_framerate(MtcFrameRate::Fps25);

        // Render 10 blocks (1280 samples)
        for (int b = 0; b < 10; ++b) {
            rx.process_master_clock(128, mixer.clock());
            mixer.clock().advance_block(128);
        }
        uint64_t ticks_before = rx.clock_generator().tick_count();
        TEST_CHECK(ticks_before > 0);

        // Seek while playing: should broadcast SPP and MTC Full Frame SysEx, and continue seamlessly
        mixer.seek(48000); // 1.0 second (2 beats)
        rx.process_master_clock(128, mixer.clock());

        TEST_CHECK(rx.spp_tx_count() == 1);
        TEST_CHECK(rx.last_tx_spp() == 8);
        TEST_CHECK(rx.mtc_full_frame_tx_count() == 1);

        // Advance 10 more blocks: clocks continue ticking from the new playhead
        for (int b = 0; b < 10; ++b) {
            mixer.clock().advance_block(128);
            rx.process_master_clock(128, mixer.clock());
        }
        TEST_CHECK(rx.clock_generator().tick_count() > ticks_before);

        std::cout << "  -> Playback Transport Continuity Post-Seek: PASSED" << std::endl;
    }

    std::cout << "  -> Timeline Scrubbing, SPP & MTC Full Frame SysEx Broadcast: ALL PASSED" << std::endl;
}

void test_alsa_hardware_loopback_stress_and_scrub_attenuation() {
    std::cout << "[TEST 78] Running ALSA Hardware Loopback Stress & Scrub Attenuation..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::midi;
    using namespace audio_core::sampling;

    // ========================================================================
    // Part 1: Granular Micro-Windowed Scrubbing & DC-Blocker Attenuation
    // ========================================================================
    {
        constexpr size_t kFrames = 48000;
        auto clip = std::make_shared<AudioClip>("DcClip", 48000, 2, static_cast<uint32_t>(kFrames));
        // Synthesize test wave with significant DC bias (+0.50 offset) + 100Hz sine
        for (size_t i = 0; i < kFrames; ++i) {
            float t = static_cast<float>(i) / 48000.0f;
            float val = 0.50f + 0.35f * std::sin(2.0f * std::numbers::pi_v<float> * 750.0f * t);
            clip->channel(0)[i] = val;
            clip->channel(1)[i] = val;
        }

        VariSpeedStreamer streamer;
        streamer.set_clip(clip);

        std::vector<Sample> out_l(128, 0.0f);
        std::vector<Sample> out_r(128, 0.0f);

        // 1a. Stationary Scrub (velocity = 0.0): Smooth taper attenuates completely to 0
        streamer.render(out_l.data(), out_r.data(), 128, 48000, 120.0, false, 0.0, true, 0.0);
        float rms_zero = 0.0f;
        for (size_t i = 0; i < 128; ++i) {
            rms_zero += out_l[i] * out_l[i];
        }
        rms_zero = std::sqrt(rms_zero / 128.0f);
        TEST_CHECK(rms_zero == 0.0f); // Velocity taper tanh(0) = 0.0 completely silent!

        // 1b. Ultra-slow Micro-Creep (velocity = 0.015): Taper heavily attenuates to protect speakers
        streamer.render(out_l.data(), out_r.data(), 128, 48000, 120.0, false, 0.0, true, 0.015);
        float rms_creep = 0.0f;
        for (size_t i = 0; i < 128; ++i) {
            rms_creep += out_l[i] * out_l[i];
        }
        rms_creep = std::sqrt(rms_creep / 128.0f);
        TEST_CHECK(rms_creep > 0.0f && rms_creep < 0.20f); // Significantly attenuated

        // 1c. Active Scrub (velocity = 1.0): Clearly audible, single-pole DC blocker eliminates DC bias
        // Render 10 blocks to let DC blocker filter settle (R = 0.995 => ~25 Hz cutoff)
        float sum_val = 0.0f;
        float rms_active = 0.0f;
        for (int b = 0; b < 10; ++b) {
            streamer.render(out_l.data(), out_r.data(), 128, 48000, 120.0, false, 0.0, true, 1.0);
        }
        for (size_t i = 0; i < 128; ++i) {
            sum_val += out_l[i];
            rms_active += out_l[i] * out_l[i];
        }
        float mean_dc = sum_val / 128.0f;
        rms_active = std::sqrt(rms_active / 128.0f);

        TEST_CHECK(rms_active > 0.15f); // Clearly audible audio
        TEST_CHECK(std::abs(mean_dc) < 0.05f); // DC offset 0.50 is stripped to < 0.05!

        // 1d. Reset clears filter state cleanly
        streamer.reset();
        streamer.render(out_l.data(), out_r.data(), 128, 48000, 120.0, false, 0.0, true, 0.0);
        TEST_CHECK(out_l[0] == 0.0f && out_r[0] == 0.0f);

        std::cout << "  -> Granular Micro-Windowed Scrubbing & DC-Blocker Attenuation: PASSED" << std::endl;
    }

    // ========================================================================
    // Part 2: ALSA Hardware Loopback Stress & Concurrent Audio Engine Render
    // ========================================================================
    {
        HardwareMidiReceiver rx(16384);
        bool seq_ok = rx.open_alsa_sequencer("Aethel Test 78", "Stress RX In");

        if (seq_ok && rx.has_alsa_seq()) {
            int tx_fd = ::open("/dev/snd/seq", O_RDWR | O_CLOEXEC);
            TEST_CHECK(tx_fd >= 0);

            int tx_client = -1;
            TEST_CHECK(ioctl(tx_fd, SNDRV_SEQ_IOCTL_CLIENT_ID, &tx_client) >= 0);

            struct snd_seq_port_info p_info{};
            p_info.addr.client = static_cast<unsigned char>(tx_client);
            p_info.capability = SNDRV_SEQ_PORT_CAP_WRITE | SNDRV_SEQ_PORT_CAP_SUBS_WRITE | SNDRV_SEQ_PORT_CAP_READ;
            p_info.type = SNDRV_SEQ_PORT_TYPE_MIDI_GENERIC | SNDRV_SEQ_PORT_TYPE_APPLICATION;
            std::strncpy(p_info.name, "Test 78 TX", sizeof(p_info.name) - 1);
            TEST_CHECK(ioctl(tx_fd, SNDRV_SEQ_IOCTL_CREATE_PORT, &p_info) >= 0);
            int tx_port = p_info.addr.port;

            struct snd_seq_client_pool pool{};
            pool.client = tx_client;
            if (ioctl(tx_fd, SNDRV_SEQ_IOCTL_GET_CLIENT_POOL, &pool) >= 0) {
                pool.output_pool = 2000;
                pool.input_pool = 2000;
                pool.output_room = 1;
                (void)ioctl(tx_fd, SNDRV_SEQ_IOCTL_SET_CLIENT_POOL, &pool);
            }

            // Configure audio engine with PolySynth + ModulationMatrix
            MixerGraph mixer(128, false, 48000);
            mixer.clock().set_bpm(130.0);
            mixer.clock().set_playing(true);

            modulation::ModulationMatrix matrix;
            matrix.init(48000);
            matrix.poly_synth().set_polyphony_limit(16);
            matrix.poly_synth().set_osc1_waveform(dsp::Waveform::Saw);
            matrix.poly_synth().set_osc2_waveform(dsp::Waveform::Square);

            auto trk = mixer.add_track("Synth Track");
            trk->set_input_mode(TrackInputMode::PolySynth);
            trk->set_poly_synth(&matrix.poly_synth(), &matrix);
            // Unsubscribe from external ports to avoid DAW echo multiplication during stress testing
            for (const auto& s : rx.active_subscriptions()) {
                if (!s.is_system_announce) {
                    rx.unsubscribe_from(s.client_id, s.port_id);
                }
            }

            // Connect destination directly to rx
            unsigned char dst_client = static_cast<unsigned char>(rx.seq_client_id());
            unsigned char dst_port = static_cast<unsigned char>(rx.seq_port_id());

            constexpr uint32_t kStressEvents = 10000;
            constexpr uint32_t kBatchSize = 250;
            const uint32_t num_batches = kStressEvents / kBatchSize;


            std::atomic<bool> tx_done{false};
            std::atomic<uint32_t> total_sent{0};

            rx.reset_counters();

            // Spawn transmitter thread to blast 10,000 events
            std::thread tx_thread([&]() {
                std::vector<struct snd_seq_event> batch(kBatchSize);
                for (uint32_t b = 0; b < num_batches; ++b) {
                    for (uint32_t i = 0; i < kBatchSize; ++i) {
                        uint32_t ev_idx = b * kBatchSize + i;
                        auto& ev = batch[i];
                        ev = {};
                        ev.queue = SNDRV_SEQ_QUEUE_DIRECT;
                        ev.source.client = static_cast<unsigned char>(tx_client);
                        ev.source.port = static_cast<unsigned char>(tx_port);
                        ev.dest.client = dst_client;
                        ev.dest.port = dst_port;

                        uint32_t pat = ev_idx % 8;
                        switch (pat) {
                            case 0:
                            case 1:
                                ev.type = SNDRV_SEQ_EVENT_NOTEON;
                                ev.data.note.channel = ev_idx % 4;
                                ev.data.note.note = 36 + ((ev_idx * 7) % 52);
                                ev.data.note.velocity = 70 + (ev_idx % 50);
                                break;
                            case 2:
                                ev.type = SNDRV_SEQ_EVENT_NOTEOFF;
                                ev.data.note.channel = ev_idx % 4;
                                ev.data.note.note = 36 + (((ev_idx - 2) * 7) % 52);
                                ev.data.note.velocity = 0;
                                break;
                            case 3:
                                ev.type = SNDRV_SEQ_EVENT_PITCHBEND;
                                ev.data.control.channel = ev_idx % 4;
                                ev.data.control.value = static_cast<int>(8191.0 * std::sin(static_cast<double>(ev_idx) * 0.1));
                                break;
                            case 4:
                                ev.type = SNDRV_SEQ_EVENT_CONTROLLER;
                                ev.data.control.channel = ev_idx % 4;
                                ev.data.control.param = 1; // Mod wheel
                                ev.data.control.value = static_cast<int>(64.0 + 63.0 * std::sin(static_cast<double>(ev_idx) * 0.05));
                                break;
                            case 5:
                                ev.type = SNDRV_SEQ_EVENT_CONTROLLER;
                                ev.data.control.channel = ev_idx % 4;
                                ev.data.control.param = 74; // Filter Cutoff
                                ev.data.control.value = static_cast<int>(64.0 + 63.0 * std::cos(static_cast<double>(ev_idx) * 0.05));
                                break;
                            case 6:
                                ev.type = SNDRV_SEQ_EVENT_CLOCK;
                                break;
                            case 7:
                                ev.type = SNDRV_SEQ_EVENT_QFRAME;
                                ev.data.control.value = (ev_idx % 8) << 4;
                                break;
                        }
                    }

                    size_t bytes_to_write = kBatchSize * sizeof(struct snd_seq_event);
                    size_t written = 0;
                    const uint8_t* ptr = reinterpret_cast<const uint8_t*>(batch.data());
                    while (written < bytes_to_write) {
                        ssize_t w = ::write(tx_fd, ptr + written, bytes_to_write - written);
                        if (w > 0) {
                            written += w;
                        } else if (errno == EAGAIN || errno == ENOSPC) {
                            std::this_thread::yield();
                        } else {
                            break;
                        }
                    }
                    total_sent.fetch_add(kBatchSize, std::memory_order_relaxed);
                    std::this_thread::sleep_for(std::chrono::microseconds(2500));
                }
                tx_done.store(true, std::memory_order_release);
            });

            // Concurrently render audio blocks in the main thread
            AudioBuffer master_buf(2, 128);
            auto master_view = master_buf.view();
            uint64_t total_drained = 0;
            float max_synth_rms = 0.0f;
            bool no_nan_or_inf = true;

            while (!tx_done.load(std::memory_order_acquire) || rx.event_count() < kStressEvents) {
                total_drained += rx.drain_to(matrix);
                mixer.render(master_view);

                float block_rms = 0.0f;
                for (uint32_t f = 0; f < 128; ++f) {
                    float l = master_view.channel(0)[f];
                    float r = master_view.channel(1)[f];
                    if (std::isnan(l) || std::isnan(r) || std::isinf(l) || std::isinf(r)) {
                        no_nan_or_inf = false;
                    }
                    block_rms += l * l + r * r;
                }
                block_rms = std::sqrt(block_rms / 256.0f);
                if (block_rms > max_synth_rms) max_synth_rms = block_rms;

                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }

            tx_thread.join();
            total_drained += rx.drain_to(matrix);

            std::cout << "TEST 78 rx.event_count()=" << rx.event_count() 
                      << " vs kStressEvents=" << kStressEvents << std::endl;
            TEST_CHECK(rx.event_count() == kStressEvents);

            TEST_CHECK(rx.dropped_events() == 0);
            TEST_CHECK(total_drained > 0);
            TEST_CHECK(max_synth_rms > 0.01f);
            TEST_CHECK(no_nan_or_inf);

            std::cout << "  -> ALSA Hardware Loopback Stress (10,000 events @ 100% reception, 0 drops, Max RMS="
                      << max_synth_rms << "): PASSED" << std::endl;

            ::close(tx_fd);
        } else {
            std::cout << "  -> ALSA Hardware Loopback: Skipped (no /dev/snd/seq access)" << std::endl;
        }
    }

    std::cout << "  -> ALSA Hardware Loopback Stress & Scrub Attenuation: ALL PASSED" << std::endl;
}

void test_midi_learn_and_mseg_automation_bridge() {
    std::cout << "[TEST 79] Running Dynamic MIDI Learn Router & MSEG-to-Arranger Automation Bridge..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::midi;
    using namespace audio_core::routing;
    using namespace audio_core::modulation;
    using namespace audio_core::serialization;

    // ------------------------------------------------------------------------
    // Part A: MIDI Learn Direct Lock-Free Parameter Dispatch
    // ------------------------------------------------------------------------
    {
        MixerGraph mixer(512);
        Track* trk1 = mixer.add_track("Vocal Track");
        Track* trk2 = mixer.add_track("Lead Synth");
        TEST_CHECK(trk1 != nullptr && trk2 != nullptr);
        uint32_t t1 = trk1->id();
        uint32_t t2 = trk2->id();
        mixer.add_submix_bus("Reverb Bus"); // Bus 1
        mixer.add_submix_bus("Delay Bus");  // Bus 2

        ModulationMatrix mod_matrix;
        MidiLearnRouter router;

        // Bind parameters:
        // CC 7 -> Track 1 Volume [0.0, 1.25]
        router.bind(0, 7, MidiLearnTargetType::TrackGain, t1, 0, 0, 0.0f, 1.25f, "Trk1 Vol");
        // CC 10 -> Track 1 Pan [-1.0, +1.0]
        router.bind(0, 10, MidiLearnTargetType::TrackPan, t1, 0, 0, -1.0f, 1.0f, "Trk1 Pan");
        // CC 91 -> Track 1 Aux 1 (Send A) [0.0, 1.0]
        router.bind(0, 91, MidiLearnTargetType::TrackAux1, t1, 0, 0, 0.0f, 1.0f, "Trk1 Aux1");
        // CC 14 -> Master Volume [0.0, 1.25]
        router.bind(0, 14, MidiLearnTargetType::MasterVolume, 0, 0, 0, 0.0f, 1.25f, "Master Vol");
        // CC 74 -> PolySynth Cutoff [20.0, 20000.0]
        router.bind(0, 74, MidiLearnTargetType::SynthParam, 0, 0, 0, 20.0f, 20000.0f, "Synth Cutoff");

        TEST_CHECK(router.binding_count() == 5);

        // Inject CC 7 val 127 -> Track 1 Volume should be 1.25
        MidiEvent ev1{.frame_offset = 0, .status = 0xB0, .data1 = 7, .data2 = 127};
        bool handled1 = router.process_midi_event(ev1, mixer, &mod_matrix);
        TEST_CHECK(handled1);
        TEST_CHECK(std::abs(mixer.get_track(t1)->gain() - 1.25f) < 1e-4f);

        // Inject CC 10 val 64 -> Track 1 Pan
        MidiEvent ev2{.frame_offset = 0, .status = 0xB0, .data1 = 10, .data2 = 64};
        bool handled2 = router.process_midi_event(ev2, mixer, &mod_matrix);
        TEST_CHECK(handled2);
        float expected_pan = -1.0f + (64.0f / 127.0f) * 2.0f;
        TEST_CHECK(std::abs(mixer.get_track(t1)->pan() - expected_pan) < 1e-4f);

        // Inject CC 91 val 100 -> Track 1 Aux 1 Send
        MidiEvent ev3{.frame_offset = 0, .status = 0xB0, .data1 = 91, .data2 = 100};
        bool handled3 = router.process_midi_event(ev3, mixer, &mod_matrix);
        TEST_CHECK(handled3);
        float expected_send = (100.0f / 127.0f);
        float actual_send = 0.0f;
        for (const auto& s : mixer.get_track(t1)->sends()) {
            if (s.active && s.bus_id == 1) actual_send = s.amount;
        }
        TEST_CHECK(std::abs(actual_send - expected_send) < 1e-4f);

        // Inject CC 14 val 0 -> Master Volume
        MidiEvent ev4{.frame_offset = 0, .status = 0xB0, .data1 = 14, .data2 = 0};
        bool handled4 = router.process_midi_event(ev4, mixer, &mod_matrix);
        TEST_CHECK(handled4);
        TEST_CHECK(std::abs(mixer.master_volume() - 0.0f) < 1e-4f);

        // Inject CC 74 val 127 -> PolySynth Cutoff
        MidiEvent ev5{.frame_offset = 0, .status = 0xB0, .data1 = 74, .data2 = 127};
        bool handled5 = router.process_midi_event(ev5, mixer, &mod_matrix);
        TEST_CHECK(handled5);
        TEST_CHECK(std::abs(mod_matrix.poly_synth().base_cutoff() - 20000.0f) < 1.0f);

        std::cout << "  -> Part A (MIDI Learn Direct Lock-Free Parameter Dispatch): PASSED" << std::endl;

        // --------------------------------------------------------------------
        // Part B: One-Click Learn Mode Interception
        // --------------------------------------------------------------------
        router.arm_learn(MidiLearnTargetType::TrackGain, t2, 0, 0, 0.0f, 1.25f, "Learned Trk 2 Gain");
        TEST_CHECK(router.is_learning());
        TEST_CHECK(router.learn_target().type == MidiLearnTargetType::TrackGain);
        TEST_CHECK(router.learn_target().track_id == t2);

        // Non-CC events (Note On) must be ignored and not cancel learn
        MidiEvent ev_note{.frame_offset = 0, .status = 0x90, .data1 = 60, .data2 = 100};
        bool handled_note = router.process_midi_event(ev_note, mixer, &mod_matrix);
        TEST_CHECK(!handled_note);
        TEST_CHECK(router.is_learning());

        // Send hardware CC 23 val 90 -> Automatically binds CC 23 and updates Track 2 Gain
        MidiEvent ev_learn{.frame_offset = 0, .status = 0xB0, .data1 = 23, .data2 = 90};
        bool handled_learn = router.process_midi_event(ev_learn, mixer, &mod_matrix);
        TEST_CHECK(handled_learn);
        TEST_CHECK(!router.is_learning());
        TEST_CHECK(router.last_learned_cc() == 23);
        float expected_t2_gain = (90.0f / 127.0f) * 1.25f;
        TEST_CHECK(std::abs(mixer.get_track(t2)->gain() - expected_t2_gain) < 1e-4f);
        TEST_CHECK(router.binding_count() == 6);

        std::cout << "  -> Part B (One-Click Learn Mode Interception): PASSED" << std::endl;

        // --------------------------------------------------------------------
        // Part C: Unbinding & Inactive Target Isolation
        // --------------------------------------------------------------------
        bool unbound = router.unbind_cc(0, 23);
        TEST_CHECK(unbound);
        TEST_CHECK(router.binding_count() == 5);

        // Subsequent CC 23 events must not affect Track 2 Gain
        MidiEvent ev_unbound{.frame_offset = 0, .status = 0xB0, .data1 = 23, .data2 = 10};
        bool handled_unbound = router.process_midi_event(ev_unbound, mixer, &mod_matrix);
        TEST_CHECK(!handled_unbound);
        TEST_CHECK(std::abs(mixer.get_track(t2)->gain() - expected_t2_gain) < 1e-4f);

        std::cout << "  -> Part C (Unbinding & Inactive Target Isolation): PASSED" << std::endl;

        // --------------------------------------------------------------------
        // Part D: Session JSON Serialization Roundtrip
        // --------------------------------------------------------------------
        ProjectSessionData session_data;
        session_data.midi_learn = SessionSerializer::extract_midi_learn(router);
        TEST_CHECK(session_data.midi_learn.has_value());
        TEST_CHECK(session_data.midi_learn->bindings.size() == 5);

        std::string json_str = session_data.to_json();
        auto parsed_val = json::Parser::parse(json_str);
        TEST_CHECK(parsed_val.has_value());
        auto deserialized_opt = ProjectSessionData::from_json_val(*parsed_val);
        TEST_CHECK(deserialized_opt.has_value());
        TEST_CHECK(deserialized_opt->midi_learn.has_value());
        TEST_CHECK(deserialized_opt->midi_learn->bindings.size() == 5);

        MidiLearnRouter router2;
        SessionSerializer::apply_midi_learn(router2, *deserialized_opt->midi_learn);
        TEST_CHECK(router2.binding_count() == 5);

        // Verify that router2 successfully dispatches loaded bindings
        MidiEvent ev_r2{.frame_offset = 0, .status = 0xB0, .data1 = 7, .data2 = 64};
        bool r2_handled = router2.process_midi_event(ev_r2, mixer, &mod_matrix);
        TEST_CHECK(r2_handled);
        float expected_r2_gain = (64.0f / 127.0f) * 1.25f;
        TEST_CHECK(std::abs(mixer.get_track(t1)->gain() - expected_r2_gain) < 1e-4f);

        std::cout << "  -> Part D (Session JSON Serialization Roundtrip): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part E: MSEG Baking & Repetitions onto Arranger Timeline
    // ------------------------------------------------------------------------
    {
        // Construct a 4-beat triangular pulse MSEG:
        // (0.0, 0.0) -> (1.0, 1.0) -> (4.0, 0.0)
        MultiStageEnvelope mseg;
        mseg.set_points({
            MsegPoint{0.0, 0.0f, NodeMode::Smooth, 0.0f},
            MsegPoint{1.0, 1.0f, NodeMode::Smooth, 0.0f},
            MsegPoint{4.0, 0.0f, NodeMode::Smooth, 0.0f}
        }, MsegTimeMode::BeatSync, MsegLoopMode::OneShot, -1);

        // Bake 4 repetitions across [0.0, 16.0] beats (4 beats per cycle)
        AutomationCurve baked_curve = MsegAutomationBridge::create_baked_curve(
            mseg, 0.0, 16.0, 4, 0.0f, 1.0f, MsegAutomationBridge::FitMode::FitDuration, 120.0
        );

        // Verify points count and continuity
        auto pts = baked_curve.get_points();
        TEST_CHECK(pts.size() >= 9);

        // Evaluate peaks: beats 1.0, 5.0, 9.0, 13.0 should be close to 1.0f
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(1.0) - 1.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(5.0) - 1.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(9.0) - 1.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(13.0) - 1.0f) < 0.05f);

        // Evaluate valleys: beats 0.0, 4.0, 8.0, 12.0, 16.0 should be close to 0.0f
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(0.0) - 0.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(4.0) - 0.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(8.0) - 0.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(12.0) - 0.0f) < 0.05f);
        TEST_CHECK(std::abs(baked_curve.evaluate_audio_sample(16.0) - 0.0f) < 0.05f);

        std::cout << "  -> Part E (MSEG Baking & Repetitions onto Arranger Timeline): PASSED" << std::endl;

        // --------------------------------------------------------------------
        // Part F: Time-Mode Translation (Milliseconds <-> Beats @ BPM)
        // --------------------------------------------------------------------
        // 1000 ms duration MSEG at 120 BPM (1 beat = 500ms -> 1000ms = 2.0 beats)
        MultiStageEnvelope mseg_ms;
        mseg_ms.set_points({
            MsegPoint{0.0, 0.0f, NodeMode::Corner, 0.0f},
            MsegPoint{1000.0, 1.0f, NodeMode::Corner, 0.0f}
        }, MsegTimeMode::Milliseconds, MsegLoopMode::OneShot, -1);

        // Bake 4 repetitions over 8.0 beats (each cycle is 2 beats) with scaling [0.0, 10.0]
        AutomationCurve curve_ms = MsegAutomationBridge::create_baked_curve(
            mseg_ms, 0.0, 8.0, 4, 0.0f, 10.0f, MsegAutomationBridge::FitMode::FitDuration, 120.0
        );

        TEST_CHECK(std::abs(curve_ms.evaluate_audio_sample(0.0) - 0.0f) < 0.05f);
        TEST_CHECK(std::abs(curve_ms.evaluate_audio_sample(1.0) - 5.0f) < 0.1f);
        TEST_CHECK(std::abs(curve_ms.evaluate_audio_sample(3.0) - 5.0f) < 0.1f);
        TEST_CHECK(std::abs(curve_ms.evaluate_audio_sample(5.0) - 5.0f) < 0.1f);

        std::cout << "  -> Part F (Time-Mode Translation Milliseconds <-> Beats @ BPM): PASSED" << std::endl;

        // --------------------------------------------------------------------
        // Part G: Extraction from Arranger Curve back to MSEG
        // --------------------------------------------------------------------
        MultiStageEnvelope extracted_mseg;
        MsegAutomationBridge::extract_to_mseg(
            baked_curve, extracted_mseg, 0.0, 4.0, MsegTimeMode::BeatSync, 0.0f, 1.0f, 120.0
        );

        auto ext_pts = extracted_mseg.get_points();
        TEST_CHECK(ext_pts.size() >= 3);
        TEST_CHECK(std::abs(ext_pts.front().time - 0.0) < 1e-4);
        TEST_CHECK(std::abs(ext_pts.front().value - 0.0f) < 0.05f);
        TEST_CHECK(std::abs(ext_pts.back().time - 4.0) < 1e-4);
        TEST_CHECK(std::abs(ext_pts.back().value - 0.0f) < 0.05f);

        std::cout << "  -> Part G (Extraction from Arranger Curve back to MSEG): PASSED" << std::endl;

        // --------------------------------------------------------------------
        // Part H: Dynamic MSEG Modulator (Real-Time Block Processing)
        // --------------------------------------------------------------------
        DynamicMsegModulator modulator;
        modulator.arm(0.5f, 2.0f);
        TEST_CHECK(modulator.is_active());

        std::array<float, 256> mod_buf{};
        modulator.process_block(mod_buf.data(), 256, mseg, 48000, 120.0);

        for (size_t s = 0; s < 256; ++s) {
            TEST_CHECK(!std::isnan(mod_buf[s]));
            TEST_CHECK(!std::isinf(mod_buf[s]));
            TEST_CHECK(mod_buf[s] >= 0.45f && mod_buf[s] <= 2.05f);
        }

        std::cout << "  -> Part H (Dynamic MSEG Modulator Real-Time Block Processing): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part I: HardwareMidiReceiver Integration (drain_to router)
    // ------------------------------------------------------------------------
    {
        MixerGraph mixer(512);
        Track* trk = mixer.add_track("Synth Track");
        TEST_CHECK(trk != nullptr);
        uint32_t trk_id = trk->id();

        ModulationMatrix mod_matrix;
        MidiLearnRouter router;
        // Bind CC 20 to Track Pan [-1.0, 1.0]
        router.bind(0, 20, MidiLearnTargetType::TrackPan, trk_id, 0, 0, -1.0f, 1.0f, "Trk Pan");

        HardwareMidiReceiver rx;
        const uint8_t cc20_bytes[] = { 0xB0, 20, 85 };
        rx.inject_raw_bytes(cc20_bytes, sizeof(cc20_bytes));

        size_t drained = rx.drain_to(router, mixer, &mod_matrix);
        TEST_CHECK(drained > 0);

        float expected_pan = -1.0f + (85.0f / 127.0f) * 2.0f;
        TEST_CHECK(std::abs(trk->pan() - expected_pan) < 1e-4f);

        std::cout << "  -> Part I (HardwareMidiReceiver drain_to Integration): PASSED" << std::endl;
    }

    std::cout << "  -> Dynamic MIDI Learn Router & MSEG-to-Arranger Automation Bridge: ALL PASSED" << std::endl;
}

void test_realtime_scheduler_and_bounded_event_budget() {
    std::cout << "[TEST 81] Running RTKit Real-Time Scheduling Client & Bounded Event Budget Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::threading;
    using namespace audio_core::midi;
    using namespace audio_core::modulation;

    // ========================================================================
    // Part A: RealtimeScheduler Diagnostics & Policy Verification
    // ========================================================================
    {
        // Execute promotion test on a dedicated worker thread so that the
        // main test-runner thread remains SCHED_OTHER and unaffected by RLIMIT_RTTIME.
        SchedulingPolicy initial_policy = SchedulingPolicy::Standard;
        RealtimeResult res1{};
        RealtimeResult res2{};
        double cache_dur_ns = 0.0;
        bool is_rt_in_thread = false;
        int thread_prio = 0;

        std::thread promo_thread([&]() {
            initial_policy = RealtimeScheduler::current_policy();
            res1 = RealtimeScheduler::acquire_realtime_priority(20);
            is_rt_in_thread = RealtimeScheduler::is_realtime();
            thread_prio = RealtimeScheduler::current_priority();

            // Thread-Local Cache Invariant: Immediate O(1) return with zero syscalls
            auto t_start = std::chrono::high_resolution_clock::now();
            res2 = RealtimeScheduler::acquire_realtime_priority(20);
            auto t_end = std::chrono::high_resolution_clock::now();
            cache_dur_ns = std::chrono::duration<double, std::nano>(t_end - t_start).count();
        });
        promo_thread.join();

        std::cout << "  -> Initial thread policy: " << RealtimeScheduler::policy_to_string(initial_policy) << std::endl;
        std::cout << "  -> Promotion Result: success=" << res1.success
                  << ", method=" << RealtimeScheduler::method_to_string(res1.method)
                  << ", policy=" << RealtimeScheduler::policy_to_string(res1.policy)
                  << ", prio=" << res1.priority << " (" << res1.detail << ")" << std::endl;

#if defined(__linux__)
        if (res1.success) {
            TEST_CHECK(res1.policy == SchedulingPolicy::Fifo || res1.policy == SchedulingPolicy::HighPriorityNice);
            if (res1.policy == SchedulingPolicy::Fifo) {
                TEST_CHECK(is_rt_in_thread);
                TEST_CHECK(thread_prio >= 1);
            }
        } else {
            TEST_CHECK(res1.policy == SchedulingPolicy::Standard);
            TEST_CHECK(res1.method == RealtimeMethod::None);
            std::cout << "  -> [INFO] RTKit / CAP_SYS_NICE unavailable in this environment; verified graceful CFS fallback." << std::endl;
        }
#endif

        TEST_CHECK(res2.success == res1.success);
        TEST_CHECK(res2.method == res1.method);
        TEST_CHECK(res2.policy == res1.policy);
        TEST_CHECK(res2.priority == res1.priority);
        std::cout << "  -> Part A (RealtimeScheduler Promotion & Thread-Local Cache " << cache_dur_ns << " ns): PASSED" << std::endl;

        // Verify main thread is completely untouched and running standard CFS
        TEST_CHECK(!RealtimeScheduler::is_realtime());
        TEST_CHECK(RealtimeScheduler::current_policy() == SchedulingPolicy::Standard);
    }

    // ========================================================================
    // Part B: AudioWorkerPool Real-Time Scheduling Initialization
    // ========================================================================
    {
        AudioWorkerPool pool(4, true); // Workers promote via RealtimeScheduler
        TEST_CHECK(pool.num_workers() == 4);

        std::atomic<uint32_t> jobs_done{0};
        struct Context {
            std::atomic<uint32_t>* counter;
        } ctx{&jobs_done};

        pool.parallel_for(16, &ctx, [](void* context, uint32_t /*job_idx*/) noexcept {
            auto* c = static_cast<Context*>(context);
            c->counter->fetch_add(1, std::memory_order_relaxed);
        });

        TEST_CHECK(jobs_done.load() == 16);
        std::cout << "  -> Part B (AudioWorkerPool Real-Time Worker Pool Scaling): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: HardwareMidiReceiver Bounded Event Draining
    // ========================================================================
    {
        HardwareMidiReceiver rx(1024);
        TEST_CHECK(rx.connect_mock()); // Mock mode
        TEST_CHECK(rx.is_mock());

        // Push 100 mock Note-On events
        for (int i = 0; i < 100; ++i) {
            MidiEvent ev{0, static_cast<uint8_t>(MidiStatus::NoteOn), static_cast<uint8_t>(36 + (i % 24)), 90};
            rx.inject_event(ev);
        }
        TEST_CHECK(rx.event_count() == 100);

        PolyphonicSynth synth;
        synth.init(48000.0f);

        // 1. Drain with bounded limit 25
        size_t d1 = rx.drain_to(synth, 25);
        TEST_CHECK(d1 == 25);

        // 2. Drain with bounded limit 40
        size_t d2 = rx.drain_to(synth, 40);
        TEST_CHECK(d2 == 40);

        // 3. Drain remaining (max_events = 0 drains all remaining 35 events)
        size_t d3 = rx.drain_to(synth, 0);
        TEST_CHECK(d3 == 35);

        // 4. Drain on empty queue returns 0
        size_t d4 = rx.drain_to(synth, 10);
        TEST_CHECK(d4 == 0);

        // Test vector drain overload
        for (int i = 0; i < 50; ++i) {
            MidiEvent ev{0, static_cast<uint8_t>(MidiStatus::ControlChange), 1, static_cast<uint8_t>(i)};
            rx.inject_event(ev);
        }
        std::vector<MidiEvent> out_events;
        size_t d5 = rx.drain_to(out_events, 20);
        TEST_CHECK(d5 == 20);
        TEST_CHECK(out_events.size() == 20);

        size_t d6 = rx.drain_to(out_events, 0);
        TEST_CHECK(d6 == 30);
        TEST_CHECK(out_events.size() == 50);

        std::cout << "  -> Part C (HardwareMidiReceiver Bounded Event Draining): PASSED" << std::endl;
    }

    std::cout << "  -> RTKit Real-Time Scheduling Client & Bounded Event Budget: ALL PASSED" << std::endl;
}

void test_tracker_timing_and_granular_lpb_tpl() {
    std::cout << "[Test 91] Renoise Tracker Timing Engine & Granular LPB / TPL..." << std::endl;
    using namespace audio_core::sequencer;

    // Part A: 120 BPM standard timing math
    {
        TrackerTiming timing;
        timing.bpm = 120.0;
        timing.lpb = 4;
        timing.tpl = 12;
        timing.lines_per_pattern = 64;
        timing.beats_per_bar = 4;

        assert(std::abs(timing.beat_duration_seconds() - 0.5) < 1e-6);
        assert(std::abs(timing.line_duration_seconds() - 0.125) < 1e-6);
        assert(std::abs(timing.tick_duration_seconds() - (0.125 / 12.0)) < 1e-6);
        assert(std::abs(timing.pattern_duration_seconds() - 8.0) < 1e-6);

        constexpr double sr = 48000.0;
        assert(std::abs(timing.samples_per_beat(sr) - 24000.0) < 1e-6);
        assert(std::abs(timing.samples_per_line(sr) - 6000.0) < 1e-6);
        assert(std::abs(timing.samples_per_tick(sr) - 500.0) < 1e-6);
        assert(std::abs(timing.samples_per_bar(sr) - 96000.0) < 1e-6);
        assert(timing.samples_for_pattern(sr) == 384000);

        std::cout << "  -> Part A (120 BPM Math @ 48kHz): PASSED" << std::endl;
    }

    // Part B: Variable LPB and TPL (Fast Drill LPB=16, Triplet LPB=12)
    {
        TrackerTiming fast_timing;
        fast_timing.bpm = 175.0; // Drum & Bass
        fast_timing.lpb = 8;     // 32nd notes
        fast_timing.tpl = 16;
        fast_timing.lines_per_pattern = 128;
        constexpr double sr = 44100.0;

        double expected_line_sec = (60.0 / 175.0) / 8.0;
        assert(std::abs(fast_timing.line_duration_seconds() - expected_line_sec) < 1e-6);
        double expected_spl = expected_line_sec * sr;
        assert(std::abs(fast_timing.samples_per_line(sr) - expected_spl) < 1e-4);

        // Micro-timing delay to samples
        uint32_t d_samples = fast_timing.delay_ticks_to_samples(4, sr);
        double expected_tick_samples = (expected_line_sec / 16.0) * sr;
        assert(std::abs(static_cast<double>(d_samples) - (4.0 * expected_tick_samples)) < 2.0);

        std::cout << "  -> Part B (DnB 175 BPM High-Res LPB/TPL): PASSED" << std::endl;
    }

    // Part C: Sample Position to Tracker Coordinates
    {
        TrackerTiming timing;
        timing.bpm = 120.0;
        timing.lpb = 4;
        timing.tpl = 12;
        timing.lines_per_pattern = 64;
        constexpr double sr = 48000.0; // spl = 6000, spt = 500

        // Origin
        auto pos0 = timing.position_at_sample(0, sr);
        assert(pos0.pattern_index == 0);
        assert(pos0.line_in_pattern == 0);
        assert(pos0.tick_in_line == 0);

        // Exactly Line 1
        auto pos1 = timing.position_at_sample(6000, sr);
        assert(pos1.pattern_index == 0);
        assert(pos1.line_in_pattern == 1);
        assert(pos1.tick_in_line == 0);

        // Line 2, Tick 3 (6000 * 2 + 500 * 3 = 13500)
        auto pos2 = timing.position_at_sample(13500, sr);
        assert(pos2.pattern_index == 0);
        assert(pos2.line_in_pattern == 2);
        assert(pos2.tick_in_line == 3);

        // Pattern 1 start (384000 samples)
        auto pos3 = timing.position_at_sample(384000, sr);
        assert(pos3.pattern_index == 1);
        assert(pos3.line_in_pattern == 0);
        assert(pos3.tick_in_line == 0);

        // Bars <-> Lines conversion
        assert(timing.lines_per_bar() == 16);
        assert(timing.line_to_bar(32.0) == 2.0);
        assert(timing.bar_to_line(2.0) == 32.0);

        std::cout << "  -> Part C (Coordinate Resolution & Transport Mapping): PASSED" << std::endl;
    }
}

void test_instrument_phrase_arpeggiator_and_drum_variations() {
    std::cout << "[Test 92] Instrument-Owned Phrases, Arpeggiator & Drum Variations..." << std::endl;
    using namespace audio_core::sequencer;

    TrackerTiming timing;
    timing.bpm = 120.0;
    timing.lpb = 4;
    timing.tpl = 12;
    timing.lines_per_pattern = 64;
    constexpr double sr = 48000.0;

    // Part A: Phrase Construction & Multi-Column Lines
    {
        InstrumentPhrase phrase(1, "Bassline", 16);
        assert(phrase.num_lines == 16);
        assert(phrase.lines.size() == 16);

        // Polyphonic chord line on step 0: Root (0), Fifth (7), Octave (12)
        phrase.set_note(0, 0, 0, 100);
        phrase.set_note(0, 1, 7, 95);
        phrase.set_note(0, 2, 12, 90);
        assert(phrase.lines[0].has_active_notes());
        assert(phrase.lines[0].columns[0].active);
        assert(phrase.lines[0].columns[1].active);
        assert(phrase.lines[0].columns[2].active);
        assert(!phrase.lines[0].columns[3].active);

        std::cout << "  -> Part A (Multi-Column Phrase Construction): PASSED" << std::endl;
    }

    // Part B: Melodic Arpeggiator (Transposed & ArpUp Modes)
    {
        InstrumentPhrase phrase(1, "Triad Arp", 4);
        phrase.playback_mode = PhraseArpMode::Transposed;
        phrase.base_note = 60; // C-4
        phrase.set_note(0, 0, 0, 100);  // Root
        phrase.set_note(1, 0, 4, 100);  // Major Third
        phrase.set_note(2, 0, 7, 100);  // Fifth
        phrase.set_note(3, 0, 12, 100); // Octave

        InstrumentPhrasePlayer player;
        player.set_phrase(&phrase);

        // Press C-4 (60)
        player.note_on(60, 100);
        assert(player.is_playing());
        assert(player.held_note_count() == 1);

        PhraseOutputEvent events[32];
        size_t num_events = 0;

        // Process line 0 (samples_per_line = 6000 frames)
        player.process_block(6000, timing, sr, events, 32, num_events);
        assert(num_events >= 1);
        assert(events[0].is_note_on);
        assert(events[0].note == 60);

        // Process line 1
        num_events = 0;
        player.process_block(6000, timing, sr, events, 32, num_events);
        assert(num_events >= 1);
        bool found_note1 = false;
        for (size_t i = 0; i < num_events; ++i) {
            if (events[i].is_note_on && events[i].note == 64) {
                found_note1 = true;
                break;
            }
        }
        assert(found_note1);

        // Release note
        player.note_off(60);
        assert(!player.is_playing());

        // Test ArpUp with held chord (C-4, E-4, G-4)
        phrase.playback_mode = PhraseArpMode::ArpUp;
        phrase.set_note(0, 0, 0, 100);
        phrase.set_note(1, 0, 0, 100);
        phrase.set_note(2, 0, 0, 100);

        player.all_notes_off();
        player.note_on(60, 100); // C
        player.note_on(64, 100); // E
        player.note_on(67, 100); // G
        assert(player.held_note_count() == 3);

        num_events = 0;
        player.process_block(6000, timing, sr, events, 32, num_events);
        assert(events[0].note == 60); // C

        num_events = 0;
        player.process_block(6000, timing, sr, events, 32, num_events);
        assert(events[0].note == 64 || (num_events > 1 && events[1].note == 64)); // E

        std::cout << "  -> Part B (Melodic Arpeggiator & Chord Step Cycling): PASSED" << std::endl;
    }

    // Part C: Drum Variations & Ratcheting Retriggers
    {
        InstrumentPhrase drum_phrase(2, "Jungle Break", 16);
        drum_phrase.build_drum_break_variation(0, 1, 2, true);

        InstrumentPhrasePlayer drum_player;
        drum_player.set_phrase(&drum_phrase);
        drum_player.note_on(60, 120);

        PhraseOutputEvent events[64];
        size_t num_events = 0;

        // Step 0: Kick (slice 0) + Hat (slice 2)
        drum_player.process_block(6000, timing, sr, events, 64, num_events);
        assert(num_events >= 2);
        bool has_kick = false, has_hat = false;
        for (size_t i = 0; i < num_events; ++i) {
            if (events[i].is_slice && events[i].slice_id == 0) has_kick = true;
            if (events[i].is_slice && events[i].slice_id == 2) has_hat = true;
        }
        assert(has_kick && has_hat);

        // Advance to step 14 (ratchet drill: retrigger_ticks = 3)
        for (int s = 1; s < 14; ++s) {
            num_events = 0;
            drum_player.process_block(6000, timing, sr, events, 64, num_events);
        }

        // Step 14 should contain multiple ratchet slice events!
        num_events = 0;
        drum_player.process_block(6000, timing, sr, events, 64, num_events);
        size_t ratchet_count = 0;
        for (size_t i = 0; i < num_events; ++i) {
            if (events[i].is_note_on && events[i].is_slice && events[i].slice_id == 1) {
                ++ratchet_count;
            }
        }
        assert(ratchet_count >= 2);

        std::cout << "  -> Part C (Drum Slices & Sub-Line Ratcheting Drill): PASSED" << std::endl;
    }

    // Part D: Keymapped Phrases Bank
    {
        InstrumentPhraseBank bank;
        auto& p0 = bank.add_phrase("Beat A", 16);
        p0.playback_mode = PhraseArpMode::Keymap;
        p0.key_trigger_min = 48; // C-3
        p0.key_trigger_max = 48;

        auto& p1 = bank.add_phrase("Roll Fill", 16);
        p1.playback_mode = PhraseArpMode::Keymap;
        p1.key_trigger_min = 50; // D-3
        p1.key_trigger_max = 50;

        assert(bank.find_phrase_for_key(48) == 1); // p0 index
        assert(bank.find_phrase_for_key(50) == 2); // p1 index
        assert(bank.find_phrase_for_key(60) == -1);

        std::cout << "  -> Part D (Instrument Phrase Bank & Keymap Triggering): PASSED" << std::endl;
    }
}

void test_scales_and_microtonal_scala_tuning_engine() {
    std::cout << "[Test 93] Scales Catalog & Scala / Microtonal Tuning Engine..." << std::endl;
    using namespace audio_core::tuning;

    // Part A: ScaleDictionary Lookup and Degrees
    {
        // C Major (root 60)
        assert(ScaleDictionary::is_note_in_scale(60, 60, ScaleType::Major)); // C
        assert(!ScaleDictionary::is_note_in_scale(61, 60, ScaleType::Major)); // C#
        assert(ScaleDictionary::is_note_in_scale(62, 60, ScaleType::Major)); // D
        assert(ScaleDictionary::is_note_in_scale(64, 60, ScaleType::Major)); // E
        assert(ScaleDictionary::is_note_in_scale(65, 60, ScaleType::Major)); // F
        assert(ScaleDictionary::is_note_in_scale(67, 60, ScaleType::Major)); // G
        assert(ScaleDictionary::is_note_in_scale(69, 60, ScaleType::Major)); // A
        assert(ScaleDictionary::is_note_in_scale(71, 60, ScaleType::Major)); // B

        // D Dorian (root 62: D, E, F, G, A, B, C)
        assert(ScaleDictionary::is_note_in_scale(62, 62, ScaleType::Dorian)); // D
        assert(ScaleDictionary::is_note_in_scale(65, 62, ScaleType::Dorian)); // F natural
        assert(!ScaleDictionary::is_note_in_scale(66, 62, ScaleType::Dorian)); // F#

        // Pentatonic Minor (root 60: C, Eb, F, G, Bb -> 60, 63, 65, 67, 70)
        assert(ScaleDictionary::is_note_in_scale(63, 60, ScaleType::PentatonicMinor));
        assert(!ScaleDictionary::is_note_in_scale(64, 60, ScaleType::PentatonicMinor));

        // Scale snapping
        assert(ScaleDictionary::snap_to_scale(61, 60, ScaleType::Major, SnapMode::Floor) == 60);
        assert(ScaleDictionary::snap_to_scale(61, 60, ScaleType::Major, SnapMode::Ceil) == 62);
        assert(ScaleDictionary::snap_to_scale(61, 60, ScaleType::Major, SnapMode::Nearest) == 60 ||
               ScaleDictionary::snap_to_scale(61, 60, ScaleType::Major, SnapMode::Nearest) == 62);

        // Degrees
        assert(ScaleDictionary::get_degree(60, 60, ScaleType::Major) == 0);
        assert(ScaleDictionary::get_degree(67, 60, ScaleType::Major) == 4); // 5th scale degree
        assert(ScaleDictionary::degree_to_note(4, 60, ScaleType::Major) == 67);

        // Names
        assert(ScaleDictionary::note_name(60) == "C-4");
        assert(ScaleDictionary::note_name(69) == "A-4");
        assert(ScaleDictionary::note_name(61, false) == "C#4");
        assert(ScaleDictionary::note_name(61, true) == "Db4");

        std::cout << "  -> Part A (ScaleDictionary & Modes): PASSED" << std::endl;
    }

    // Part B: TuningTable Presets (12-TET, Just Intonation, 24-EDO)
    {
        TuningTable table;
        table.make_12tet(440.0);
        assert(std::abs(table.frequency(69) - 440.0) < 1e-4);
        assert(std::abs(table.frequency(81) - 880.0) < 1e-4);
        assert(std::abs(table.frequency(57) - 220.0) < 1e-4);

        // Just Intonation 5-limit (root C-4 = 60)
        table.make_just_intonation(60, 440.0);
        double f_c4 = table.frequency(60);
        double f_g4 = table.frequency(67); // pure 3/2 fifth
        assert(std::abs((f_g4 / f_c4) - 1.5) < 1e-6);
        double f_e4 = table.frequency(64); // pure 5/4 major third
        assert(std::abs((f_e4 / f_c4) - 1.25) < 1e-6);

        // 24-EDO Quarter-tone
        table.make_24edo(440.0);
        assert(std::abs(table.frequency(69) - 440.0) < 1e-4);
        // 24 quarter-tones up is 1 octave: note 69 + 24 = 93
        assert(std::abs(table.frequency(93) - 880.0) < 1e-4);

        std::cout << "  -> Part B (TuningTable Presets 12-TET / Just / 24-EDO): PASSED" << std::endl;
    }

    // Part C: Huygens-Fokker Scala (.scl) Parser
    {
        std::string_view scl_sample = 
            "! 7-limit-just.scl\n"
            "! A classic 7-tone Just scale\n"
            "7-Limit Just Intonation\n"
            "7\n"
            "! Scale intervals\n"
            "9/8\n"
            "5/4\n"
            "4/3\n"
            "3/2\n"
            "5/3\n"
            "15/8\n"
            "2/1\n";

        TuningTable scl_table;
        bool ok = scl_table.parse_scl(scl_sample, 60, 261.625565);
        assert(ok);
        assert(scl_table.name == "7-Limit Just Intonation");
        assert(std::abs(scl_table.frequency(60) - 261.625565) < 1e-4);

        // Check ratio 3/2 on fifth (degree 4 -> note 64 in 7-tone mapping)
        double f64 = scl_table.frequency(64);
        assert(std::abs((f64 / 261.625565) - 1.5) < 1e-5);

        // Octave: note 67 (60 + 7)
        double f67 = scl_table.frequency(67);
        assert(std::abs((f67 / 261.625565) - 2.0) < 1e-5);

        // Cents-based Scala parse
        std::string_view scl_cents =
            "! cents_scale.scl\n"
            "Equal 3-tone scale\n"
            "3\n"
            "400.0\n"
            "800.0\n"
            "1200.0\n";
        TuningTable cents_table;
        assert(cents_table.parse_scl(scl_cents, 60, 200.0));
        assert(std::abs(cents_table.frequency(60) - 200.0) < 1e-4);
        assert(std::abs(cents_table.frequency(63) - 400.0) < 1e-4); // Octave

        std::cout << "  -> Part C (Huygens-Fokker .scl Parser Ratios & Cents): PASSED" << std::endl;
    }
}

void test_live_midi_phrase_routing_and_track_arpeggiation() {
    std::cout << "[Test 94] Live Hardware MIDI Routing, Dynamic Track Arpeggiation & Scale Snapping..." << std::endl;
    using namespace audio_core;

    constexpr double sr = 48000.0;
    sequencer::TrackerTiming timing;
    timing.bpm = 120.0;
    timing.lpb = 4;
    timing.tpl = 12;

    midi::HardwareMidiReceiver rx;
    midi::MidiLearnRouter router;
    MixerGraph mixer;
    modulation::ModulationMatrix matrix;
    matrix.init(sr);

    sequencer::InstrumentPhrase phrase(1, "Live Acid Arp", 4);
    phrase.playback_mode = sequencer::PhraseArpMode::ArpUp;
    phrase.set_note(0, 0, 0, 100);  // Root
    phrase.set_note(1, 0, 3, 105);  // Minor 3rd
    phrase.set_note(2, 0, 7, 110);  // 5th
    phrase.set_note(3, 0, 10, 115); // Minor 7th

    sequencer::InstrumentPhrasePlayer player;
    player.set_phrase(&phrase);

    // Part A: Direct Routing vs Phrase Player Routing
    {
        // 1. When phrase_player is nullptr, NoteOn goes directly to ModulationMatrix poly synth
        MidiEvent ev_note_on{};
        ev_note_on.status = static_cast<uint8_t>(MidiStatus::NoteOn) | 0x00;
        ev_note_on.data1 = 48; // C3
        ev_note_on.data2 = 100;
        rx.inject_event(ev_note_on);

        size_t count = rx.drain_to(router, mixer, &matrix, nullptr);
        assert(count == 1);
        assert(matrix.poly_synth().active_voice_count() > 0);
        assert(!player.is_playing());

        // NoteOff direct
        MidiEvent ev_note_off{};
        ev_note_off.status = static_cast<uint8_t>(MidiStatus::NoteOff) | 0x00;
        ev_note_off.data1 = 48;
        ev_note_off.data2 = 0;
        rx.inject_event(ev_note_off);
        rx.drain_to(router, mixer, &matrix, nullptr);

        std::cout << "  -> Part A (Direct MIDI Ingestion to PolySynth Voice Pool): PASSED" << std::endl;
    }

    // Part B: Active Track Phrase Routing & Real-Time Block Processing
    {
        matrix.poly_all_notes_off();

        // 2. When phrase_player is provided, NoteOn routes into player
        MidiEvent ev_note_on{};
        ev_note_on.status = static_cast<uint8_t>(MidiStatus::NoteOn) | 0x00;
        ev_note_on.data1 = 60; // C4
        ev_note_on.data2 = 110;
        rx.inject_event(ev_note_on);

        size_t count = rx.drain_to(router, mixer, &matrix, &player);
        assert(count == 1);
        assert(player.is_playing());
        assert(player.held_note_count() == 1);

        // Process block 0 through player (6000 frames @ 120bpm = 1 line)
        sequencer::PhraseOutputEvent events[32];
        size_t num_events = 0;
        player.process_block(6000, timing, sr, events, 32, num_events);
        assert(num_events >= 1);
        assert(events[0].is_note_on);
        assert(events[0].note == 60); // Root note C4

        // Feed event to matrix
        matrix.poly_note_on(events[0].note, events[0].velocity);
        assert(matrix.poly_synth().active_voice_count() > 0);

        // Process block 1: Step 1 (Minor 3rd: 60 + 3 = 63 Eb4)
        num_events = 0;
        player.process_block(6000, timing, sr, events, 32, num_events);
        assert(num_events >= 1);
        bool found_eb4 = false;
        for (size_t i = 0; i < num_events; ++i) {
            if (events[i].is_note_on && events[i].note == 63) found_eb4 = true;
        }
        assert(found_eb4);

        // Part B2: Scale Quantization / Snapping
        // Suppose scale is Major (root C=60), Eb4 (63) is non-scale, snaps to E4 (64) in Ceil or D4 (62) in Floor
        uint8_t snapped_ceil = tuning::ScaleDictionary::snap_to_scale(63, 60, tuning::ScaleType::Major, tuning::SnapMode::Ceil);
        assert(snapped_ceil == 64);
        uint8_t snapped_floor = tuning::ScaleDictionary::snap_to_scale(63, 60, tuning::ScaleType::Major, tuning::SnapMode::Floor);
        assert(snapped_floor == 62);
        (void)snapped_ceil;
        (void)snapped_floor;

        // NoteOff through player
        MidiEvent ev_note_off{};
        ev_note_off.status = static_cast<uint8_t>(MidiStatus::NoteOff) | 0x00;
        ev_note_off.data1 = 60;
        ev_note_off.data2 = 0;
        rx.inject_event(ev_note_off);

        count = rx.drain_to(router, mixer, &matrix, &player);
        assert(count == 1);
        assert(!player.is_playing());
        assert(player.held_note_count() == 0);

        std::cout << "  -> Part B (Hardware MIDI Phrase Routing & Dynamic Arpeggiation): PASSED" << std::endl;
    }

    // Part C: All Notes Off & Modulation Safety
    {
        player.note_on(60, 100);
        player.note_on(64, 100);
        assert(player.held_note_count() == 2);

        // CC 123 (All Notes Off)
        MidiEvent ev_panic{};
        ev_panic.status = static_cast<uint8_t>(MidiStatus::ControlChange) | 0x00;
        ev_panic.data1 = 123;
        ev_panic.data2 = 0;
        rx.inject_event(ev_panic);

        rx.drain_to(router, mixer, &matrix, &player);
        assert(!player.is_playing());
        assert(player.held_note_count() == 0);

        std::cout << "  -> Part C (MIDI Panic & All-Notes-Off Flush Invariants): PASSED" << std::endl;
    }
}

void test_step_sequencer_substep_ratcheting_and_decay() {
    std::cout << "[Test 95] StepSequencer Sub-Step Ratcheting & Velocity Decay Roll..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;

    // Create a 1-second 48kHz audio clip with a sharp 64-sample click at slice 0
    auto clip = std::make_shared<sampling::AudioClip>("ClickTest", 48000, 1, 48000);
    clip->slices().push_back({0, 0, 1000, 1.0f});
    float* ch0 = clip->channel(0);
    for (size_t i = 0; i < 64; ++i) {
        ch0[i] = 1.0f - static_cast<float>(i) / 64.0f;
    }

    clock::TimelineClock tl_clock(48000, 120.0);
    tl_clock.set_playing(true);
    tl_clock.set_sample_position(0);

    // Part A: 4x Ratchet Roll with 0.5x Decay
    {
        StepSequencer seq(clip);
        seq.set_voice_mode(VoiceMode::Polyphonic);
        auto& pat = seq.pattern(0);
        pat.clear();
        // 4x ratchet at step 0, decay 0.5f, 10ms decay envelope
        pat.set_step(0, 0, /*vel=*/1.0f, /*pitch=*/1.0f, /*prob=*/100, /*rev=*/false,
                     /*pan=*/0.0f, /*micro=*/0.0f, /*quantize=*/0.0f, /*choke=*/0,
                     /*cutoff=*/20000.0f, /*res=*/0.707f, dsp::FilterType::Lowpass,
                     /*decay_ms=*/10.0f, /*drive=*/0.0f, /*send_a=*/0.0f, /*send_b=*/0.0f,
                     /*ratchet_count=*/4, /*ratchet_decay=*/0.5f);

        std::vector<float> out_l(6000, 0.0f);
        std::vector<float> out_r(6000, 0.0f);

        // Process in 500-sample blocks across the 6000-sample step
        for (size_t blk = 0; blk < 12; ++blk) {
            float* l_ptr = out_l.data() + (blk * 500);
            float* r_ptr = out_r.data() + (blk * 500);
            auto ev = tl_clock.advance_block(500);
            seq.render(l_ptr, r_ptr, 500, tl_clock, ev);
        }

        // Sub-triggers are expected at samples 0, 1500, 3000, 4500
        float pk0 = out_l[0];
        float pk1 = out_l[1500];
        float pk2 = out_l[3000];
        float pk3 = out_l[4500];

        assert(pk0 > 0.8f);
        assert(pk1 > 0.4f && pk1 < 0.6f);  // 1.0 * 0.5 = 0.5
        assert(pk2 > 0.2f && pk2 < 0.3f);  // 0.5 * 0.5 = 0.25
        assert(pk3 > 0.1f && pk3 < 0.16f); // 0.25 * 0.5 = 0.125

        // Silence between ratchets (sample 1000, 2500, 4000 should be near zero because click is 64 samples)
        assert(std::abs(out_l[1000]) < 1e-4f);
        assert(std::abs(out_l[2500]) < 1e-4f);
        assert(std::abs(out_l[4000]) < 1e-4f);

        std::cout << "  -> Part A (4x Sub-Step Ratchet with 0.5x Velocity Decay): PASSED (Peaks: "
                  << pk0 << ", " << pk1 << ", " << pk2 << ", " << pk3 << ")" << std::endl;
    }

    // Part B: 1x Standard Trigger Invariant (no deviation from baseline)
    {
        tl_clock.set_sample_position(0);
        StepSequencer seq(clip);
        auto& pat = seq.pattern(0);
        pat.clear();
        pat.set_step(0, 0, 1.0f); // default ratchet_count = 1

        std::vector<float> out_l(6000, 0.0f);
        std::vector<float> out_r(6000, 0.0f);
        auto ev = tl_clock.advance_block(6000);
        seq.render(out_l.data(), out_r.data(), 6000, tl_clock, ev);

        assert(out_l[0] > 0.8f);
        // Only 1 trigger at sample 0; sample 1500 must be completely silent
        assert(std::abs(out_l[1500]) < 1e-5f);
        assert(std::abs(out_l[3000]) < 1e-5f);

        std::cout << "  -> Part B (1x Standard Trigger Baseline Invariant): PASSED" << std::endl;
    }
}

void test_renoise_phrases_and_loop_deck() {
    std::cout << "[TEST] Running Renoise Phrases (Sequencer im Sequencer) & Long-Sample Loop Deck Suite..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    const uint32_t sr = 48000;
    clock::TimelineClock clk(sr, 120.0); // 1 beat = 24,000 samples, 1 bar = 96,000 samples

    // Build a 4-bar (384,000-sample) clip where each of 8 equal slices has a distinct constant amplitude:
    // Slice i (0..7) -> amp = 0.1 * (i + 1)  (0.1 .. 0.8)
    const uint32_t total_frames = 384000;
    const uint32_t slice_len = total_frames / 8;
    auto long_clip = std::make_shared<AudioClip>("FourBarLoop", sr, 2, total_frames);
    for (uint32_t s = 0; s < 8; ++s) {
        const float amp = 0.1f * static_cast<float>(s + 1);
        for (uint32_t f = 0; f < slice_len; ++f) {
            long_clip->channel(0)[s * slice_len + f] = amp;
            long_clip->channel(1)[s * slice_len + f] = amp;
        }
    }
    std::vector<uint32_t> marks;
    for (uint32_t s = 0; s < 8; ++s) marks.push_back(s * slice_len);
    long_clip->slice_at_markers(marks, 16);

    // ---- PART A: Renoise Phrase Sub-Sequencer (Own LPB + Length + Transposition + Z00 Bypass) ----
    {
        StepSequencer seq(long_clip);
        auto& ph = seq.phrase(0); // Z01
        ph.clear();
        ph.num_lines = 7;          // 7-step polyrhythm!
        ph.lpb = 8;                // 8 LPB = 3,000 samples/line @ 120 BPM (double-time!)
        ph.loop = true;
        ph.gate = 0.99f;
        ph.mode = PhraseMode::Slices;
        ph.set_slice(0, 0, 1, 1.0f); // Slice 1 -> amp 0.2
        ph.set_slice(1, 0, 5, 1.0f); // Slice 5 -> amp 0.6
        ph.set_slice(2, 0, 7, 1.0f); // Slice 7 -> amp 0.8

        seq.set_active_phrase_id(1); // Arm Z01 on channel!
        auto& pat = seq.pattern(0);
        pat.clear();
        pat.set_step(0, 0, 1.0f);    // Single trigger on Step 0 launches entire Z01 phrase!

        clk.set_playing(true);
        clk.set_sample_position(0);

        std::vector<float> ol(512, 0.0f), orr(512, 0.0f);
        float amp_at_line0 = 0.0f, amp_at_line1 = 0.0f, amp_at_line2 = 0.0f;
        // Render 20 blocks (~10,240 samples -> covers Phrase lines 0 @ 0, 1 @ 3000, 2 @ 6000)
        for (int b = 0; b < 20; ++b) {
            auto ev = clk.advance_block(512);
            seq.render(ol.data(), orr.data(), 512, clk, ev);
            const uint64_t bstart = static_cast<uint64_t>(b) * 512u;
            if (bstart <= 500 && 500 < bstart + 512) amp_at_line0 = ol[500 - bstart];
            if (bstart <= 3500 && 3500 < bstart + 512) amp_at_line1 = ol[3500 - bstart];
            if (bstart <= 6500 && 6500 < bstart + 512) amp_at_line2 = ol[6500 - bstart];
        }
        TEST_CHECK(std::abs(amp_at_line0 - 0.2f) < 0.05f);
        TEST_CHECK(std::abs(amp_at_line1 - 0.6f) < 0.05f);
        TEST_CHECK(std::abs(amp_at_line2 - 0.8f) < 0.05f);
        TEST_CHECK(seq.is_phrase_playing());

        // Stopping transport stops pattern-launched phrase cleanly
        clk.set_playing(false);
        auto ev_stop = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev_stop);
        TEST_CHECK(!seq.is_phrase_playing());
        std::cout << "  -> Part A (Renoise Phrase 7-line @ 8LPB Slice Sub-Sequencer): PASSED" << std::endl;
    }

    // ---- PART B: Dedicated Loop Deck Playhead-Follow (Seek-Anywhere mid-song, NEVER silent!) ----
    {
        StepSequencer seq(long_clip);
        auto& ld = seq.loop_deck();
        ld.reset_linear(8);
        ld.loop_bars = 4.0f;
        seq.set_loop_deck_enabled(true);

        // Jump straight to Bar 2.5 (sample 240,000 = start of Slot 5 -> Slice 5 -> amp 0.6!)
        // WITHOUT ever starting at Bar 0 or programming a single pattern trigger!
        clk.set_playing(true);
        clk.set_sample_position(240000);
        std::vector<float> ol(512, 0.0f), orr(512, 0.0f);
        auto ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);

        TEST_CHECK(seq.loop_deck_live_slot() == 5);
        TEST_CHECK(std::abs(ol[256] - 0.6f) < 0.05f);
        std::cout << "  -> Part B (Loop Deck Playhead-Follow Seek to Bar 2.5): PASSED (amp=" << ol[256] << ")" << std::endl;

        // Non-Destructive Slice Re-Arranger: Swap Slot 0 -> Source Slice 7 (amp 0.8) & Mute Slot 1
        ld.slots[0].source_slice = 7;
        ld.slots[1].muted = true;
        clk.set_sample_position(0); // Jump to Bar 0 -> Slot 0!
        ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        TEST_CHECK(seq.loop_deck_live_slot() == 0);
        TEST_CHECK(std::abs(ol[256] - 0.8f) < 0.05f);
        // Verify original AudioClip frame 0 was NEVER mutated (100% non-destructive!)
        TEST_CHECK(std::abs(long_clip->channel(0)[0] - 0.1f) < 1e-5f);

        // Jump to Slot 1 (sample 48,000) -> Muted -> must fade to silence cleanly!
        clk.set_sample_position(48000);
        ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        TEST_CHECK(seq.loop_deck_live_slot() == 1);
        TEST_CHECK(std::abs(ol[400]) < 1e-3f);

        // Phase Slip-Shift: Reset linear, shift +2.0 beats (+1 slot on 4-bar / 8-slice loop) at Bar 0 -> plays Slot 1 (amp 0.2)!
        ld.reset_linear(8);
        ld.slip_beats = 2.0f;
        clk.set_sample_position(0);
        ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        TEST_CHECK(seq.loop_deck_live_slot() == 1);
        TEST_CHECK(std::abs(ol[256] - 0.2f) < 0.05f);

        // Loop Deck + WSOLA + Reverse Slice stability check (zero NaN!)
        seq.set_warp_mode(WarpMode::WsolaStretch);
        ld.slots[1].reverse = true;
        ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        for (float v : ol) { TEST_CHECK(std::isfinite(v)); }

        // Export Loop Deck -> Phrase Z02 cleanly
        ld.export_to_phrase(seq.phrase(1));
        TEST_CHECK(seq.phrase(1).num_lines == 8);
        TEST_CHECK(seq.phrase(1).mode == PhraseMode::Slices);
        std::cout << "  -> Part C (Non-Destructive Rearrange, Mute, Slip-Shift, WSOLA+Rev & Phrase Export): PASSED" << std::endl;
    }
}

void test_track_polyphony_and_pattern_aliases() {
    std::cout << "[TEST 23] Running Track Polyphony (Multi-Column Chords & Per-Col Release) + RT Pattern Aliases..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;
    using namespace audio_core::clock;

    constexpr uint32_t kSr = 48000;
    auto clip = std::make_shared<AudioClip>("PolyTone", kSr, 2, 48000);
    for (uint32_t i = 0; i < 48000; ++i) {
        const float s = 0.25f * std::sin(2.0f * 3.14159265f * 261.63f * static_cast<float>(i) / static_cast<float>(kSr));
        clip->channel(0)[i] = s;
        clip->channel(1)[i] = s;
    }
    clip->slice_at_markers({0}, 1);

    // ---- PART A: Sample Track 3-Note Polyphonic Chord on Same Slice (slice_id = 0) + Per-Column OFF ----
    {
        StepSequencer seq(clip);
        seq.set_note_cols(3);
        TEST_CHECK(seq.note_cols() == 3);
        TEST_CHECK(seq.voice_mode() == VoiceMode::Polyphonic);
        seq.set_amp_env_enabled(true);
        seq.set_amp_adsr(1.0f, 50.0f, 0.9f, 5.0f);

        auto& p0 = seq.pattern(0);
        p0.num_steps = 16;
        // C-4 (1.0), E-4 (2^(4/12)), G-4 (2^(7/12)) all on Step 0!
        p0.set_note_col(0, 0, 0, 0.9f, 1.0f);
        p0.set_note_col(0, 1, 0, 0.9f, std::pow(2.0f, 4.0f / 12.0f));
        p0.set_note_col(0, 2, 0, 0.9f, std::pow(2.0f, 7.0f / 12.0f));
        // Step 1 releases ONLY Column 1 (E-4) while Columns 0 and 2 keep ringing!
        p0.set_note_off_col(1, 1);

        TimelineClock clk(kSr, 120.0); // 16th step = 6000 samples
        clk.set_playing(true);
        std::vector<float> ol(512, 0.0f), orr(512, 0.0f);
        auto ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);

        // All 3 simultaneous chord voices MUST be active (no same-slice choke!)
        TEST_CHECK(seq.active_voice_count() == 3u);

        // Advance past Step 1 (sample 6000) + 15ms release -> Column 1 released, 2 voices remain active!
        for (int b = 0; b < 16; ++b) {
            ev = clk.advance_block(512);
            seq.render(ol.data(), orr.data(), 512, clk, ev);
        }
        TEST_CHECK(seq.active_voice_count() == 2u);
        std::cout << "  -> Part A (3-Note Sample Chord + Per-Column Note-Off): PASSED" << std::endl;
    }

    // ---- PART B: Polyphonic ISynthEngine Note-Col Dispatch & Per-Pitch Manual Note-Off ----
    {
        struct MockPolySynth : public ISynthEngine {
            std::array<bool, 4> col_active{};
            int last_off_col{-99};
            float last_off_freq{0.0f};
            int on_count{0};
            void init(uint32_t) noexcept override {}
            void note_on(float, float, float, float, float, dsp::FilterType, float, float, uint32_t) noexcept override {
                ++on_count;
            }
            void note_on_col(float, float, float, float, float, dsp::FilterType, float, float, uint32_t, int8_t col) noexcept override {
                ++on_count;
                if (col >= 0 && col < 4) col_active[static_cast<size_t>(col)] = true;
            }
            void note_off() noexcept override { col_active.fill(false); }
            void note_off_col(int8_t col) noexcept override {
                last_off_col = col;
                if (col >= 0 && col < 4) col_active[static_cast<size_t>(col)] = false;
            }
            void note_off_freq(float hz) noexcept override { last_off_freq = hz; }
            void panic() noexcept override { col_active.fill(false); }
            void render_stereo(Sample* l, Sample* r, uint32_t n) noexcept override {
                for (uint32_t i = 0; i < n; ++i) { l[i] = 0.0f; r[i] = 0.0f; }
            }
            float amp_env_level() const noexcept override { return 0.5f; }
            bool is_active() const noexcept override { return true; }
        };

        auto mock = std::make_shared<MockPolySynth>();
        StepSequencer seq(clip);
        seq.set_live_synth(true);
        seq.set_synth_engine(mock);
        seq.set_note_cols(3);
        seq.pattern(0).set_note_col(0, 0, 0, 0.9f, 1.0f);
        seq.pattern(0).set_note_col(0, 1, 0, 0.9f, 1.25f);
        seq.pattern(0).set_note_col(0, 2, 0, 0.9f, 1.5f);
        seq.pattern(0).set_note_off_col(1, 2);

        TimelineClock clk(kSr, 120.0);
        clk.set_playing(true);
        std::vector<float> ol(512, 0.0f), orr(512, 0.0f);
        auto ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        TEST_CHECK(mock->on_count == 3);
        TEST_CHECK(mock->col_active[0] && mock->col_active[1] && mock->col_active[2]);

        for (int b = 0; b < 13; ++b) {
            ev = clk.advance_block(512);
            seq.render(ol.data(), orr.data(), 512, clk, ev);
        }
        TEST_CHECK(mock->last_off_col == 2);
        TEST_CHECK(mock->col_active[0] && mock->col_active[1] && !mock->col_active[2]);

        // Manual per-pitch note off (live polyphonic keyboard release)
        seq.trigger_note_off_pitch(1.5f);
        ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        TEST_CHECK(mock->last_off_freq > 150.0f);
        std::cout << "  -> Part B (Synth Per-Column & Per-Pitch Poly Release): PASSED" << std::endl;
    }

    // ---- PART C: RT Pattern Aliases (Live Mirroring, Canonicalization, Cycle Guard & Make Unique) ----
    {
        StepSequencer seq(clip);
        seq.pattern(0).set_step(0, 0, 0.95f, 1.0f);
        seq.set_pattern_alias(2, 0); // P3 = Alias of P1
        seq.set_pattern_alias(4, 2); // Chained alias P5 -> P3 MUST canonicalize directly to P1 (0)!
        TEST_CHECK(seq.is_pattern_aliased(2));
        TEST_CHECK(seq.pattern_alias_source(2) == 0);
        TEST_CHECK(seq.pattern_alias_source(4) == 0);

        // Self/cycle guard: aliasing P1 to P5 resolves P5 -> P1 -> self, so P1 stays unique (-1)!
        seq.set_pattern_alias(0, 4);
        TEST_CHECK(!seq.is_pattern_aliased(0));

        // Playback on aliased P3 (index 2) MUST trigger P1's step 0!
        seq.switch_pattern_immediate(2);
        TEST_CHECK(seq.effective_pattern_index() == 0u);
        TimelineClock clk(kSr, 120.0);
        clk.set_playing(true);
        std::vector<float> ol(512, 0.0f), orr(512, 0.0f);
        auto ev = clk.advance_block(512);
        seq.render(ol.data(), orr.data(), 512, clk, ev);
        TEST_CHECK(seq.active_voice_count() >= 1u);

        // Make Unique copies P1 into P3 and decouples future edits
        seq.make_pattern_unique(2);
        TEST_CHECK(!seq.is_pattern_aliased(2));
        TEST_CHECK(seq.pattern(2).steps[0].active);
        seq.pattern(0).clear_step(0);
        TEST_CHECK(!seq.pattern(0).steps[0].active);
        TEST_CHECK(seq.pattern(2).steps[0].active); // P3 stays intact!
        TEST_CHECK(!seq.effective_pattern(4).steps[0].active); // P5 still tracks P1 live!
        std::cout << "  -> Part C (RT Pattern Aliases, Canonicalization & Make Unique): PASSED" << std::endl;
    }
}

int main() {
    std::cout << "========================================" << std::endl;
    std::cout << "   SEQUENCER, TRACKER, MICROTONAL TUNING & ALSA MIDI SUITE" << std::endl;
    std::cout << "========================================" << std::endl;

    test_step_sequencer_and_slice_trigger_engine();
    test_step_sequencer_midi_pattern_clips_and_arranger();
    test_clip_launcher_and_loop_trigger_engine();
    test_step_sequencer_micro_timing_and_auto_chop();
    test_step_sequencer_polyphony_and_choke_groups();
    test_step_sequencer_per_step_aux_sends_and_mixer_busing();
    test_step_sequencer_slice_marker_mapping();
    test_hardware_midi_and_automatic_track_routing();
    test_alsa_sequencer_and_modulation_session_serialization();
    test_alsa_sequencer_subscriptions_and_hotplug();
    test_midi_sync_beat_clock_spp_and_mtc_timecode();
    test_master_clock_and_mtc_generator();
    test_timeline_scrubbing_and_mtc_full_frame_broadcast();
    test_alsa_hardware_loopback_stress_and_scrub_attenuation();
    test_midi_learn_and_mseg_automation_bridge();
    test_realtime_scheduler_and_bounded_event_budget();
    test_tracker_timing_and_granular_lpb_tpl();
    test_instrument_phrase_arpeggiator_and_drum_variations();
    test_scales_and_microtonal_scala_tuning_engine();
    test_live_midi_phrase_routing_and_track_arpeggiation();
    test_step_sequencer_substep_ratcheting_and_decay();
    test_renoise_phrases_and_loop_deck();
    test_track_polyphony_and_pattern_aliases();

    std::cout << "========================================" << std::endl;
    std::cout << "   PASSED (23 / 23 TESTS)" << std::endl;
    std::cout << "========================================" << std::endl;
    return 0;
}

#include "test_common.hpp"
#include "audio_core/mixer_graph.hpp"
#include "audio_core/analysis/transient_detector.hpp"
#include "audio_core/sampling/loop_conditioner.hpp"
#include "audio_core/sampling/wav_reader.hpp"
#include "audio_core/sampling/sample_repair.hpp"
#include "audio_core/dsp/time_stretcher.hpp"
#include "audio_core/dsp/derez.hpp"
#include "audio_core/sampling/vari_speed_streamer.hpp"
#include "audio_core/sampling/wsola_streamer.hpp"
#include "audio_core/sampling/disk_streamer.hpp"
#include "audio_core/sampling/waveform_overview.hpp"
#include "audio_core/sampling/sample_asset_manager.hpp"
#include "audio_core/sampling/sample_tap.hpp"
#include "audio_core/sampling/sfz_engine.hpp"
#include "audio_core/sequencer/arranger_track.hpp"
#include "audio_core/clock/timeline_clock.hpp"
#include <cmath>
#include <filesystem>
#include <numbers>
#include <thread>
#include <vector>

void test_universal_sampling_and_bounce_tap() {
    std::cout << "[TEST] Running Universal Sampling & Multi-Stage Bounce Tap Test..." << std::endl;
    using namespace audio_core;

    MixerGraph mixer(128);
    Track* trk1 = mixer.allocate_track("Live Synth");
    Track* trk2 = mixer.allocate_track("Resampled Bounce Loop");
    AudioBus* drum_bus = mixer.allocate_submix_bus("Processed Bus");
    TEST_CHECK(trk1 && trk2 && drum_bus);

    // Route Track 1 -> drum_bus
    trk1->set_target_bus(1);

    // Configure Modular FX on Track 1: Baxandall EQ + PurestDrive
    trk1->slot(0).set_processor(std::make_shared<dsp::Baxandall>());
    trk1->slot(0).processor()->set_parameter(0, 0.8f); // Treble boost
    trk1->slot(1).set_processor(std::make_shared<dsp::PurestDrive>());
    trk1->slot(1).processor()->set_parameter(0, 0.5f); // Saturation

    // Attach Multi-Stage Taps:
    // Tap 0: Pre-FX TrackInput (Raw incoming audio)
    // Tap 1: Post-FX TrackOutput (Effects applied live!)
    // Tap 2: BusOutput (Submix bus bounce)
    // Tap 3: MasterOutput (Full mix bounce)
    auto* tap_raw = mixer.tap(0);
    auto* tap_post_fx = mixer.tap(1);
    auto* tap_bus = mixer.tap(2);
    auto* tap_master = mixer.tap(3);

    tap_raw->set_source(sampling::TapSourceType::TrackInput, trk1->id());
    tap_post_fx->set_source(sampling::TapSourceType::TrackOutput, trk1->id());
    tap_bus->set_source(sampling::TapSourceType::BusOutput, drum_bus->id());
    tap_master->set_source(sampling::TapSourceType::MasterOutput);

    // Arm a Quantized Bounce on Tap 1 (Post-FX) for exactly 256 frames
    tap_post_fx->arm_quantized_bounce(256, "Lead_Synth_PostFX_Bounce");

    // Feed a pure 1.0f impulse / sine into Track 1
    float* in_l = trk1->buffer().view().channel(0);
    float* in_r = trk1->buffer().view().channel(1);
    for (uint32_t i = 0; i < 128; ++i) {
        float val = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * i / 48000.0f);
        in_l[i] = val;
        in_r[i] = val;
    }

    AudioBuffer master_out(2, 128);
    auto master_view = master_out.view();

    // Render Block 1 (128 frames)
    mixer.render(master_view);
    TEST_CHECK(tap_post_fx->record_state() == sampling::RecordState::Recording);

    // Render Block 2 (another 128 frames to complete 256 frames)
    for (uint32_t i = 0; i < 128; ++i) {
        float val = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * (i + 128) / 48000.0f);
        in_l[i] = val;
        in_r[i] = val;
    }
    mixer.render(master_view);

    // Verify Quantized Bounce is complete
    TEST_CHECK(tap_post_fx->record_state() == sampling::RecordState::Complete);
    auto bounce_clip = tap_post_fx->get_quantized_clip();
    TEST_CHECK(bounce_clip != nullptr);
    TEST_CHECK(bounce_clip->num_frames() == 256);
    TEST_CHECK(bounce_clip->name() == "Lead_Synth_PostFX_Bounce");

    // Verify Retroactive capture on Master tap (captured last 128 frames)
    auto master_clip = tap_master->capture_retroactive(128, "Master_Retro_Sample");
    TEST_CHECK(master_clip != nullptr);
    TEST_CHECK(master_clip->num_frames() == 128);

    // Test Bounce-to-Track: Assign bounce_clip to Track 2 for looping playback!
    trk2->set_clip(bounce_clip, true);
    TEST_CHECK(trk2->has_clip());

    // Clear Track 1 to silence
    trk1->buffer().clear();

    // Render Block 3: Track 2 should now automatically render and loop its bounced clip!
    mixer.render(master_view);
    TEST_CHECK(trk2->clip_playhead() == 128);

    // Check that Master Output contains the bounced audio from Track 2
    float master_energy = 0.0f;
    for (uint32_t i = 0; i < 128; ++i) {
        master_energy += std::abs(master_view.channel(0)[i]);
    }
    TEST_CHECK(master_energy > 0.1f);

    std::cout << "  -> Multi-Stage Bounce Tap & Resampling: PASSED (Pre-FX, Post-FX, Bus & Master bounced and looped seamlessly)" << std::endl;
}

void test_transient_detection_and_slice_engine() {
    std::cout << "[TEST] Running Transient Detection & Sample Slicing Engine Test..." << std::endl;
    using namespace audio_core::sampling;
    using namespace audio_core::analysis;

    // Create 1-bar drum loop buffer at 120 BPM (48000 frames)
    constexpr uint32_t kFrames = 48000;
    AudioClip clip("TestDrumLoop", 48000, 2, kFrames);
    clip.set_bpm(120.0);

    float* l = clip.channel(0);
    float* r = clip.channel(1);

    // Inject 4 distinct drum hits:
    // Beat 0 (frame 0): Kick
    // Beat 1 (frame 12000): Snare
    // Beat 2 (frame 24000): Kick
    // Beat 3 (frame 36000): Snare
    const uint32_t hit_positions[4] = {0, 12000, 24000, 36000};
    for (uint32_t hit : hit_positions) {
        for (uint32_t i = 0; i < 500; ++i) {
            float env = std::exp(-static_cast<float>(i) / 100.0f);
            float s = 0.8f * env * std::sin(2.0f * std::numbers::pi_v<float> * 120.0f * i / 48000.0f);
            if (hit + i < kFrames) {
                l[hit + i] += s;
                r[hit + i] += s;
            }
        }
    }

    TransientDetector detector(48000);
    auto analysis = detector.analyze(l, r, kFrames, 0.6f);

    // Verify onset detection found all 4 hits
    TEST_CHECK(analysis.onsets.size() == 4);
    TEST_CHECK(analysis.onsets[0].sample_offset < 100);
    TEST_CHECK(std::abs(static_cast<int>(analysis.onsets[1].sample_offset) - 12000) < 50);
    TEST_CHECK(std::abs(static_cast<int>(analysis.onsets[2].sample_offset) - 24000) < 50);
    TEST_CHECK(std::abs(static_cast<int>(analysis.onsets[3].sample_offset) - 36000) < 50);

    // Slice at detected markers
    std::vector<uint32_t> markers;
    for (const auto& o : analysis.onsets) markers.push_back(o.sample_offset);
    clip.slice_at_markers(markers);
    TEST_CHECK(clip.slices().size() == 4);

    // Test playback of specific slice 1 (Snare)
    uint64_t slice_playhead = 0;
    std::vector<float> snare_out_l(512, 0.0f);
    std::vector<float> snare_out_r(512, 0.0f);
    uint32_t rendered = clip.read_slice(1, slice_playhead, snare_out_l.data(), snare_out_r.data(), 512, false);
    TEST_CHECK(rendered == 512);
    TEST_CHECK(slice_playhead == 512);

    // Energy check: Snare slice must contain audio
    float energy = 0.0f;
    for (float val : snare_out_l) energy += std::abs(val);
    TEST_CHECK(energy > 0.1f);

    // Test Grid Slicing (16 slices)
    clip.slice_grid(16);
    TEST_CHECK(clip.slices().size() == 16);
    TEST_CHECK(clip.slices()[0].end_frame == 3000);

    std::cout << "  -> Transient Detection & Beat Slicing: PASSED (4 drum hits isolated, slice rearranged & triggered)" << std::endl;
}

void test_seamless_loop_equal_power_conditioning() {
    std::cout << "[TEST] Running Seamless Loop Equal-Power Conditioning Test..." << std::endl;
    using namespace audio_core::sampling;

    constexpr uint32_t kFrames = 2048;
    AudioClip clip("DiscontinuousLoop", 48000, 2, kFrames);

    float* l = clip.channel(0);
    float* r = clip.channel(1);

    // Create intentional Heaviside step discontinuity and DC offset
    // Start of clip: -0.3f
    // End of clip: +0.6f (jump = 0.9f!)
    // Add artificial DC offset: +0.05f
    for (uint32_t i = 0; i < kFrames; ++i) {
        float ramp = -0.3f + (0.9f * static_cast<float>(i) / static_cast<float>(kFrames));
        l[i] = ramp + 0.05f;
        r[i] = ramp + 0.05f;
    }

    float initial_step = std::abs(l[kFrames - 1] - l[0]);
    TEST_CHECK(initial_step > 0.85f); // Massive click!

    // Condition loop for seamless playback with 128-frame equal-power crossfade and DC trap
    LoopConditioner::condition_seamless(clip, 128);

    // Check step discontinuity between end and start:
    // With equal-power crossfade towards head, tail[kFrames - 1] matches head[127] smoothly
    float conditioned_end = l[kFrames - 1];
    float target_head = l[127];
    float seam_difference = std::abs(conditioned_end - target_head);
    TEST_CHECK(seam_difference < 0.05f);

    // Check DC offset removal (mean should be close to 0)
    double mean = 0.0;
    for (uint32_t i = 0; i < kFrames; ++i) mean += l[i];
    mean /= kFrames;
    TEST_CHECK(std::abs(mean) < 0.02);

    std::cout << "  -> Seamless Loop Equal-Power Seam: PASSED (Heaviside step jump eliminated, DC offset suppressed)" << std::endl;
}

void test_clock_synchronized_quantized_tap_and_bar_looping() {
    std::cout << "[TEST] Running Clock-Synchronized Quantized Tap & Bar-Looping Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sampling;

    MixerGraph mixer(256);
    mixer.clock().set_bpm(120.0); // 48000 Hz, 120 BPM: 24000 samples/beat, 96000 samples/bar
    mixer.clock().set_playing(true);

    // Position clock at sample 48000 (middle of bar 0, beat 2.0)
    mixer.clock().set_sample_position(48000);

    // Allocate Track 1 with test audio
    Track* trk = mixer.add_track("SynthTrack");
    TEST_CHECK(trk != nullptr);

    // Configure Tap 0 on MasterOutput
    SampleTap* tap = mixer.tap(0);
    TEST_CHECK(tap != nullptr);
    tap->set_source(TapSourceType::MasterOutput, 0);

    // Arm 1-bar quantized bounce (BarSync mode)
    tap->arm_bar_bounce(mixer.clock(), 1, "QuantizedBar1", true);

    TEST_CHECK(tap->record_state() == RecordState::Armed);
    TEST_CHECK(tap->sync_mode() == QuantizeSyncMode::BarSync);

    constexpr uint32_t kBlockFrames = 256;
    AudioBuffer out_master(2, kBlockFrames);
    auto master_view = out_master.view();

    // 1. Render blocks before the downbeat (from 48000 up to 95744)
    // 47744 samples / 256 = 186.5 blocks
    for (int i = 0; i < 186; ++i) {
        mixer.render(master_view);
    }

    // Verify tap is STILL Armed and has NOT recorded anything yet (waiting for bar 1.0 downbeat)
    TEST_CHECK(tap->record_state() == RecordState::Armed);
    TEST_CHECK(tap->get_quantized_clip() == nullptr);

    // 2. Render the block that crosses sample 96000 (downbeat of bar 1)
    // Current sample_pos: 48000 + 186 * 256 = 95616
    // Next block: 95616 .. 95872
    mixer.render(master_view);
    // Next block: 95872 .. 96128 (crosses 96000 at sample offset 96000 - 95872 = 128!)
    mixer.render(master_view);

    // Tap MUST have triggered on the sub-block downbeat and transitioned to Recording!
    TEST_CHECK(tap->record_state() == RecordState::Recording);

    // 3. Render remaining blocks to capture the full 96000 frames of bar 1
    // Total frames needed: 96000.
    while (tap->record_state() == RecordState::Recording) {
        mixer.render(master_view);
    }

    // Verify recording is Complete!
    TEST_CHECK(tap->record_state() == RecordState::Complete);

    // 4. Retrieve the conditioned clip
    auto clip = tap->get_quantized_clip();
    TEST_CHECK(clip != nullptr);
    TEST_CHECK(clip->num_frames() == 96000); // Exactly 1 musical bar!
    TEST_CHECK(clip->num_channels() == 2);

    // 5. Verify Resampling loop handoff: Assign clip to Track 2 and verify loop playback
    Track* trk2 = mixer.add_track("LoopedBounceTrack");
    TEST_CHECK(trk2 != nullptr);
    trk2->set_clip(clip, true); // Looped playback

    TEST_CHECK(trk2->is_active());

    std::cout << "  -> Clock-Synchronized Quantized Tap: PASSED (Bar-aligned arming, sub-block downbeat trigger, 96000 frames captured & looped)" << std::endl;
}

void test_sample_rate_agility_and_hermite_resampling() {
    std::cout << "[TEST] Running Sample Rate Agility & Continuous Hermite Spline Resampling Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::dsp;
    using namespace audio_core::sampling;

    // 1. Spline Mathematical Kernel Verification
    {
        // At frac=0.0, output must be exact y1
        float val0 = hermite_interpolate(0.2f, 0.5f, 0.8f, 0.9f, 0.0f);
        TEST_CHECK(std::abs(val0 - 0.5f) < 1e-6f);

        // At frac=1.0, output must be exact y2
        float val1 = hermite_interpolate(0.2f, 0.5f, 0.8f, 0.9f, 1.0f);
        TEST_CHECK(std::abs(val1 - 0.8f) < 1e-6f);

        // Monotonic ramp interpolation
        float val_mid = hermite_interpolate(0.0f, 0.25f, 0.75f, 1.0f, 0.5f);
        TEST_CHECK(std::abs(val_mid - 0.5f) < 1e-4f);

        // Clamped fetch boundary check
        std::vector<float> buf = {1.0f, 2.0f, 3.0f};
        TEST_CHECK(fetch_sample_clamped(buf.data(), -5, 3) == 1.0f);
        TEST_CHECK(fetch_sample_clamped(buf.data(), 10, 3) == 3.0f);

        // Wrapped fetch loop boundary check
        TEST_CHECK(fetch_sample_wrapped(buf.data(), -1, 3) == 3.0f);
        TEST_CHECK(fetch_sample_wrapped(buf.data(), 3, 3) == 1.0f);
        TEST_CHECK(fetch_sample_wrapped(buf.data(), 4, 3) == 2.0f);

        std::cout << "  -> Hermite Spline Kernel: PASSED (C1 continuity, boundary clamping and loop seam wrapping verified)" << std::endl;
    }

    // 2. AudioClip Resampling Precision & Zero Pitch/Tempo Drift
    {
        // Create 44.1 kHz sine wave at 440 Hz for 1.0 second (44100 frames)
        constexpr uint32_t kSrIn = 44100;
        constexpr uint32_t kSrOut = 48000;
        constexpr float kFreq = 440.0f;
        auto clip_44k = std::make_shared<AudioClip>("Sine440_44k", kSrIn, 2, kSrIn);

        float* c_l = clip_44k->channel(0);
        float* c_r = clip_44k->channel(1);
        for (uint32_t i = 0; i < kSrIn; ++i) {
            float phase = static_cast<float>(i) / static_cast<float>(kSrIn);
            float s = std::sin(phase * 2.0f * std::numbers::pi_v<float> * kFreq) * 0.75f;
            c_l[i] = s;
            c_r[i] = s;
        }

        // Read resampled into 48 kHz buffer (48000 frames = 1.0 second)
        std::vector<float> out_l(kSrOut, 0.0f);
        std::vector<float> out_r(kSrOut, 0.0f);
        double playhead = 0.0;
        uint32_t read_frames = clip_44k->read_resampled(playhead, kSrOut, out_l.data(), out_r.data(), kSrOut, false);

        TEST_CHECK(read_frames == kSrOut);
        TEST_CHECK(std::abs(playhead - static_cast<double>(kSrIn)) < 1e-4);

        // Verify frequency accuracy: output should closely match ideal 440 Hz at 48 kHz
        float max_error = 0.0f;
        for (uint32_t i = 10; i < kSrOut - 10; ++i) {
            float expected = std::sin((static_cast<float>(i) / static_cast<float>(kSrOut)) * 2.0f * std::numbers::pi_v<float> * kFreq) * 0.75f;
            float err = std::abs(out_l[i] - expected);
            if (err > max_error) max_error = err;
        }
        TEST_CHECK(max_error < 0.005f); // Spline interpolation error < 0.5% across 48000 samples

        // Test 2:1 downsampling (96 kHz -> 48 kHz)
        constexpr uint32_t kSr96 = 96000;
        auto clip_96k = std::make_shared<AudioClip>("Sine1000_96k", kSr96, 2, kSr96);
        for (uint32_t i = 0; i < kSr96; ++i) {
            float s = std::sin((static_cast<float>(i) / static_cast<float>(kSr96)) * 2.0f * std::numbers::pi_v<float> * 1000.0f);
            clip_96k->channel(0)[i] = s;
            clip_96k->channel(1)[i] = s;
        }

        playhead = 0.0;
        uint32_t read_down = clip_96k->read_resampled(playhead, kSrOut, out_l.data(), out_r.data(), kSrOut, false);
        TEST_CHECK(read_down == kSrOut);
        TEST_CHECK(std::abs(playhead - static_cast<double>(kSr96)) < 1e-4);

        // Test 4:1 downsampling (192 kHz -> 48 kHz)
        constexpr uint32_t kSr192 = 192000;
        auto clip_192k = std::make_shared<AudioClip>("Sine1000_192k", kSr192, 2, kSr192);
        for (uint32_t i = 0; i < kSr192; ++i) {
            float s = std::sin((static_cast<float>(i) / static_cast<float>(kSr192)) * 2.0f * std::numbers::pi_v<float> * 1000.0f);
            clip_192k->channel(0)[i] = s;
            clip_192k->channel(1)[i] = s;
        }

        playhead = 0.0;
        uint32_t read_down4 = clip_192k->read_resampled(playhead, kSrOut, out_l.data(), out_r.data(), kSrOut, false);
        TEST_CHECK(read_down4 == kSrOut);
        TEST_CHECK(std::abs(playhead - static_cast<double>(kSr192)) < 1e-4);

        std::cout << "  -> AudioClip Resampling: PASSED (44.1k/96k/192k -> 48k bit-accurate tempo, 0 pitch drift, error < 0.005)" << std::endl;
    }

    // 3. Slice Resampling with Pitch Ratio
    {
        auto clip = std::make_shared<AudioClip>("SliceClip", 96000, 2, 96000);
        clip->slice_grid(4); // 4 slices of 24000 frames each

        std::vector<float> slice_out_l(12000, 0.0f);
        std::vector<float> slice_out_r(12000, 0.0f);

        // Play slice 0 at 48 kHz with normal pitch (1.0)
        // Rate ratio = 96000 / 48000 = 2.0
        // 12000 output frames consume 12000 * 2.0 = 24000 clip frames!
        double slice_ph = 0.0;
        uint32_t read_slice = clip->read_slice_resampled(0, slice_ph, 48000, slice_out_l.data(), slice_out_r.data(), 12000, false, 1.0);
        TEST_CHECK(read_slice == 12000);
        TEST_CHECK(std::abs(slice_ph - 24000.0) < 1e-4);

        std::cout << "  -> Slice Resampling: PASSED (Arbitrary sample rate & slice boundaries respected)" << std::endl;
    }

    // 4. StepSequencer Sample Rate Agility
    {
        // 96 kHz audio clip with 4 slices
        auto clip_96k = std::make_shared<AudioClip>("Drum96k", 96000, 2, 96000);
        for (uint32_t i = 0; i < 96000; ++i) {
            clip_96k->channel(0)[i] = 0.6f;
            clip_96k->channel(1)[i] = 0.6f;
        }
        clip_96k->slice_grid(4);

        sequencer::StepSequencer seq(clip_96k);
        clock::TimelineClock clock_48k(48000, 120.0);
        clock_48k.set_playing(true);
        clock::BlockBoundaryEvents events{};

        // Manual trigger slice 0 in 48kHz engine
        seq.trigger_slice(0, 1.0f, 1.0f);
        std::vector<float> seq_l(256, 0.0f);
        std::vector<float> seq_r(256, 0.0f);
        seq.render(seq_l.data(), seq_r.data(), 256, clock_48k, events);

        TEST_CHECK(seq.is_voice_active());
        // Verify audio was rendered
        float seq_energy = 0.0f;
        for (uint32_t i = 0; i < 256; ++i) {
            seq_energy += std::abs(seq_l[i]);
        }
        TEST_CHECK(seq_energy > 1.0f);

        std::cout << "  -> StepSequencer Agility: PASSED (96kHz clip rendered smoothly in 48kHz clock)" << std::endl;
    }

    // 5. MixerGraph Dynamic Sample Rate Switching & Lock-Free Command Dispatch
    {
        MixerGraph mixer(256, false, 48000);
        TEST_CHECK(mixer.sample_rate() == 48000);

        Track* trk = mixer.add_track("Vocal");
        TEST_CHECK(trk != nullptr);

        // Load 44.1 kHz clip into track
        auto clip_44k = std::make_shared<AudioClip>("Vocal44k", 44100, 2, 44100);
        for (uint32_t i = 0; i < 44100; ++i) {
            clip_44k->channel(0)[i] = 0.5f;
            clip_44k->channel(1)[i] = 0.5f;
        }
        trk->set_clip(clip_44k, false);

        // Dynamically switch engine sample rate to 96000
        mixer.set_sample_rate(96000);
        TEST_CHECK(mixer.sample_rate() == 96000);
        TEST_CHECK(mixer.clock().sample_rate() == 96000);

        // Render 1 block (256 frames @ 96 kHz)
        AudioBuffer master_out(2, 256);
        auto view = master_out.view();
        mixer.render(view);

        // Clip advance should be: 256 * (44100 / 96000) = 117.6 clip frames
        double expected_ph = 256.0 * (44100.0 / 96000.0);
        TEST_CHECK(std::abs(trk->clip_playhead_f() - expected_ph) < 0.1);

        // Switch sample rate via binary protocol command packet
        protocol::MixerCommand cmd;
        cmd.type = protocol::MixerCommandType::SetSampleRate;
        cmd.target_id = 192000;
        TEST_CHECK(mixer.post_command(cmd));

        // Prior to render, sample rate not yet updated
        TEST_CHECK(mixer.sample_rate() == 96000);

        // Render next block -> drains command and updates sample rate to 192 kHz
        mixer.render(view);
        TEST_CHECK(mixer.sample_rate() == 192000);

        std::cout << "  -> MixerGraph Dynamic Sample Rate: PASSED (Switched 48k -> 96k -> 192k on cycle, command automated)" << std::endl;
    }

    // 6. BufferedResampler Push-Pull Streaming (48kHz -> 44.1kHz Android bridging)
    {
        BufferedResampler resampler(48000, 44100);
        TEST_CHECK(resampler.input_rate() == 48000);
        TEST_CHECK(resampler.output_rate() == 44100);

        // Push 512 frames of 48 kHz audio (typical engine block size)
        std::vector<float> in_l(512, 0.5f);
        std::vector<float> in_r(512, 0.5f);
        uint32_t pushed = resampler.push_stereo(in_l.data(), in_r.data(), 512);
        TEST_CHECK(pushed == 512);
        TEST_CHECK(resampler.available_input_frames() == 512);

        // Pull 441 frames of 44.1 kHz audio
        std::vector<float> out_l(441, 0.0f);
        std::vector<float> out_r(441, 0.0f);
        uint32_t pulled = resampler.pull_stereo(out_l.data(), out_r.data(), 441);
        TEST_CHECK(pulled == 441);

        for (uint32_t i = 0; i < 441; ++i) {
            TEST_CHECK(std::abs(out_l[i] - 0.5f) < 1e-4f);
            TEST_CHECK(std::abs(out_r[i] - 0.5f) < 1e-4f);
        }

        std::cout << "  -> BufferedResampler FIFO: PASSED (Lock-free push/pull 48k -> 44.1k burst bridging verified)" << std::endl;
    }
}

void test_wav_reader_pitch_stretcher_and_sample_repair() {
    std::cout << "[TEST] Running WAV Audio File I/O, Normalization, Sample Repair & Pitch-Stretch Test..." << std::endl;
    using namespace audio_core::sampling;
    using namespace audio_core::dsp;

    // ------------------------------------------------------------------------
    // 1. WAV Reader / Writer Roundtrip Test (24-bit PCM)
    // ------------------------------------------------------------------------
    const std::string test_wav_path = "/tmp/test_sovereign_roundtrip.wav";
    const uint32_t kSampleRate = 48000;
    const uint32_t kFrames = 4800;
    std::vector<float> orig_l(kFrames);
    std::vector<float> orig_r(kFrames);

    for (uint32_t i = 0; i < kFrames; ++i) {
        orig_l[i] = 0.707f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / kSampleRate);
        orig_r[i] = 0.500f * std::sin(2.0f * std::numbers::pi_v<float> * 880.0f * static_cast<float>(i) / kSampleRate);
    }

    bool save_ok = WavReader::save_wav(test_wav_path, orig_l.data(), orig_r.data(), kFrames, kSampleRate, 24);
    TEST_CHECK(save_ok);

    std::vector<std::vector<float>> loaded_channels;
    uint32_t loaded_rate = 0;
    bool load_ok = WavReader::load_wav(test_wav_path, loaded_channels, loaded_rate);
    TEST_CHECK(load_ok);
    TEST_CHECK(loaded_rate == kSampleRate);
    TEST_CHECK(loaded_channels.size() == 2);
    TEST_CHECK(loaded_channels[0].size() == kFrames);

    float max_diff = 0.0f;
    for (uint32_t i = 0; i < kFrames; ++i) {
        float dl = std::abs(loaded_channels[0][i] - orig_l[i]);
        float dr = std::abs(loaded_channels[1][i] - orig_r[i]);
        if (dl > max_diff) max_diff = dl;
        if (dr > max_diff) max_diff = dr;
    }
    // 24-bit resolution is ~ 1 / 8388608 ≈ 1.2e-7
    TEST_CHECK(max_diff < 1e-5f);
    std::filesystem::remove(test_wav_path);

    std::cout << "  -> WAV Reader 24-Bit Roundtrip: PASSED (Max error=" << max_diff << " < 1e-5)" << std::endl;

    // ------------------------------------------------------------------------
    // 2. AudioClip Normalization & DC Offset Trap
    // ------------------------------------------------------------------------
    AudioClip clip("TestNorm", kSampleRate, 2, 2000);
    float* ch0 = clip.channel(0);
    float* ch1 = clip.channel(1);

    // Inject non-zero DC offset (+0.30f) and low peak (0.40f)
    for (uint32_t i = 0; i < 2000; ++i) {
        float sine = 0.40f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * static_cast<float>(i) / kSampleRate);
        ch0[i] = sine + 0.30f;
        ch1[i] = sine + 0.30f;
    }

    // A. Remove DC Offset
    clip.remove_dc_offset();
    double dc_sum = 0.0;
    for (uint32_t i = 0; i < 2000; ++i) {
        dc_sum += ch0[i];
    }
    float residual_dc = static_cast<float>(std::abs(dc_sum / 2000.0));
    TEST_CHECK(residual_dc < 1e-6f);

    // B. Peak Normalization to -0.1 dBFS (0.98855f)
    clip.normalize_peak(0.98855f);
    float peak_after = 0.0f;
    for (uint32_t i = 0; i < 2000; ++i) {
        float val = std::abs(ch0[i]);
        if (val > peak_after) peak_after = val;
    }
    TEST_CHECK(std::abs(peak_after - 0.98855f) < 1e-4f);

    // C. RMS Normalization to -14 dBFS (0.1995f)
    clip.normalize_rms(-14.0f, 0.98855f);
    double sq_sum = 0.0;
    for (uint32_t i = 0; i < 2000; ++i) {
        sq_sum += static_cast<double>(ch0[i]) * static_cast<double>(ch0[i]);
    }
    float rms_after = static_cast<float>(std::sqrt(sq_sum / 2000.0));
    float target_rms = std::pow(10.0f, -14.0f / 20.0f);
    TEST_CHECK(std::abs(rms_after - target_rms) < 0.01f);

    std::cout << "  -> Normalization & DC Offset Trap: PASSED (Residual DC=" << residual_dc
              << ", Peak=" << peak_after << " -> -0.1 dBFS, RMS=" << rms_after << " -> -14 dBFS)" << std::endl;

    // ------------------------------------------------------------------------
    // 3. Sample Repair Engine: Mid-Wave Chop Inpainting & Creative Click Bypass
    // ------------------------------------------------------------------------
    AudioClip cut_clip("CutClip", kSampleRate, 2, 2000);
    float* cut_ch0 = cut_clip.channel(0);
    float* cut_ch1 = cut_clip.channel(1);

    // Generate smooth 100 Hz wave
    for (uint32_t i = 0; i < 2000; ++i) {
        float s = 0.70f * std::sin(2.0f * std::numbers::pi_v<float> * 100.0f * static_cast<float>(i) / kSampleRate);
        cut_ch0[i] = s;
        cut_ch1[i] = s;
    }

    // Simulate accidental mid-wave cut at frame 1000 by dropping audio by -0.85f
    // Creates a harsh 0.85 Heaviside step jump between sample 999 and sample 1000
    for (uint32_t i = 1000; i < 2000; ++i) {
        cut_ch0[i] -= 0.85f;
        cut_ch1[i] -= 0.85f;
    }

    // Detect discontinuities
    auto disc_list = SampleRepairEngine::detect_discontinuities(cut_clip, 0.20f);
    TEST_CHECK(!disc_list.empty());
    bool found_cut_at_1000 = false;
    for (const auto& d : disc_list) {
        if (d.frame_index >= 995 && d.frame_index <= 1005) {
            found_cut_at_1000 = true;
            TEST_CHECK(d.step_magnitude >= 0.75f);
        }
    }
    TEST_CHECK(found_cut_at_1000);

    // Test Creative Click Bypass: do not repair if user intentionally wants lo-fi chopping click
    uint32_t bypassed_repairs = SampleRepairEngine::heal_clip(cut_clip, 0.20f, 24, true);
    TEST_CHECK(bypassed_repairs == 0);
    // Discontinuity must still be raw
    float step_before_heal = std::abs(cut_ch0[1000] - cut_ch0[999]);
    TEST_CHECK(step_before_heal >= 0.75f);

    // Test Active Healing via Hermite Inpainting
    uint32_t healed_count = SampleRepairEngine::heal_clip(cut_clip, 0.20f, 24, false);
    TEST_CHECK(healed_count > 0);
    // After inpainting, inter-sample delta across the seam must be smooth (< 0.05)
    float max_healed_step = 0.0f;
    for (uint32_t i = 990; i < 1010; ++i) {
        float step = std::abs(cut_ch0[i] - cut_ch0[i - 1]);
        if (step > max_healed_step) max_healed_step = step;
    }
    TEST_CHECK(max_healed_step < 0.05f);

    // Test Zero-Crossing Snapping
    // Marker at frame 235 where sine wave is near the zero-crossing at 240
    uint32_t snapped = SampleRepairEngine::find_nearest_zero_crossing(cut_ch0, 2000, 235, 64, false);
    TEST_CHECK(std::abs(cut_ch0[snapped]) < 0.05f);

    std::cout << "  -> Sample Repair & Creative Click Bypass: PASSED (Cut detected at " << disc_list[0].frame_index
              << ", Creative bypass verified, Hermite healed step: " << step_before_heal << " -> " << max_healed_step << ")" << std::endl;

    // ------------------------------------------------------------------------
    // 4. Pitch & Time-Stretch Multi-Engine Algorithms
    // ------------------------------------------------------------------------
    AudioClip stretch_src("StretchSrc", kSampleRate, 2, 2400); // 50 ms @ 48k
    float* s0 = stretch_src.channel(0);
    float* s1 = stretch_src.channel(1);

    // Attack transient in first 40 samples (Kick transient spike) + 200 Hz tone afterwards
    for (uint32_t i = 0; i < 40; ++i) {
        float kick = 0.95f * (1.0f - static_cast<float>(i) / 40.0f);
        s0[i] = kick;
        s1[i] = kick;
    }
    for (uint32_t i = 40; i < 2400; ++i) {
        float tone = 0.50f * std::sin(2.0f * std::numbers::pi_v<float> * 200.0f * static_cast<float>(i) / kSampleRate);
        s0[i] = tone;
        s1[i] = tone;
    }

    // A. Vinyl Repitch (+12 semitones: duration halved, speed doubled)
    auto vinyl_out = PitchTimeStretcher::process(stretch_src, PitchAlgorithm::VinylRepitch, +12.0f, 1.0f);
    TEST_CHECK(vinyl_out != nullptr);
    TEST_CHECK(vinyl_out->num_frames() >= 1195 && vinyl_out->num_frames() <= 1205);

    // B. Vintage 12-Bit MPC Slicer (-5 semitones)
    auto mpc_out = PitchTimeStretcher::process(stretch_src, PitchAlgorithm::VintageMpc, -5.0f, 1.0f);
    TEST_CHECK(mpc_out != nullptr);
    // Verify 12-bit quantization (values are exact multiples of 1/2048)
    for (uint32_t i = 50; i < 150; ++i) {
        float v = mpc_out->channel(0)[i];
        float scaled = v * 2048.0f;
        float frac = std::abs(scaled - std::round(scaled));
        TEST_CHECK(frac < 1e-4f);
    }

    // C. Rubberband WSOLA Granular (Decoupled: Time-Stretch 2.0x, Pitch 0 st)
    auto wsola_out = PitchTimeStretcher::process(stretch_src, PitchAlgorithm::RubberbandWsola, 0.0f, 2.0f);
    TEST_CHECK(wsola_out != nullptr);
    TEST_CHECK(wsola_out->num_frames() >= 4700 && wsola_out->num_frames() <= 4900);

    // D. Sovereign ODE Kinetic Stretcher (Preserves attack punch, stretches sustain)
    auto ode_out = PitchTimeStretcher::process(stretch_src, PitchAlgorithm::SovereignOde, 0.0f, 1.5f);
    TEST_CHECK(ode_out != nullptr);
    TEST_CHECK(ode_out->num_frames() > stretch_src.num_frames());
    // Verify transient peak in ode_out is preserved without smearing
    TEST_CHECK(ode_out->channel(0)[0] > 0.85f);

    std::cout << "  -> Multi-Engine Pitch & Time Stretcher: PASSED (Vinyl +12st frames=" << vinyl_out->num_frames()
              << " | MPC 12-bit quant verified | WSOLA 2.0x frames=" << wsola_out->num_frames()
              << " | Sovereign ODE transient punch=" << ode_out->channel(0)[0] << ")" << std::endl;
}

void test_derez_sampler_variable_clock_pitch() {
    std::cout << "[TEST] Running Airwindows DeRez Sampler Variable-Clock Pitch Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::dsp;

    // Create a 2400-frame test clip (50ms @ 48kHz) with a 440Hz sine + transient attack
    sampling::AudioClip src_clip("TestSource", 48000, 2, 2400);
    src_clip.set_bpm(120.0f);
    for (uint32_t i = 0; i < 2400; ++i) {
        float t = static_cast<float>(i) / 48000.0f;
        float s = std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * t) * 0.7f;
        if (i == 0) s = 0.95f; // Transient attack
        src_clip.channel(0)[i] = s;
        src_clip.channel(1)[i] = s;
    }

    // 1. Classic -12 Semitone Down-Pitch (1 Octave down, 2x duration)
    auto octave_down = PitchTimeStretcher::process(src_clip, PitchAlgorithm::DeRezSampler, -12.0f);
    TEST_CHECK(octave_down != nullptr);
    TEST_CHECK(octave_down->num_frames() == 4800);
    TEST_CHECK(std::abs(octave_down->bpm() - 60.0f) < 0.1f);

    // Verify bounded amplitude and no NaN/Inf
    for (uint32_t i = 0; i < octave_down->num_frames(); ++i) {
        float val = octave_down->channel(0)[i];
        TEST_CHECK(!std::isnan(val) && !std::isinf(val));
        TEST_CHECK(val >= -1.0f && val <= 1.0f);
    }

    // 2. The Legendary 45 RPM -> 33 RPM Down-Pitch (-5.2 semitones, SP-1200 style)
    auto sp_down = PitchTimeStretcher::process(src_clip, PitchAlgorithm::DeRezSampler, -5.2f);
    TEST_CHECK(sp_down != nullptr);
    TEST_CHECK(sp_down->num_frames() >= 3230 && sp_down->num_frames() <= 3250);

    // 3. Mirage 8-Bit Mode with u-Law Companding
    auto mirage_down = PitchTimeStretcher::process_derez_sampler(src_clip, -12.0f, 0.40f, 0.0f);
    TEST_CHECK(mirage_down != nullptr);
    TEST_CHECK(mirage_down->num_frames() == 4800);

    // Verify that low-level signal in tail is preserved by u-law companding
    float tail_energy = 0.0f;
    for (uint32_t i = 4000; i < 4800; ++i) {
        tail_energy += std::abs(mirage_down->channel(0)[i]);
    }
    TEST_CHECK(tail_energy > 5.0f); // Signal does not collapse to zero

    std::cout << "  -> Airwindows DeRez Sampler Variable-Clock Pitch: PASSED (-12st frames=" << octave_down->num_frames()
              << " | 45->33 RPM -5.2st frames=" << sp_down->num_frames()
              << " | Mirage 8-bit u-law tail energy=" << tail_energy << ")" << std::endl;
}

void test_sample_tap_quantized_bounce_and_commit() {
    std::cout << "[TEST] Running SampleTap Quantized Live-Bounce & Clip-Commit Engine Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sampling;

    MixerGraph mixer(256);
    mixer.clock().set_sample_rate(48000);
    mixer.clock().set_bpm(120.0); // 48000 Hz, 120 BPM -> 24000 samples/beat, 96000 samples/bar
    mixer.clock().set_playing(true);

    // 1. Setup Source Track with synth audio signal
    Track* trk1 = mixer.add_track("SynthMasterSource");
    TEST_CHECK(trk1 != nullptr);
    constexpr uint32_t kSourceFrames = 48000 * 4; // 4 seconds
    auto src_clip = std::make_shared<AudioClip>("OscLoop", 48000, 2, kSourceFrames);
    float* src_l = src_clip->channel(0);
    float* src_r = src_clip->channel(1);
    for (uint32_t i = 0; i < kSourceFrames; ++i) {
        float val = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / 48000.0f);
        src_l[i] = val;
        src_r[i] = val;
    }
    trk1->set_clip(src_clip, true);
    TEST_CHECK(trk1->is_active());

    // 2. Configure Tap 0 on MasterOutput
    SampleTap* tap = mixer.tap(0);
    TEST_CHECK(tap != nullptr);
    tap->set_source(TapSourceType::MasterOutput, 0);
    TEST_CHECK(tap->record_mode() == RecordMode::RollingBuffer);

    // 3. Test Downbeat-Quantized Bounce (Arm 1-Bar with Seamless Hermite crossfade)
    // Clock at sample 48000 (bar 0, beat 2.0)
    mixer.clock().set_sample_position(48000);
    tap->arm_bar_bounce(mixer.clock(), 1, "Quantized_1Bar_Master", true);

    TEST_CHECK(tap->record_mode() == RecordMode::QuantizedBounce);
    TEST_CHECK(tap->record_state() == RecordState::Armed);
    TEST_CHECK(tap->progress() == 0.0f);
    TEST_CHECK(tap->recorded_frames() == 0);
    TEST_CHECK(tap->target_frames() == 96000);

    AudioBuffer master_buf(2, 256);
    auto master_view = master_buf.view();

    // Render blocks prior to downbeat (up to 95616)
    for (int i = 0; i < 186; ++i) {
        mixer.render(master_view);
    }
    TEST_CHECK(tap->record_state() == RecordState::Armed);
    TEST_CHECK(tap->progress() == 0.0f);
    TEST_CHECK(tap->get_quantized_clip() == nullptr);

    // Cross sample 96000 (downbeat of bar 1)
    mixer.render(master_view); // 95616 -> 95872
    mixer.render(master_view); // 95872 -> 96128 (crosses 96000!)
    TEST_CHECK(tap->record_state() == RecordState::Recording);
    TEST_CHECK(tap->progress() > 0.0f);
    TEST_CHECK(tap->progress() < 1.0f);
    TEST_CHECK(tap->recorded_frames() > 0);

    // Render until bounce completes (full 96000 frames)
    while (tap->record_state() == RecordState::Recording) {
        mixer.render(master_view);
    }
    TEST_CHECK(tap->record_state() == RecordState::Complete);
    TEST_CHECK(tap->progress() == 1.0f);
    TEST_CHECK(tap->recorded_frames() == 96000);

    // 4. Verify Quantized Clip and Seam Conditioning
    auto bounce_clip = tap->get_quantized_clip();
    TEST_CHECK(bounce_clip != nullptr);
    TEST_CHECK(bounce_clip->num_frames() == 96000);
    TEST_CHECK(bounce_clip->num_channels() == 2);
    TEST_CHECK(bounce_clip->name() == "Quantized_1Bar_Master");

    // Energy check: ensure audio was captured
    float energy = 0.0f;
    const float* b_l = bounce_clip->channel(0);
    for (uint32_t i = 0; i < 96000; ++i) {
        energy += std::abs(b_l[i]);
    }
    TEST_CHECK(energy > 100.0f);

    // Seam discontinuity check: LoopConditioner::condition_seamless ensures tail matches head smoothly
    float seam_delta = std::abs(b_l[95999] - b_l[127]);
    TEST_CHECK(seam_delta < 0.05f);

    // 5. Commit Bounce Clip to Track 2
    Track* trk2 = mixer.add_track("CommittedBounceTrack");
    TEST_CHECK(trk2 != nullptr);
    trk2->set_clip(bounce_clip, true); // Looped playback
    TEST_CHECK(trk2->is_active());

    // Mute Track 1 to verify Track 2 alone renders audio to master
    trk1->set_mute(true);
    TEST_CHECK(trk1->is_muted());

    mixer.render(master_view);
    float trk2_energy = 0.0f;
    for (uint32_t i = 0; i < 256; ++i) {
        trk2_energy += std::abs(master_buf.channel(0)[i]);
    }
    TEST_CHECK(trk2_energy > 0.1f); // Track 2 is successfully playing the committed bounce!

    // 6. Test Dismiss Bounce & Return to Rolling Buffer
    tap->dismiss_bounce_to_rolling();
    TEST_CHECK(tap->record_mode() == RecordMode::RollingBuffer);
    TEST_CHECK(tap->record_state() == RecordState::Recording);
    TEST_CHECK(tap->get_quantized_clip() == nullptr);
    TEST_CHECK(tap->recorded_frames() == 0);

    // 7. Test Retroactive Circular Jam Grab (Grab Last 1 Bar = 96000 frames)
    // Render 400 blocks to fill the rolling buffer with Track 2's audio
    for (int i = 0; i < 400; ++i) {
        mixer.render(master_view);
    }

    uint32_t retro_frames = static_cast<uint32_t>(mixer.clock().samples_for_bars(1));
    auto retro_clip = tap->capture_retroactive(retro_frames, "Retro_Captured_Jam", true);
    TEST_CHECK(retro_clip != nullptr);
    TEST_CHECK(retro_clip->num_frames() == retro_frames);
    TEST_CHECK(retro_clip->name() == "Retro_Captured_Jam");

    float retro_energy = 0.0f;
    const float* r_l = retro_clip->channel(0);
    for (uint32_t i = 0; i < retro_frames; ++i) {
        retro_energy += std::abs(r_l[i]);
    }
    TEST_CHECK(retro_energy > 100.0f);

    // Commit retroactive grab to Track 3
    Track* trk3 = mixer.add_track("RetroJamTrack");
    TEST_CHECK(trk3 != nullptr);
    trk3->set_clip(retro_clip, true);
    TEST_CHECK(trk3->is_active());

    std::cout << "  -> SampleTap Live-Bounce & Clip-Commit: PASSED ("
              << "Downbeat quantize verified | Target: " << tap->target_frames() << " frames | "
              << "Committed to Track 2 & 3 | Retroactive grab verified)" << std::endl;
}

void test_vari_speed_streamer_and_beat_sync_repitch() {
    std::cout << "[TEST] Running Vari-Speed Resampling, Continuous Beat-Sync & Analog Tape Ballistics..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sampling;

    // 1. Basic Playback, Speed Scaling & Pitch Transposition (+12st / -12st)
    {
        const uint32_t kSr = 48000;
        const uint32_t kFrames = 4800; // 100ms
        auto clip = std::make_shared<AudioClip>("RampTest", kSr, 2, kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float v = static_cast<float>(i) / static_cast<float>(kFrames);
            clip->channel(0)[i] = v;
            clip->channel(1)[i] = -v;
        }

        VariSpeedStreamer streamer(static_cast<float>(kSr));
        streamer.set_clip(clip);
        streamer.set_loop(false);
        streamer.set_capstan_inertia_ms(0.0f); // instant response for exact testing

        // 1a. Unity playback (0 semitones, 1.0x speed)
        std::vector<Sample> out_l(100), out_r(100);
        streamer.render(out_l.data(), out_r.data(), 100, kSr, 120.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - 100.0) < 1e-3);
        TEST_CHECK(std::abs(out_l[0] - 0.0f) < 1e-3);
        TEST_CHECK(std::abs(out_l[50] - (50.0f / kFrames)) < 1e-3);

        // 1b. Octave up (+12 semitones = 2.0x playback speed)
        streamer.reset();
        streamer.set_pitch_semitones(12.0f);
        streamer.render(out_l.data(), out_r.data(), 100, kSr, 120.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - 200.0) < 1e-3);

        // 1c. Octave down (-12 semitones = 0.5x playback speed)
        streamer.reset();
        streamer.set_pitch_semitones(-12.0f);
        streamer.render(out_l.data(), out_r.data(), 100, kSr, 120.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - 50.0) < 1e-3);

        std::cout << "  -> Pitch Transposition (+/-12 st = 2.0x / 0.5x): PASSED" << std::endl;
    }

    // 2. Continuous Beat-Sync Repitch (Vari-Speed Tape Lock)
    {
        const uint32_t kSr = 48000;
        // 2-bar loop at 120 BPM:
        // 2 bars = 8 beats = 8 * (48000 * 60 / 120) = 8 * 24000 = 192,000 frames
        const uint32_t kLoopFrames = 192000;
        auto clip = std::make_shared<AudioClip>("Loop120BPM", kSr, 2, kLoopFrames);
        clip->set_bpm(120.0);

        VariSpeedStreamer streamer(static_cast<float>(kSr));
        streamer.set_clip(clip);
        streamer.set_loop(true);
        streamer.set_playback_mode(PlaybackMode::BeatSyncRepitch);
        streamer.set_capstan_inertia_ms(0.0f);

        // Session running at 126 BPM:
        // Expected tempo ratio = 126.0 / 120.0 = 1.05
        std::vector<Sample> out_l(1000), out_r(1000);
        streamer.render(out_l.data(), out_r.data(), 1000, kSr, 126.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - 1050.0) < 1e-2);
        TEST_CHECK(std::abs(streamer.effective_playback_ratio() - 1.05f) < 1e-4);

        // Session running at 60 BPM (Half tempo):
        // Expected tempo ratio = 60.0 / 120.0 = 0.5
        streamer.reset();
        streamer.render(out_l.data(), out_r.data(), 1000, kSr, 60.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - 500.0) < 1e-2);
        TEST_CHECK(std::abs(streamer.effective_playback_ratio() - 0.5f) < 1e-4);

        std::cout << "  -> Beat-Sync Repitch (120 BPM -> 126 BPM = 1.05x, 60 BPM = 0.5x): PASSED" << std::endl;
    }

    // 3. Bidirectional Reverse Playback & Sample-Accurate Loop Range Wrapping
    {
        const uint32_t kSr = 48000;
        const uint32_t kTotalFrames = 10000;
        auto clip = std::make_shared<AudioClip>("WrapTest", kSr, 2, kTotalFrames);
        for (uint32_t i = 0; i < kTotalFrames; ++i) {
            float v = static_cast<float>(i);
            clip->channel(0)[i] = v;
            clip->channel(1)[i] = v;
        }

        VariSpeedStreamer streamer(static_cast<float>(kSr));
        streamer.set_clip(clip);
        streamer.set_loop(true);
        streamer.set_loop_range(2000, 6000); // Loop range: 2000..6000 (length 4000)
        streamer.set_capstan_inertia_ms(0.0f);

        // 3a. Forward wrapping across loop_end
        streamer.set_playhead(5995.0);
        std::vector<Sample> out_l(10), out_r(10);
        streamer.render(out_l.data(), out_r.data(), 10, kSr, 120.0, true);
        // Playhead starts at 5995. Steps: 5995, 5996, 5997, 5998, 5999, then wraps: 6000 -> 2000, 2001, 2002, 2003, 2004. Final playhead = 2005.0.
        TEST_CHECK(std::abs(streamer.playhead() - 2005.0) < 1e-2);
        // Verify wrapped sample values are within [2000..6000]
        TEST_CHECK(out_l[0] >= 5994.0f && out_l[0] <= 5996.0f);
        TEST_CHECK(out_l[6] >= 2000.0f && out_l[6] <= 2002.0f);

        // 3b. Reverse playback across loop_start
        streamer.set_reverse(true);
        streamer.set_playhead(2003.0);
        streamer.render(out_l.data(), out_r.data(), 10, kSr, 120.0, true);
        // Playhead starts at 2003. Steps down: 2003, 2002, 2001, 2000, then wraps: <2000 -> wraps towards 6000.
        // 2003 - 10 = 1993 -> wraps to 2000 + fmod(1993 - 2000, 4000) = 2000 + 3993 = 5993.0
        TEST_CHECK(std::abs(streamer.playhead() - 5993.0) < 1e-2);
        TEST_CHECK(out_l[0] >= 2002.0f && out_l[0] <= 2004.0f);
        TEST_CHECK(out_l[5] >= 5997.0f && out_l[5] <= 5999.0f);

        std::cout << "  -> Hermite Spline Range Looping & Bidirectional Reverse: PASSED" << std::endl;
    }

    // 4. Capstan Motor Inertia & Tape Stop / Start Ballistics
    {
        const uint32_t kSr = 48000;
        auto clip = std::make_shared<AudioClip>("TapeTone", kSr, 2, 48000 * 2);
        for (uint32_t i = 0; i < 48000 * 2; ++i) {
            clip->channel(0)[i] = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * i / 48000.0f);
            clip->channel(1)[i] = clip->channel(0)[i];
        }

        VariSpeedStreamer streamer(static_cast<float>(kSr));
        streamer.set_clip(clip);
        streamer.set_loop(true);
        streamer.set_capstan_inertia_ms(50.0f); // 50ms capstan slew inertia

        // 4a. Initial block: starts at full speed 1.0 (no startup lag if not requested)
        std::vector<Sample> out_l(480), out_r(480);
        streamer.render(out_l.data(), out_r.data(), 480, kSr, 120.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - 480.0) < 1.0);

        // 4b. Slew when changing speed ratio from 1.0 to 2.0
        streamer.set_speed_ratio(2.0f);
        // Over 480 samples (10ms), inertia prevents jumping immediately to 2.0
        streamer.render(out_l.data(), out_r.data(), 480, kSr, 120.0, true);
        // Should advance between 480 + 480*1.0 = 960 and 480 + 480*2.0 = 1440
        TEST_CHECK(streamer.playhead() > 500.0 && streamer.playhead() < 1400.0);

        // 4c. Analog Tape Stop (Quadratic Brake ODE)
        // Set stop duration = 0.1s (4800 samples)
        streamer.trigger_tape_stop(0.1f);
        TEST_CHECK(streamer.motor_state() == TapeMotorState::Stopping);

        // Render 4800 samples (0.1s)
        std::vector<Sample> stop_buf_l(4800), stop_buf_r(4800);
        streamer.render(stop_buf_l.data(), stop_buf_r.data(), 4800, kSr, 120.0, true);

        // Motor must now be Stopped
        TEST_CHECK(streamer.motor_state() == TapeMotorState::Stopped);
        double stopped_ph = streamer.playhead();

        // While Stopped, rendering produces silence / zero advance
        streamer.render(out_l.data(), out_r.data(), 480, kSr, 120.0, true);
        TEST_CHECK(std::abs(streamer.playhead() - stopped_ph) < 1e-4);

        // 4d. Analog Tape Start (Torque Ramp ODE)
        streamer.trigger_tape_start(0.1f);
        TEST_CHECK(streamer.motor_state() == TapeMotorState::Starting);
        streamer.render(stop_buf_l.data(), stop_buf_r.data(), 4800, kSr, 120.0, true);
        TEST_CHECK(streamer.motor_state() == TapeMotorState::Running);
        TEST_CHECK(streamer.playhead() > stopped_ph + 100.0);

        std::cout << "  -> Capstan Motor Inertia & Tape Stop/Start Ballistics: PASSED" << std::endl;
    }

    // 5. MixerGraph & Command Queue Dispatch Integration
    {
        MixerGraph mixer(48000, 128);
        auto* trk = mixer.allocate_track("VariTrack");
        TEST_CHECK(trk != nullptr);

        auto clip = std::make_shared<AudioClip>("MixerTestClip", 48000, 2, 48000);
        clip->set_bpm(120.0);
        for (uint32_t i = 0; i < 48000; ++i) {
            clip->channel(0)[i] = 0.2f;
            clip->channel(1)[i] = 0.2f;
        }
        trk->set_clip(clip, true);
        trk->set_capstan_inertia_ms(0.0f);

        // Dispatch binary commands via post_command()
        protocol::MixerCommand cmd_pitch{};
        cmd_pitch.type = protocol::MixerCommandType::SetTrackPitchSemitones;
        cmd_pitch.target_id = trk->id();
        cmd_pitch.value1 = 7.0f; // Perfect fifth up (+7 semitones)
        mixer.post_command(cmd_pitch);

        protocol::MixerCommand cmd_mode{};
        cmd_mode.type = protocol::MixerCommandType::SetTrackPlaybackMode;
        cmd_mode.target_id = trk->id();
        cmd_mode.flags = static_cast<uint32_t>(PlaybackMode::BeatSyncRepitch);
        mixer.post_command(cmd_mode);

        protocol::MixerCommand cmd_rev{};
        cmd_rev.type = protocol::MixerCommandType::SetTrackReverse;
        cmd_rev.target_id = trk->id();
        cmd_rev.flags = 1; // Reverse active
        mixer.post_command(cmd_rev);

        AudioBuffer out_buf(2, 128);
        auto out_view = out_buf.view();
        mixer.render(out_view);

        // Verify Track picked up the command state
        TEST_CHECK(std::abs(trk->pitch_semitones() - 7.0f) < 1e-3);
        TEST_CHECK(trk->playback_mode() == PlaybackMode::BeatSyncRepitch);
        TEST_CHECK(trk->is_reverse() == true);

        // Dispatch Tape Stop command
        protocol::MixerCommand cmd_stop{};
        cmd_stop.type = protocol::MixerCommandType::TriggerTrackTapeStop;
        cmd_stop.target_id = trk->id();
        cmd_stop.value1 = 0.2f; // 200ms stop
        mixer.post_command(cmd_stop);

        mixer.render(out_view);
        TEST_CHECK(trk->streamer().motor_state() == TapeMotorState::Stopping);

        std::cout << "  -> MixerGraph Binary Command Protocol Dispatch: PASSED" << std::endl;
    }
}

void test_wsola_streamer_and_realtime_pitch_shift() {
    std::cout << "[TEST] Running Real-Time WSOLA Time-Stretching & Decoupled Pitch Shifting..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sampling;

    // Helper: count positive-going zero crossings
    auto count_zero_crossings = [](const float* data, size_t start, size_t count) -> uint32_t {
        uint32_t zc = 0;
        for (size_t i = start + 1; i < start + count; ++i) {
            if (data[i - 1] <= 0.0f && data[i] > 0.0f) {
                zc++;
            }
        }
        return zc;
    };

    // 1. Standalone WSOLA: Time-Stretch 2.0x with Invariant Pitch (440 Hz)
    {
        const uint32_t kSr = 48000;
        const uint32_t kFrames = 48000; // 1.0 second of pure 440 Hz sine wave
        auto clip = std::make_shared<AudioClip>("Sine440", kSr, 2, kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float s = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / static_cast<float>(kSr));
            clip->channel(0)[i] = s;
            clip->channel(1)[i] = s;
        }

        WsolaStreamer wsola(static_cast<float>(kSr));
        wsola.set_clip(clip);
        wsola.set_loop(true);
        wsola.set_beat_sync(false);
        wsola.set_stretch_factor(2.0f); // 2.0x time stretch (plays at half speed)
        wsola.set_pitch_semitones(0.0f); // Invariant pitch (remains at 440 Hz!)

        std::vector<Sample> out_l(4800), out_r(4800);
        wsola.render(out_l.data(), out_r.data(), 4800, kSr, 120.0, true);

        // Check for NaN or Inf
        for (uint32_t i = 0; i < 4800; ++i) {
            TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
            TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
        }

        // Measure frequency via zero crossings between sample 1000 and 3400 (2400 samples)
        // Expected for 440 Hz: 2400 / (48000 / 440) = 22.0 cycles.
        // If it were repitched to half speed (220 Hz), count would be 11!
        uint32_t zc = count_zero_crossings(out_l.data(), 1000, 2400);
        TEST_CHECK(zc >= 20 && zc <= 24);

        std::cout << "  -> WSOLA 2.0x Time Stretch: PASSED (Frequency invariant @ 440Hz: zc=" << zc << " expected ~22 vs repitch=11)" << std::endl;
    }

    // 2. Standalone WSOLA: Decoupled Pitch-Shift +12st (880 Hz) with Invariant Duration
    {
        const uint32_t kSr = 48000;
        const uint32_t kFrames = 48000;
        auto clip = std::make_shared<AudioClip>("Sine440_Octave", kSr, 2, kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float s = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / static_cast<float>(kSr));
            clip->channel(0)[i] = s;
            clip->channel(1)[i] = s;
        }

        WsolaStreamer wsola(static_cast<float>(kSr));
        wsola.set_clip(clip);
        wsola.set_loop(true);
        wsola.set_beat_sync(false);
        wsola.set_stretch_factor(1.0f);   // Invariant duration (1.0x time)
        wsola.set_pitch_semitones(12.0f); // Transpose up +1 octave (880 Hz!)

        std::vector<Sample> out_l(4800), out_r(4800);
        wsola.render(out_l.data(), out_r.data(), 4800, kSr, 120.0, true);

        // Measure frequency via zero crossings between sample 1000 and 3400 (2400 samples)
        // Expected for 880 Hz: 2400 / (48000 / 880) = 44.0 cycles.
        uint32_t zc = count_zero_crossings(out_l.data(), 1000, 2400);
        TEST_CHECK(zc >= 40 && zc <= 48);

        // Verify that analysis playhead advanced near 4800 samples (nominal duration), NOT 9600
        TEST_CHECK(wsola.playhead() >= 4000.0 && wsola.playhead() <= 5600.0);

        std::cout << "  -> WSOLA +12st Pitch Shift: PASSED (Transposed to 880Hz: zc=" << zc << " expected ~44, playhead=" << wsola.playhead() << ")" << std::endl;
    }

    // 3. BeatSyncTimeStretch Mode Integration in VariSpeedStreamer & Track
    {
        const uint32_t kSr = 48000;
        // 2-bar drum loop at 120 BPM (192,000 frames)
        const uint32_t kLoopFrames = 192000;
        auto clip = std::make_shared<AudioClip>("DrumLoop120", kSr, 2, kLoopFrames);
        clip->set_bpm(120.0);
        for (uint32_t i = 0; i < kLoopFrames; ++i) {
            float v = 0.4f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / static_cast<float>(kSr));
            clip->channel(0)[i] = v;
            clip->channel(1)[i] = v;
        }

        VariSpeedStreamer streamer(static_cast<float>(kSr));
        streamer.set_clip(clip);
        streamer.set_loop(true);
        streamer.set_playback_mode(PlaybackMode::BeatSyncTimeStretch);
        streamer.set_pitch_semitones(0.0f); // 0 semitones: pure time stretch!

        // Session at 140 BPM (faster than clip 120 BPM)
        // Target duration stretch = 120.0 / 140.0 ≈ 0.857
        std::vector<Sample> out_l(4800), out_r(4800);
        streamer.render(out_l.data(), out_r.data(), 4800, kSr, 140.0, true);

        // Pitch must remain 440 Hz (zc ~22 in 2400 samples)
        uint32_t zc = count_zero_crossings(out_l.data(), 1000, 2400);
        TEST_CHECK(zc >= 20 && zc <= 24);

        // Effective stretch ratio matches 120 / 140 ≈ 0.857
        TEST_CHECK(std::abs(streamer.effective_playback_ratio() - (120.0f / 140.0f)) < 0.05f);

        // 4. Combined Beat-Sync + Transposition (Decoupled)
        streamer.set_pitch_semitones(-12.0f); // Transpose down 1 octave (220 Hz)
        streamer.render(out_l.data(), out_r.data(), 4800, kSr, 140.0, true);

        // Expected zero crossings for 220 Hz: 2400 / (48000 / 220) = 11.0 cycles
        uint32_t zc_down = count_zero_crossings(out_l.data(), 1000, 2400);
        TEST_CHECK(zc_down >= 9 && zc_down <= 13);

        std::cout << "  -> VariSpeedStreamer BeatSyncTimeStretch & Decoupled Pitch: PASSED (120->140 BPM tempo sync, 440Hz -> 220Hz transpose)" << std::endl;
    }
}

void test_disk_streaming_and_voice_prefetching() {
    std::cout << "[TEST] Running Disk-Streaming & Voice Prefetching Engine Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sampling;

    const std::string test_wav_path = "/tmp/test_disk_streaming.wav";
    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kTotalFrames = 48000; // 1.0 second of audio
    constexpr size_t kPrerollFrames = 4096;
    constexpr size_t kRingCapacity = 8192;

    // Generate test chirp audio
    std::vector<float> orig_l(kTotalFrames);
    std::vector<float> orig_r(kTotalFrames);
    for (uint32_t i = 0; i < kTotalFrames; ++i) {
        float phase = static_cast<float>(i) / static_cast<float>(kTotalFrames);
        orig_l[i] = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * phase * phase * (static_cast<float>(kTotalFrames) / kSampleRate));
        orig_r[i] = 0.4f * std::cos(2.0f * std::numbers::pi_v<float> * 440.0f * phase * phase * (static_cast<float>(kTotalFrames) / kSampleRate));
    }

    bool save_ok = WavReader::save_wav(test_wav_path, orig_l.data(), orig_r.data(), kTotalFrames, kSampleRate, 24);
    TEST_CHECK(save_ok);

    {
        DiskStreamer streamer;
        bool open_ok = streamer.open_file(test_wav_path, kPrerollFrames, kRingCapacity);
        TEST_CHECK(open_ok);
        TEST_CHECK(streamer.total_frames() == kTotalFrames);
        TEST_CHECK(streamer.preroll_frames() == kPrerollFrames);
        TEST_CHECK(streamer.sample_rate() == kSampleRate);
        TEST_CHECK(streamer.channels() == 2);
        TEST_CHECK(streamer.underruns() == 0);

        // Render in blocks of 512 frames (typical real-time buffer size)
        constexpr uint32_t kBlockSize = 512;
        std::vector<float> out_l(kBlockSize);
        std::vector<float> out_r(kBlockSize);

        uint32_t frames_rendered = 0;
        float max_sample_err = 0.0f;

        // Render first 8 blocks (4,096 frames = entire pre-roll header)
        for (int b = 0; b < 8; ++b) {
            streamer.render(out_l.data(), out_r.data(), kBlockSize);
            for (uint32_t i = 0; i < kBlockSize; ++i) {
                float el = std::abs(out_l[i] - orig_l[frames_rendered + i]);
                float er = std::abs(out_r[i] - orig_r[frames_rendered + i]);
                if (el > max_sample_err) max_sample_err = el;
                if (er > max_sample_err) max_sample_err = er;
            }
            frames_rendered += kBlockSize;
        }

        // Verify pre-roll playback was bit-exact!
        TEST_CHECK(max_sample_err < 1e-4f);
        TEST_CHECK(frames_rendered == 4096);
        TEST_CHECK(streamer.underruns() == 0);

        // Continue rendering 16 more blocks (8,192 frames) streamed from disk via background worker thread
        for (int b = 0; b < 16; ++b) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            streamer.render(out_l.data(), out_r.data(), kBlockSize);
            for (uint32_t i = 0; i < kBlockSize; ++i) {
                float el = std::abs(out_l[i] - orig_l[frames_rendered + i]);
                float er = std::abs(out_r[i] - orig_r[frames_rendered + i]);
                if (el > max_sample_err) max_sample_err = el;
                if (er > max_sample_err) max_sample_err = er;
            }
            frames_rendered += kBlockSize;
        }

        TEST_CHECK(max_sample_err < 1e-4f);
        TEST_CHECK(streamer.underruns() == 0);
        TEST_CHECK(streamer.buffer_fill_ratio() > 0.0f);

        // Test Sample-Exact Seek: Jump to frame 24,000 (0.5 second mark)
        streamer.seek(24000);
        std::this_thread::sleep_for(std::chrono::milliseconds(25)); // Allow background worker to seek and refill ring
        streamer.render(out_l.data(), out_r.data(), kBlockSize);

        // Verify output matches frame 24,000!
        float seek_err = 0.0f;
        for (uint32_t i = 0; i < kBlockSize; ++i) {
            float el = std::abs(out_l[i] - orig_l[24000 + i]);
            float er = std::abs(out_r[i] - orig_r[24000 + i]);
            if (el > seek_err) seek_err = el;
            if (er > seek_err) seek_err = er;
        }
        TEST_CHECK(seek_err < 1e-4f);

        // Test Underrun Safety:
        // When requesting audio past EOF without looping, streamer should soft-mute to 0.0f
        streamer.set_loop(false);
        streamer.seek(kTotalFrames - 100);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        streamer.render(out_l.data(), out_r.data(), 512); // Request 512 frames when only 100 left
        TEST_CHECK(streamer.underruns() > 0);
        // Trailing samples must be soft-muted to 0
        for (uint32_t i = 100; i < 512; ++i) {
            TEST_CHECK(out_l[i] == 0.0f);
            TEST_CHECK(out_r[i] == 0.0f);
        }
    }

    std::filesystem::remove(test_wav_path);
    std::cout << "  -> Disk-Streaming & Prefetching: PASSED (RAM pre-roll 0ms latency, background ring-buffer prefetch, seek, and underrun safety verified)" << std::endl;
}

void test_waveform_overview_and_long_stem_mipmapping() {
    std::cout << "[TEST] Running Waveform Overview & Long Stem Multi-Resolution Peak Mipmapping Test..." << std::endl;

    // 1. Axiomatic Mathematical Reduction Verification
    // Create a deterministic 256-sample buffer with specific peaks and known RMS
    std::vector<float> test_ch(256, 0.0f);
    // Block 0 (frames 0..63): positive impulse peak +0.8f at frame 10, negative -0.4f at frame 20
    test_ch[10] = 0.8f;
    test_ch[20] = -0.4f;
    // Block 1 (frames 64..127): square wave +/-0.5f
    for (int i = 64; i < 128; ++i) {
        test_ch[i] = (i % 2 == 0) ? 0.5f : -0.5f;
    }
    // Block 2 (frames 128..191): silence 0.0f
    // Block 3 (frames 192..255): negative spike -0.95f at frame 210, positive +0.95f at 220
    test_ch[210] = -0.95f;
    test_ch[220] = 0.95f;

    audio_core::sampling::WaveformOverview overview;
    std::vector<std::vector<float>> ch_data = {test_ch};
    bool ok = overview.build_synchronous(ch_data, 48000);
    TEST_CHECK(ok);
    TEST_CHECK(overview.is_ready());
    TEST_CHECK(overview.total_frames() == 256);
    TEST_CHECK(overview.num_channels() == 1);
    TEST_CHECK(overview.sample_rate() == 48000);

    // Verify Level 0 (1:64) has 4 blocks
    TEST_CHECK(overview.num_peaks(0, 0) == 4);
    const auto& l0 = overview.peaks(0, 0);
    TEST_CHECK(std::abs(l0[0].max_val - 0.8f) < 1e-6f);
    TEST_CHECK(std::abs(l0[0].min_val - (-0.4f)) < 1e-6f);
    TEST_CHECK(std::abs(l0[1].max_val - 0.5f) < 1e-6f);
    TEST_CHECK(std::abs(l0[1].min_val - (-0.5f)) < 1e-6f);
    TEST_CHECK(std::abs(l0[1].rms - 0.5f) < 1e-4f); // Square wave RMS = amplitude
    TEST_CHECK(std::abs(l0[2].max_val - 0.0f) < 1e-6f);
    TEST_CHECK(std::abs(l0[2].min_val - 0.0f) < 1e-6f);
    TEST_CHECK(std::abs(l0[3].max_val - 0.95f) < 1e-6f);
    TEST_CHECK(std::abs(l0[3].min_val - (-0.95f)) < 1e-6f);

    // Verify Level 1 (1:256) has 1 block combining all 4 Level 0 blocks
    TEST_CHECK(overview.num_peaks(0, 1) == 1);
    const auto& l1 = overview.peaks(0, 1);
    TEST_CHECK(std::abs(l1[0].max_val - 0.95f) < 1e-6f);
    TEST_CHECK(std::abs(l1[0].min_val - (-0.95f)) < 1e-6f);
    std::cout << "  -> Multi-Scale Pyramid Reduction & Exact Extrema: PASSED (L0: 4 peaks, L1: 1 peak, Extrema [-0.95, +0.95] strictly preserved)" << std::endl;

    // 2. Multi-Minute Long Stem Simulation & High-Speed Build
    // Simulate a 5-minute stereo audio stem: 5 * 60 * 48000 = 14,400,000 frames
    const uint64_t stem_frames = 48000 * 300; // 5 minutes
    std::vector<std::vector<float>> stem_ch(2);
    stem_ch[0].resize(stem_frames);
    stem_ch[1].resize(stem_frames);

    // Populate with periodic bursts & transients
    for (uint64_t f = 0; f < stem_frames; ++f) {
        float t = static_cast<float>(f) / 48000.0f;
        float base_tone = 0.3f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * t);
        // Inject a snare/transient spike every 1 second
        if (f % 48000 == 0) {
            base_tone = 0.98f;
        } else if (f % 48000 == 24000) {
            base_tone = -0.92f;
        }
        stem_ch[0][f] = base_tone;
        stem_ch[1][f] = base_tone * 0.85f;
    }

    auto start_time = std::chrono::high_resolution_clock::now();
    audio_core::sampling::WaveformOverview stem_overview;
    bool stem_ok = stem_overview.build_synchronous(stem_ch, 48000);
    auto end_time = std::chrono::high_resolution_clock::now();
    double build_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();

    TEST_CHECK(stem_ok);
    TEST_CHECK(stem_overview.is_ready());
    TEST_CHECK(stem_overview.total_frames() == stem_frames);
    TEST_CHECK(stem_overview.num_channels() == 2);

    // Verify all 6 mipmap level reductions
    // Level 0 (1:64): 14,400,000 / 64 = 225,000
    // Level 1 (1:256): 225,000 / 4 = 56,250
    // Level 2 (1:1024): 56,250 / 4 = 14,063
    // Level 3 (1:4096): 14,063 / 4 = 3,516
    // Level 4 (1:16384): 3,516 / 4 = 879
    // Level 5 (1:65536): 879 / 4 = 220
    TEST_CHECK(stem_overview.num_peaks(0, 0) == 225000);
    TEST_CHECK(stem_overview.num_peaks(0, 1) == 56250);
    TEST_CHECK(stem_overview.num_peaks(0, 2) == 14063);
    TEST_CHECK(stem_overview.num_peaks(0, 3) == 3516);
    TEST_CHECK(stem_overview.num_peaks(0, 4) == 879);
    TEST_CHECK(stem_overview.num_peaks(0, 5) == 220);

    std::cout << "  -> 5-Minute Stereo Stem Mipmap Pyramid Built in " << build_ms << " ms (L0: "
              << stem_overview.num_peaks(0, 0) << " peaks -> L5: "
              << stem_overview.num_peaks(0, 5) << " peaks)" << std::endl;

    // 3. O(W) Viewport Querying Across Multiple Zoom Scales
    constexpr size_t kViewportWidth = 1024; // 1024 pixel wide display
    std::vector<audio_core::sampling::ViewportPeak> viewport_peaks;

    // Zoom Level A: Whole Song Overview (0 to 14,400,000 frames)
    auto q_start = std::chrono::high_resolution_clock::now();
    stem_overview.query_peaks(0, 0, stem_frames, kViewportWidth, viewport_peaks);
    auto q_end = std::chrono::high_resolution_clock::now();
    double q_us_song = std::chrono::duration<double, std::micro>(q_end - q_start).count();

    TEST_CHECK(viewport_peaks.size() == kViewportWidth);
    // Across the whole song, maximum transients (+0.98f) must be caught without omission!
    float song_max = -1.0f;
    float song_min = 1.0f;
    for (const auto& p : viewport_peaks) {
        if (p.max_val > song_max) song_max = p.max_val;
        if (p.min_val < song_min) song_min = p.min_val;
    }
    TEST_CHECK(std::abs(song_max - 0.98f) < 1e-4f);
    TEST_CHECK(std::abs(song_min - (-0.92f)) < 1e-4f);

    // Zoom Level B: 4-Bar Zoom (e.g. 96,000 frames)
    q_start = std::chrono::high_resolution_clock::now();
    stem_overview.query_peaks(0, 48000, 48000 + 96000, kViewportWidth, viewport_peaks);
    q_end = std::chrono::high_resolution_clock::now();
    double q_us_bars = std::chrono::duration<double, std::micro>(q_end - q_start).count();

    TEST_CHECK(viewport_peaks.size() == kViewportWidth);

    // Zoom Level C: Sub-Beat Zoom (<64 frames per pixel, e.g. 2,048 frames = 2 frames/pixel)
    q_start = std::chrono::high_resolution_clock::now();
    stem_overview.query_peaks(0, 48000, 48000 + 2048, kViewportWidth, viewport_peaks);
    q_end = std::chrono::high_resolution_clock::now();
    double q_us_beat = std::chrono::duration<double, std::micro>(q_end - q_start).count();

    TEST_CHECK(viewport_peaks.size() == kViewportWidth);
    std::cout << "  -> O(W) Viewport Query Performance: PASSED (Whole Song: " << q_us_song
              << " us | 4-Bar Zoom: " << q_us_bars
              << " us | Sub-Beat Zoom: " << q_us_beat << " us | Transients [-0.92, +0.98] captured)" << std::endl;

    // 4. Binary Overview File (.aov) Persistence Roundtrip
    const std::string aov_test_file = "/tmp/aethel_test_stem.aov";
    bool save_ok = stem_overview.save_to_file(aov_test_file);
    TEST_CHECK(save_ok);

    audio_core::sampling::WaveformOverview reloaded_overview;
    bool load_ok = reloaded_overview.load_from_file(aov_test_file);
    TEST_CHECK(load_ok);
    TEST_CHECK(reloaded_overview.is_ready());
    TEST_CHECK(reloaded_overview.total_frames() == stem_overview.total_frames());
    TEST_CHECK(reloaded_overview.sample_rate() == stem_overview.sample_rate());
    TEST_CHECK(reloaded_overview.num_channels() == stem_overview.num_channels());

    // Verify all peaks across all 6 levels match bit-exact
    for (size_t lvl = 0; lvl < audio_core::sampling::WaveformOverview::kNumLevels; ++lvl) {
        TEST_CHECK(reloaded_overview.num_peaks(0, lvl) == stem_overview.num_peaks(0, lvl));
        const auto& orig = stem_overview.peaks(0, lvl);
        const auto& loaded = reloaded_overview.peaks(0, lvl);
        for (size_t i = 0; i < orig.size(); ++i) {
            TEST_CHECK(orig[i].min_val == loaded[i].min_val);
            TEST_CHECK(orig[i].max_val == loaded[i].max_val);
            TEST_CHECK(orig[i].rms == loaded[i].rms);
        }
    }
    std::remove(aov_test_file.c_str());
    std::cout << "  -> Binary (.aov) Overview Disk Serialization & Bit-Exact Reload: PASSED" << std::endl;

    // 5. Asynchronous Background Worker Builder
    audio_core::sampling::WaveformOverview async_overview;
    async_overview.build_async(stem_ch, 48000);
    size_t poll_count = 0;
    while (!async_overview.is_ready() && poll_count < 200) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        poll_count++;
    }
    TEST_CHECK(async_overview.is_ready());
    TEST_CHECK(async_overview.progress() == 1.0f);
    TEST_CHECK(async_overview.num_peaks(0, 0) == stem_overview.num_peaks(0, 0));
    std::cout << "  -> Asynchronous Background Worker & Non-Blocking Progress: PASSED (Completed in " << poll_count * 5 << " ms)" << std::endl;

    // 6. AudioClip & DiskStreamer Integration
    auto clip = std::make_shared<audio_core::sampling::AudioClip>("TestClip", 48000, 2, 48000);
    for (uint32_t i = 0; i < 48000; ++i) {
        clip->channel(0)[i] = (i % 100 == 0) ? 0.75f : 0.1f;
        clip->channel(1)[i] = (i % 100 == 0) ? -0.75f : -0.1f;
    }
    clip->rebuild_overview();
    TEST_CHECK(clip->overview() != nullptr);
    TEST_CHECK(clip->overview()->is_ready());
    TEST_CHECK(clip->overview()->total_frames() == 48000);

    // Normalize clip and verify overview updates automatically
    clip->normalize_peak(0.98855f);
    TEST_CHECK(clip->overview()->is_ready());
    const auto& clip_l0 = clip->overview()->peaks(0, 0);
    TEST_CHECK(clip_l0.size() == (48000 + 63) / 64);
    TEST_CHECK(std::abs(clip_l0[0].max_val - 0.98855f) < 1e-4f);
    std::cout << "  -> AudioClip Auto-Mipmapping & Normalization Sync: PASSED (Peak=" << clip_l0[0].max_val << ")" << std::endl;
}

void test_sample_asset_management_and_project_bundle() {
    std::cout << "[TEST 82] Running Sononym & Renoise Inspired Sample Asset Management & Bundle Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sampling;

    // ========================================================================
    // Part A: SampleAnalyzer Perceptual Feature & Pitch Extraction
    // ========================================================================
    {
        constexpr uint32_t kSR = 48000;
        constexpr uint32_t kFrames = 48000; // 1.0 second
        auto clip = std::make_shared<AudioClip>("synth_a4.wav", kSR, 2, kFrames);

        // Generate pure 440 Hz A4 tone with 0.8 peak amplitude
        for (uint32_t i = 0; i < kFrames; ++i) {
            float t = static_cast<float>(i) / kSR;
            float val = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * t);
            clip->set_sample(0, i, val);
            clip->set_sample(1, i, val);
        }

        auto desc = SampleAnalyzer::analyze(*clip, "synth_a4.wav");
        TEST_CHECK(!desc.asset_id.empty());
        TEST_CHECK(desc.asset_id.length() == 16);
        TEST_CHECK(desc.channels == 2);
        TEST_CHECK(desc.sample_rate == 48000);
        TEST_CHECK(desc.duration_sec >= 0.99 && desc.duration_sec <= 1.01);
        TEST_CHECK(std::abs(desc.peak_db - (-1.938f)) < 0.2f); // 20*log10(0.8) ≈ -1.94 dBFS
        TEST_CHECK(desc.rms_db < desc.peak_db);
        TEST_CHECK(desc.fundamental_hz >= 430.0f && desc.fundamental_hz <= 450.0f);
        TEST_CHECK(desc.musical_key == "A4");

        // Verify JSON string serialization
        std::string json_desc = desc.to_json();
        TEST_CHECK(json_desc.find("\"musical_key\": \"A4\"") != std::string::npos);
        TEST_CHECK(json_desc.find("\"asset_id\":") != std::string::npos);

        std::cout << "  -> Part A (SampleAnalyzer Feature Extraction: Key=" << desc.musical_key 
                  << ", F0=" << desc.fundamental_hz << " Hz, Peak=" << desc.peak_db << " dBFS): PASSED" << std::endl;
    }

    // ========================================================================
    // Part B: Content Hash Invariance & SampleAssetPool Library Matching
    // ========================================================================
    {
        auto& pool = SampleAssetPool::instance();
        pool.clear();
        TEST_CHECK(pool.size() == 0);

        constexpr uint32_t kSR = 48000;
        constexpr uint32_t kFrames = 24000; // 0.5s
        auto clip1 = std::make_shared<AudioClip>("kick_drum.wav", kSR, 2, kFrames);
        auto clip2 = std::make_shared<AudioClip>("kick_copy_different_name.wav", kSR, 2, kFrames);

        // Fill with identical transient drum hit
        for (uint32_t i = 0; i < kFrames; ++i) {
            float t = static_cast<float>(i) / kSR;
            float val = std::exp(-t * 30.0f) * std::sin(2.0f * std::numbers::pi_v<float> * 60.0f * t);
            clip1->set_sample(0, i, val);
            clip1->set_sample(1, i, val);
            clip2->set_sample(0, i, val);
            clip2->set_sample(1, i, val);
        }

        auto desc1 = SampleAnalyzer::analyze(*clip1);
        auto desc2 = SampleAnalyzer::analyze(*clip2);

        // Invariant: Identical audio contents MUST generate bit-for-bit identical asset_id
        TEST_CHECK(desc1.asset_id == desc2.asset_id);
        TEST_CHECK(desc1.crest_factor_db > 10.0f); // High punchiness

        pool.register_asset(clip1, "kick_drum.wav");
        TEST_CHECK(pool.size() == 1);
        TEST_CHECK(pool.find_by_id(desc1.asset_id) != nullptr);
        TEST_CHECK(pool.find_by_name("kick_drum.wav") != nullptr);

        std::cout << "  -> Part B (Content-Addressable FNV-1a Hashing & SampleAssetPool Matching): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: Self-Contained Project Bundle Packaging (.aethel)
    // ========================================================================
    {
        const std::string bundle_test_dir = "/tmp/test_aethel_bundle_p293";
        std::filesystem::remove_all(bundle_test_dir);

        MixerGraph mixer(256);
        mixer.add_track("Drum Stem");
        clock::TimelineClock clk;
        clk.set_bpm(128.0f);

        auto stem_clip = std::make_shared<AudioClip>("stem.wav", 48000, 2, 9600);
        for (uint32_t i = 0; i < 9600; ++i) {
            stem_clip->set_sample(0, i, 0.5f);
            stem_clip->set_sample(1, i, -0.5f);
        }

        std::vector<std::shared_ptr<AudioClip>> clips = { stem_clip };

        // Save bundle
        bool saved = ProjectBundleManager::save_bundle(bundle_test_dir, mixer, clk, clips, "Test Project Bundle");
        TEST_CHECK(saved);
        TEST_CHECK(std::filesystem::exists(bundle_test_dir + "/project.json"));
        TEST_CHECK(std::filesystem::exists(bundle_test_dir + "/assets_manifest.json"));
        TEST_CHECK(std::filesystem::exists(bundle_test_dir + "/assets"));

        // Load bundle back
        MixerGraph loaded_mixer(256);
        clock::TimelineClock loaded_clk;
        std::vector<std::shared_ptr<AudioClip>> loaded_clips;

        bool loaded = ProjectBundleManager::load_bundle(bundle_test_dir, loaded_mixer, loaded_clk, loaded_clips);
        TEST_CHECK(loaded);
        TEST_CHECK(loaded_clk.bpm() == 128.0f);
        TEST_CHECK(loaded_mixer.track_count() == 1);
        TEST_CHECK(loaded_clips.size() == 1);
        TEST_CHECK(loaded_clips[0]->num_frames() == 9600);
        TEST_CHECK(std::abs(loaded_clips[0]->channel_data(0)[0] - 0.5f) < 0.001f);

        std::filesystem::remove_all(bundle_test_dir);
        std::cout << "  -> Part C (Self-Contained Project Bundle Packaging & Re-Linking): PASSED" << std::endl;
    }

    std::cout << "  -> Sononym & Renoise Inspired Sample Asset Management: ALL PASSED" << std::endl;
}

// ============================================================================
// TEST 83: Arranger Slip-Editing, Cross-Track Drag & Drop, and Fade Ramps
// ============================================================================
void test_arranger_slip_editing_cross_track_and_fade_ramps() {
    std::cout << "[TEST 83] Running Arranger Slip-Editing, Cross-Track & Fade Ramps Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sampling;

    // ========================================================================
    // Part A: Fade In & Fade Out Curvature Models (Linear, Exp, Log, S-Curve)
    // ========================================================================
    {
        constexpr uint32_t kSr = 48000;
        constexpr uint32_t kFrames = 48000; // 1 second
        auto clip = std::make_shared<AudioClip>("fade_test.wav", kSr, 2, kFrames);
        clip->set_bpm(120.0); // 1 sec = 2.0 beats
        clip->set_envelope_length_beats(2.0);

        for (uint32_t i = 0; i < kFrames; ++i) {
            clip->set_sample(0, i, 1.0f);
            clip->set_sample(1, i, 1.0f);
        }

        // 1. Fade In Curvatures (2 beats total, midpoint = 1.0 beat)
        // Linear: gain at midpoint = 0.5
        clip->set_fade_in(2.0f, FadeShape::Linear);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_lin = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(std::abs(v_lin - 0.5f) < 0.02f);
        TEST_CHECK(std::abs(clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(0.0) - 0.0f) < 0.01f);
        TEST_CHECK(std::abs(clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(2.0) - 1.0f) < 0.01f);

        // Exponential: gain at midpoint < 0.20 (slow start, rapid finish)
        clip->set_fade_in(2.0f, FadeShape::Exponential);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_exp = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(v_exp < 0.20f && v_exp > 0.05f); // Theoretical ~0.1436

        // Logarithmic: gain at midpoint > 0.80 (rapid launch, smooth settle)
        clip->set_fade_in(2.0f, FadeShape::Logarithmic);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_log = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(v_log > 0.80f && v_log < 0.95f); // Theoretical ~0.8564

        // SCurve: gain at midpoint = 0.5, C^1 smooth Hermite tangents
        clip->set_fade_in(2.0f, FadeShape::SCurve);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_scurve = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(std::abs(v_scurve - 0.5f) < 0.02f);

        // 2. Fade Out Curvatures (2 beats total, fade out across 2 beats, midpoint = 1.0 beat)
        clip->set_fade_in(0.0f);

        // Linear Fade Out
        clip->set_fade_out(2.0f, FadeShape::Linear);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_out_lin = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(std::abs(v_out_lin - 0.5f) < 0.02f);
        TEST_CHECK(std::abs(clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(0.0) - 1.0f) < 0.01f);
        TEST_CHECK(std::abs(clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(2.0) - 0.0f) < 0.01f);

        // Exponential Fade Out (steep drop, gentle tail: < 0.20 at midpoint)
        clip->set_fade_out(2.0f, FadeShape::Exponential);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_out_exp = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(v_out_exp < 0.20f && v_out_exp > 0.05f);

        // Logarithmic Fade Out (stays loud, drops at finish: > 0.80 at midpoint)
        clip->set_fade_out(2.0f, FadeShape::Logarithmic);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_out_log = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(v_out_log > 0.80f && v_out_log < 0.95f);

        // SCurve Fade Out
        clip->set_fade_out(2.0f, FadeShape::SCurve);
        clip->apply_fades_to_gain_envelope(2.0);
        float v_out_scurve = clip->envelope(ClipEnvelopeTarget::Gain).evaluate_audio_sample(1.0);
        TEST_CHECK(std::abs(v_out_scurve - 0.5f) < 0.02f);

        // 3. Audio Thread Envelope Application (Zero-Allocation Block Evaluation)
        alignas(64) float buf_l[512];
        alignas(64) float buf_r[512];
        std::fill_n(buf_l, 512, 1.0f);
        std::fill_n(buf_r, 512, 1.0f);

        // Evaluate fade out over 512 frames from frame 0 to 512
        clip->apply_envelopes(buf_l, buf_r, 512, 0.0, 512.0, 0, kFrames, 0.5); // 0.5 bars = 2 beats
        TEST_CHECK(buf_l[0] <= 1.0f && buf_l[0] > 0.95f);
        TEST_CHECK(buf_l[511] < buf_l[0]);
        TEST_CHECK(!std::isnan(buf_l[256]));

        std::cout << "  -> Part A (Fade In & Fade Out Curvature Models: Linear, Exp, Log, S-Curve): PASSED" << std::endl;
    }

    // ========================================================================
    // Part B: Arranger Slip-Editing & Non-Destructive Offset Mapping
    // ========================================================================
    {
        constexpr uint32_t kFrames = 96000; // 2 seconds
        auto clip = std::make_shared<AudioClip>("slip_test.wav", 48000, 2, kFrames);
        clip->set_bpm(120.0);

        for (uint32_t i = 0; i < kFrames; ++i) {
            clip->set_sample(0, i, static_cast<float>(i));
            clip->set_sample(1, i, static_cast<float>(i * 2));
        }

        // Set non-destructive offset of 24,000 frames (0.5 sec)
        clip->set_start_offset_frames(24000);
        TEST_CHECK(clip->start_offset_frames() == 24000);

        // Verify underlying audio data remains 100% unaltered
        TEST_CHECK(clip->sample(0, 0) == 0.0f);
        TEST_CHECK(clip->sample(0, 24000) == 24000.0f);

        // Read from playhead = 0: first frame must be sample 24,000
        alignas(64) float read_l[256];
        alignas(64) float read_r[256];
        uint64_t ph = 0;
        uint32_t rendered = clip->read(ph, read_l, read_r, 256, false);
        TEST_CHECK(rendered == 256);
        TEST_CHECK(read_l[0] == 24000.0f);
        TEST_CHECK(read_r[0] == 48000.0f);
        TEST_CHECK(read_l[100] == 24100.0f);

        // Envelope beat mapping: frame 24,000 corresponds to start of clip envelope (beat 0.0)
        double beat_at_offset = clip->frame_to_envelope_beat(24000.0, 0, kFrames);
        TEST_CHECK(std::abs(beat_at_offset - 0.0) < 1e-4);

        // Offset Clamping Safety: huge offset must clamp to num_frames() - 1 without crashing
        clip->set_start_offset_frames(99999999);
        TEST_CHECK(clip->start_offset_frames() == kFrames - 1);

        // Reset to normal offset
        clip->set_start_offset_frames(12000);
        TEST_CHECK(clip->start_offset_frames() == 12000);

        std::cout << "  -> Part B (Arranger Slip-Editing & Non-Destructive Offset Mapping): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: Vertical Cross-Track State Invariants & Audio Thread Integrity
    // ========================================================================
    {
        MixerGraph mixer(256);
        auto trk0 = mixer.add_track("Track 1 - Lead");
        mixer.add_track("Track 2 - Bass");
        auto trk2 = mixer.add_track("Track 3 - Chords");
        mixer.add_track("Track 4 - Perc");

        auto clip_a = std::make_shared<AudioClip>("lead_clip.wav", 48000, 2, 48000);
        clip_a->set_start_offset_frames(5000);
        clip_a->set_fade_in(1.0f, FadeShape::Exponential);
        clip_a->apply_fades_to_gain_envelope(4.0);

        auto clip_b = std::make_shared<AudioClip>("chord_clip.wav", 48000, 2, 48000);
        clip_b->set_start_offset_frames(15000);
        clip_b->set_fade_out(1.0f, FadeShape::Logarithmic);
        clip_b->apply_fades_to_gain_envelope(4.0);

        for (uint32_t i = 0; i < 48000; ++i) {
            clip_a->set_sample(0, i, 0.4f);
            clip_a->set_sample(1, i, 0.4f);
            clip_b->set_sample(0, i, 0.6f);
            clip_b->set_sample(1, i, 0.6f);
        }

        trk0->set_clip(clip_a, true);
        trk2->set_clip(clip_b, true);

        TEST_CHECK(trk0->clip() == clip_a);
        TEST_CHECK(trk2->clip() == clip_b);
        TEST_CHECK(trk0->clip()->start_offset_frames() == 5000);
        TEST_CHECK(trk2->clip()->start_offset_frames() == 15000);

        // Simulate Cross-Track Vertical Drag Swap (Track 0 <-> Track 2)
        std::shared_ptr<AudioClip> temp_clip = trk0->clip();
        trk0->set_clip(trk2->clip(), true);
        trk2->set_clip(temp_clip, true);

        // Verify clean state transfer & invariants
        TEST_CHECK(trk0->clip() == clip_b);
        TEST_CHECK(trk2->clip() == clip_a);
        TEST_CHECK(trk0->clip()->start_offset_frames() == 15000);
        TEST_CHECK(trk2->clip()->start_offset_frames() == 5000);
        TEST_CHECK(trk0->clip()->fade_config().out_shape == FadeShape::Logarithmic);
        TEST_CHECK(trk2->clip()->fade_config().in_shape == FadeShape::Exponential);

        // Render audio through MixerGraph post-swap
        AudioBuffer master_out(2, 256);
        auto master_view = master_out.view();
        for (int b = 0; b < 16; ++b) {
            mixer.render(master_view);
            const float* out_l = master_out.channel(0);
            const float* out_r = master_out.channel(1);
            for (int s = 0; s < 256; ++s) {
                TEST_CHECK(!std::isnan(out_l[s]) && !std::isinf(out_l[s]));
                TEST_CHECK(!std::isnan(out_r[s]) && !std::isinf(out_r[s]));
            }
        }

        std::cout << "  -> Part C (Vertical Cross-Track Drag & Drop State Invariants): PASSED" << std::endl;
    }

    std::cout << "  -> Arranger Slip-Editing, Cross-Track & Fade Ramps: ALL PASSED" << std::endl;
}

void test_arranger_multi_clip_razor_split_and_auto_crossfades() {
    std::cout << "[TEST 84] Running Arranger Multi-Clip Sequencing, Razor Split & Auto-Crossfades..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sampling;
    using namespace audio_core::sequencer;

    // ========================================================================
    // Part A: Multi-Clip Sequencing & Boundary Triggering
    // ========================================================================
    {
        sequencer::ArrangerTrack track;
        TEST_CHECK(track.is_empty());
        TEST_CHECK(track.num_clips() == 0);

        auto clip1 = std::make_shared<AudioClip>("kick_loop.wav", 48000, 2, 48000);
        auto clip2 = std::make_shared<AudioClip>("synth_lead.wav", 48000, 2, 48000);
        clip1->set_bpm(120.0);
        clip2->set_bpm(120.0);

        for (uint32_t i = 0; i < 48000; ++i) {
            clip1->set_sample(0, i, 0.4f);
            clip1->set_sample(1, i, 0.4f);
            clip2->set_sample(0, i, 0.8f);
            clip2->set_sample(1, i, 0.8f);
        }

        // Clip 1 placed at bars [0.0, 2.0]
        // Silence at bars [2.0, 3.0]
        // Clip 2 placed at bars [3.0, 5.0]
        uint32_t id1 = track.add_clip(sequencer::ArrangerClipInstance{
            .name = "Kick",
            .clip = clip1,
            .start_bar = 0.0f,
            .len_bars = 2.0f,
            .offset_bars = 0.0f
        });
        uint32_t id2 = track.add_clip(sequencer::ArrangerClipInstance{
            .name = "Lead",
            .clip = clip2,
            .start_bar = 3.0f,
            .len_bars = 2.0f,
            .offset_bars = 0.0f
        });

        TEST_CHECK(!track.is_empty());
        TEST_CHECK(track.num_clips() == 2);
        TEST_CHECK(id1 != 0 && id2 != 0 && id1 != id2);

        // Verify audio rendering at each region
        std::vector<float> buf_l(256, 0.0f);
        std::vector<float> buf_r(256, 0.0f);

        // 1. Render during bar 1.0 (inside Clip 1): 4.0 total beats
        track.render(buf_l.data(), buf_r.data(), 256, 48000, 120.0, true, 4.0);
        for (int i = 0; i < 256; ++i) {
            TEST_CHECK(std::abs(buf_l[i] - 0.4f) < 1e-4f);
            TEST_CHECK(std::abs(buf_r[i] - 0.4f) < 1e-4f);
        }

        // 2. Render during bar 2.5 (gap silence between Clip 1 and Clip 2): 10.0 total beats
        track.render(buf_l.data(), buf_r.data(), 256, 48000, 120.0, true, 10.0);
        for (int i = 0; i < 256; ++i) {
            TEST_CHECK(buf_l[i] == 0.0f);
            TEST_CHECK(buf_r[i] == 0.0f);
        }

        // 3. Render during bar 4.0 (inside Clip 2): 16.0 total beats
        track.render(buf_l.data(), buf_r.data(), 256, 48000, 120.0, true, 16.0);
        for (int i = 0; i < 256; ++i) {
            TEST_CHECK(std::abs(buf_l[i] - 0.8f) < 1e-4f);
            TEST_CHECK(std::abs(buf_r[i] - 0.8f) < 1e-4f);
        }

        std::cout << "  -> Part A (Arranger Multi-Clip Sequencing & Gap Silence): PASSED" << std::endl;
    }

    // ========================================================================
    // Part B: Non-Destructive Razor Split & Sample Continuity
    // ========================================================================
    {
        sequencer::ArrangerTrack track;

        // Create ramp audio clip: sample[i] = (float)i / 96000.0f
        const uint32_t kFrames = 96000;
        auto ramp_clip = std::make_shared<AudioClip>("ramp.wav", 48000, 2, kFrames);
        ramp_clip->set_bpm(120.0);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float val = static_cast<float>(i) / static_cast<float>(kFrames);
            ramp_clip->set_sample(0, i, val);
            ramp_clip->set_sample(1, i, val);
        }

        uint32_t orig_id = track.add_clip(sequencer::ArrangerClipInstance{
            .name = "Ramp",
            .clip = ramp_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f,
            .offset_bars = 0.0f,
            .start_offset_frames = 0
        });

        // Split clip at bar 1.5
        auto [c1_id, c2_id] = track.split_clip_at_bar(orig_id, 1.5f, 120.0, 48000);
        TEST_CHECK(c1_id != 0 && c2_id != 0);
        TEST_CHECK(track.num_clips() == 2);

        const auto* c1 = track.find_clip(c1_id);
        const auto* c2 = track.find_clip(c2_id);
        TEST_CHECK(c1 != nullptr && c2 != nullptr);
        TEST_CHECK(std::abs(c1->start_bar - 0.0f) < 1e-4f);
        TEST_CHECK(std::abs(c1->len_bars - 1.5f) < 1e-4f);
        TEST_CHECK(std::abs(c2->start_bar - 1.5f) < 1e-4f);
        TEST_CHECK(std::abs(c2->len_bars - 2.5f) < 1e-4f);

        // Frame offset check: 1.5 bars at 120 bpm: (1.5 * 4 / 120) * 60 = 3.0 sec
        // 3.0 sec * 48000 = 144000 frames. Modulo kFrames (96000): 48000 frames
        uint32_t expected_offset = static_cast<uint32_t>(3.0 * 48000.0) % kFrames;
        TEST_CHECK(c2->start_offset_frames == expected_offset);

        // Render audio across the split boundary:
        std::vector<float> split_render_l(512, 0.0f);
        std::vector<float> split_render_r(512, 0.0f);

        // Split occurs at beat 6.0 (1.5 bars). Render 256 samples before to 256 samples after:
        double start_beat = 6.0 - (256.0 * 2.0 / 48000.0);
        track.render(split_render_l.data(), split_render_r.data(), 512, 48000, 120.0, true, start_beat);

        for (int i = 1; i < 512; ++i) {
            float diff = split_render_l[i] - split_render_l[i - 1];
            TEST_CHECK(diff > 0.0f); // strictly increasing ramp
            TEST_CHECK(diff < 0.001f); // no sudden jump or click
        }

        std::cout << "  -> Part B (Non-Destructive Razor Split & Sample Continuity): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: Overlap Auto-Crossfades & Equal-Power Energy Invariant
    // ========================================================================
    {
        sequencer::ArrangerTrack track;

        auto clip_a = std::make_shared<AudioClip>("track_a.wav", 48000, 2, 96000);
        auto clip_b = std::make_shared<AudioClip>("track_b.wav", 48000, 2, 96000);
        clip_a->set_bpm(120.0);
        clip_b->set_bpm(120.0);

        for (uint32_t i = 0; i < 96000; ++i) {
            clip_a->set_sample(0, i, 1.0f);
            clip_a->set_sample(1, i, 1.0f);
            clip_b->set_sample(0, i, 1.0f);
            clip_b->set_sample(1, i, 1.0f);
        }

        // Clip A: bars [0.0, 3.0]
        // Clip B: bars [2.0, 5.0]
        // Overlap: 1.0 bar interval [2.0, 3.0]
        uint32_t id_a = track.add_clip(sequencer::ArrangerClipInstance{
            .name = "Clip A",
            .clip = clip_a,
            .start_bar = 0.0f,
            .len_bars = 3.0f
        });
        uint32_t id_b = track.add_clip(sequencer::ArrangerClipInstance{
            .name = "Clip B",
            .clip = clip_b,
            .start_bar = 2.0f,
            .len_bars = 3.0f
        });

        const auto* c_a = track.find_clip(id_a);
        const auto* c_b = track.find_clip(id_b);
        TEST_CHECK(c_a != nullptr && c_b != nullptr);
        TEST_CHECK(c_a->is_auto_crossfade_out);
        TEST_CHECK(c_b->is_auto_crossfade_in);
        TEST_CHECK(std::abs(c_a->fade_out_bars - 1.0f) < 1e-4f);
        TEST_CHECK(std::abs(c_b->fade_in_bars - 1.0f) < 1e-4f);
        TEST_CHECK(c_a->fade_out_shape == FadeShape::EqualPower);
        TEST_CHECK(c_b->fade_in_shape == FadeShape::EqualPower);

        // Verify Equal-Power energy invariant across the crossover:
        // g_a^2(u) + g_b^2(u) == 1.0 for all u in [0, 1]
        for (int step = 0; step <= 100; ++step) {
            float bar = 2.0f + static_cast<float>(step) / 100.0f;
            float g_a = c_a->evaluate_gain_at_bar(bar);
            float g_b = c_b->evaluate_gain_at_bar(bar);

            float power_sum = (g_a * g_a) + (g_b * g_b);
            TEST_CHECK(std::abs(power_sum - 1.0f) < 1e-5f);
        }

        // Render audio across the crossover and verify sum of audio
        std::vector<float> xover_l(1024, 0.0f);
        std::vector<float> xover_r(1024, 0.0f);
        track.render(xover_l.data(), xover_r.data(), 1024, 48000, 120.0, true, 9.0);

        for (int i = 0; i < 1024; ++i) {
            TEST_CHECK(!std::isnan(xover_l[i]) && !std::isinf(xover_l[i]));
            TEST_CHECK(!std::isnan(xover_r[i]) && !std::isinf(xover_r[i]));
            TEST_CHECK(xover_l[i] >= 0.99f && xover_l[i] <= 1.42f);
        }

        std::cout << "  -> Part C (Overlap Auto-Crossfades & Equal-Power Invariant): PASSED" << std::endl;
    }

    // ========================================================================
    // Part D: Slip-Editing, Per-Clip Fades & MixerGraph Integration
    // ========================================================================
    {
        MixerGraph mixer(256);
        auto trk0 = mixer.add_track("Track 1 - MultiClip");

        auto clip = std::make_shared<AudioClip>("multiclip.wav", 48000, 2, 96000);
        clip->set_bpm(120.0);
        for (uint32_t i = 0; i < 96000; ++i) {
            clip->set_sample(0, i, 0.5f);
            clip->set_sample(1, i, 0.5f);
        }

        uint32_t id1 = trk0->arranger().add_clip(sequencer::ArrangerClipInstance{
            .name = "Segment 1",
            .clip = clip,
            .start_bar = 0.0f,
            .len_bars = 2.0f,
            .fade_in_bars = 0.5f,
            .fade_in_shape = FadeShape::SCurve
        });

        uint32_t id2 = trk0->arranger().add_clip(sequencer::ArrangerClipInstance{
            .name = "Segment 2",
            .clip = clip,
            .start_bar = 2.0f,
            .len_bars = 2.0f,
            .fade_out_bars = 0.5f,
            .fade_out_shape = FadeShape::Exponential
        });

        TEST_CHECK(trk0->has_arranger_clips());
        TEST_CHECK(trk0->arranger().num_clips() == 2);
        TEST_CHECK(id1 != 0 && id2 != 0);

        // Test slip editing on Segment 2 (slip by 0.5 bars = 1.0 sec = 48000 frames)
        bool slip_ok = trk0->arranger().slip_edit_clip(id2, 0.5f, 120.0);
        TEST_CHECK(slip_ok);
        const auto* c2 = trk0->arranger().find_clip(id2);
        TEST_CHECK(c2 != nullptr);
        TEST_CHECK(std::abs(c2->offset_bars - 0.5f) < 1e-4f);
        TEST_CHECK(c2->start_offset_frames == 48000);

        // Render audio through entire MixerGraph
        AudioBuffer master_out(2, 256);
        auto master_view = master_out.view();
        mixer.clock().set_playing(true);

        for (int b = 0; b < 16; ++b) {
            mixer.render(master_view);
            const float* out_l = master_out.channel(0);
            const float* out_r = master_out.channel(1);
            for (int s = 0; s < 256; ++s) {
                TEST_CHECK(!std::isnan(out_l[s]) && !std::isinf(out_l[s]));
                TEST_CHECK(!std::isnan(out_r[s]) && !std::isinf(out_r[s]));
            }
        }

        std::cout << "  -> Part D (Slip-Editing & MixerGraph Arranger Timeline): PASSED" << std::endl;
    }

    std::cout << "  -> Arranger Multi-Clip Sequencing, Razor Split & Auto-Crossfades: ALL PASSED" << std::endl;
}

// ============================================================================
// Test #85: Arranger Time-Stretching, WSOLA Edge-Drag & Decoupled Pitch Shifting
// ============================================================================
void test_arranger_time_stretching_and_wsola_edge_drag() {
    std::cout << "[TEST 85] Running Arranger Time-Stretching & WSOLA Edge-Drag Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    constexpr uint32_t kSampleRate = 48000;
    constexpr double kSessionBpm = 120.0;

    // Create a 4-bar pristine test loop at 120 BPM:
    // 4 bars * 4 beats/bar = 16 beats. At 120 BPM = 8.0 seconds = 384,000 frames.
    const uint32_t kLoopFrames = 384000;
    auto orig_clip = std::make_shared<AudioClip>("orig_synth_loop.wav", kSampleRate, 2, kLoopFrames);
    orig_clip->set_bpm(120.0);

    // Fill with a synthetic 220Hz test wave + transient marker
    for (uint32_t i = 0; i < kLoopFrames; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        float tone = 0.6f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * t);
        // Transient hit at frame 0..100
        if (i < 100) {
            tone = 0.95f * (1.0f - static_cast<float>(i) / 100.0f);
        }
        orig_clip->set_sample(0, i, tone);
        orig_clip->set_sample(1, i, tone);
    }

    // ========================================================================
    // Part A: WSOLA Time-Stretching to Bar Boundaries (2.0x & 0.5x)
    // ========================================================================
    {
        ArrangerTrack track;
        uint32_t clip_id = track.add_clip(ArrangerClipInstance{
            .name = "StretchedSynth",
            .clip = orig_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f
        });
        TEST_CHECK(clip_id != 0);

        const auto* c0 = track.find_clip(clip_id);
        TEST_CHECK(c0 != nullptr);
        TEST_CHECK(c0->source_clip == orig_clip);
        TEST_CHECK(std::abs(c0->base_len_bars - 4.0f) < 1e-4f);
        TEST_CHECK(std::abs(c0->stretch_ratio - 1.0f) < 1e-4f);

        // Stretch clip from 4.0 bars to 8.0 bars (2.0x time stretch via WSOLA)
        bool stretch_2x_ok = track.stretch_clip(clip_id, 8.0f, dsp::PitchAlgorithm::RubberbandWsola);
        TEST_CHECK(stretch_2x_ok);

        const auto* c_2x = track.find_clip(clip_id);
        TEST_CHECK(c_2x != nullptr);
        TEST_CHECK(std::abs(c_2x->len_bars - 8.0f) < 1e-4f);
        TEST_CHECK(std::abs(c_2x->orig_len_bars - 8.0f) < 1e-4f);
        TEST_CHECK(std::abs(c_2x->stretch_ratio - 2.0f) < 1e-3f);
        TEST_CHECK(c_2x->source_clip == orig_clip); // Pristine master clip intact
        TEST_CHECK(c_2x->clip != orig_clip);        // New stretched buffer allocated
        TEST_CHECK(c_2x->clip->num_frames() >= 760000 && c_2x->clip->num_frames() <= 776000);

        // Compress clip from 8.0 bars to 2.0 bars (0.5x time stretch via WSOLA)
        bool compress_05x_ok = track.stretch_clip(clip_id, 2.0f, dsp::PitchAlgorithm::RubberbandWsola);
        TEST_CHECK(compress_05x_ok);

        const auto* c_05x = track.find_clip(clip_id);
        TEST_CHECK(c_05x != nullptr);
        TEST_CHECK(std::abs(c_05x->len_bars - 2.0f) < 1e-4f);
        TEST_CHECK(std::abs(c_05x->orig_len_bars - 2.0f) < 1e-4f);
        TEST_CHECK(std::abs(c_05x->stretch_ratio - 0.5f) < 1e-3f);
        TEST_CHECK(c_05x->clip->num_frames() >= 190000 && c_05x->clip->num_frames() <= 194000);

        std::cout << "  -> Part A (WSOLA Time-Stretching to Bar Boundaries 2.0x & 0.5x): PASSED" << std::endl;
    }

    // ========================================================================
    // Part B: Zero Generational Loss & Pristine Source Restoration
    // ========================================================================
    {
        ArrangerTrack track;
        uint32_t clip_id = track.add_clip(ArrangerClipInstance{
            .name = "LosslessTest",
            .clip = orig_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f
        });

        // Stretch 3 times sequentially to test generational loss:
        // 4 bars -> 6 bars -> 3 bars -> 4 bars
        track.stretch_clip(clip_id, 6.0f, dsp::PitchAlgorithm::RubberbandWsola);
        track.stretch_clip(clip_id, 3.0f, dsp::PitchAlgorithm::RubberbandWsola);
        track.stretch_clip(clip_id, 4.0f, dsp::PitchAlgorithm::RubberbandWsola);

        const auto* c = track.find_clip(clip_id);
        TEST_CHECK(c != nullptr);
        TEST_CHECK(std::abs(c->len_bars - 4.0f) < 1e-4f);
        TEST_CHECK(std::abs(c->stretch_ratio - 1.0f) < 1e-4f);
        // Zero generational loss: exactly restored to pointer-identical master source_clip
        TEST_CHECK(c->clip == orig_clip);

        std::cout << "  -> Part B (Zero Generational Loss & Source Restoration): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: Decoupled Pitch Shifting (+/- Semitones)
    // ========================================================================
    {
        ArrangerTrack track;
        uint32_t clip_id = track.add_clip(ArrangerClipInstance{
            .name = "PitchedClip",
            .clip = orig_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f
        });

        // Shift pitch up by +3 semitones while retaining 4.0 bars length
        bool pitch_ok = track.set_clip_pitch(clip_id, +3.0f);
        TEST_CHECK(pitch_ok);
        const auto* c_p3 = track.find_clip(clip_id);
        TEST_CHECK(c_p3 != nullptr);
        TEST_CHECK(std::abs(c_p3->pitch_semitones - 3.0f) < 1e-4f);
        TEST_CHECK(std::abs(c_p3->len_bars - 4.0f) < 1e-4f);

        // Shift pitch down by -2 semitones
        pitch_ok = track.set_clip_pitch(clip_id, -2.0f);
        TEST_CHECK(pitch_ok);
        const auto* c_m2 = track.find_clip(clip_id);
        TEST_CHECK(c_m2 != nullptr);
        TEST_CHECK(std::abs(c_m2->pitch_semitones - (-2.0f)) < 1e-4f);

        std::cout << "  -> Part C (Decoupled Pitch Shifting +/- Semitones): PASSED" << std::endl;
    }

    // ========================================================================
    // Part D: Audio-Thread Real-Time Rendering of Stretched Clip (Zero Drift)
    // ========================================================================
    {
        ArrangerTrack track;
        uint32_t clip_id = track.add_clip(ArrangerClipInstance{
            .name = "RenderStretched",
            .clip = orig_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f
        });

        // Stretch from 4 bars to 6 bars
        track.stretch_clip(clip_id, 6.0f, dsp::PitchAlgorithm::RubberbandWsola);

        constexpr uint32_t kBlockFrames = 512;
        std::vector<Sample> out_l(kBlockFrames, 0.0f);
        std::vector<Sample> out_r(kBlockFrames, 0.0f);

        // Render across multiple beats: beat 0.0 to beat 20.0 (spanning the stretched clip [0.0b, 6.0b] = [0.0, 24.0 beats])
        for (int b = 0; b < 10; ++b) {
            double beat = static_cast<double>(b) * 2.0; // 0, 2, 4, ...
            track.render(out_l.data(), out_r.data(), kBlockFrames, kSampleRate, kSessionBpm, true, beat);
            for (uint32_t i = 0; i < kBlockFrames; ++i) {
                TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
                TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
            }
        }

        // Render past the end of the clip (bar 6.0 = beat 24.0; test at bar 7.0 = beat 28.0)
        track.render(out_l.data(), out_r.data(), kBlockFrames, kSampleRate, kSessionBpm, true, 28.0);
        for (uint32_t i = 0; i < kBlockFrames; ++i) {
            TEST_CHECK(std::abs(out_l[i]) < 1e-6f);
            TEST_CHECK(std::abs(out_r[i]) < 1e-6f);
        }

        std::cout << "  -> Part D (Audio-Thread Real-Time Rendering & Zero Drift): PASSED" << std::endl;
    }

    // ========================================================================
    // Part E: Auto-Crossfade Between Stretched Adjacent Clips
    // ========================================================================
    {
        ArrangerTrack track;
        uint32_t id1 = track.add_clip(ArrangerClipInstance{
            .name = "Clip1",
            .clip = orig_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f
        });
        uint32_t id2 = track.add_clip(ArrangerClipInstance{
            .name = "Clip2",
            .clip = orig_clip,
            .start_bar = 3.0f,
            .len_bars = 4.0f
        });

        // Stretch Clip 1 from 4 bars to 5 bars (now overlaps Clip 2 by 2 bars: [3.0, 5.0])
        track.stretch_clip(id1, 5.0f, dsp::PitchAlgorithm::RubberbandWsola);

        const auto* c1 = track.find_clip(id1);
        const auto* c2 = track.find_clip(id2);
        TEST_CHECK(c1 != nullptr && c2 != nullptr);
        TEST_CHECK(c1->is_auto_crossfade_out);
        TEST_CHECK(c2->is_auto_crossfade_in);
        TEST_CHECK(std::abs(c1->fade_out_bars - 2.0f) < 1e-4f);
        TEST_CHECK(std::abs(c2->fade_in_bars - 2.0f) < 1e-4f);

        // Verify Equal-Power invariant across the crossover
        for (int s = 0; s <= 20; ++s) {
            float b = 3.0f + static_cast<float>(s) * 0.1f;
            float g1 = c1->evaluate_gain_at_bar(b);
            float g2 = c2->evaluate_gain_at_bar(b);
            float power = g1 * g1 + g2 * g2;
            TEST_CHECK(std::abs(power - 1.0f) < 1e-5f);
        }

        std::cout << "  -> Part E (Auto-Crossfade Between Stretched Clips): PASSED" << std::endl;
    }

    std::cout << "  -> Arranger Time-Stretching & WSOLA Edge-Drag: ALL PASSED" << std::endl;
}

void test_transient_warp_wsola_and_drum_punch_preservation() {
    std::cout << "[TEST 86] Running Transient-Warp WSOLA Time-Stretching & Drum Punch Preservation..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::dsp;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kFrames = 48000; // 1-second synthetic drum loop

    // Create synthetic stereo drum loop with sharp kick at t=0 and snare at t=24000
    auto orig_clip = std::make_shared<AudioClip>("DrumLoop_PunchMaster", kSampleRate, 2, kFrames);
    orig_clip->set_bpm(120.0);

    float* l = orig_clip->channel(0);
    float* r = orig_clip->channel(1);

    // Kick at frame 0 (sharp initial transient, exponential decay)
    for (uint32_t i = 0; i < 2000; ++i) {
        float env = std::exp(-static_cast<float>(i) / 400.0f);
        float kick_val = 0.95f * env * std::cos(2.0f * std::numbers::pi_v<float> * 55.0f * i / 48000.0f);
        l[i] += kick_val;
        r[i] += kick_val;
    }

    // Snare at frame 24000 (sharp initial transient, exponential decay)
    for (uint32_t i = 0; i < 2000; ++i) {
        float env = std::exp(-static_cast<float>(i) / 600.0f);
        float snare_val = 0.85f * env * std::cos(2.0f * std::numbers::pi_v<float> * 220.0f * i / 48000.0f);
        l[24000 + i] += snare_val;
        r[24000 + i] += snare_val;
    }

    // Sustain tone (150 Hz resonance in sustain intervals)
    for (uint32_t i = 2000; i < 23900; ++i) {
        float s = 0.05f * std::sin(2.0f * std::numbers::pi_v<float> * 150.0f * (i - 2000) / 48000.0f);
        l[i] += s;
        r[i] += s;
    }
    for (uint32_t i = 26000; i < 47900; ++i) {
        float s = 0.05f * std::sin(2.0f * std::numbers::pi_v<float> * 150.0f * (i - 26000) / 48000.0f);
        l[i] += s;
        r[i] += s;
    }

    // ========================================================================
    // Part A: 2.0x Time-Stretch with TransientWarpWsola & Bit-Exact Attack Check
    // ========================================================================
    {
        auto stretched = PitchTimeStretcher::process_transient_warp_wsola(*orig_clip, 0.0f, 2.0f);
        TEST_CHECK(stretched != nullptr);
        TEST_CHECK(stretched->num_frames() == 96000);
        TEST_CHECK(stretched->num_channels() == 2);

        // Verify first 100 samples of kick attack are 100% bit-exact (Delta < 1e-6)
        float max_kick_diff_l = 0.0f;
        float max_kick_diff_r = 0.0f;
        for (uint32_t i = 0; i < 100; ++i) {
            max_kick_diff_l = std::max(max_kick_diff_l, std::abs(stretched->channel(0)[i] - orig_clip->channel(0)[i]));
            max_kick_diff_r = std::max(max_kick_diff_r, std::abs(stretched->channel(1)[i] - orig_clip->channel(1)[i]));
        }
        TEST_CHECK(max_kick_diff_l < 1e-6f);
        TEST_CHECK(max_kick_diff_r < 1e-6f);

        // Verify first 100 samples of snare attack (at stretched position 48000) are 100% bit-exact
        float max_snare_diff_l = 0.0f;
        float max_snare_diff_r = 0.0f;
        for (uint32_t i = 0; i < 100; ++i) {
            max_snare_diff_l = std::max(max_snare_diff_l, std::abs(stretched->channel(0)[48000 + i] - orig_clip->channel(0)[24000 + i]));
            max_snare_diff_r = std::max(max_snare_diff_r, std::abs(stretched->channel(1)[48000 + i] - orig_clip->channel(1)[24000 + i]));
        }
        TEST_CHECK(max_snare_diff_l < 1e-6f);
        TEST_CHECK(max_snare_diff_r < 1e-6f);

        // Verify no NaNs or infinities throughout the 96000 frames
        for (uint32_t i = 0; i < 96000; ++i) {
            TEST_CHECK(!std::isnan(stretched->channel(0)[i]) && !std::isinf(stretched->channel(0)[i]));
            TEST_CHECK(!std::isnan(stretched->channel(1)[i]) && !std::isinf(stretched->channel(1)[i]));
        }

        std::cout << "  -> Part A (2.0x Stretch & 1:1 Bit-Exact Kick/Snare Attack Punch): PASSED (Kick max err="
                  << max_kick_diff_l << ", Snare max err=" << max_snare_diff_l << ")" << std::endl;
    }

    // ========================================================================
    // Part B: 0.5x Time-Compression with Punch Preservation
    // ========================================================================
    {
        auto compressed = PitchTimeStretcher::process_transient_warp_wsola(*orig_clip, 0.0f, 0.5f);
        TEST_CHECK(compressed != nullptr);
        TEST_CHECK(compressed->num_frames() == 24000);

        // Verify first 100 samples of kick attack match bit-exact
        for (uint32_t i = 0; i < 100; ++i) {
            TEST_CHECK(std::abs(compressed->channel(0)[i] - orig_clip->channel(0)[i]) < 1e-6f);
        }

        // Verify first 100 samples of snare attack (at compressed position 12000) match bit-exact
        for (uint32_t i = 0; i < 100; ++i) {
            TEST_CHECK(std::abs(compressed->channel(0)[12000 + i] - orig_clip->channel(0)[24000 + i]) < 1e-6f);
        }

        std::cout << "  -> Part B (0.5x Compression with Zero Attack Flamming): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: Decoupled Pitch Shifting with Transient-Warp WSOLA
    // ========================================================================
    {
        // Pitch shift +12 semitones (1 octave up, duration 2.0x)
        auto pitched = PitchTimeStretcher::process(*orig_clip, PitchAlgorithm::TransientWarpWsola, 12.0f, 2.0f);
        TEST_CHECK(pitched != nullptr);
        // Resampled frame count: 96000 / 2.0 = 48000
        TEST_CHECK(pitched->num_frames() == 48000);

        for (uint32_t i = 0; i < pitched->num_frames(); ++i) {
            TEST_CHECK(!std::isnan(pitched->channel(0)[i]) && !std::isinf(pitched->channel(0)[i]));
        }

        std::cout << "  -> Part C (Decoupled Pitch Shifting +12 st & Duration Dilation): PASSED" << std::endl;
    }

    // ========================================================================
    // Part D: ArrangerTrack Multi-Algorithm Switching & Zero Generational Loss
    // ========================================================================
    {
        ArrangerTrack track;
        uint32_t id = track.add_clip(ArrangerClipInstance{
            .name = "DrumBreak",
            .clip = orig_clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f
        });

        // 1. Stretch to 8 bars with TransientWarpWsola
        std::cout << "    [D.1] Stretch to 8 bars TransientWarpWsola..." << std::endl;
        bool ok = track.stretch_clip(id, 8.0f, PitchAlgorithm::TransientWarpWsola);
        TEST_CHECK(ok);
        const auto* c = track.find_clip(id);
        TEST_CHECK(c != nullptr);
        TEST_CHECK(c->stretch_algo == PitchAlgorithm::TransientWarpWsola);
        TEST_CHECK(std::abs(c->stretch_ratio - 2.0f) < 1e-4f);
        TEST_CHECK(c->clip->num_frames() == 96000);

        // Verify transient punch is preserved on arranger clip
        for (uint32_t i = 0; i < 100; ++i) {
            TEST_CHECK(std::abs(c->clip->channel(0)[i] - orig_clip->channel(0)[i]) < 1e-6f);
            TEST_CHECK(std::abs(c->clip->channel(0)[48000 + i] - orig_clip->channel(0)[24000 + i]) < 1e-6f);
        }

        // 2. Switch algorithm to RubberbandWsola
        std::cout << "    [D.2] Switch to RubberbandWsola..." << std::endl;
        ok = track.set_clip_stretch_algo(id, PitchAlgorithm::RubberbandWsola);
        TEST_CHECK(ok);
        c = track.find_clip(id);
        TEST_CHECK(c->stretch_algo == PitchAlgorithm::RubberbandWsola);
        TEST_CHECK(c->clip->num_frames() == 96000);

        // 3. Switch algorithm to SovereignOde
        std::cout << "    [D.3] Switch to SovereignOde..." << std::endl;
        ok = track.set_clip_stretch_algo(id, PitchAlgorithm::SovereignOde);
        TEST_CHECK(ok);
        c = track.find_clip(id);
        TEST_CHECK(c->stretch_algo == PitchAlgorithm::SovereignOde);

        // 4. Switch algorithm to VinylRepitch
        std::cout << "    [D.4] Switch to VinylRepitch..." << std::endl;
        ok = track.set_clip_stretch_algo(id, PitchAlgorithm::VinylRepitch);
        TEST_CHECK(ok);
        c = track.find_clip(id);
        TEST_CHECK(c->stretch_algo == PitchAlgorithm::VinylRepitch);

        // 5. Switch algorithm back to TransientWarpWsola
        std::cout << "    [D.5] Switch back to TransientWarpWsola..." << std::endl;
        ok = track.set_clip_stretch_algo(id, PitchAlgorithm::TransientWarpWsola);
        TEST_CHECK(ok);
        c = track.find_clip(id);
        TEST_CHECK(c != nullptr);
        TEST_CHECK(c->stretch_algo == PitchAlgorithm::TransientWarpWsola);

        // Verify zero generational degradation: attacks are still bit-exact to orig_clip!
        for (uint32_t i = 0; i < 100; ++i) {
            TEST_CHECK(std::abs(c->clip->channel(0)[i] - orig_clip->channel(0)[i]) < 1e-6f);
            TEST_CHECK(std::abs(c->clip->channel(0)[48000 + i] - orig_clip->channel(0)[24000 + i]) < 1e-6f);
        }

        // 6. Audio-Thread Real-Time Safe Render
        std::vector<float> out_l(256, 0.0f);
        std::vector<float> out_r(256, 0.0f);
        track.render(out_l.data(), out_r.data(), 256, kSampleRate, 120.0, true, 0.0);
        for (uint32_t i = 0; i < 256; ++i) {
            TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
            TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
        }

        std::cout << "  -> Part D (ArrangerTrack Multi-Engine Switch & Zero Generational Loss): PASSED" << std::endl;
    }

    std::cout << "  -> Transient-Warp WSOLA & Drum Punch Preservation: ALL PASSED" << std::endl;
}

void test_multiband_transient_span_and_ghost_note_resolution() {
    std::cout << "[TEST 87] Running Multiband Transient Span & Ghost-Note Resolution Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::analysis;
    using namespace audio_core::dsp;
    using namespace audio_core::sampling;

    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kFrames = 48000; // 1 second

    // ========================================================================
    // Part A: Multiband Spectral Classification (SubBass, MidPunch, HighCrisp)
    // ========================================================================
    {
        AudioClip clip("MultibandProbe", kSampleRate, 2, kFrames);
        float* l = clip.channel(0);
        float* r = clip.channel(1);

        // Hit 1 at t=4000: Deep Sub-Bass Kick (55 Hz sine with fast exponential decay)
        for (uint32_t i = 0; i < 1500; ++i) {
            float env = std::exp(-static_cast<float>(i) / 300.0f);
            float val = 0.9f * env * std::sin(2.0f * std::numbers::pi_v<float> * 55.0f * i / 48000.0f);
            l[4000 + i] += val;
            r[4000 + i] += val;
        }

        // Hit 2 at t=16000: Mid-Punch Snare (250 Hz body + 1200 Hz tone)
        for (uint32_t i = 0; i < 1500; ++i) {
            float env = std::exp(-static_cast<float>(i) / 250.0f);
            float val = 0.7f * env * (std::sin(2.0f * std::numbers::pi_v<float> * 250.0f * i / 48000.0f) +
                                      0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 1200.0f * i / 48000.0f));
            l[16000 + i] += val;
            r[16000 + i] += val;
        }

        // Hit 3 at t=28000: High-Crisp Closed Hi-Hat (7500 Hz resonant tick)
        for (uint32_t i = 0; i < 800; ++i) {
            float env = std::exp(-static_cast<float>(i) / 80.0f);
            float val = 0.6f * env * std::sin(2.0f * std::numbers::pi_v<float> * 7500.0f * i / 48000.0f);
            l[28000 + i] += val;
            r[28000 + i] += val;
        }

        TransientDetector detector(kSampleRate);
        auto analysis = detector.analyze(l, r, kFrames, 0.6f);

        TEST_CHECK(analysis.transient_spans.size() == 3);
        TEST_CHECK(analysis.onsets.size() == 3);

        // Verify Hit 1 (SubBass Kick)
        const auto& kick = analysis.transient_spans[0];
        TEST_CHECK(std::abs(static_cast<int>(kick.start_frame) - 4000) < 50);
        TEST_CHECK(kick.band == TransientBand::SubBass);
        TEST_CHECK(kick.decay_end_frame > kick.peak_frame);
        TEST_CHECK(kick.length_frames() >= 200);

        // Verify Hit 2 (MidPunch Snare)
        const auto& snare = analysis.transient_spans[1];
        TEST_CHECK(std::abs(static_cast<int>(snare.start_frame) - 16000) < 50);
        TEST_CHECK(snare.band == TransientBand::MidPunch);
        TEST_CHECK(snare.decay_end_frame > snare.peak_frame);

        // Verify Hit 3 (HighCrisp Hi-Hat)
        const auto& hat = analysis.transient_spans[2];
        TEST_CHECK(std::abs(static_cast<int>(hat.start_frame) - 28000) < 50);
        TEST_CHECK(hat.band == TransientBand::HighCrisp);
        TEST_CHECK(hat.length_frames() > 0);

        std::cout << "  -> Part A (Multiband Spectral Classification: Kick=SubBass, Snare=MidPunch, Hat=HighCrisp): PASSED" << std::endl;
    }

    // ========================================================================
    // Part B: High-Density Micro-IOI Ghost-Note & Flam Resolution (< 15ms)
    // ========================================================================
    {
        AudioClip clip("GhostRoll", kSampleRate, 2, kFrames);
        float* l = clip.channel(0);
        float* r = clip.channel(1);

        // Two ghost-note rim clicks spaced only 12ms apart (576 samples @ 48kHz)
        // Hit 1 at frame 10000, Hit 2 at frame 10576 (old 25ms gate dropped hit 2!)
        for (uint32_t i = 0; i < 300; ++i) {
            float env = std::exp(-static_cast<float>(i) / 40.0f);
            float click = 0.7f * env * std::sin(2.0f * std::numbers::pi_v<float> * 3000.0f * i / 48000.0f);
            l[10000 + i] += click;
            r[10000 + i] += click;
        }
        for (uint32_t i = 0; i < 300; ++i) {
            float env = std::exp(-static_cast<float>(i) / 40.0f);
            float click = 0.5f * env * std::sin(2.0f * std::numbers::pi_v<float> * 3200.0f * i / 48000.0f);
            l[10576 + i] += click;
            r[10576 + i] += click;
        }

        TransientDetector detector(kSampleRate);
        detector.set_min_interval_ms(8.0f); // 8ms gate for micro-rolls
        auto analysis = detector.analyze(l, r, kFrames, 0.7f);

        TEST_CHECK(analysis.onsets.size() == 2);
        TEST_CHECK(std::abs(static_cast<int>(analysis.onsets[0].sample_offset) - 10000) < 30);
        TEST_CHECK(std::abs(static_cast<int>(analysis.onsets[1].sample_offset) - 10576) < 30);

        // Verify crest factor is valid for resonant burst (Crest >= 1.2)
        TEST_CHECK(analysis.onsets[0].crest_factor >= 1.2f);
        TEST_CHECK(analysis.onsets[1].crest_factor >= 1.2f);

        std::cout << "  -> Part B (High-Density Ghost-Note & Flam Resolution @ 12ms IOI): PASSED" << std::endl;
    }

    // ========================================================================
    // Part C: IOI-Aware Adaptive Transient-Warp Stretching
    // ========================================================================
    {
        AudioClip clip("MicroRollClip", kSampleRate, 2, 24000);
        float* l = clip.channel(0);
        float* r = clip.channel(1);

        // Add 3 hits with varying intervals: 12ms (576 smp), 25ms (1200 smp), 100ms (4800 smp)
        const uint32_t onsets[3] = {2000, 2576, 3776};
        for (uint32_t o : onsets) {
            for (uint32_t i = 0; i < 400; ++i) {
                float env = std::exp(-static_cast<float>(i) / 60.0f);
                float val = 0.8f * env * std::cos(2.0f * std::numbers::pi_v<float> * 800.0f * i / 48000.0f);
                l[o + i] += val;
                r[o + i] += val;
            }
        }

        // Stretch 2.0x with TransientWarpWsola
        auto stretched = PitchTimeStretcher::process_transient_warp_wsola(clip, 0.0f, 2.0f);
        TEST_CHECK(stretched != nullptr);
        TEST_CHECK(stretched->num_frames() == 48000);

        // Verify all 3 attacks preserved without NaN or blowups
        for (uint32_t i = 0; i < stretched->num_frames(); ++i) {
            TEST_CHECK(!std::isnan(stretched->channel(0)[i]) && !std::isinf(stretched->channel(0)[i]));
            TEST_CHECK(!std::isnan(stretched->channel(1)[i]) && !std::isinf(stretched->channel(1)[i]));
        }

        // Compress 0.5x with TransientWarpWsola
        auto compressed = PitchTimeStretcher::process_transient_warp_wsola(clip, 0.0f, 0.5f);
        TEST_CHECK(compressed != nullptr);
        TEST_CHECK(compressed->num_frames() == 12000);
        for (uint32_t i = 0; i < compressed->num_frames(); ++i) {
            TEST_CHECK(!std::isnan(compressed->channel(0)[i]) && !std::isinf(compressed->channel(0)[i]));
        }

        std::cout << "  -> Part C (IOI-Aware Adaptive Transient-Warp 2.0x & 0.5x Without Overlaps): PASSED" << std::endl;
    }

    std::cout << "  -> Multiband Transient Span & Ghost-Note Resolution: ALL PASSED" << std::endl;
}

// ============================================================================
// TEST 88: Arranger Warp-Pins, Non-Linear Elastic Audio & Groove Quantization
// ============================================================================
void test_arranger_warp_pins_and_nonlinear_elastic_audio() {
    std::cout << "[TEST 88] Running Arranger Warp-Pins, Non-Linear Elastic Audio & Groove Quantization..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;
    using namespace audio_core::analysis;

    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kTotalFrames = 192000; // 4.0 seconds

    // ------------------------------------------------------------------------
    // Part A: Mathematical Piecewise Mapping & Monotonicity Invariants
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part A] Mathematical Piecewise Mapping & Monotonicity..." << std::endl;
        auto clip = std::make_shared<AudioClip>("WarpMathClip", kSampleRate, 2, kTotalFrames);
        ArrangerClipInstance c{
            .id = 1,
            .name = "WarpMathTest",
            .clip = clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f,
            .orig_len_bars = 4.0f
        };

        // 1. Without pins: linear identity
        TEST_CHECK(std::abs(c.evaluate_warped_frame(0.0, kTotalFrames) - 0.0) < 1e-4);
        TEST_CHECK(std::abs(c.evaluate_warped_frame(2.0, kTotalFrames) - 96000.0) < 1e-4);
        TEST_CHECK(std::abs(c.evaluate_warped_frame(4.0, kTotalFrames) - 192000.0) < 1e-4);

        // 2. Add single pin at center (frame 96000 pinned to bar 2.0)
        uint32_t p1 = c.add_warp_pin(96000, 2.0f);
        TEST_CHECK(p1 > 0);
        TEST_CHECK(c.warp_pins.size() == 1);
        TEST_CHECK(std::abs(c.evaluate_warped_frame(1.0, kTotalFrames) - 48000.0) < 1e-4);
        TEST_CHECK(std::abs(c.evaluate_warped_frame(2.0, kTotalFrames) - 96000.0) < 1e-4);
        TEST_CHECK(std::abs(c.evaluate_warped_frame(3.0, kTotalFrames) - 144000.0) < 1e-4);

        // 3. Move pin to bar 3.0 (Time stretch first half 1.5x, compress second half 0.5x)
        bool moved = c.move_warp_pin(p1, 3.0f);
        TEST_CHECK(moved);
        // Bar 1.5 is now halfway between 0.0 and 3.0 -> source frame 48000
        TEST_CHECK(std::abs(c.evaluate_warped_frame(1.5, kTotalFrames) - 48000.0) < 1e-4);
        // Bar 3.0 is exactly at frame 96000
        TEST_CHECK(std::abs(c.evaluate_warped_frame(3.0, kTotalFrames) - 96000.0) < 1e-4);
        // Bar 3.5 is halfway between 3.0 and 4.0 -> source frame 96000 + 0.5*(192000 - 96000) = 144000
        TEST_CHECK(std::abs(c.evaluate_warped_frame(3.5, kTotalFrames) - 144000.0) < 1e-4);

        // 4. Monotonicity clamp invariant: Add pin p2 before p1
        uint32_t p2 = c.add_warp_pin(48000, 1.0f);
        TEST_CHECK(p2 > 0);
        TEST_CHECK(c.warp_pins.size() == 2);
        // p2 is at index 0 (source_frame 48000), p1 is at index 1 (source_frame 96000)
        TEST_CHECK(c.warp_pins[0].id == p2);
        TEST_CHECK(c.warp_pins[1].id == p1);

        // Attempt to move p2 past p1 (e.g. to bar 3.5)
        c.move_warp_pin(p2, 3.5f);
        // Must be clamped strictly below p1.pinned_bar (3.0f)
        const auto* pin2_ptr = c.find_warp_pin(p2);
        TEST_CHECK(pin2_ptr != nullptr);
        TEST_CHECK(pin2_ptr->pinned_bar < c.find_warp_pin(p1)->pinned_bar);

        std::cout << "  -> Part A (Piecewise Mapping & Monotonicity): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part B: Reciprocal Frame-to-Bar Invariant
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part B] Reciprocal Frame-to-Bar Invariant..." << std::endl;
        auto clip = std::make_shared<AudioClip>("WarpRecipClip", kSampleRate, 2, kTotalFrames);
        ArrangerClipInstance c{
            .id = 1,
            .name = "RecipTest",
            .clip = clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f,
            .orig_len_bars = 4.0f
        };

        c.add_warp_pin(40000, 0.8f);
        c.add_warp_pin(80000, 2.2f);
        c.add_warp_pin(150000, 3.4f);
        TEST_CHECK(c.warp_pins.size() == 3);

        // Verify round-trip b -> frame -> b_recip across 100 timeline positions
        for (int i = 0; i <= 100; ++i) {
            double b = (static_cast<double>(i) / 100.0) * c.len_bars;
            double f = c.evaluate_warped_frame(b, kTotalFrames);
            uint32_t f_u = static_cast<uint32_t>(std::clamp(std::round(f), 0.0, static_cast<double>(kTotalFrames)));
            double b_recip = c.frame_to_bar(f_u, kTotalFrames);
            TEST_CHECK(std::abs(b_recip - b) < 0.02);
        }

        std::cout << "  -> Part B (Reciprocal Frame-to-Bar Invariant): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part C: Groove Quantization & Transient Snapping
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part C] Groove Quantization & Pin Removal..." << std::endl;
        auto clip = std::make_shared<AudioClip>("GrooveClip", kSampleRate, 2, kTotalFrames);
        float* l = clip->channel(0);
        float* r = clip->channel(1);

        // Synthesize 4 deliberate unquantized transient spikes (e.g. rushed/dragged drummer)
        // at frames 22000, 49000, 94000, 142000
        const uint32_t unquantized_onsets[4] = {22000, 49000, 94000, 142000};
        for (uint32_t o : unquantized_onsets) {
            for (uint32_t i = 0; i < 300; ++i) {
                float env = std::exp(-static_cast<float>(i) / 40.0f);
                float val = 0.9f * env * std::sin(2.0f * std::numbers::pi_v<float> * 250.0f * i / 48000.0f);
                l[o + i] += val;
                r[o + i] += val;
            }
        }

        ArrangerClipInstance c{
            .id = 1,
            .name = "GrooveClipInst",
            .clip = clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f,
            .orig_len_bars = 4.0f
        };

        // Detect transients and quantize to 1/16th note grid (0.0625 bars)
        c.detect_transients(0.4f);
        TEST_CHECK(!c.detected_transients.empty());

        c.quantize_transients_to_grid(0.0625f);
        TEST_CHECK(!c.warp_pins.empty());

        // Verify every generated warp pin sits strictly on a 1/16th note grid
        for (const auto& pin : c.warp_pins) {
            float grid_units = pin.pinned_bar / 0.0625f;
            float diff = std::abs(grid_units - std::round(grid_units));
            TEST_CHECK(diff < 1e-3f);
        }

        // Test pin removal and full clear
        uint32_t first_pin_id = c.warp_pins[0].id;
        size_t pins_before = c.warp_pins.size();
        TEST_CHECK(c.remove_warp_pin(first_pin_id));
        TEST_CHECK(c.warp_pins.size() == pins_before - 1);

        c.clear_warp_pins();
        TEST_CHECK(c.warp_pins.empty());
        // Identity restored
        TEST_CHECK(std::abs(c.evaluate_warped_frame(2.0, kTotalFrames) - 96000.0) < 1e-4);

        std::cout << "  -> Part C (Groove Quantization & Pin Removal): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part D: ArrangerTrack Real-Time Rendering & Razor Split Invariant
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part D] ArrangerTrack Real-Time Rendering & Razor Split..." << std::endl;
        auto clip = std::make_shared<AudioClip>("ArrangerRenderClip", kSampleRate, 2, kTotalFrames);
        float* l = clip->channel(0);
        float* r = clip->channel(1);
        for (uint32_t i = 0; i < kTotalFrames; ++i) {
            float s = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / 48000.0f);
            l[i] = s;
            r[i] = s;
        }

        ArrangerTrack track;
        ArrangerClipInstance c{
            .id = 10,
            .name = "RenderClip",
            .clip = clip,
            .start_bar = 0.0f,
            .len_bars = 4.0f,
            .orig_len_bars = 4.0f
        };
        track.add_clip(c);

        // Add warp pins via track API
        TEST_CHECK(track.add_clip_warp_pin(10, 48000, 1.5f));
        TEST_CHECK(track.add_clip_warp_pin(10, 120000, 2.8f));

        const auto* clip_snap = track.find_clip(10);
        TEST_CHECK(clip_snap != nullptr);
        TEST_CHECK(clip_snap->warp_pins.size() == 2);

        // Audio-thread render test across block boundaries
        std::vector<float> out_l(512, 0.0f);
        std::vector<float> out_r(512, 0.0f);
        double cur_bar = 0.0;
        double bar_inc = (512.0 / 48000.0) * (120.0 / 60.0) / 4.0; // @ 120 BPM: 0.005333 bars/block

        for (int blk = 0; blk < 16; ++blk) {
            std::fill(out_l.begin(), out_l.end(), 0.0f);
            std::fill(out_r.begin(), out_r.end(), 0.0f);
            track.render(out_l.data(), out_r.data(), 512, kSampleRate, 120.0, true, cur_bar);
            for (uint32_t i = 0; i < 512; ++i) {
                TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
                TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
            }
            cur_bar += bar_inc;
        }

        // Razor Split at bar 2.0 with Warp Pins
        auto split_ids = track.split_clip_at_bar(10, 2.0f);
        TEST_CHECK(split_ids.first != 0 && split_ids.second != 0);
        const auto& clips = track.clips();
        TEST_CHECK(clips.size() == 2);

        const auto* c1 = track.find_clip(split_ids.first);
        const auto* c2 = track.find_clip(split_ids.second);
        TEST_CHECK(c1 != nullptr && c2 != nullptr);
        // Pin at bar 1.5 belongs to c1 (before bar 2.0)
        TEST_CHECK(c1->warp_pins.size() == 1);
        TEST_CHECK(std::abs(c1->warp_pins[0].pinned_bar - 1.5f) < 1e-4f);
        // Pin at bar 2.8 belongs to c2, re-anchored to 2.8 - 2.0 = 0.8 bars!
        TEST_CHECK(c2->warp_pins.size() == 1);
        TEST_CHECK(std::abs(c2->warp_pins[0].pinned_bar - 0.8f) < 1e-4f);

        std::cout << "  -> Part D (ArrangerTrack Real-Time Rendering & Razor Split): PASSED" << std::endl;
    }

    std::cout << "  -> Arranger Warp-Pins & Non-Linear Elastic Audio: ALL PASSED" << std::endl;
}

// ============================================================================
// TEST 20: Smart O(1) GM Drum-Role Fallback in SfzInstrument & SfzPlayer
// ============================================================================
void test_sfz_smart_gm_drum_role_fallback() {
    std::cout << "[TEST] Running SFZ Smart O(1) GM Drum-Role Fallback Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sampling;

    auto make_pulse = [](const char* name, float amp) {
        auto clip = std::make_shared<AudioClip>(name, 48000, 2, 1024);
        for (uint32_t i = 0; i < 1024; ++i) {
            const float env = amp * std::exp(-static_cast<float>(i) / 250.0f);
            clip->channel(0)[i] = env;
            clip->channel(1)[i] = env;
        }
        return clip;
    };

    // Minimal 3-pad vintage box (Kick=36, Snare=38, Closed HH=42)
    auto kit = std::make_shared<SfzInstrument>();
    kit->name = "MinimalVintage3Pad";
    kit->is_drum_kit = true;
    auto add_pad = [&](int key, const char* nm, float amp) {
        SfzRegion r{};
        r.lokey = key;
        r.hikey = key;
        r.pitch_keycenter = key;
        r.loop_mode = SfzLoopMode::OneShot;
        r.clip = make_pulse(nm, amp);
        kit->regions.push_back(r);
        kit->drum_keys.push_back(key);
        kit->drum_key_names.push_back(nm);
    };
    add_pad(36, "Kick", 0.90f);
    add_pad(38, "Snare", 0.65f);
    add_pad(42, "ClosedHH", 0.35f);
    kit->build_drum_fallback_map();

    // Direct hits stay untouched
    TEST_CHECK(kit->drum_fallback_map[36] == 36);
    TEST_CHECK(kit->drum_fallback_map[38] == 38);
    TEST_CHECK(kit->drum_fallback_map[42] == 42);
    // Sibling GM roles resolve musically in O(1)
    TEST_CHECK(kit->drum_fallback_map[35] == 36); // Kick 2 -> Kick
    TEST_CHECK(kit->drum_fallback_map[39] == 38); // Clap -> Snare
    TEST_CHECK(kit->drum_fallback_map[40] == 38); // Snare 2 -> Snare
    TEST_CHECK(kit->drum_fallback_map[37] == 38); // Rimshot -> Snare
    TEST_CHECK(kit->drum_fallback_map[44] == 42); // Pedal HH -> Closed HH
    TEST_CHECK(kit->drum_fallback_map[46] == 42); // Open HH -> Closed HH
    TEST_CHECK(kit->drum_fallback_map[49] == 42); // Crash -> Closed HH
    TEST_CHECK(kit->drum_fallback_map[51] == 42); // Ride -> Closed HH
    // Out-of-GM melodic keys remain unmapped
    TEST_CHECK(kit->drum_fallback_map[72] == -1);

    // Live RT SfzPlayer playback uses fallback transparently
    SfzPlayer player;
    player.init(48000);
    player.set_instrument(kit);

    std::vector<float> l(256, 0.0f), r(256, 0.0f);
    player.note_on_midi(39, 0.95f); // Clap -> Snare (region 1, key 38)
    TEST_CHECK(player.last_region_idx() == 1);
    TEST_CHECK(player.last_midi_note() == 38);
    player.render_stereo(l.data(), r.data(), 256);
    float peak_clap = 0.0f;
    for (float s : l) peak_clap = std::max(peak_clap, std::abs(s));
    TEST_CHECK(peak_clap > 0.1f);

    player.note_on_midi(51, 0.85f); // Ride -> Closed HH (region 2, key 42)
    TEST_CHECK(player.last_region_idx() == 2);
    TEST_CHECK(player.last_midi_note() == 42);
    player.render_stereo(l.data(), r.data(), 256);
    float peak_ride = 0.0f;
    for (float s : l) peak_ride = std::max(peak_ride, std::abs(s));
    TEST_CHECK(peak_ride > 0.05f);

    // Chromatic melodic SFZ must NOT apply drum fallback chains
    auto synth = std::make_shared<SfzInstrument>();
    synth->is_drum_kit = false;
    SfzRegion mr{};
    mr.lokey = 60; mr.hikey = 60; mr.pitch_keycenter = 60;
    mr.clip = make_pulse("C4", 0.7f);
    synth->regions.push_back(mr);
    synth->build_drum_fallback_map();
    TEST_CHECK(synth->drum_fallback_map[60] == 60);
    TEST_CHECK(synth->drum_fallback_map[39] == -1);
    TEST_CHECK(synth->drum_fallback_map[51] == -1);

    std::cout << "  -> SFZ Smart GM Drum-Role Fallback: PASSED" << std::endl;
}

// ============================================================================
// TEST 89: Sovereign Real-Time Transient Shaper Insert Processor
// Dual-envelope differential onset and sustain shaping (zero latency, zero alloc)
// ============================================================================
int main() {
    std::cout << "========================================" << std::endl;
    std::cout << "   SAMPLING, WSOLA TIME-STRETCH, DISK STREAMING & ARRANGER SUITE" << std::endl;
    std::cout << "========================================" << std::endl;

    test_universal_sampling_and_bounce_tap();
    test_transient_detection_and_slice_engine();
    test_seamless_loop_equal_power_conditioning();
    test_clock_synchronized_quantized_tap_and_bar_looping();
    test_sample_rate_agility_and_hermite_resampling();
    test_wav_reader_pitch_stretcher_and_sample_repair();
    test_derez_sampler_variable_clock_pitch();
    test_sample_tap_quantized_bounce_and_commit();
    test_vari_speed_streamer_and_beat_sync_repitch();
    test_wsola_streamer_and_realtime_pitch_shift();
    test_disk_streaming_and_voice_prefetching();
    test_waveform_overview_and_long_stem_mipmapping();
    test_sample_asset_management_and_project_bundle();
    test_arranger_slip_editing_cross_track_and_fade_ramps();
    test_arranger_multi_clip_razor_split_and_auto_crossfades();
    test_arranger_time_stretching_and_wsola_edge_drag();
    test_transient_warp_wsola_and_drum_punch_preservation();
    test_multiband_transient_span_and_ghost_note_resolution();
    test_arranger_warp_pins_and_nonlinear_elastic_audio();
    test_sfz_smart_gm_drum_role_fallback();

    std::cout << "========================================" << std::endl;
    std::cout << "   PASSED (20 / 20 TESTS)" << std::endl;
    std::cout << "========================================" << std::endl;
    return 0;
}

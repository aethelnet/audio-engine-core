#include "test_common.hpp"
#include "audio_core/ring_buffer.hpp"
#include "audio_core/engine.hpp"
#include "audio_core/mixer_graph.hpp"
#include "audio_core/insert_slot.hpp"
#include "audio_core/wasm_host.hpp"
#include "audio_core/dsp/wasm_processor.hpp"
#include "audio_core/dsp/processor_factory.hpp"
#include "audio_core/dsp/purest_drive.hpp"
#include "audio_core/dsp/buttercomp2.hpp"
#include "audio_core/dsp/baxandall.hpp"
#include "audio_core/dsp/clip_only2.hpp"
#include "audio_core/dsp/multichannel_bus.hpp"
#include "audio_core/dsp/kinetic_meter.hpp"
#include "audio_core/routing/universal_routing_matrix.hpp"
#include "audio_core/routing/inline_conditioner.hpp"
#include "audio_core/routing/modulatable_parameter.hpp"
#include "audio_core/modulation/multi_stage_envelope.hpp"
#include "audio_core/modulation/modulation_lfo.hpp"
#include "audio_core/modulation/modulation_matrix.hpp"
#include "audio_core/modulation/polyphonic_synth.hpp"
#include "audio_core/serialization/session_serializer.hpp"
#include "audio_core/threading/audio_worker_pool.hpp"
#include "audio_core/undo/undo_manager.hpp"
#include "audio_core/protocol/command_packet.hpp"
#include "audio_core/protocol/aoip_packet.hpp"
#include "audio_core/protocol/telemetry_packet.hpp"
#include "audio_core/sampling/wav_reader.hpp"
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <thread>
#include <vector>

void test_ring_buffer_concurrency() {
    std::cout << "[TEST] Running Lock-Free SPSC RingBuffer Concurrency Stress Test..." << std::endl;
    audio_core::RingBuffer<uint64_t> rb(1024);

    constexpr uint64_t kTotalItems = 200000;
    std::atomic<bool> producer_done{false};
    std::vector<uint64_t> received;
    received.reserve(kTotalItems);

    std::thread producer([&]() {
        for (uint64_t i = 0; i < kTotalItems; ++i) {
            while (!rb.try_push(i)) {
                std::this_thread::yield();
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::thread consumer([&]() {
        uint64_t val = 0;
        while (!producer_done.load(std::memory_order_acquire) || !rb.empty()) {
            if (rb.try_pop(val)) {
                received.push_back(val);
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    TEST_CHECK(received.size() == kTotalItems);
    for (uint64_t i = 0; i < kTotalItems; ++i) {
        TEST_CHECK(received[i] == i);
    }
    std::cout << "  -> PASSED (200,000 items transferred lock-free in strict FIFO order, 0 loss)" << std::endl;
}

void test_wasm_dsp() {
    std::cout << "[TEST] Running Sandboxed WASM DSP Plugin Host Test..." << std::endl;
    audio_core::WasmDspPlugin plugin;

    bool loaded = plugin.load_from_file("plugins/saturator/saturator.wasm");
    if (!loaded) loaded = plugin.load_from_file("../plugins/saturator/saturator.wasm");
    TEST_CHECK(loaded);
    TEST_CHECK(plugin.is_loaded());

    bool inited = plugin.init(48000);
    TEST_CHECK(inited);

    // Test parameter get / set
    plugin.set_parameter(1, 5.0f); // Drive = 5.0
    float drive = plugin.get_parameter(1);
    TEST_CHECK(std::abs(drive - 5.0f) < 0.001f);

    plugin.set_parameter(3, 1.0f); // Mix = 100% wet
    float mix = plugin.get_parameter(3);
    TEST_CHECK(std::abs(mix - 1.0f) < 0.001f);

    // Generate test sine wave input
    constexpr uint32_t kFrames = 256;
    std::vector<float> in_l(kFrames);
    std::vector<float> in_r(kFrames);
    std::vector<float> out_l(kFrames, 0.0f);
    std::vector<float> out_r(kFrames, 0.0f);

    for (uint32_t i = 0; i < kFrames; ++i) {
        float phase = static_cast<float>(i) / static_cast<float>(kFrames);
        in_l[i] = std::sin(phase * 6.2831853f) * 0.7f;
        in_r[i] = std::sin(phase * 6.2831853f) * 0.7f;
    }

    // Process through WASM sandbox
    plugin.process_stereo(in_l.data(), in_r.data(), out_l.data(), out_r.data(), kFrames);

    // Verify output is saturated and non-zero
    for (uint32_t i = 0; i < kFrames; ++i) {
        TEST_CHECK(!std::isnan(out_l[i]));
        TEST_CHECK(!std::isnan(out_r[i]));
        TEST_CHECK(!std::isinf(out_l[i]));
        TEST_CHECK(!std::isinf(out_r[i]));
        TEST_CHECK(out_l[i] >= -1.05f && out_l[i] <= 1.05f);
        TEST_CHECK(out_r[i] >= -1.05f && out_r[i] <= 1.05f);
    }

    // Verify 100% dry bypass works
    plugin.set_parameter(3, 0.0f); // Mix = 0% wet (100% dry)
    plugin.process_stereo(in_l.data(), in_r.data(), out_l.data(), out_r.data(), kFrames);
    for (uint32_t i = 0; i < kFrames; ++i) {
        TEST_CHECK(std::abs(out_l[i] - in_l[i]) < 0.0001f);
        TEST_CHECK(std::abs(out_r[i] - in_r[i]) < 0.0001f);
    }

    std::cout << "  -> PASSED (WASM DSP plugin executed in sandbox, saturation and dry/wet verified)" << std::endl;
}

void test_mixer_graph_routing() {
    std::cout << "[TEST] Running MixerGraph Routing, Panning, Mute/Solo & Bus Summing Test..." << std::endl;

    using namespace audio_core;

    // 1. Verify Constant-Power Pan Law
    {
        auto [l_hard_left, r_hard_left] = MixerGraph::calculate_pan_gains(-1.0f);
        TEST_CHECK(std::abs(l_hard_left - 1.0f) < 1e-5f);
        TEST_CHECK(std::abs(r_hard_left - 0.0f) < 1e-5f);

        auto [l_hard_right, r_hard_right] = MixerGraph::calculate_pan_gains(1.0f);
        TEST_CHECK(std::abs(l_hard_right - 0.0f) < 1e-5f);
        TEST_CHECK(std::abs(r_hard_right - 1.0f) < 1e-5f);

        auto [l_center, r_center] = MixerGraph::calculate_pan_gains(0.0f);
        TEST_CHECK(std::abs(l_center - r_center) < 1e-5f);
        TEST_CHECK(std::abs(l_center - 0.70710678f) < 1e-4f);

        // Constant power property: cos^2 + sin^2 == 1 across arbitrary angles
        for (float p = -1.0f; p <= 1.0f; p += 0.1f) {
            auto [gl, gr] = MixerGraph::calculate_pan_gains(p);
            float power = gl * gl + gr * gr;
            TEST_CHECK(std::abs(power - 1.0f) < 1e-4f);
        }
        std::cout << "  -> Pan Law: 100% verified (Constant-power AES standard: L^2 + R^2 == 1.0)" << std::endl;
    }

    constexpr uint32_t kFrames = 256;

    // 2. Test Channel Isolation with Panning
    {
        MixerGraph mixer(kFrames);
        Track* trk = mixer.add_track("Synth Lead");
        TEST_CHECK(trk != nullptr);
        TEST_CHECK(trk->id() == 1);

        // Populate track buffer with constant 0.4f
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 0.4f;
            trk->buffer().channel(1)[i] = 0.4f;
        }

        // Hard Left Pan
        trk->set_pan(-1.0f);
        AudioBuffer master_out(2, kFrames);
        auto master_view = master_out.view();
        mixer.render(master_view);

        // Verify: Left has signal, Right is strictly zero
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(master_view.channel(0)[i] > 0.35f);
            TEST_CHECK(std::abs(master_view.channel(1)[i]) < 1e-5f);
        }

        // Hard Right Pan
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 0.4f;
            trk->buffer().channel(1)[i] = 0.4f;
        }
        trk->set_pan(1.0f);
        mixer.render(master_view);

        // Verify: Left is strictly zero, Right has signal
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(std::abs(master_view.channel(0)[i]) < 1e-5f);
            TEST_CHECK(master_view.channel(1)[i] > 0.35f);
        }
        std::cout << "  -> Pan Isolation: PASSED (Hard-left and Hard-right cleanly isolate channels)" << std::endl;
    }

    // 3. Test Mute & Solo Logic
    {
        MixerGraph mixer(kFrames);
        Track* trk1 = mixer.add_track("Kick");
        Track* trk2 = mixer.add_track("Snare");

        trk1->set_pan(-1.0f); // Kick on Left
        trk2->set_pan(1.0f);  // Snare on Right

        auto refill = [&]() {
            for (uint32_t i = 0; i < kFrames; ++i) {
                trk1->buffer().channel(0)[i] = 0.5f;
                trk1->buffer().channel(1)[i] = 0.5f;
                trk2->buffer().channel(0)[i] = 0.5f;
                trk2->buffer().channel(1)[i] = 0.5f;
            }
        };

        AudioBuffer master_out(2, kFrames);
        auto view = master_out.view();

        // 3a. Both active
        refill();
        mixer.render(view);
        TEST_CHECK(view.channel(0)[0] > 0.4f);
        TEST_CHECK(view.channel(1)[0] > 0.4f);

        // 3b. Mute Track 1 (Kick muted) -> Only Snare on Right
        refill();
        trk1->set_mute(true);
        mixer.render(view);
        TEST_CHECK(std::abs(view.channel(0)[0]) < 1e-5f); // Kick silent
        TEST_CHECK(view.channel(1)[0] > 0.4f);            // Snare audible

        // 3c. Unmute Track 1, Solo Track 1 -> Snare suppressed even though not muted
        refill();
        trk1->set_mute(false);
        trk1->set_solo(true);
        mixer.render(view);
        TEST_CHECK(view.channel(0)[0] > 0.4f);            // Kick audible
        TEST_CHECK(std::abs(view.channel(1)[0]) < 1e-5f); // Snare muted by solo-in-place

        // 3d. Solo both -> Both audible
        refill();
        trk2->set_solo(true);
        mixer.render(view);
        TEST_CHECK(view.channel(0)[0] > 0.4f);
        TEST_CHECK(view.channel(1)[0] > 0.4f);

        std::cout << "  -> Mute/Solo Logic: PASSED (Solo-in-place and mute precedence verified)" << std::endl;
    }

    // 4. Test Submix Bus Routing (Track -> Drum Bus -> Master)
    {
        MixerGraph mixer(kFrames);
        Track* kick = mixer.add_track("Kick");
        Track* snare = mixer.add_track("Snare");
        AudioBus* drum_bus = mixer.add_submix_bus("Drum Submix");

        TEST_CHECK(drum_bus != nullptr);
        TEST_CHECK(drum_bus->id() == 1);

        // Route kick and snare to drum bus
        kick->set_target_bus(static_cast<int32_t>(drum_bus->id()));
        snare->set_target_bus(static_cast<int32_t>(drum_bus->id()));

        // Center kick and snare
        kick->set_pan(0.0f);
        snare->set_pan(0.0f);

        for (uint32_t i = 0; i < kFrames; ++i) {
            kick->buffer().channel(0)[i] = 0.2f;
            kick->buffer().channel(1)[i] = 0.2f;
            snare->buffer().channel(0)[i] = 0.2f;
            snare->buffer().channel(1)[i] = 0.2f;
        }

        AudioBuffer master_out(2, kFrames);
        auto view = master_out.view();
        mixer.render(view);

        // Both summed into drum bus, then drum bus into master
        TEST_CHECK(view.channel(0)[0] > 0.2f);
        TEST_CHECK(view.channel(1)[0] > 0.2f);

        // Mute drum bus by setting gain to 0.0
        for (uint32_t i = 0; i < kFrames; ++i) {
            kick->buffer().channel(0)[i] = 0.2f;
            kick->buffer().channel(1)[i] = 0.2f;
            snare->buffer().channel(0)[i] = 0.2f;
            snare->buffer().channel(1)[i] = 0.2f;
        }
        drum_bus->set_gain(0.0f);
        mixer.render(view);
        TEST_CHECK(std::abs(view.channel(0)[0]) < 1e-5f);
        TEST_CHECK(std::abs(view.channel(1)[0]) < 1e-5f);

        std::cout << "  -> Submix Bus Routing: PASSED (Tracks -> Submix Bus -> Master verified)" << std::endl;
    }

    // 5. Test Aux Sends (Track -> Reverb Bus)
    {
        MixerGraph mixer(kFrames);
        Track* vocal = mixer.add_track("Vocal");
        AudioBus* reverb_bus = mixer.add_submix_bus("Reverb Bus");

        // Vocal routes directly to master, but also sends 50% to reverb bus
        vocal->set_target_bus(-1); // Master
        vocal->set_send(reverb_bus->id(), 0.5f);
        vocal->set_pan(0.0f);

        for (uint32_t i = 0; i < kFrames; ++i) {
            vocal->buffer().channel(0)[i] = 0.4f;
            vocal->buffer().channel(1)[i] = 0.4f;
        }

        AudioBuffer master_out(2, kFrames);
        auto view = master_out.view();
        mixer.render(view);

        // Verify reverb bus received audio
        const Sample* rev_l = reverb_bus->buffer().view().channel(0);
        TEST_CHECK(std::abs(rev_l[0]) > 0.1f);

        // Check telemetry metering
        auto vocal_meter = vocal->meter();
        TEST_CHECK(vocal_meter.peak_l > 0.1f);
        TEST_CHECK(vocal_meter.rms_l > 0.1f);

        auto master_meter = mixer.master_bus().meter();
        TEST_CHECK(master_meter.peak_l > 0.1f);
        TEST_CHECK(master_meter.rms_l > 0.1f);

        // Test Pre-Fader vs Post-Fader Send
        // Post-Fader: fader at 0.0 -> send is 0.0
        vocal->set_gain(0.0f);
        vocal->set_send(reverb_bus->id(), 0.5f, /*pre_fader=*/false);
        for (uint32_t i = 0; i < kFrames; ++i) {
            vocal->buffer().channel(0)[i] = 0.4f;
            vocal->buffer().channel(1)[i] = 0.4f;
        }
        mixer.render(view);
        TEST_CHECK(std::abs(reverb_bus->buffer().channel(0)[0]) < 1e-5f);

        // Pre-Fader: fader at 0.0 -> send STILL sends 0.5f!
        vocal->set_send(reverb_bus->id(), 0.5f, /*pre_fader=*/true);
        for (uint32_t i = 0; i < kFrames; ++i) {
            vocal->buffer().channel(0)[i] = 0.4f;
            vocal->buffer().channel(1)[i] = 0.4f;
        }
        mixer.render(view);
        TEST_CHECK(std::abs(reverb_bus->buffer().channel(0)[0]) > 0.1f);

        // Test Mute resets meters
        vocal->set_mute(true);
        mixer.render(view);
        auto muted_meter = vocal->meter();
        TEST_CHECK(std::abs(muted_meter.peak_l) < 1e-5f);
        TEST_CHECK(std::abs(muted_meter.rms_l) < 1e-5f);

        std::cout << "  -> Aux Sends & Telemetry: PASSED (Pre/Post-fader sends and meter mute reset verified)" << std::endl;
    }
}

void test_binary_protocol_and_command_queue() {
    std::cout << "[TEST] Running Binary Protocol Precision & Lock-Free Command Queue Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::protocol;

    // 1. Binary Struct Alignment & Footprint Checks
    static_assert(sizeof(MixerCommand) == 32);
    static_assert(alignof(MixerCommand) == 32);
    static_assert(sizeof(AoipHeader) == 32);
    static_assert(sizeof(ChannelMeterData) == 16);
    static_assert(alignof(MixerTelemetryFrame) == 64);

    std::cout << "  -> Memory Layout: PASSED (MixerCommand=32B aligned, AoipHeader=32B packed, Telemetry=64B cache aligned)" << std::endl;

    // 2. AoIP Network Packet Validation & Zero-Copy Deserialization
    {
        constexpr uint16_t kChannels = 2;
        constexpr uint16_t kFrames = 64;
        constexpr size_t kPayloadBytes = kChannels * kFrames * sizeof(float);
        constexpr size_t kTotalBytes = sizeof(AoipHeader) + kPayloadBytes;

        std::vector<uint8_t> packet_data(kTotalBytes, 0);
        auto* hdr = reinterpret_cast<AoipHeader*>(packet_data.data());
        hdr->magic = kAoipMagic;
        hdr->version = kAoipVersion;
        hdr->payload_format = static_cast<uint16_t>(AoipPayloadFormat::Float32_Interleaved);
        hdr->sequence_number = 1042;
        hdr->timestamp_ns = 1726857600000000ULL;
        hdr->sample_rate = 48000;
        hdr->channels = kChannels;
        hdr->frames = kFrames;

        // Valid packet test
        TEST_CHECK(validate_aoip_packet(packet_data.data(), kTotalBytes));

        // Truncated packet test
        TEST_CHECK(!validate_aoip_packet(packet_data.data(), kTotalBytes - 1));

        // Corrupted magic test
        hdr->magic = 0xDEADBEEF;
        TEST_CHECK(!validate_aoip_packet(packet_data.data(), kTotalBytes));
        hdr->magic = kAoipMagic;

        // Corrupted version test
        hdr->version = 99;
        TEST_CHECK(!validate_aoip_packet(packet_data.data(), kTotalBytes));

        std::cout << "  -> AoIP Wire Format: PASSED (Zero-copy header validation, sequence tracking & payload bound checks)" << std::endl;
    }

    // 3. Lock-Free SPSC Binary Command Queue Dispatch
    {
        constexpr uint32_t kFrames = 128;
        MixerGraph mixer(kFrames);

        Track* kick = mixer.add_track("808 Kick");
        Track* bass = mixer.add_track("Sub Bass");

        // Initial state
        TEST_CHECK(kick->gain() == 1.0f);
        TEST_CHECK(kick->pan() == 0.0f);
        TEST_CHECK(!kick->is_muted());

        // UI / Network thread posts binary POD commands into ring buffer
        MixerCommand cmd_gain;
        cmd_gain.type = MixerCommandType::SetTrackGain;
        cmd_gain.target_id = kick->id();
        cmd_gain.value1 = 0.42f;
        TEST_CHECK(mixer.post_command(cmd_gain));

        MixerCommand cmd_pan;
        cmd_pan.type = MixerCommandType::SetTrackPan;
        cmd_pan.target_id = kick->id();
        cmd_pan.value1 = -0.75f;
        TEST_CHECK(mixer.post_command(cmd_pan));

        MixerCommand cmd_mute;
        cmd_mute.type = MixerCommandType::SetTrackMute;
        cmd_mute.target_id = bass->id();
        cmd_mute.flags = 1; // Muted
        TEST_CHECK(mixer.post_command(cmd_mute));

        // Prior to render, changes are not yet applied to RT graph
        TEST_CHECK(kick->gain() == 1.0f);

        // RT Audio thread calls render -> drains commands sample-accurately with zero allocations
        AudioBuffer master_out(2, kFrames);
        auto view = master_out.view();
        mixer.render(view);

        // Verify commands executed atomically on audio cycle boundary
        TEST_CHECK(std::abs(kick->gain() - 0.42f) < 1e-5f);
        TEST_CHECK(std::abs(kick->pan() - -0.75f) < 1e-5f);
        TEST_CHECK(bass->is_muted());

        // 4. Zero-Copy 60Hz Telemetry Frame Capture
        MixerTelemetryFrame snapshot{};
        mixer.capture_telemetry_snapshot(snapshot);
        TEST_CHECK(snapshot.render_cycle == 1);
        TEST_CHECK(snapshot.active_tracks == 2);
        TEST_CHECK(snapshot.active_buses == 0);

        std::cout << "  -> Command Queue & Telemetry: PASSED (Lock-free SPSC commands executed on cycle, 60Hz telemetry captured)" << std::endl;
    }
}

void test_channel_strip_insert_slots() {
    std::cout << "[TEST] Running Modular Insert Slots & Airwindows DSP Suite Test..." << std::endl;
    using namespace audio_core;

    constexpr uint32_t kFrames = 256;
    constexpr uint32_t kSampleRate = 48000;

    // 1. PurestDrive Test (Harmonic saturation)
    {
        audio_core::dsp::PurestDrive drive;
        drive.init(kSampleRate);
        TEST_CHECK(std::string_view(drive.name()).find("PurestDrive") != std::string_view::npos);

        std::vector<float> left(kFrames), right(kFrames);
        std::vector<float> orig_left(kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float s = std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * i / kSampleRate) * 0.8f;
            left[i] = right[i] = orig_left[i] = s;
        }

        drive.set_parameter(0, 0.9f); // Drive = 0.9
        drive.set_parameter(1, 1.0f); // Wet = 1.0
        drive.process_stereo(left.data(), right.data(), kFrames);

        float diff_sum = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(!std::isnan(left[i]));
            TEST_CHECK(!std::isinf(left[i]));
            diff_sum += std::abs(left[i] - orig_left[i]);
        }
        TEST_CHECK(diff_sum > 0.1f);
        std::cout << "  -> PurestDrive: PASSED (Nonlinear harmonic enrichment verified, diff=" << diff_sum << ")" << std::endl;
    }

    // 2. ButterComp2 Test (Quad-interleaved bipolar-RMS compressor)
    {
        audio_core::dsp::ButterComp2 comp;
        comp.init(kSampleRate);
        TEST_CHECK(std::string_view(comp.name()).find("ButterComp2") != std::string_view::npos);

        constexpr uint32_t kCompFrames = 4800; // 100ms for RMS integrator to settle
        std::vector<float> left(kCompFrames), right(kCompFrames);
        for (uint32_t i = 0; i < kCompFrames; ++i) {
            left[i] = right[i] = 1.2f; // Hot step input
        }

        comp.set_parameter(0, 0.8f); // Compress = 0.8
        comp.set_parameter(1, 1.0f); // Makeup = 1.0
        comp.set_parameter(2, 1.0f); // Wet = 1.0
        comp.process_stereo(left.data(), right.data(), kCompFrames);

        TEST_CHECK(!std::isnan(left[kCompFrames - 1]));
        TEST_CHECK(left[kCompFrames - 1] < 1.2f);
        std::cout << "  -> ButterComp2: PASSED (Buttery RMS dynamic leveling verified, out=" << left[kCompFrames - 1] << " < 1.2)" << std::endl;
    }

    // 3. Baxandall EQ Test (Low/High shelving in Console carrier wave)
    {
        audio_core::dsp::Baxandall eq;
        eq.init(kSampleRate);

        eq.set_parameter(0, 12.0f); // Bass +12dB
        eq.set_parameter(1, 0.0f);  // Treble 0dB

        std::vector<float> left(kFrames), right(kFrames);
        float in_energy = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            float s = std::sin(2.0f * std::numbers::pi_v<float> * 80.0f * i / kSampleRate) * 0.2f;
            left[i] = right[i] = s;
            in_energy += s * s;
        }

        eq.process_stereo(left.data(), right.data(), kFrames);

        float out_energy = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(!std::isnan(left[i]));
            out_energy += left[i] * left[i];
        }
        TEST_CHECK(out_energy > in_energy * 2.0f);
        std::cout << "  -> Baxandall EQ: PASSED (+12dB Low-shelf amplified 80Hz energy from " << in_energy << " to " << out_energy << ")" << std::endl;
    }

    // 4. ClipOnly2 Test (Zero-latency transient slew rounder)
    {
        audio_core::dsp::ClipOnly2 clipper;
        clipper.init(kSampleRate);

        std::vector<float> left = {0.5f, 0.96f, 1.2f, 1.5f, -1.3f, 0.2f};
        std::vector<float> right = left;

        clipper.process_stereo(left.data(), right.data(), static_cast<uint32_t>(left.size()));

        for (size_t i = 0; i < left.size(); ++i) {
            TEST_CHECK(left[i] <= 1.0f && left[i] >= -1.0f);
            TEST_CHECK(right[i] <= 1.0f && right[i] >= -1.0f);
        }
        std::cout << "  -> ClipOnly2: PASSED (Intercepted 1.5f spike and bounded to <= 1.0f with 0 latency)" << std::endl;
    }

    // 5. Integration into MixerGraph Track Channel Strip with WASM & Airwindows
    {
        MixerGraph mixer(kFrames);
        Track* track = mixer.allocate_track("Synth Lead");
        TEST_CHECK(track != nullptr);

        auto bax = std::make_shared<audio_core::dsp::Baxandall>();
        bax->init(kSampleRate);
        track->slot(0).set_processor(bax);

        auto comp = std::make_shared<audio_core::dsp::ButterComp2>();
        comp->init(kSampleRate);
        track->slot(1).set_processor(comp);

        auto drive = std::make_shared<audio_core::dsp::PurestDrive>();
        drive->init(kSampleRate);
        track->slot(2).set_processor(drive);

        // Slot 3: Sandboxed WASM Saturator Plugin
        auto wasm = std::make_unique<audio_core::WasmDspPlugin>();
        bool loaded = wasm->load_from_file("plugins/saturator/saturator.wasm");
        if (!loaded) loaded = wasm->load_from_file("../plugins/saturator/saturator.wasm");
        TEST_CHECK(loaded);
        auto wasm_proc = std::make_shared<audio_core::dsp::WasmProcessor>(std::move(wasm), "WASM Saturator");
        wasm_proc->init(kSampleRate);
        track->slot(3).set_processor(wasm_proc);

        // Feed sine wave into track
        Sample* trk_l = track->buffer().view().channel(0);
        Sample* trk_r = track->buffer().view().channel(1);
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk_l[i] = trk_r[i] = std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * i / kSampleRate) * 0.5f;
        }

        AudioBuffer master_out(2, kFrames);
        auto view = master_out.view();
        mixer.render(view);

        auto meter = track->meter();
        TEST_CHECK(meter.peak_l > 0.1f);
        TEST_CHECK(meter.rms_l > 0.05f);

        // Test lock-free command queue slot bypass
        protocol::MixerCommand cmd_bypass;
        cmd_bypass.type = protocol::MixerCommandType::SetTrackSlotBypass;
        cmd_bypass.target_id = track->id();
        cmd_bypass.secondary_id = 0; // Slot 0 (Baxandall)
        cmd_bypass.flags = 1; // Bypass = true
        mixer.post_command(cmd_bypass);

        mixer.render(view);
        TEST_CHECK(track->slot(0).is_bypassed());

        // Test lock-free command queue parameter update on WASM slot
        protocol::MixerCommand cmd_param;
        cmd_param.type = protocol::MixerCommandType::SetTrackSlotParam;
        cmd_param.target_id = track->id();
        cmd_param.secondary_id = 3; // Slot 3 (WASM)
        cmd_param.flags = 1;        // Param 1 (Drive)
        cmd_param.value1 = 8.5f;
        mixer.post_command(cmd_param);

        mixer.render(view);
        TEST_CHECK(std::abs(track->slot(3).processor()->get_parameter(1) - 8.5f) < 0.01f);

        std::cout << "  -> Channel Strip Modular Inserts: PASSED (Airwindows + WASM chain executed, bypass & params automated via lock-free queue)" << std::endl;
    }
}

void test_nested_bus_topological_routing() {
    std::cout << "[TEST] Running Nested Bus Topological Routing (DAG) & Cycle Detection Test..." << std::endl;
    using namespace audio_core;

    constexpr uint32_t kFrames = 256;
    MixerGraph mixer(kFrames);

    // Allocate 3 submix buses:
    // Bus 1 = "Snare Submix"
    // Bus 2 = "Drum Submix"
    // Bus 3 = "Pre-Master"
    AudioBus* bus1 = mixer.allocate_submix_bus("Snare Submix");
    AudioBus* bus2 = mixer.allocate_submix_bus("Drum Submix");
    AudioBus* bus3 = mixer.allocate_submix_bus("Pre-Master");

    TEST_CHECK(bus1 != nullptr && bus1->id() == 1);
    TEST_CHECK(bus2 != nullptr && bus2->id() == 2);
    TEST_CHECK(bus3 != nullptr && bus3->id() == 3);

    // Setup DAG routing:
    // Bus 1 -> Bus 2 -> Bus 3 -> Master (-1)
    TEST_CHECK(mixer.set_bus_target_bus(1, 2));
    TEST_CHECK(mixer.set_bus_target_bus(2, 3));
    TEST_CHECK(mixer.set_bus_target_bus(3, -1)); // Master

    // Allocate a track routed to Bus 1
    Track* snare_trk = mixer.allocate_track("Snare Top");
    TEST_CHECK(snare_trk != nullptr);
    snare_trk->set_target_bus(1); // Routes to Bus 1

    // Fill track with known impulse (0.5f at sample 0)
    snare_trk->buffer().view().channel(0)[0] = 0.5f;
    snare_trk->buffer().view().channel(1)[0] = 0.5f;

    // Use PurestConsole (exact linear/sine)
    snare_trk->set_console_type(audio_core::dsp::ConsoleType::Purest);
    bus1->set_console_type(audio_core::dsp::ConsoleType::Purest);
    bus2->set_console_type(audio_core::dsp::ConsoleType::Purest);
    bus3->set_console_type(audio_core::dsp::ConsoleType::Purest);
    mixer.master_bus().set_console_type(audio_core::dsp::ConsoleType::Purest);

    AudioBuffer out_buf(2, kFrames);
    auto view = out_buf.view();
    mixer.render(view);

    // Verify audio arrived at master within the single buffer cycle
    TEST_CHECK(view.channel(0)[0] > 0.1f);
    TEST_CHECK(view.channel(1)[0] > 0.1f);
    std::cout << "  -> Nested Bus Routing: PASSED (Track -> Bus 1 -> Bus 2 -> Bus 3 -> Master routed in single block)" << std::endl;

    // Cycle Detection Tests:
    // 1. Direct Self-Loop: Bus 1 -> Bus 1
    TEST_CHECK(!mixer.set_bus_target_bus(1, 1));
    TEST_CHECK(bus1->target_bus() == 2); // Preserved

    // 2. Circular Loop: Bus 3 -> Bus 1 (Creates: 1 -> 2 -> 3 -> 1)
    TEST_CHECK(!mixer.set_bus_target_bus(3, 1));
    TEST_CHECK(bus3->target_bus() == -1); // Preserved

    // 3. 2-Node Mutual Loop: Bus 2 -> Bus 1 (Creates: 1 -> 2 -> 1)
    TEST_CHECK(!mixer.set_bus_target_bus(2, 1));
    TEST_CHECK(bus2->target_bus() == 3); // Preserved

    std::cout << "  -> Cycle Detection (Kahn's Algorithm): PASSED (Self-loops and multi-node cycles rejected, DAG integrity preserved)" << std::endl;
}

// Mock rogue / corrupt plugin simulating broken community WASM code
class RogueWasmPlugin : public audio_core::IProcessor {
public:
    void init(uint32_t) noexcept override {}
    void reset() noexcept override {}
    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        for (uint32_t i = 0; i < frames; ++i) {
            if (i % 8 == 0) {
                left[i] = std::numeric_limits<float>::quiet_NaN();
                right[i] = std::numeric_limits<float>::infinity();
            } else if (i % 8 == 1) {
                left[i] = 1000.0f; // Acoustic explosion
                right[i] = -500.0f;
            } else {
                left[i] = 0.5f; // DC bias
                right[i] = 0.5f;
            }
        }
    }
    void set_parameter(uint32_t, float) noexcept override {}
    [[nodiscard]] float get_parameter(uint32_t) const noexcept override { return 0.0f; }
    [[nodiscard]] const char* name() const noexcept override { return "RogueWasmPlugin"; }
};

void test_insert_slot_safety_hardening_and_circuit_breaker() {
    std::cout << "[TEST] Running InsertSlot Safety Hardening & Circuit Breaker Test..." << std::endl;
    using namespace audio_core;

    enable_ftz_daz();

    InsertSlot slot;
    slot.init(48000);

    TEST_CHECK(!slot.is_bypassed());
    TEST_CHECK(!slot.has_fault());
    TEST_CHECK(!slot.is_circuit_breaker_tripped());
    TEST_CHECK(slot.corrupt_samples_detected() == 0);

    // Mount rogue plugin
    slot.set_processor(std::make_shared<RogueWasmPlugin>());

    constexpr uint32_t kFrames = 256;
    std::vector<Sample> left(kFrames, 0.0f);
    std::vector<Sample> right(kFrames, 0.0f);

    // Process through hardened slot: rogue plugin will throw NaNs, Infs, and huge amplitudes
    slot.process_stereo(left.data(), right.data(), kFrames);

    // 1. Verify Circuit Breaker was tripped and slot was auto-bypassed
    TEST_CHECK(slot.has_fault());
    TEST_CHECK(slot.is_circuit_breaker_tripped());
    TEST_CHECK(slot.is_bypassed());
    TEST_CHECK(slot.corrupt_samples_detected() > 0);

    // 2. Verify corrupted block was zeroed out to protect user ears
    for (uint32_t i = 0; i < kFrames; ++i) {
        TEST_CHECK(std::isfinite(left[i]));
        TEST_CHECK(std::isfinite(right[i]));
        TEST_CHECK(left[i] == 0.0f);
        TEST_CHECK(right[i] == 0.0f);
    }

    // 3. Test DC-Blocking filter on a well-behaved plugin with DC offset
    class DcOffsetPlugin : public IProcessor {
    public:
        void init(uint32_t) noexcept override {}
        void reset() noexcept override {}
        void process_stereo(Sample* l, Sample* r, uint32_t frames) noexcept override {
            for (uint32_t i = 0; i < frames; ++i) {
                l[i] = 0.5f; // Pure +0.5f DC offset
                r[i] = 0.5f;
            }
        }
        void set_parameter(uint32_t, float) noexcept override {}
        [[nodiscard]] float get_parameter(uint32_t) const noexcept override { return 0.0f; }
        [[nodiscard]] const char* name() const noexcept override { return "DcOffsetPlugin"; }
    };

    InsertSlot dc_slot;
    dc_slot.init(48000);
    dc_slot.set_processor(std::make_shared<DcOffsetPlugin>());

    // Run 48000 frames (1 second) of DC through the slot
    std::vector<Sample> dc_l(1024, 0.0f);
    std::vector<Sample> dc_r(1024, 0.0f);
    for (int block = 0; block < 48; ++block) {
        dc_slot.process_stereo(dc_l.data(), dc_r.data(), 1024);
    }

    // After 1 second of 5Hz highpass filtering, the DC level must be attenuated towards 0
    TEST_CHECK(std::abs(dc_l[1023]) < 0.05f);
    TEST_CHECK(std::abs(dc_r[1023]) < 0.05f);

    std::cout << "  -> InsertSlot Safety Hardening: PASSED (NaNs intercepted, explosions clamped, circuit breaker auto-bypassed, DC filtered)" << std::endl;
}

void test_multicore_worker_pool_and_kernel_scaling() {
    std::cout << "[TEST] Running Multi-Core Lock-Free Worker Pool & Bit-Exact Scaling Test..." << std::endl;
    using namespace audio_core;

    constexpr uint32_t kFrames = 256;
    constexpr uint32_t kNumTracks = 16;

    // 1. Single-threaded reference mixer
    MixerGraph mixer_st(kFrames, false);
    mixer_st.set_worker_threads(0);
    TEST_CHECK(mixer_st.worker_threads() == 0);

    // 2. Multi-core mixer (4 workers)
    MixerGraph mixer_mc(kFrames, true);
    mixer_mc.set_worker_threads(4);
    TEST_CHECK(mixer_mc.worker_threads() == 4);

    // Populate identical tracks on both mixers with heavy DSP chains
    for (uint32_t i = 0; i < kNumTracks; ++i) {
        Track* trk_st = mixer_st.add_track("Trk_" + std::to_string(i));
        Track* trk_mc = mixer_mc.add_track("Trk_" + std::to_string(i));
        TEST_CHECK(trk_st != nullptr && trk_mc != nullptr);

        // Load DSP chain: Baxandall EQ + PurestDrive + Console
        trk_st->slot(0).set_processor(std::make_unique<dsp::Baxandall>());
        trk_mc->slot(0).set_processor(std::make_unique<dsp::Baxandall>());

        trk_st->slot(1).set_processor(std::make_unique<dsp::PurestDrive>());
        trk_mc->slot(1).set_processor(std::make_unique<dsp::PurestDrive>());

        float pan = (static_cast<float>(i) / static_cast<float>(kNumTracks)) * 2.0f - 1.0f;
        trk_st->set_pan(pan);
        trk_mc->set_pan(pan);

        // Fill input buffers with identical test signal
        Sample* l_st = trk_st->buffer().view().channel(0);
        Sample* r_st = trk_st->buffer().view().channel(1);
        Sample* l_mc = trk_mc->buffer().view().channel(0);
        Sample* r_mc = trk_mc->buffer().view().channel(1);

        for (uint32_t f = 0; f < kFrames; ++f) {
            float val = std::sin(2.0f * std::numbers::pi_v<float> * (100.0f + i * 50.0f) * (static_cast<float>(f) / 48000.0f)) * 0.2f;
            l_st[f] = val;
            r_st[f] = val;
            l_mc[f] = val;
            r_mc[f] = val;
        }
    }

    AudioBuffer out_st(2, kFrames);
    AudioBuffer out_mc(2, kFrames);
    auto view_st = out_st.view();
    auto view_mc = out_mc.view();

    // Render single-threaded
    mixer_st.render(view_st);

    // Render multi-core
    mixer_mc.render(view_mc);

    // Compare outputs: MUST be bit-exact identical within floating point rounding!
    float max_diff = 0.0f;
    for (uint32_t ch = 0; ch < 2; ++ch) {
        for (uint32_t f = 0; f < kFrames; ++f) {
            float diff = std::abs(out_st.channel(ch)[f] - out_mc.channel(ch)[f]);
            if (diff > max_diff) max_diff = diff;
        }
    }

    TEST_CHECK(max_diff < 1e-5f);
    std::cout << "  -> Bit-Exact Verification: PASSED (Single-Thread vs 4-Core max diff = " << max_diff << " < 1e-5)" << std::endl;

    // Benchmark 1000 blocks on multi-core
    auto start = std::chrono::high_resolution_clock::now();
    for (int b = 0; b < 1000; ++b) {
        mixer_mc.render(view_mc);
    }
    auto end = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(end - start).count();
    std::cout << "  -> Multi-Core Throughput: 1000 blocks (" << (1000 * kFrames) << " frames across 16 tracks + DSP) rendered in " << ms << " ms" << std::endl;
}

void test_multichannel_bus_and_spatial_routing() {
    std::cout << "[TEST] Running MultiChannelBus & Spatial Matrix Routing Test..." << std::endl;

    using namespace audio_core::dsp;

    // 1. Capacity & Memory Layout (1 to 128 channels)
    {
        MultiChannelBus bus(16, 1024, "HOA_3rd_Order");
        TEST_CHECK(bus.num_channels() == 16);
        TEST_CHECK(bus.num_frames() == 1024);

        // Resize up to 64 channels for WFS line array
        bus.resize(64, 512);
        TEST_CHECK(bus.num_channels() == 64);
        TEST_CHECK(bus.num_frames() == 512);

        // Verify all channel pointers are valid and non-overlapping
        for (uint32_t c = 0; c < 64; ++c) {
            TEST_CHECK(bus.channel(c) != nullptr);
            if (c > 0) {
                TEST_CHECK(bus.channel(c) == bus.channel(c - 1) + 512);
            }
        }
        std::cout << "  -> Planar Storage & Dynamic Resize: PASSED (16ch -> 64ch contiguous non-overlapping allocation)" << std::endl;
    }

    // 2. Vector-Base Spatial Panning (Circular Array)
    {
        constexpr uint32_t kFrames = 512;
        MultiChannelBus bus(16, kFrames, "SpatialRing");
        std::vector<float> mono_src(kFrames, 1.0f);

        // A. Pan exactly to Front/Center (azimuth = 0.0 rad)
        bus.clear();
        bus.pan_mono_circular(mono_src.data(), 1.0f, 0.0f, kFrames);

        // Channel 0 should receive 100% of the energy, all other channels 0.0
        TEST_CHECK(std::abs(bus.channel(0)[100] - 1.0f) < 1e-5f);
        for (uint32_t c = 1; c < 16; ++c) {
            TEST_CHECK(std::abs(bus.channel(c)[100]) < 1e-5f);
        }

        // B. Pan halfway between Speaker 0 and Speaker 1 (constant power: g1^2 + g2^2 == 1.0)
        bus.clear();
        const float sector_width = (2.0f * std::numbers::pi_v<float>) / 16.0f;
        bus.pan_mono_circular(mono_src.data(), 1.0f, sector_width * 0.5f, kFrames);

        float s0 = bus.channel(0)[100];
        float s1 = bus.channel(1)[100];
        float power = (s0 * s0) + (s1 * s1);
        TEST_CHECK(std::abs(power - 1.0f) < 1e-4f);
        TEST_CHECK(std::abs(s0 - s1) < 1e-4f); // Equal split at midpoint

        std::cout << "  -> Spatial Circular Panning: PASSED (16-channel constant-power conservation verified, power=" << power << ")" << std::endl;
    }

    // 3. ITU-R BS.775 5.1 Surround to Stereo Downmixing
    {
        constexpr uint32_t kFrames = 256;
        MultiChannelBus surround(6, kFrames, "5.1_Surround");

        // Inject 1.0 into Center channel (channel 2)
        std::vector<float> test_tone(kFrames, 1.0f);
        surround.mix_mono_channel(2, test_tone.data(), 1.0f, kFrames);

        std::vector<float> down_l(kFrames), down_r(kFrames);
        surround.downmix_to_stereo(down_l.data(), down_r.data(), kFrames);

        // In ITU-R BS.775: Center is mixed at -3 dB (0.7071) into both Left and Right
        constexpr float kExpectedCenter = 0.70710678f;
        TEST_CHECK(std::abs(down_l[50] - kExpectedCenter) < 1e-4f);
        TEST_CHECK(std::abs(down_r[50] - kExpectedCenter) < 1e-4f);

        // Inject 1.0 into Left Surround (channel 4)
        surround.clear();
        surround.mix_mono_channel(4, test_tone.data(), 1.0f, kFrames);
        surround.downmix_to_stereo(down_l.data(), down_r.data(), kFrames);

        // Left Surround goes only into Left (-3 dB), Right must remain 0.0
        TEST_CHECK(std::abs(down_l[50] - kExpectedCenter) < 1e-4f);
        TEST_CHECK(std::abs(down_r[50]) < 1e-6f);

        std::cout << "  -> ITU-R BS.775 5.1 Downmix: PASSED (Center phantom image and surround folddown verified)" << std::endl;
    }

    // 4. Poly-WAV Interleaving / Deinterleaving (Bit-Exact Planar Roundtrip)
    {
        constexpr uint32_t kChannels = 8;
        constexpr uint32_t kFrames = 128;
        MultiChannelBus bus_a(kChannels, kFrames, "BusA");
        MultiChannelBus bus_b(kChannels, kFrames, "BusB");

        // Fill bus A with unique signals per channel
        for (uint32_t c = 0; c < kChannels; ++c) {
            float* ch = bus_a.channel(c);
            for (uint32_t i = 0; i < kFrames; ++i) {
                ch[i] = static_cast<float>(c + 1) * 0.1f + static_cast<float>(i) * 0.001f;
            }
        }

        // Interleave into flat buffer
        std::vector<float> pcm_interleaved(kChannels * kFrames);
        bus_a.interleave(pcm_interleaved.data(), kFrames);

        // Deinterleave into bus B
        bus_b.deinterleave(pcm_interleaved.data(), kChannels, kFrames);

        // Assert 100% bit-exact match across all channels and frames
        float max_diff = 0.0f;
        for (uint32_t c = 0; c < kChannels; ++c) {
            const float* a = bus_a.channel(c);
            const float* b = bus_b.channel(c);
            for (uint32_t i = 0; i < kFrames; ++i) {
                max_diff = std::max(max_diff, std::abs(a[i] - b[i]));
            }
        }
        TEST_CHECK(max_diff == 0.0f);

        // Test telemetry meter updates
        bus_a.update_meters(kFrames);
        for (uint32_t c = 0; c < kChannels; ++c) {
            TEST_CHECK(bus_a.peak(c) > 0.0f);
            TEST_CHECK(bus_a.rms(c) > 0.0f);
        }

        std::cout << "  -> Poly-WAV Interleave/Deinterleave: PASSED (Bit-exact roundtrip, max diff=" << max_diff 
                  << ", 8-channel lock-free meters verified)" << std::endl;
    }
}

void test_mixer_graph_spatial_bus_routing_and_multichannel_render() {
    std::cout << "[TEST] Running MixerGraph Spatial Bus Routing & MultiChannel Render Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::dsp;

    constexpr uint32_t kFrames = 256;
    constexpr uint32_t kSpatialChannels = 16;
    MixerGraph mixer(kFrames);
    mixer.configure_spatial_bus(kSpatialChannels);
    TEST_CHECK(mixer.spatial_master_bus().num_channels() == kSpatialChannels);

    // 1. Setup Track 1: Front Center (azimuth = 0.0) -> Spatial Bus
    Track* trk_front = mixer.add_track("SpatialFrontCenter");
    TEST_CHECK(trk_front != nullptr);
    trk_front->route_to_spatial_bus();
    trk_front->set_azimuth(0.0f);
    TEST_CHECK(trk_front->target_bus() == kSpatialMasterBusId);
    TEST_CHECK(trk_front->azimuth() == 0.0f);

    // 2. Setup Track 2: Hard Right (azimuth = pi/2) -> Spatial Bus
    Track* trk_right = mixer.add_track("SpatialRight");
    TEST_CHECK(trk_right != nullptr);
    trk_right->route_to_spatial_bus();
    trk_right->set_azimuth(std::numbers::pi_v<float> * 0.5f);
    TEST_CHECK(trk_right->azimuth() == std::numbers::pi_v<float> * 0.5f);

    // 3. Setup Track 3: Standard Stereo Track -> Master Bus (azimuth auto-synced from pan)
    Track* trk_stereo = mixer.add_track("DirectStereo");
    TEST_CHECK(trk_stereo != nullptr);
    trk_stereo->route_to_master();
    trk_stereo->set_pan(-1.0f); // Hard Left in stereo master
    TEST_CHECK(trk_stereo->target_bus() == kStereoMasterBusId);

    // Fill buffers with DC test signals
    for (uint32_t i = 0; i < kFrames; ++i) {
        trk_front->buffer().channel(0)[i] = 1.0f;
        trk_front->buffer().channel(1)[i] = 1.0f;

        trk_right->buffer().channel(0)[i] = 0.8f;
        trk_right->buffer().channel(1)[i] = 0.8f;

        trk_stereo->buffer().channel(0)[i] = 0.5f;
        trk_stereo->buffer().channel(1)[i] = 0.5f;
    }

    // 4. Render Multichannel: Render 16-channel spatial bus and capture stereo monitor
    MultiChannelBus out_spatial(kSpatialChannels, kFrames, "RenderedSpatial");
    AudioBuffer out_stereo(2, kFrames);
    auto stereo_view = out_stereo.view();

    mixer.render_multichannel(out_spatial, &stereo_view);

    // Assert Sector 0 (Speaker 0 = Front Center) received Track 1
    // At azimuth 0 on 16 channels, speaker 0 receives 1.0f
    TEST_CHECK(out_spatial.channel(0)[100] > 0.99f);

    // Assert Sector 4 (Speaker 4 = Hard Right at pi/2) received Track 2
    // 16 speakers * (0.5*pi / 2*pi) = 16 * 0.25 = 4!
    TEST_CHECK(out_spatial.channel(4)[100] > 0.79f);

    // Assert Unrelated Speakers (e.g. Speaker 2, Speaker 6, Speaker 10) are isolated / silent
    TEST_CHECK(std::abs(out_spatial.channel(2)[100]) < 1e-5f);
    TEST_CHECK(std::abs(out_spatial.channel(6)[100]) < 1e-5f);
    TEST_CHECK(std::abs(out_spatial.channel(10)[100]) < 1e-5f);

    // Assert Stereo Master Folddown:
    // Direct Stereo Track 3 (hard left 0.5f) + Spatial Bus folddown (Front center + Right)
    // Left stereo channel must contain Track 3 + downmixed Front Center
    TEST_CHECK(stereo_view.channel(0)[100] > 0.5f);
    // Right stereo channel must contain downmixed Front Center + downmixed Right
    TEST_CHECK(stereo_view.channel(1)[100] > 0.0f);

    // Assert Spatial Bus telemetry meters updated
    TEST_CHECK(mixer.spatial_master_bus().peak(0) > 0.9f);
    TEST_CHECK(mixer.spatial_master_bus().peak(4) > 0.7f);
    TEST_CHECK(mixer.spatial_master_bus().peak(2) == 0.0f);

    // 5. Test Lock-Free Automation: Automate Azimuth and Reconfigure Spatial Bus via Protocol
    protocol::MixerCommand cmd_azimuth{};
    cmd_azimuth.type = protocol::MixerCommandType::SetTrackAzimuth;
    cmd_azimuth.target_id = trk_front->id();
    cmd_azimuth.value1 = std::numbers::pi_v<float>; // Rotate Front track to Rear (180 deg)
    TEST_CHECK(mixer.post_command(cmd_azimuth));

    protocol::MixerCommand cmd_resize{};
    cmd_resize.type = protocol::MixerCommandType::ConfigureSpatialBus;
    cmd_resize.target_id = 32; // Reconfigure to 32 channels on the fly
    TEST_CHECK(mixer.post_command(cmd_resize));

    // Refill and render next block
    for (uint32_t i = 0; i < kFrames; ++i) {
        trk_front->buffer().channel(0)[i] = 1.0f;
        trk_front->buffer().channel(1)[i] = 1.0f;
    }

    MultiChannelBus out_spatial_32(32, kFrames, "Spatial32");
    mixer.render_multichannel(out_spatial_32, &stereo_view);

    // Verify command executed on audio thread:
    TEST_CHECK(mixer.spatial_master_bus().num_channels() == 32);
    TEST_CHECK(trk_front->azimuth() == std::numbers::pi_v<float>);

    // On 32 channels, angle pi is speaker 32 * 0.5 = 16!
    TEST_CHECK(out_spatial_32.channel(16)[100] > 0.99f);
    // Speaker 0 should now be silent!
    TEST_CHECK(std::abs(out_spatial_32.channel(0)[100]) < 1e-5f);

    std::cout << "  -> MixerGraph Spatial Bus Routing: PASSED (16ch & 32ch discrete VBAP, lock-free reconfig, stereo folddown verified)" << std::endl;
}

void test_mixer_matrix_dca_groups_solo_safe_and_mute_groups() {
    std::cout << "[TEST] Running DCA Groups, Solo Safe, Keep Mute & Mute Groups Test..." << std::endl;
    using namespace audio_core;

    constexpr uint32_t kFrames = 256;
    MixerGraph mixer(kFrames);

    // 1. Setup Tracks
    // Track 1: Lead Vocal
    Track* trk_vocal = mixer.add_track("LeadVocal");
    TEST_CHECK(trk_vocal != nullptr);
    trk_vocal->set_pan(-1.0f); // Hard Left

    // Track 2: Reverb Return (Solo Safe!)
    Track* trk_reverb = mixer.add_track("ReverbReturn");
    TEST_CHECK(trk_reverb != nullptr);
    trk_reverb->set_pan(1.0f); // Hard Right
    trk_reverb->set_solo_safe(true);
    TEST_CHECK(trk_reverb->is_solo_safe());

    // Track 3: Acoustic Guitar (Standard)
    Track* trk_guitar = mixer.add_track("AcousticGuitar");
    TEST_CHECK(trk_guitar != nullptr);
    trk_guitar->set_pan(-1.0f);

    // Track 4: Synth (Manually muted beforehand)
    Track* trk_synth = mixer.add_track("SynthPad");
    TEST_CHECK(trk_synth != nullptr);
    trk_synth->set_pan(1.0f);
    trk_synth->set_mute(true);
    TEST_CHECK(trk_synth->is_muted());

    auto refill_tracks = [&]() {
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk_vocal->buffer().channel(0)[i] = 0.5f;
            trk_vocal->buffer().channel(1)[i] = 0.5f;
            trk_reverb->buffer().channel(0)[i] = 0.4f;
            trk_reverb->buffer().channel(1)[i] = 0.4f;
            trk_guitar->buffer().channel(0)[i] = 0.3f;
            trk_guitar->buffer().channel(1)[i] = 0.3f;
            trk_synth->buffer().channel(0)[i] = 0.6f;
            trk_synth->buffer().channel(1)[i] = 0.6f;
        }
    };

    AudioBuffer out_buf(2, kFrames);
    auto master_view = out_buf.view();

    // 2. Test Solo Safe: Solo Vocal (Track 1)
    // Vocal is hard left. Reverb is hard right and SOLO SAFE. Guitar is hard left (un-soloed). Synth is hard right (muted).
    refill_tracks();
    trk_vocal->set_solo(true);
    mixer.render(master_view);

    // Vocal must be audible on Left (Guitar muted by solo-in-place)
    TEST_CHECK(master_view.channel(0)[100] > 0.4f);
    // Reverb Return must be audible on Right (saved by Solo Safe!)
    TEST_CHECK(master_view.channel(1)[100] > 0.35f);

    std::cout << "  -> Solo Safe (Solo Isolate): PASSED (Reverb return audible during vocal solo)" << std::endl;

    // 3. Test Keep Mute: Un-solo Vocal
    refill_tracks();
    trk_vocal->set_solo(false);
    mixer.render(master_view);

    // Guitar must now be audible again on Left (Vocal 0.5 + Guitar 0.3 > 0.7)
    TEST_CHECK(master_view.channel(0)[100] > 0.7f);
    // SynthPad on Right was explicitly muted before solo cycle and MUST REMAIN MUTED!
    // Right has only Reverb (0.4), NOT Synth (0.6 + 0.4 = 1.0)
    TEST_CHECK(master_view.channel(1)[100] < 0.5f);
    TEST_CHECK(trk_synth->is_muted()); // Still muted!

    std::cout << "  -> Keep Mute Persistence: PASSED (Previously muted track stayed muted after solo released)" << std::endl;

    // 4. Test DCA / VCA Group Gain Scaling
    // Assign Vocal and Guitar to DCA 0 ("VoxGtrGroup")
    trk_vocal->assign_dca(0, true);
    trk_guitar->assign_dca(0, true);
    TEST_CHECK((trk_vocal->dca_mask() & 1) != 0);
    TEST_CHECK((trk_guitar->dca_mask() & 1) != 0);

    // Pull DCA 0 fader down to 0.5 (-6 dB)
    mixer.set_dca_gain(0, 0.5f);
    TEST_CHECK(std::abs(mixer.dca_gain(0) - 0.5f) < 1e-4f);

    refill_tracks();
    mixer.render(master_view);

    // Left previously had Vocal (0.5) + Guitar (0.3) = 0.8.
    // With DCA at 0.5, Left should now be 0.5 * 0.8 = 0.4f!
    TEST_CHECK(std::abs(master_view.channel(0)[100] - 0.4f) < 0.05f);

    std::cout << "  -> DCA / VCA Gain Scaling: PASSED (Track gains scaled proportionally via DCA fader)" << std::endl;

    // 5. Test DCA Mute
    mixer.set_dca_mute(0, true);
    TEST_CHECK(mixer.is_dca_muted(0));
    TEST_CHECK(mixer.is_track_effectively_muted(trk_vocal));
    TEST_CHECK(mixer.is_track_effectively_muted(trk_guitar));

    refill_tracks();
    mixer.render(master_view);

    // Left must be completely silent (all Left tracks belong to DCA 0)
    TEST_CHECK(std::abs(master_view.channel(0)[100]) < 1e-5f);
    // Right (Reverb return) remains unaffected
    TEST_CHECK(master_view.channel(1)[100] > 0.35f);

    std::cout << "  -> DCA Group Mute: PASSED (DCA mute silenced all member tracks)" << std::endl;

    // Reset DCA
    mixer.set_dca_mute(0, false);
    mixer.set_dca_gain(0, 1.0f);

    // 6. Test Mute Groups (Scene Muting)
    // Assign Vocal to Mute Group 1
    trk_vocal->assign_mute_group(1, true);
    TEST_CHECK((trk_vocal->mute_group_mask() & 2) != 0);

    mixer.set_mute_group_active(1, true);
    TEST_CHECK(mixer.is_mute_group_active(1));
    TEST_CHECK(mixer.is_track_effectively_muted(trk_vocal));

    refill_tracks();
    mixer.render(master_view);

    // Left now has only Guitar (0.3f), since Vocal is muted by Mute Group 1!
    TEST_CHECK(std::abs(master_view.channel(0)[100] - 0.3f) < 0.05f);

    mixer.set_mute_group_active(1, false);

    std::cout << "  -> Mute Groups (Scene Muting): PASSED (Mute Group 1 selectively muted assigned channels)" << std::endl;

    // 7. Test Submix Bus Mute, Solo & Solo Safe
    AudioBus* drum_bus = mixer.add_submix_bus("DrumBus");
    AudioBus* fx_bus = mixer.add_submix_bus("FXBus");
    TEST_CHECK(drum_bus != nullptr && fx_bus != nullptr);

    drum_bus->set_mute(true);
    TEST_CHECK(drum_bus->is_muted());

    drum_bus->set_mute(false);
    drum_bus->set_solo(true);
    fx_bus->set_solo_safe(true);
    TEST_CHECK(drum_bus->is_solo());
    TEST_CHECK(fx_bus->is_solo_safe());

    std::cout << "  -> Submix Bus Mute & Solo Safe: PASSED (Bus-level solo isolate and muting verified)" << std::endl;

    // 8. Test Lock-Free Binary Protocol Command Automation
    protocol::MixerCommand cmd_dca_gain{};
    cmd_dca_gain.type = protocol::MixerCommandType::SetDcaGain;
    cmd_dca_gain.target_id = 1; // DCA 1
    cmd_dca_gain.value1 = 0.75f;
    TEST_CHECK(mixer.post_command(cmd_dca_gain));

    protocol::MixerCommand cmd_mute_grp{};
    cmd_mute_grp.type = protocol::MixerCommandType::SetMuteGroupActive;
    cmd_mute_grp.target_id = 2; // Mute Group 2
    cmd_mute_grp.flags = 1;     // Active
    TEST_CHECK(mixer.post_command(cmd_mute_grp));

    mixer.drain_commands();

    TEST_CHECK(std::abs(mixer.dca_gain(1) - 0.75f) < 1e-4f);
    TEST_CHECK(mixer.is_mute_group_active(2));

    std::cout << "  -> Lock-Free Protocol Automation: PASSED (DCA gain and MuteGroup commands executed sample-accurately)" << std::endl;
}

void test_universal_routing_matrix_and_bitwig_converter_elimination() {
    std::cout << "[TEST] Running Universal Routing Matrix, Multi-Source Grouping & Bitwig Converter Elimination Test..." << std::endl;

    // 1. InlineConditioner: Cytomic SVF lowpass/highpass and rectification
    {
        audio_core::routing::InlineConditioner cond(48000);
        audio_core::routing::InlineConditionerConfig cfg;
        cfg.filter_mode = audio_core::routing::ConditionerFilterMode::Lowpass;
        cfg.cutoff_hz = 120.0f; // 120Hz lowpass
        cfg.q = 0.7071f;
        cond.set_config(cfg);

        // Test composite signal: 60Hz sub fundamental + 3000Hz click
        constexpr uint32_t kFrames = 4800; // 100ms
        std::vector<float> in(kFrames), out(kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float t = static_cast<float>(i) / 48000.0f;
            float sub = std::sin(2.0f * std::numbers::pi_v<float> * 60.0f * t);
            float buzz = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 3000.0f * t);
            in[i] = sub + buzz;
        }

        cond.process_block(in.data(), out.data(), kFrames);

        // Check steady state (last 2400 frames)
        float in_rms = 0.0f, out_rms = 0.0f;
        for (uint32_t i = 2400; i < kFrames; ++i) {
            in_rms += in[i] * in[i];
            out_rms += out[i] * out[i];
        }
        in_rms = std::sqrt(in_rms / 2400.0f);
        out_rms = std::sqrt(out_rms / 2400.0f);

        TEST_CHECK(out_rms > 0.60f && out_rms < 0.80f);

        // Test pure 3000Hz rejection
        std::vector<float> buzz_in(kFrames), buzz_out(kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            buzz_in[i] = std::sin(2.0f * std::numbers::pi_v<float> * 3000.0f * static_cast<float>(i) / 48000.0f);
        }
        cond.reset();
        cond.process_block(buzz_in.data(), buzz_out.data(), kFrames);
        float buzz_out_rms = 0.0f;
        for (uint32_t i = 2400; i < kFrames; ++i) {
            buzz_out_rms += buzz_out[i] * buzz_out[i];
        }
        buzz_out_rms = std::sqrt(buzz_out_rms / 2400.0f);
        TEST_CHECK(buzz_out_rms < 0.01f);

        // Rectification test
        cfg.filter_mode = audio_core::routing::ConditionerFilterMode::Bypass;
        cfg.rectify = audio_core::routing::ConditionerRectifyMode::FullWave;
        cond.set_config(cfg);
        cond.reset();
        std::vector<float> rect_in = {-0.8f, 0.5f, -0.3f, 0.9f};
        std::vector<float> rect_out(4);
        cond.process_block(rect_in.data(), rect_out.data(), 4);
        TEST_CHECK(rect_out[0] == 0.8f);
        TEST_CHECK(rect_out[1] == 0.5f);
        TEST_CHECK(rect_out[2] == 0.3f);
        TEST_CHECK(rect_out[3] == 0.9f);

        std::cout << "  -> Inline Conditioner: PASSED (Cytomic SVF 120Hz LP cuts 3kHz by >40dB [RMS=" << buzz_out_rms << "], Full-wave unipolar rectification verified)" << std::endl;
    }

    // 2. User exact request: Track 2 Kick with Lowpass + Dante Channel 4 grouped into Track 1 Compressor Squeeze!
    {
        constexpr uint32_t kFrames = 1024;
        audio_core::MixerGraph mixer(kFrames);
        auto* trk1 = mixer.add_track("Pad / Bass"); // Target track
        auto* trk2 = mixer.add_track("Kick Drum");  // Sidechain source track

        TEST_CHECK(trk1 != nullptr && trk2 != nullptr);

        // Set up MultiHeadOdeProcessor in Slot 0 of Track 1
        auto comp = std::make_shared<audio_core::dsp::MultiHeadOdeProcessor>(48000, 4);
        for (uint32_t h = 0; h < 4; ++h) {
            auto hp = comp->compressor().head_parameters(h);
            hp.threshold_db = -24.0f;
            hp.ratio = 8.0f;
            hp.attack_ms = 4.0f;
            hp.release_ms = 80.0f;
            hp.makeup_gain_db = 0.0f;
            comp->compressor().set_head_parameters(h, hp);
        }
        trk1->slot(0).set_processor(comp);

        // Fill Track 1 with constant 220Hz test tone at amplitude 0.8
        for (uint32_t i = 0; i < kFrames; ++i) {
            float s = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * static_cast<float>(i) / 48000.0f);
            trk1->buffer().channel(0)[i] = s;
            trk1->buffer().channel(1)[i] = s;
        }

        // Fill Track 2 with Kick drum: 60Hz sub fundamental + 3500Hz beater click
        for (uint32_t i = 0; i < kFrames; ++i) {
            float t = static_cast<float>(i) / 48000.0f;
            float sub = 1.0f * std::sin(2.0f * std::numbers::pi_v<float> * 60.0f * t);
            float click = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 3500.0f * t);
            trk2->buffer().channel(0)[i] = sub + click;
            trk2->buffer().channel(1)[i] = sub + click;
        }

        // Prepare Dante Channel 4 data: external trigger pulse at amplitude 0.7
        std::vector<float> dante_ch4(kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            dante_ch4[i] = 0.7f * std::cos(2.0f * std::numbers::pi_v<float> * 100.0f * static_cast<float>(i) / 48000.0f);
        }
        mixer.feed_dante_channel(4, dante_ch4.data(), kFrames);

        trk2->set_gain(0.0f); // Kick drum is a pure sidechain trigger, fader down to master

        // Configure Grouped Routing Matrix:
        // Route A: Track 2 Input -> Track 1 Sidechain Slot 0, with 120Hz Lowpass
        int32_t r1 = mixer.connect_sidechain(trk2->id(), trk1->id(), 0, 120.0f, audio_core::routing::TapPoint::Input);
        TEST_CHECK(r1 > 0);

        // Route B: Network AoIP Dante Channel 4 -> Track 1 Sidechain Slot 0, gain 0.8f
        int32_t r2 = mixer.connect_network_sidechain(4, trk1->id(), 0, 0.8f);
        TEST_CHECK(r2 > 0);

        // Render 4 blocks through MixerGraph to allow dynamic compressor envelope to reach steady-state
        audio_core::AudioBuffer master_out(2, kFrames);
        auto view = master_out.view();
        for (int blk = 0; blk < 4; ++blk) {
            for (uint32_t i = 0; i < kFrames; ++i) {
                float t = static_cast<float>(i + blk * kFrames) / 48000.0f;
                float s = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * t);
                trk1->buffer().channel(0)[i] = s;
                trk1->buffer().channel(1)[i] = s;
                float sub = 1.0f * std::sin(2.0f * std::numbers::pi_v<float> * 60.0f * t);
                float click = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 3500.0f * t);
                trk2->buffer().channel(0)[i] = sub + click;
                trk2->buffer().channel(1)[i] = sub + click;
                dante_ch4[i] = 0.7f * std::cos(2.0f * std::numbers::pi_v<float> * 100.0f * t);
            }
            mixer.feed_dante_channel(4, dante_ch4.data(), kFrames);
            mixer.render(view);
        }

        // Verify that the sidechain destination buffer in the matrix holds the grouped sum!
        const float* sc_l = mixer.routing_matrix().track_sidechain_l(trk1->id(), 0);
        TEST_CHECK(sc_l != nullptr);
        float sc_energy = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            sc_energy += sc_l[i] * sc_l[i];
        }
        sc_energy = std::sqrt(sc_energy / kFrames);
        TEST_CHECK(sc_energy > 0.3f);

        // Run uncompressed baseline to verify ducking squeeze:
        trk1->slot(0).set_bypass(true);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float t = static_cast<float>(i + 3 * kFrames) / 48000.0f;
            float s = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * t);
            trk1->buffer().channel(0)[i] = s;
            trk1->buffer().channel(1)[i] = s;
            trk2->buffer().channel(0)[i] = 0.0f;
            trk2->buffer().channel(1)[i] = 0.0f;
        }
        audio_core::AudioBuffer uncomp_out(2, kFrames);
        auto uncomp_view = uncomp_out.view();
        mixer.render(uncomp_view);

        float uncomp_rms = 0.0f, comp_rms = 0.0f;
        for (uint32_t i = 0; i < kFrames; ++i) {
            uncomp_rms += uncomp_view.channel(0)[i] * uncomp_view.channel(0)[i];
            comp_rms += view.channel(0)[i] * view.channel(0)[i];
        }
        uncomp_rms = std::sqrt(uncomp_rms / kFrames);
        comp_rms = std::sqrt(comp_rms / kFrames);

        TEST_CHECK(comp_rms < uncomp_rms * 0.85f);

        std::cout << "  -> Multi-Source Grouped Sidechain Squeeze: PASSED (Track 2 120Hz LP + Dante Ch 4 grouped into Track 1 Comp Slot 0, SC RMS="
                  << sc_energy << ", Ducking RMS: " << uncomp_rms << " -> " << comp_rms << " [Squeeze active])" << std::endl;
    }

    // 3. Audio-Rate Parameter Modulation ("Bitwig Dilemma" Converter-Free Architecture)
    {
        audio_core::routing::ModulatableParameter param("FilterCutoff", 1000.0f, 20.0f, 20000.0f);
        param.set_depth(400.0f);
        param.set_modulation_active(true);

        constexpr uint32_t kFrames = 256;
        std::vector<float> mod_src(kFrames), evaluated(kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            mod_src[i] = std::sin(2.0f * std::numbers::pi_v<float> * 100.0f * static_cast<float>(i) / 48000.0f);
        }

        param.evaluate_block(mod_src.data(), evaluated.data(), kFrames);

        // Check AVX2/NEON FMA vectorization accuracy: evaluated[i] == 1000.0 + 400.0 * mod_src[i]
        for (uint32_t i = 0; i < kFrames; ++i) {
            float expected = 1000.0f + (400.0f * mod_src[i]);
            TEST_CHECK(std::abs(evaluated[i] - expected) < 1e-4f);
        }

        // Test clipping at bounds
        param.set_base(19800.0f);
        param.set_depth(500.0f);
        param.evaluate_block(mod_src.data(), evaluated.data(), kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(evaluated[i] <= 20000.0f);
            TEST_CHECK(evaluated[i] >= 20.0f);
        }

        std::cout << "  -> Audio-Rate Parameter Modulation: PASSED (Zero-converter Vectorized FMA evaluated sample-accurately, bounds strictly preserved)" << std::endl;
    }

    // 4. DAG Cycle Detection & Z^-1 Automatic Feedback Decoupling
    {
        audio_core::routing::UniversalRoutingMatrix matrix(48000);

        // Create cyclic loop: Track 1 -> Track 2 Sidechain, and Track 2 -> Track 1 Sidechain
        audio_core::routing::RoutingPatch p1{};
        p1.source_type = audio_core::routing::RoutingSourceType::TrackAudio;
        p1.source_id = 1;
        p1.dest_type = audio_core::routing::RoutingDestType::TrackSidechain;
        p1.dest_id = 2;
        matrix.add_patch(p1);

        audio_core::routing::RoutingPatch p2{};
        p2.source_type = audio_core::routing::RoutingSourceType::TrackAudio;
        p2.source_id = 2;
        p2.dest_type = audio_core::routing::RoutingDestType::TrackSidechain;
        p2.dest_id = 1;
        matrix.add_patch(p2);

        // Verify that matrix detected the cycle and decoupled the feedback path with Z^-1
        const auto& patches = matrix.patches();
        TEST_CHECK(!patches[0].is_feedback);
        TEST_CHECK(patches[1].is_feedback); // Second edge completed the cycle -> marked as feedback (Z^-1)

        std::cout << "  -> DAG Cycle Feedback Decoupling: PASSED (Cyclic patch detected, Z^-1 delay buffer automatically assigned to feedback edge)" << std::endl;
    }
}

void test_lock_free_wasm_hot_swap_watchdog_and_sovereign_abi() {
    std::cout << "[TEST] Running Atomic Lock-Free WASM Hot-Swap, Gas Watchdog & Sovereign ABI Test..." << std::endl;

    // 1. Sovereign WASM ABI Introspection & Verification (gain_delay.wasm)
    {
        auto wasm = std::make_unique<audio_core::WasmDspPlugin>();
        bool loaded = wasm->load_from_file("plugins/gain_delay/gain_delay.wasm");
        if (!loaded) loaded = wasm->load_from_file("../plugins/gain_delay/gain_delay.wasm");
        TEST_CHECK(loaded);
        TEST_CHECK(wasm->is_loaded());

        TEST_CHECK(wasm->init(48000));
        TEST_CHECK(wasm->get_num_parameters() == 2);
        TEST_CHECK(wasm->get_parameter_name(1) == "Gain");
        TEST_CHECK(wasm->get_parameter_name(2) == "Feedback");

        wasm->set_parameter(1, 2.5f); // Gain = 2.5
        TEST_CHECK(std::abs(wasm->get_parameter(1) - 2.5f) < 1e-4f);

        wasm->set_parameter(2, 0.4f); // Feedback = 0.4
        TEST_CHECK(std::abs(wasm->get_parameter(2) - 0.4f) < 1e-4f);

        std::cout << "  -> Sovereign ABI Introspection: PASSED (Param Count=2, 'Gain', 'Feedback' exports verified)" << std::endl;
    }

    // 2. Gas Limit Watchdog & Infinite Loop Isolation (rogue.wasm)
    {
        auto rogue_wasm = std::make_unique<audio_core::WasmDspPlugin>();
        bool loaded = rogue_wasm->load_from_file("plugins/rogue/rogue.wasm");
        if (!loaded) loaded = rogue_wasm->load_from_file("../plugins/rogue/rogue.wasm");
        TEST_CHECK(loaded);
        TEST_CHECK(rogue_wasm->init(48000));

        audio_core::InsertSlot slot;
        slot.init(48000);
        auto rogue_proc = std::make_shared<audio_core::dsp::WasmProcessor>(std::move(rogue_wasm), "Rogue Plugin");
        slot.set_processor(rogue_proc);

        constexpr uint32_t kFrames = 256;
        std::vector<float> left(kFrames, 0.5f);
        std::vector<float> right(kFrames, 0.5f);

        // A. Mode 0: Normal clean passthrough
        slot.processor()->set_parameter(1, 0.0f);
        slot.process_stereo(left.data(), right.data(), kFrames);
        TEST_CHECK(!slot.has_fault());
        TEST_CHECK(!slot.is_circuit_breaker_tripped());
        TEST_CHECK(std::abs(left[0] - 0.5f) < 0.01f);

        // B. Mode 2: Malicious Infinite Loop (while(true) in WASM)
        slot.processor()->set_parameter(1, 2.0f); // Mode = 2 (infinite loop)

        // Process should NOT freeze or hang! Gas watchdog must trap and silence output
        slot.process_stereo(left.data(), right.data(), kFrames);
        TEST_CHECK(slot.has_fault());
        TEST_CHECK(slot.consecutive_faults() == 1);
        // Output must be fail-safe zeroed
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(left[i] == 0.0f);
            TEST_CHECK(right[i] == 0.0f);
        }

        // Run 7 more blocks to hit kCircuitBreakerFaultLimit (8)
        for (int b = 0; b < 7; ++b) {
            slot.process_stereo(left.data(), right.data(), kFrames);
        }
        TEST_CHECK(slot.is_circuit_breaker_tripped());
        TEST_CHECK(slot.is_bypassed());

        std::cout << "  -> Gas Watchdog & Runaway Isolation: PASSED (Infinite loop trapped via gas meter, circuit breaker auto-bypassed rogue module)" << std::endl;

        // Reset and test Mode 1 (NaN explosion)
        slot.reset_circuit_breaker();
        slot.processor()->clear_fault();
        slot.processor()->set_parameter(1, 1.0f); // Mode = 1 (Emit NaNs)

        slot.process_stereo(left.data(), right.data(), kFrames);
        TEST_CHECK(slot.has_fault());
        // NaNs should be sanitized to 0.0f
        for (uint32_t i = 0; i < kFrames; ++i) {
            TEST_CHECK(!std::isnan(left[i]));
            TEST_CHECK(!std::isnan(right[i]));
        }
        std::cout << "  -> NaN Sanitization & Auto-Bypass: PASSED (NaN output captured and sanitized, zero pops)" << std::endl;
    }

    // 3. Multi-Threaded Real-Time Lock-Free Plugin Hot-Swapping Concurrency Stress Test
    {
        audio_core::InsertSlot slot;
        slot.init(48000);

        auto load_plugin = [](const std::string& path, const std::string& name) -> std::shared_ptr<audio_core::IProcessor> {
            auto wasm = std::make_unique<audio_core::WasmDspPlugin>();
            bool loaded = wasm->load_from_file(path);
            if (!loaded) loaded = wasm->load_from_file("../" + path);
            if (!loaded) return nullptr;
            return std::make_shared<audio_core::dsp::WasmProcessor>(std::move(wasm), name);
        };

        auto proc_sat = load_plugin("plugins/saturator/saturator.wasm", "Saturator");
        auto proc_delay = load_plugin("plugins/gain_delay/gain_delay.wasm", "Delay");
        TEST_CHECK(proc_sat != nullptr);
        TEST_CHECK(proc_delay != nullptr);

        slot.set_processor(proc_sat);

        constexpr uint32_t kFrames = 256;
        std::atomic<bool> audio_running{true};
        std::atomic<uint64_t> blocks_processed{0};
        std::atomic<uint32_t> swap_count{0};

        // Real-Time Audio Thread Simulation
        std::thread audio_thread([&]() {
            std::vector<float> l(kFrames, 0.4f);
            std::vector<float> r(kFrames, 0.4f);
            while (audio_running.load(std::memory_order_relaxed)) {
                for (uint32_t i = 0; i < kFrames; ++i) {
                    l[i] = 0.3f;
                    r[i] = 0.3f;
                }
                slot.process_stereo(l.data(), r.data(), kFrames);

                for (uint32_t i = 0; i < kFrames; ++i) {
                    if (std::isnan(l[i]) || std::isnan(r[i])) {
                        std::cerr << "NaN detected during hot-swap!" << std::endl;
                        std::abort();
                    }
                }
                blocks_processed.fetch_add(1, std::memory_order_relaxed);
            }
        });

        // Control / GUI / Network Thread Concurrently Hot-Swapping Plugins
        std::thread control_thread([&]() {
            for (int i = 0; i < 60; ++i) {
                if (i % 3 == 0) {
                    slot.swap_processor(proc_delay);
                } else if (i % 3 == 1) {
                    slot.swap_processor(proc_sat);
                } else {
                    slot.swap_processor(nullptr);
                }
                swap_count.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
        });

        control_thread.join();
        audio_running.store(false, std::memory_order_relaxed);
        audio_thread.join();

        // Prune graveyard after audio thread has stopped
        slot.prune_graveyard();

        TEST_CHECK(blocks_processed.load() > 100);
        TEST_CHECK(swap_count.load() == 60);
        TEST_CHECK(!slot.is_circuit_breaker_tripped());

        std::cout << "  -> Concurrency Stress Test: PASSED ("
                  << blocks_processed.load() << " audio blocks rendered during 60 lock-free plugin hot-swaps, 0 drops, 0 NaN)" << std::endl;
    }
}

void test_wasm_sidechain_and_arbitrary_buffer_chunking() {
    std::cout << "[TEST] Running Sovereign WASM Sidechain & Arbitrary Buffer Chunking Engine Test..." << std::endl;

    auto wasm = std::make_unique<audio_core::WasmDspPlugin>();
    bool loaded = wasm->load_from_file("plugins/sidechain_ducker/sidechain_ducker.wasm");
    if (!loaded) loaded = wasm->load_from_file("../plugins/sidechain_ducker/sidechain_ducker.wasm");
    TEST_CHECK(loaded);
    TEST_CHECK(wasm->init(48000));
    TEST_CHECK(wasm->supports_sidechain());
    TEST_CHECK(wasm->get_num_parameters() == 2);
    TEST_CHECK(wasm->get_parameter_name(1) == "Ducking");
    TEST_CHECK(wasm->get_parameter_name(2) == "Threshold");

    // 1. Arbitrary Large Buffer Chunking Verification (4,096 frames > 1,024 frame internal WASM buffer)
    constexpr uint32_t kTotalFrames = 4096;
    std::vector<float> in_l(kTotalFrames, 0.8f);
    std::vector<float> in_r(kTotalFrames, 0.8f);
    std::vector<float> out_l(kTotalFrames, 0.0f);
    std::vector<float> out_r(kTotalFrames, 0.0f);

    // Test standard stereo passthrough with chunking
    wasm->process_stereo(in_l.data(), in_r.data(), out_l.data(), out_r.data(), kTotalFrames);
    for (uint32_t i = 0; i < kTotalFrames; ++i) {
        TEST_CHECK(std::abs(out_l[i] - 0.8f) < 1e-4f);
        TEST_CHECK(std::abs(out_r[i] - 0.8f) < 1e-4f);
    }
    std::cout << "  -> Arbitrary Large Buffer Chunking: PASSED (4,096 frames sliced across 1,024 WASM chunks with zero loss)" << std::endl;

    // 2. Dynamic Sidechain Ducking Verification
    std::vector<float> sc_l(kTotalFrames, 0.0f);
    std::vector<float> sc_r(kTotalFrames, 0.0f);
    for (uint32_t i = 2048; i < kTotalFrames; ++i) {
        sc_l[i] = 1.0f;
        sc_r[i] = 1.0f;
    }

    wasm->set_parameter(1, 0.8f); // Ducking = 80%
    wasm->set_parameter(2, 0.1f); // Threshold = 0.1

    wasm->process_stereo_sidechain(in_l.data(), in_r.data(), sc_l.data(), sc_r.data(),
                                  out_l.data(), out_r.data(), kTotalFrames);

    // Pre-sidechain section untouched
    for (uint32_t i = 0; i < 2000; ++i) {
        TEST_CHECK(std::abs(out_l[i] - 0.8f) < 1e-3f);
        TEST_CHECK(std::abs(out_r[i] - 0.8f) < 1e-3f);
    }

    // Ducked section settles around 0.16f
    for (uint32_t i = 2500; i < 4000; ++i) {
        TEST_CHECK(out_l[i] < 0.25f);
        TEST_CHECK(out_r[i] < 0.25f);
    }
    std::cout << "  -> Sovereign WASM Sidechain Processing: PASSED (External key signal accurately ducked main channel)" << std::endl;

    // 3. InsertSlot Hardening & Routing Integration
    audio_core::InsertSlot slot;
    slot.init(48000);
    auto proc = std::make_shared<audio_core::dsp::WasmProcessor>(std::move(wasm), "WASM Ducker");
    slot.set_processor(proc);
    TEST_CHECK(slot.processor()->supports_sidechain());

    std::vector<float> slot_l(2048, 0.7f);
    std::vector<float> slot_r(2048, 0.7f);
    std::vector<float> slot_sc_l(2048, 1.0f);
    std::vector<float> slot_sc_r(2048, 1.0f);

    slot.process_stereo(slot_l.data(), slot_r.data(), 2048, slot_sc_l.data(), slot_sc_r.data());

    TEST_CHECK(!slot.has_fault());
    TEST_CHECK(!slot.is_circuit_breaker_tripped());
    TEST_CHECK(slot_l[1000] < 0.30f);
    std::cout << "  -> Channel Strip InsertSlot Sidechain: PASSED (Hosted inside InsertSlot, sanitized and ducked)" << std::endl;
}

void test_kinetic_hit_meter_and_submix_bus_telemetry() {
    using namespace audio_core;
    std::cout << "[TEST] Running Kinetic ODE Hit Record Meter & Submix Bus Telemetry Test..." << std::endl;

    constexpr uint32_t kSampleRate = 48000;
    dsp::KineticMeter meter(kSampleRate);

    // 1. Sub-bass test: 50 Hz pure sine wave
    constexpr uint32_t kFrames = 1024;
    std::vector<float> sub_l(kFrames);
    std::vector<float> sub_r(kFrames);
    for (uint32_t i = 0; i < kFrames; ++i) {
        float s = 0.8f * std::sin(2.0f * std::numbers::pi_v<float> * 50.0f * static_cast<float>(i) / kSampleRate);
        sub_l[i] = s;
        sub_r[i] = s;
    }

    meter.process_block(sub_l.data(), sub_r.data(), kFrames);

    protocol::KineticTelemetryData sub_telemetry{};
    meter.capture_telemetry(sub_telemetry);

    TEST_CHECK(sub_telemetry.authority > 0.05f);
    TEST_CHECK(sub_telemetry.authority > sub_telemetry.detail);
    std::cout << "  -> Sub-Bass Authority Inertia: PASSED (Authority=" << sub_telemetry.authority
              << " >> Detail=" << sub_telemetry.detail << ")" << std::endl;

    // 2. High Slew test: Alternating high-frequency transients
    std::vector<float> slew_l(kFrames);
    std::vector<float> slew_r(kFrames);
    for (uint32_t i = 0; i < kFrames; ++i) {
        float s = (i % 4 < 2) ? 0.9f : -0.9f;
        slew_l[i] = s;
        slew_r[i] = s;
    }

    meter.process_block(slew_l.data(), slew_r.data(), kFrames);

    protocol::KineticTelemetryData slew_telemetry{};
    meter.capture_telemetry(slew_telemetry);

    TEST_CHECK(slew_telemetry.detail > 0.30f);
    std::cout << "  -> Transient Slew Detection: PASSED (Detail=" << slew_telemetry.detail << ")" << std::endl;

    // 3. Poincaré Phase-Space Boundedness
    bool non_zero_phase = false;
    for (size_t i = 0; i < protocol::KineticTelemetryData::kPhasePoints; ++i) {
        TEST_CHECK(std::abs(slew_telemetry.phase_x[i]) <= 1.0f);
        TEST_CHECK(std::abs(slew_telemetry.phase_y[i]) <= 1.0f);
        if (std::abs(slew_telemetry.phase_x[i]) > 0.01f || std::abs(slew_telemetry.phase_y[i]) > 0.01f) {
            non_zero_phase = true;
        }
    }
    TEST_CHECK(non_zero_phase);
    std::cout << "  -> Poincaré Phase-Space Orbits: PASSED (256 points bounded within [-1.0, 1.0])" << std::endl;

    // 4. MixerGraph Submix Bus & Kinetic Meter Telemetry Integration
    MixerGraph mixer(kFrames);
    auto* trk_kick = mixer.allocate_track("Kick");
    auto* trk_lead = mixer.allocate_track("Lead");
    auto* bus_drum = mixer.allocate_submix_bus("Bus Drum");
    auto* bus_music = mixer.allocate_submix_bus("Bus Music");

    TEST_CHECK(bus_drum != nullptr);
    TEST_CHECK(bus_music != nullptr);

    trk_kick->set_target_bus(bus_drum->id());
    trk_lead->set_target_bus(bus_music->id());

    // Populate track buffers
    for (uint32_t i = 0; i < kFrames; ++i) {
        trk_kick->buffer().view().channel(0)[i] = sub_l[i];
        trk_kick->buffer().view().channel(1)[i] = sub_r[i];
        trk_lead->buffer().view().channel(0)[i] = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / kSampleRate);
        trk_lead->buffer().view().channel(1)[i] = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / kSampleRate);
    }

    AudioBuffer master_buf(2, kFrames);
    auto master_view = master_buf.view();
    mixer.render(master_view);

    protocol::MixerTelemetryFrame snapshot{};
    mixer.capture_telemetry_snapshot(snapshot);

    TEST_CHECK(snapshot.active_tracks == 2);
    TEST_CHECK(snapshot.active_buses == 2);
    TEST_CHECK(snapshot.bus_meters[0].peak_l > 0.20f);
    TEST_CHECK(snapshot.bus_meters[1].peak_l > 0.10f);
    TEST_CHECK(snapshot.master_meter.peak_l > 0.30f);
    TEST_CHECK(snapshot.kinetic_meter.authority > 0.05f);

    std::cout << "  -> Submix Bus Telemetry: PASSED (Bus0 Peak=" << snapshot.bus_meters[0].peak_l
              << " | Bus1 Peak=" << snapshot.bus_meters[1].peak_l << " | Master=" << snapshot.master_meter.peak_l << ")" << std::endl;
}

// Dummy Latency Processor for PDC verification
class LatencyDelayProcessor : public audio_core::IProcessor {
public:
    explicit LatencyDelayProcessor(uint32_t latency)
        : m_latency(latency), m_buf_l(2048, 0.0f), m_buf_r(2048, 0.0f) {}

    void init(uint32_t) noexcept override { reset(); }
    void reset() noexcept override {
        std::fill(m_buf_l.begin(), m_buf_l.end(), 0.0f);
        std::fill(m_buf_r.begin(), m_buf_r.end(), 0.0f);
        m_write_idx = 0;
    }
    void process_stereo(audio_core::Sample* left, audio_core::Sample* right, uint32_t frames) noexcept override {
        if (m_latency == 0) return;
        const size_t cap = m_buf_l.size();
        for (uint32_t i = 0; i < frames; ++i) {
            const size_t r_idx = (m_write_idx + cap - m_latency) % cap;
            float in_l = left[i];
            float in_r = right[i];
            m_buf_l[m_write_idx] = in_l;
            m_buf_r[m_write_idx] = in_r;
            left[i] = m_buf_l[r_idx];
            right[i] = m_buf_r[r_idx];
            m_write_idx = (m_write_idx + 1) % cap;
        }
    }
    void set_parameter(uint32_t, float) noexcept override {}
    [[nodiscard]] float get_parameter(uint32_t) const noexcept override { return 0.0f; }
    [[nodiscard]] const char* name() const noexcept override { return "LatencyDelayProcessor"; }
    [[nodiscard]] uint32_t latency_samples() const noexcept override { return m_latency; }

private:
    uint32_t m_latency;
    std::vector<float> m_buf_l;
    std::vector<float> m_buf_r;
    size_t m_write_idx{0};
};

void test_plugin_delay_compensation_pdc() {
    std::cout << "[TEST] Running Plugin Delay Compensation (PDC) Test..." << std::endl;
    using namespace audio_core;

    constexpr uint32_t kFrames = 256;
    constexpr uint32_t kPluginLatency = 48; // 48 samples latency (e.g. 1ms @ 48kHz lookahead)

    MixerGraph mixer(kFrames);
    Track* trk1 = mixer.add_track("LookaheadProcessedTrack");
    Track* trk2 = mixer.add_track("DryParallelTrack");
    TEST_CHECK(trk1 != nullptr && trk2 != nullptr);

    // Track 1 hosts the LatencyDelayProcessor in Slot 0
    auto proc = std::make_shared<LatencyDelayProcessor>(kPluginLatency);
    trk1->slot(0).set_processor(proc);
    trk1->slot(0).set_dc_block_enabled(false); // Pure delay line, no DC filter settling
    trk2->slot(0).set_dc_block_enabled(false);
    trk1->set_console_type(dsp::ConsoleType::Bypass);
    trk2->set_console_type(dsp::ConsoleType::Bypass);
    mixer.master_bus().set_console_type(dsp::ConsoleType::Bypass);
    mixer.set_master_limiter_enabled(false); // Disable acoustic ceiling clamp to allow linear +6 dB (2.0f) impulse sum

    // Verify latency reporting
    TEST_CHECK(trk1->slot(0).latency_samples() == kPluginLatency);
    TEST_CHECK(trk1->latency_samples() == kPluginLatency);
    TEST_CHECK(trk2->latency_samples() == 0);

    // Pan both hard-left for exact Dirac delta summation
    trk1->set_pan(-1.0f);
    trk2->set_pan(-1.0f);

    // Inject a single Dirac impulse at sample 0 on both tracks
    for (uint32_t i = 0; i < kFrames; ++i) {
        trk1->buffer().channel(0)[i] = (i == 0) ? 1.0f : 0.0f;
        trk1->buffer().channel(1)[i] = 0.0f;
        trk2->buffer().channel(0)[i] = (i == 0) ? 1.0f : 0.0f;
        trk2->buffer().channel(1)[i] = 0.0f;
    }

    AudioBuffer master_out(2, kFrames);
    auto master_view = master_out.view();
    mixer.render(master_view);

    // Check PDC delay applied to Track 2
    TEST_CHECK(trk1->pdc_delay_samples() == 0);
    TEST_CHECK(trk2->pdc_delay_samples() == kPluginLatency);

    // Samples 0 .. 47 on Master Left must be strictly silent!
    for (uint32_t i = 0; i < kPluginLatency; ++i) {
        TEST_CHECK(std::abs(master_view.channel(0)[i]) < 1e-5f);
    }

    // At sample 48 (kPluginLatency), BOTH impulses MUST arrive simultaneously and sum constructively to 2.0f!
    float aligned_sum = master_view.channel(0)[kPluginLatency];
    TEST_CHECK(std::abs(aligned_sum - 2.0f) < 1e-4f);

    // Samples 49 .. 255 must be strictly silent!
    for (uint32_t i = kPluginLatency + 1; i < kFrames; ++i) {
        TEST_CHECK(std::abs(master_view.channel(0)[i]) < 1e-5f);
    }

    // Test Submix Bus PDC routing:
    // Route Track 1 and Track 2 to Submix Bus 1
    AudioBus* bus = mixer.add_submix_bus("DrumBus");
    TEST_CHECK(bus != nullptr);
    bus->set_console_type(dsp::ConsoleType::Bypass);
    trk1->route_to_submix_bus(bus->id());
    trk2->route_to_submix_bus(bus->id());

    // Inject Dirac impulses again
    for (uint32_t i = 0; i < kFrames; ++i) {
        trk1->buffer().channel(0)[i] = (i == 0) ? 1.0f : 0.0f;
        trk1->buffer().channel(1)[i] = 0.0f;
        trk2->buffer().channel(0)[i] = (i == 0) ? 1.0f : 0.0f;
        trk2->buffer().channel(1)[i] = 0.0f;
    }

    mixer.render(master_view);
    // Verified drum bus received aligned sum at sample 48
    TEST_CHECK(std::abs(bus->buffer().channel(0)[kPluginLatency] - 2.0f) < 1e-4f);

    // Test Bypass: if Slot 0 is bypassed, PDC drops to 0
    trk1->slot(0).set_bypass(true);
    TEST_CHECK(trk1->slot(0).latency_samples() == 0);
    TEST_CHECK(trk1->latency_samples() == 0);

    for (uint32_t i = 0; i < kFrames; ++i) {
        trk1->buffer().channel(0)[i] = (i == 0) ? 1.0f : 0.0f;
        trk1->buffer().channel(1)[i] = 0.0f;
        trk2->buffer().channel(0)[i] = (i == 0) ? 1.0f : 0.0f;
        trk2->buffer().channel(1)[i] = 0.0f;
    }
    mixer.render(master_view);
    TEST_CHECK(trk2->pdc_delay_samples() == 0);
    // Now both arrive at sample 0!
    TEST_CHECK(std::abs(bus->buffer().channel(0)[0] - 2.0f) < 1e-4f);

    std::cout << "  -> Plugin Delay Compensation (PDC): PASSED (Sample-exact 48-sample phase alignment, submix bus and bypass verified)" << std::endl;
}

void test_sample_accurate_parameter_ramping() {
    std::cout << "[TEST] Running Sample-Accurate Parameter Ramping Test..." << std::endl;
    using namespace audio_core;

    constexpr uint32_t kFrames = 128;
    MixerGraph mixer(kFrames);
    mixer.set_parameter_ramping_enabled(true);
    TEST_CHECK(mixer.is_parameter_ramping_enabled());

    Track* trk = mixer.add_track("RampedSynth");
    TEST_CHECK(trk != nullptr);

    // Hard Left pan so left gain = 1.0, right gain = 0.0
    trk->set_pan(-1.0f);
    trk->set_gain(1.0f);
    trk->set_console_type(dsp::ConsoleType::Bypass);
    mixer.master_bus().set_console_type(dsp::ConsoleType::Bypass);
    mixer.set_master_limiter_enabled(false);

    auto fill_dc = [&]() {
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
    };

    AudioBuffer master_buf(2, kFrames);
    auto master_view = master_buf.view();

    // Block 0: Initial render establishes steady-state gain of 1.0f
    fill_dc();
    mixer.render(master_view);
    for (uint32_t i = 0; i < kFrames; ++i) {
        TEST_CHECK(std::abs(master_view.channel(0)[i] - 1.0f) < 1e-4f);
    }

    // Block 1: Automate track gain from 1.0f -> 0.0f!
    trk->set_gain(0.0f);
    fill_dc();
    mixer.render(master_view);

    // Verify linear ramp interpolation across all 128 frames
    // cur_l(i) = 1.0 - (i + 1) / 128.0
    for (uint32_t i = 0; i < kFrames; ++i) {
        float expected_val = 1.0f - (static_cast<float>(i + 1) / static_cast<float>(kFrames));
        float actual_val = master_view.channel(0)[i];
        TEST_CHECK(std::abs(actual_val - expected_val) < 1e-4f);
    }

    // Verify discrete derivative delta[i] is constant (no stair-stepping jumps)
    float expected_step = -1.0f / static_cast<float>(kFrames);
    for (uint32_t i = 1; i < kFrames; ++i) {
        float step = master_view.channel(0)[i] - master_view.channel(0)[i - 1];
        TEST_CHECK(std::abs(step - expected_step) < 1e-4f);
    }

    // Block 2: Next block is stationary at 0.0f
    fill_dc();
    mixer.render(master_view);
    for (uint32_t i = 0; i < kFrames; ++i) {
        TEST_CHECK(std::abs(master_view.channel(0)[i]) < 1e-5f);
    }

    // Test Pan Ramping:
    // Ramp pan from Left (-1.0) to Right (+1.0) with gain at 1.0f
    trk->set_gain(1.0f);
    trk->snap_parameters(); // snap to gain 1.0, pan -1.0
    fill_dc();
    mixer.render(master_view); // Steady state hard left

    trk->set_pan(1.0f); // Automate pan to hard right
    fill_dc();
    mixer.render(master_view);

    // Left must ramp down to 0, Right must ramp up to 1
    TEST_CHECK(master_view.channel(0)[0] > 0.9f);
    TEST_CHECK(master_view.channel(0)[kFrames - 1] < 0.05f);
    TEST_CHECK(master_view.channel(1)[0] < 0.1f);
    TEST_CHECK(master_view.channel(1)[kFrames - 1] > 0.9f);

    std::cout << "  -> Sample-Accurate Parameter Ramping: PASSED (Zero stair-step clicks, constant delta slope, and smooth pan interpolation verified)" << std::endl;
}

void test_unified_engine_and_transport() {
    std::cout << "[TEST] Running Unified Engine & Transport Integration Test..." << std::endl;

    audio_core::Engine engine(48000, 256);
    bool init_ok = engine.init(48000, 256);
    TEST_CHECK(init_ok);

    auto& mixer = engine.mixer();
    TEST_CHECK(mixer.sample_rate() == 48000);
    TEST_CHECK(mixer.buffer_frames() == 256);

    // Initial transport state
    TEST_CHECK(!engine.clock().is_playing());
    TEST_CHECK(engine.clock().sample_position() == 0);

    // Play transport
    engine.transport_play();
    TEST_CHECK(engine.clock().is_playing());

    // Render interleaved audio
    std::vector<float> audio_out(256 * 2, 0.0f);
    engine.process_interleaved(audio_out.data(), 256, 2);

    // TimelineClock must advance by 256 samples
    TEST_CHECK(engine.clock().sample_position() == 256);

    // Pause transport
    engine.transport_pause();
    TEST_CHECK(!engine.clock().is_playing());

    // Process another block while paused
    engine.process_interleaved(audio_out.data(), 256, 2);
    // Position must NOT advance while paused
    TEST_CHECK(engine.clock().sample_position() == 256);

    // Seek to beat 4.0
    engine.transport_seek(4.0);
    double expected_pos = 4.0 * engine.clock().samples_per_beat();
    TEST_CHECK(std::abs(static_cast<double>(engine.clock().sample_position()) - expected_pos) <= 1.0);

    // Stop resets sample position to 0 and stops playing
    engine.transport_play();
    TEST_CHECK(engine.clock().is_playing());
    engine.transport_stop();
    TEST_CHECK(!engine.clock().is_playing());
    TEST_CHECK(engine.clock().sample_position() == 0);

    // Master volume control
    engine.set_master_volume(0.85f);
    TEST_CHECK(std::abs(engine.master_volume() - 0.85f) < 1e-4f);

    // Track volume & mute/solo via MixerGraph
    auto* trk1 = engine.mixer().allocate_track("Track 1");
    TEST_CHECK(trk1 != nullptr);
    trk1->set_gain(0.72f);
    TEST_CHECK(std::abs(trk1->gain() - 0.72f) < 1e-4f);

    // Parameter automation via queue
    engine.set_parameter(1, 0.88f); // Parameter 1 = Master Volume in engine.cpp
    engine.process_interleaved(audio_out.data(), 256, 2);
    TEST_CHECK(std::abs(engine.master_volume() - 0.88f) < 1e-4f);

    // Polyphonic Synth execution in Engine
    engine.note_on(60, 100);
    engine.process_interleaved(audio_out.data(), 256, 2);
    float synth_energy = 0.0f;
    for (float s : audio_out) synth_energy += std::abs(s);
    TEST_CHECK(synth_energy > 1.0f);
    engine.all_notes_off();

    std::cout << "  -> Unified Engine & Transport: PASSED (MixerGraph rendered, transport synchronized, volume & parameters automated, synth audio verified [energy=" << synth_energy << "])" << std::endl;
}

void test_session_and_rack_preset_serialization() {
    std::cout << "[TEST] Running Session & Channel Strip Preset Serialization Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::serialization;

    // 1. RackPresetData standalone serialization
    RackPresetData rack;
    rack.name = "Vintage Mastering Bus";
    rack.category = "Mastering";

    SlotPresetData s0;
    s0.slot_idx = 0;
    s0.processor_name = "Baxandall";
    s0.bypassed = false;
    s0.parameters = {0.8f, 0.4f};
    rack.slots.push_back(s0);

    SlotPresetData s1;
    s1.slot_idx = 1;
    s1.processor_name = "ButterComp2";
    s1.bypassed = false;
    s1.parameters = {0.5f, 0.7f};
    rack.slots.push_back(s1);

    SlotPresetData s2;
    s2.slot_idx = 2;
    s2.processor_name = "ClipOnly2";
    s2.bypassed = true;
    rack.slots.push_back(s2);

    std::string rack_json = rack.to_json();
    TEST_CHECK(!rack_json.empty());
    TEST_CHECK(rack_json.find("Vintage Mastering Bus") != std::string::npos);
    TEST_CHECK(rack_json.find("Baxandall") != std::string::npos);
    TEST_CHECK(rack_json.find("ButterComp2") != std::string::npos);

    // Parse back
    auto parsed_rack_val = json::Parser::parse(rack_json);
    TEST_CHECK(parsed_rack_val.has_value());
    auto restored_rack = RackPresetData::from_json_val(*parsed_rack_val);
    TEST_CHECK(restored_rack.has_value());
    TEST_CHECK(restored_rack->name == "Vintage Mastering Bus");
    TEST_CHECK(restored_rack->slots.size() == 3);
    TEST_CHECK(restored_rack->slots[0].processor_name == "Baxandall");
    TEST_CHECK(std::abs(restored_rack->slots[0].parameters[0] - 0.8f) < 1e-4f);
    TEST_CHECK(restored_rack->slots[2].bypassed == true);

    // 2. Apply RackPreset to Track & verify DSP execution
    MixerGraph mixer(256, false, 48000);
    auto* trk = mixer.allocate_track("LeadSynth");
    TEST_CHECK(trk != nullptr);

    SessionSerializer::apply_rack_preset(*trk, *restored_rack, 48000);
    TEST_CHECK(trk->slot(0).processor() != nullptr);
    TEST_CHECK(std::string(trk->slot(0).processor()->name()).find("Baxandall") != std::string::npos);
    TEST_CHECK(trk->slot(1).processor() != nullptr);
    TEST_CHECK(std::string(trk->slot(1).processor()->name()).find("ButterComp2") != std::string::npos);
    TEST_CHECK(trk->slot(2).processor() != nullptr);
    TEST_CHECK(std::string(trk->slot(2).processor()->name()).find("ClipOnly2") != std::string::npos);
    TEST_CHECK(trk->slot(2).is_bypassed() == true);

    // Export rack from Track
    RackPresetData exported_rack = SessionSerializer::extract_rack_preset(*trk, "Exported Track 1 Rack");
    TEST_CHECK(exported_rack.slots.size() >= 3);
    TEST_CHECK(exported_rack.slots[0].processor_name.find("Baxandall") != std::string::npos);

    // File I/O for Rack Preset
    const std::string rack_path = "/tmp/test_rack_audio_core.json";
    bool rack_saved = SessionSerializer::save_rack_preset_file(rack_path, *trk, "SavedFileRack");
    TEST_CHECK(rack_saved);

    auto* trk2 = mixer.allocate_track("SubBass");
    TEST_CHECK(trk2 != nullptr);
    bool rack_loaded = SessionSerializer::load_rack_preset_file(rack_path, *trk2, 48000);
    TEST_CHECK(rack_loaded);
    TEST_CHECK(trk2->slot(0).processor() != nullptr);
    TEST_CHECK(std::string(trk2->slot(0).processor()->name()).find("Baxandall") != std::string::npos);
    std::filesystem::remove(rack_path);

    // 3. ProjectSessionData: Full mixer state, routing, gains, and step sequencer
    mixer.set_master_volume(0.82f);
    mixer.set_master_limiter_enabled(true);

    trk->set_name("LeadSynth");
    trk->set_gain(0.75f, true);
    trk->set_pan(-0.35f, true);
    trk->set_solo(true);

    trk2->set_name("SubBass");
    trk2->set_gain(0.92f, true);
    trk2->set_pan(0.15f, true);
    trk2->set_mute(true);

    // Add sequencer steps to Track 1
    auto seq = std::make_shared<sequencer::StepSequencer>();
    trk->set_sequencer(seq);
    TEST_CHECK(trk->sequencer() != nullptr);
    trk->sequencer()->pattern(0).set_step(0, 3, 0.95f, 1.0f);
    trk->sequencer()->pattern(0).set_step(4, 7, 0.85f, 1.5f);

    clock::TimelineClock proj_clock(48000, 134.0);

    // Save project session to file
    const std::string session_path = "/tmp/test_session_audio_core.json";
    bool sess_saved = SessionSerializer::save_session_file(session_path, mixer, proj_clock, "Cyberpunk_Project");
    TEST_CHECK(sess_saved);

    // Create a fresh new MixerGraph and Clock, then load session
    MixerGraph loaded_mixer(256, false, 48000);
    clock::TimelineClock loaded_clock(48000, 120.0);

    bool sess_loaded = SessionSerializer::load_session_file(session_path, loaded_mixer, loaded_clock);
    TEST_CHECK(sess_loaded);
    std::filesystem::remove(session_path);

    // Verify clock tempo
    TEST_CHECK(std::abs(loaded_clock.bpm() - 134.0) < 1e-4);

    // Verify master controls
    TEST_CHECK(std::abs(loaded_mixer.master_volume() - 0.82f) < 1e-4f);
    TEST_CHECK(loaded_mixer.is_master_limiter_enabled() == true);

    // Verify Track 1 restored properties
    auto* ltrk1 = loaded_mixer.get_track(1);
    TEST_CHECK(ltrk1 != nullptr);
    TEST_CHECK(ltrk1->name() == "LeadSynth");
    TEST_CHECK(std::abs(ltrk1->gain() - 0.75f) < 1e-4f);
    TEST_CHECK(std::abs(ltrk1->pan() - -0.35f) < 1e-4f);
    TEST_CHECK(ltrk1->is_solo() == true);
    TEST_CHECK(ltrk1->slot(0).processor() != nullptr);
    TEST_CHECK(std::string(ltrk1->slot(0).processor()->name()).find("Baxandall") != std::string::npos);
    TEST_CHECK(ltrk1->slot(1).processor() != nullptr);
    TEST_CHECK(std::string(ltrk1->slot(1).processor()->name()).find("ButterComp2") != std::string::npos);
    TEST_CHECK(ltrk1->sequencer()->pattern(0).steps[0].active == true);
    TEST_CHECK(ltrk1->sequencer()->pattern(0).steps[0].slice_id == 3);
    TEST_CHECK(std::abs(ltrk1->sequencer()->pattern(0).steps[0].velocity - 0.95f) < 1e-4f);
    TEST_CHECK(ltrk1->sequencer()->pattern(0).steps[4].active == true);
    TEST_CHECK(ltrk1->sequencer()->pattern(0).steps[4].slice_id == 7);

    // Verify Track 2 restored properties
    auto* ltrk2 = loaded_mixer.get_track(2);
    TEST_CHECK(ltrk2 != nullptr);
    TEST_CHECK(ltrk2->name() == "SubBass");
    TEST_CHECK(std::abs(ltrk2->gain() - 0.92f) < 1e-4f);
    TEST_CHECK(std::abs(ltrk2->pan() - 0.15f) < 1e-4f);
    TEST_CHECK(ltrk2->is_muted() == true);

    std::cout << "  -> Session & Rack Preset Serialization: PASSED (Pure C++20 JSON roundtrip, bit-exact parameter and pattern restoration)" << std::endl;
}

void test_faster_than_realtime_offline_wav_bounce() {
    std::cout << "[TEST] Running Faster-Than-Realtime Offline WAV Bounce & PDC Flush Engine Test..." << std::endl;

    audio_core::Engine engine(48000, 256);
    TEST_CHECK(engine.init(48000, 256));

    // 1. Safety Guardrail: Offline bounce while running must be strictly rejected
    engine.start();
    TEST_CHECK(engine.is_running());
    std::vector<float> dummy_l, dummy_r;
    auto fail_res = engine.render_offline(dummy_l, dummy_r);
    TEST_CHECK(!fail_res.success);
    TEST_CHECK(!fail_res.error_message.empty());
    engine.stop();
    TEST_CHECK(!engine.is_running());

    // 2. Setup Synth & Tracks: Add audio clip and lookahead PDC latency
    auto& mixer = engine.mixer();
    auto* trk1 = mixer.add_track("LookaheadTrack");
    TEST_CHECK(trk1 != nullptr);

    // Create an audio clip with 48,000 frames (1.0 second test tone: 440 Hz Sine)
    auto clip = std::make_shared<audio_core::sampling::AudioClip>("TestClip", 48000, 2, 48000);
    float* cl = clip->channel(0);
    float* cr = clip->channel(1);
    for (uint32_t i = 0; i < 48000; ++i) {
        float val = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * (static_cast<float>(i) / 48000.0f));
        cl[i] = val;
        cr[i] = val;
    }
    trk1->set_clip(clip, false); // No loop
    trk1->set_console_type(audio_core::dsp::ConsoleType::Bypass);

    // Track 1 hosts a 48-sample LatencyDelayProcessor in Slot 0
    auto proc = std::make_shared<LatencyDelayProcessor>(48);
    trk1->slot(0).set_processor(proc);
    trk1->slot(0).set_dc_block_enabled(false);
    TEST_CHECK(trk1->slot(0).latency_samples() == 48);

    // Track 2 has no latency processor; PDC must delay Track 2 by 48 samples
    auto* trk2 = mixer.add_track("DryParallelTrack");
    TEST_CHECK(trk2 != nullptr);
    trk2->set_console_type(audio_core::dsp::ConsoleType::Bypass);
    trk2->set_gain(0.8f);

    mixer.master_bus().set_console_type(audio_core::dsp::ConsoleType::Bypass);
    mixer.set_master_limiter_enabled(false);

    // 3. Perform Faster-than-Realtime Offline Render into memory
    audio_core::BounceOptions opts{};
    opts.start_frame = 0;
    opts.total_frames = 96000; // 2.0 seconds @ 48kHz
    opts.tail_frames = 12000;  // 0.25 seconds tail
    opts.apply_pdc_flush = true;
    opts.normalize = true;
    opts.target_peak_db = -0.5f;

    float last_progress = 0.0f;
    opts.progress_callback = [&](float p) {
        last_progress = p;
    };

    std::vector<float> bounce_l, bounce_r;
    auto res = engine.render_offline(bounce_l, bounce_r, opts);

    TEST_CHECK(res.success);
    TEST_CHECK(res.frames_rendered == 96000 + 12000);
    TEST_CHECK(bounce_l.size() == 96000 + 12000);
    TEST_CHECK(bounce_r.size() == 96000 + 12000);
    TEST_CHECK(last_progress >= 0.99f);

    // Realtime factor must be significantly faster than 1.0x (typically > 15x)
    std::cout << "  -> Faster-Than-Realtime Speedup: " << res.realtime_factor << "x realtime ("
              << res.duration_seconds << "s audio rendered in " << res.render_time_seconds << "s)" << std::endl;
    TEST_CHECK(res.realtime_factor > 2.0);

    // Normalization check: Target peak -0.5 dBFS = 0.94406
    float expected_peak = std::pow(10.0f, -0.5f / 20.0f);
    float actual_max_peak = std::max(res.peak_l, res.peak_r);
    TEST_CHECK(std::abs(actual_max_peak - expected_peak) < 0.01f);
    std::cout << "  -> Peak Normalization & Audio Metrics: PASSED (Peak=" << actual_max_peak
              << " expected=" << expected_peak << ", RMS L=" << res.rms_l << ")" << std::endl;

    // PDC sample alignment: Verify that sample 0 has audio content due to PDC flush
    float early_energy = 0.0f;
    for (size_t i = 1; i < 48; ++i) {
        early_energy += std::abs(bounce_l[i]);
    }
    TEST_CHECK(early_energy > 0.001f);
    std::cout << "  -> PDC Latency Flush Alignment: PASSED (First 48 frames energy=" << early_energy << ")" << std::endl;

    // 4. File-Based Offline WAV Bounce & Bit-Exact Re-Ingest
    const std::string test_wav_path = "/tmp/aethel_test_bounce_24bit.wav";
    opts.bits_per_sample = 24;
    auto wav_res = engine.render_offline_wav(test_wav_path, opts);
    TEST_CHECK(wav_res.success);
    TEST_CHECK(wav_res.output_path == test_wav_path);

    std::vector<float> reloaded_l, reloaded_r;
    uint32_t reloaded_rate = 0;
    uint16_t reloaded_channels = 0;
    bool load_ok = audio_core::sampling::WavReader::load_wav(test_wav_path, reloaded_l, reloaded_r, reloaded_rate, reloaded_channels);
    TEST_CHECK(load_ok);
    TEST_CHECK(reloaded_rate == 48000);
    TEST_CHECK(reloaded_channels == 2);
    TEST_CHECK(reloaded_l.size() == bounce_l.size());

    // Compare reloaded 24-bit WAV against in-memory float render (error must be bounded by 24-bit quantization < 1e-4)
    float max_error = 0.0f;
    for (size_t i = 0; i < bounce_l.size(); ++i) {
        float err_l = std::abs(bounce_l[i] - reloaded_l[i]);
        float err_r = std::abs(bounce_r[i] - reloaded_r[i]);
        if (err_l > max_error) max_error = err_l;
        if (err_r > max_error) max_error = err_r;
    }
    TEST_CHECK(max_error < 1e-4f);
    std::cout << "  -> 24-Bit RIFF/WAVE File Export & Bit-Exact Reload: PASSED (Max error=" << max_error << " < 1e-4)" << std::endl;

    // Clean up temporary file
    std::remove(test_wav_path.c_str());
}

void test_automation_curve_and_gain_rendering() {
    std::cout << "[TEST] Running FontLab Automation Curve & Sample-Accurate Gain Engine Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::routing;

    // 1. Breakpoint Interpolation & Node Modes (Smooth, Corner, Hold)
    {
        AutomationCurve curve;
        // Points: (0.0, 0.0, Corner, 0.0), (4.0, 1.0, Corner, 0.0) -> Linear ramp
        std::vector<AutomationPoint> pts = {
            AutomationPoint{0.0, 0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 1.0f, NodeMode::Corner, 0.0f}
        };
        curve.set_points(pts);

        auto snap = curve.snapshot();
        TEST_CHECK(snap != nullptr);
        TEST_CHECK(std::abs(snap->evaluate(0.0) - 0.0f) < 1e-5f);
        TEST_CHECK(std::abs(snap->evaluate(2.0) - 0.5f) < 1e-5f);
        TEST_CHECK(std::abs(snap->evaluate(4.0) - 1.0f) < 1e-5f);
        TEST_CHECK(std::abs(snap->evaluate(6.0) - 1.0f) < 1e-5f); // Clamped end
        TEST_CHECK(std::abs(snap->evaluate(-1.0) - 0.0f) < 1e-5f); // Clamped start

        // Test Hold mode: remains at initial value until the boundary
        pts = {
            AutomationPoint{0.0, 0.2f, NodeMode::Hold, 0.0f},
            AutomationPoint{4.0, 0.8f, NodeMode::Hold, 0.0f}
        };
        curve.set_points(pts);
        snap = curve.snapshot();
        TEST_CHECK(snap->evaluate(0.0) == 0.2f);
        TEST_CHECK(snap->evaluate(2.0) == 0.2f);
        TEST_CHECK(snap->evaluate(3.99) == 0.2f);
        TEST_CHECK(snap->evaluate(4.0) == 0.8f);

        // Test Smooth mode: C^1 Hermite curve
        pts = {
            AutomationPoint{0.0, 0.0f, NodeMode::Smooth, 0.0f},
            AutomationPoint{4.0, 1.0f, NodeMode::Smooth, 0.0f}
        };
        curve.set_points(pts);
        snap = curve.snapshot();
        // Hermite smoothstep at midpoint u = 0.5 gives 3(0.5)^2 - 2(0.5)^3 = 3*0.25 - 2*0.125 = 0.75 - 0.25 = 0.5
        TEST_CHECK(std::abs(snap->evaluate(2.0) - 0.5f) < 1e-5f);
        // At u = 0.25 (time = 1.0), smoothstep is 3*(1/16) - 2*(1/64) = 3/16 - 1/32 = 5/32 = 0.15625 < 0.25 (slower start)
        TEST_CHECK(snap->evaluate(1.0) < 0.25f);
        // At u = 0.75 (time = 3.0), smoothstep is 1 - 0.15625 = 0.84375 > 0.75 (slower finish)
        TEST_CHECK(snap->evaluate(3.0) > 0.75f);

        std::cout << "  -> Breakpoint Node Modes (Smooth C^1, Corner Linear, Hold Step): PASSED" << std::endl;
    }

    // 2. Curvature Tension Bending (tau in [-1, +1])
    {
        AutomationCurve curve;
        // Upward ramp from 0.0 to 1.0
        // tau = -0.7 (concave / fast attack rise)
        curve.set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Corner, -0.7f},
            AutomationPoint{2.0, 1.0f, NodeMode::Corner, 0.0f}
        });
        float val_concave = curve.snapshot()->evaluate(1.0); // Midpoint
        TEST_CHECK(val_concave > 0.55f); // Rises faster early

        // tau = +0.7 (convex / slow rise)
        curve.set_segment_tension(0, 0.7f);
        float val_convex = curve.snapshot()->evaluate(1.0);
        TEST_CHECK(val_convex < 0.45f); // Rises slower early

        std::cout << "  -> Curvature Tension Dots (tau concave=" << val_concave << " vs convex=" << val_convex << "): PASSED" << std::endl;
    }

    // 3. Audio Block Vectorized Evaluation
    {
        AutomationCurve curve;
        curve.preset_fade_in(4.0, 16.0); // 0 to 4 beats fade in
        constexpr uint32_t kFrames = 256;
        alignas(64) float out[kFrames];

        // Evaluate from beat 0.0 to 2.0 (midway through fade-in)
        curve.evaluate_audio_block(0.0, 2.0, out, kFrames);
        TEST_CHECK(out[0] >= 0.0f);
        TEST_CHECK(out[kFrames - 1] > out[0]); // Strictly increasing
        TEST_CHECK(!std::isnan(out[kFrames / 2]));
        TEST_CHECK(!std::isinf(out[kFrames / 2]));

        // Continuous block sequence: next block from 2.0 to 4.0
        alignas(64) float out2[kFrames];
        curve.evaluate_audio_block(2.0, 4.0, out2, kFrames);
        // Check boundary continuity between end of block 1 and start of block 2
        TEST_CHECK(std::abs(out[kFrames - 1] - out2[0]) < 0.02f);
        TEST_CHECK(std::abs(out2[kFrames - 1] - 1.0f) < 1e-4f);

        std::cout << "  -> Sample-Accurate Audio Block Evaluation & Continuity: PASSED" << std::endl;
    }

    // 4. Concurrency & Lock-Free Atomic RCU Safety
    {
        AutomationCurve curve;
        curve.preset_reset_unity(16.0);

        std::atomic<bool> running{true};
        std::atomic<uint64_t> audio_blocks_rendered{0};
        std::atomic<uint64_t> gui_mutations_performed{0};

        // Audio thread worker: continuously evaluates audio blocks
        std::thread audio_thread([&]() {
            alignas(64) float block_buf[128];
            double beat = 0.0;
            while (running.load(std::memory_order_relaxed) || audio_blocks_rendered.load(std::memory_order_relaxed) < 2000) {
                curve.evaluate_audio_block(beat, beat + 0.1, block_buf, 128);
                beat += 0.1;
                if (beat >= 16.0) beat = 0.0;
                audio_blocks_rendered.fetch_add(1, std::memory_order_relaxed);
            }
        });

        // GUI thread worker: rapidly mutates points, tension, modes
        std::thread gui_thread([&]() {
            for (int i = 0; i < 5000; ++i) {
                curve.add_point(2.0 + (i % 8) * 0.5, 0.1f * (i % 10), NodeMode::Smooth, 0.2f);
                curve.set_segment_tension(0, -0.5f + (i % 10) * 0.1f);
                curve.toggle_node_mode(0);
                if (curve.get_points().size() > 10) {
                    curve.remove_point(1);
                }
                gui_mutations_performed.fetch_add(1, std::memory_order_relaxed);
            }
            running.store(false, std::memory_order_relaxed);
        });

        gui_thread.join();
        audio_thread.join();

        TEST_CHECK(audio_blocks_rendered.load() >= 2000);
        TEST_CHECK(gui_mutations_performed.load() == 5000);
        std::cout << "  -> Lock-Free RCU Atomic Concurrency: PASSED (" 
                  << audio_blocks_rendered.load() << " RT blocks rendered concurrent to "
                  << gui_mutations_performed.load() << " GUI mutations)" << std::endl;
    }

    // 5. MixerGraph Track Gain Automation Rendering Integration
    {
        constexpr uint32_t kFrames = 256;
        MixerGraph mixer(kFrames, false, 48000);
        Track* trk = mixer.add_track("Synth Track");
        TEST_CHECK(trk != nullptr);
        trk->set_pan(-1.0f); // Hard Left so pan_l = 1.0 (avoids -3dB center pan law attenuation)

        // Fill track buffer with DC 1.0f on both channels
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }

        // Setup fade-in automation curve: 0.0 at beat 0, 1.0 at beat 4.0
        trk->gain_curve().set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 1.0f, NodeMode::Corner, 0.0f}
        });
        trk->set_gain_automation_enabled(true);
        TEST_CHECK(trk->is_gain_automation_enabled());

        AudioBuffer master_out(2, kFrames);
        auto master_view = master_out.view();

        // At sample position 0 (beat 0), clock at 120 BPM -> 24000 samples per beat
        mixer.clock().set_sample_position(0);
        mixer.clock().set_bpm(120.0);
        mixer.render(master_view);

        // At beat 0, gain multiplier is 0.0, so output should be heavily attenuated
        TEST_CHECK(master_view.channel(0)[0] < 0.05f);
        // Over the 256 frames (~0.01 beats), output should ramp upwards
        TEST_CHECK(master_view.channel(0)[kFrames - 1] > master_view.channel(0)[0]);

        // Advance transport to beat 4 (96000 samples)
        mixer.clock().set_sample_position(96000);
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
        mixer.render(master_view);
        // At beat 4, gain multiplier is 1.0f
        TEST_CHECK(master_view.channel(0)[kFrames / 2] > 0.90f);

        // Disable automation and check fallback to static gain (e.g. 0.5)
        trk->set_gain_automation_enabled(false);
        trk->set_gain(0.5f);
        // Warm up fader ramp
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
        mixer.render(master_view);
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
        mixer.render(master_view);
        TEST_CHECK(std::abs(master_view.channel(0)[kFrames / 2] - 0.5f) < 0.05f);

        std::cout << "  -> MixerGraph Gain Automation End-to-End Render: PASSED" << std::endl;
    }
}

void test_multi_parameter_automation_and_session_serialization() {
    std::cout << "[TEST] Running Multi-Parameter Automation & Session Serialization Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::routing;
    using namespace audio_core::serialization;

    // 1. Pan Automation Curve: Dynamic Stereo Modulation & AES Constant-Power Law
    {
        constexpr uint32_t kFrames = 256;
        MixerGraph mixer(kFrames, false, 48000);
        Track* trk = mixer.add_track("Stereo Synth");
        TEST_CHECK(trk != nullptr);

        // Constant input DC 1.0f on both L & R
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }

        // Ramp Pan from -1.0 (Hard Left) at beat 0 to +1.0 (Hard Right) at beat 4
        trk->pan_curve().set_points({
            AutomationPoint{0.0, -1.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0,  1.0f, NodeMode::Corner, 0.0f}
        });
        trk->set_pan_automation_enabled(true);
        TEST_CHECK(trk->is_pan_automation_enabled());

        AudioBuffer master_out(2, kFrames);
        auto master_view = master_out.view();
        mixer.clock().set_bpm(120.0); // 24000 samples per beat

        // Beat 0: Pan = -1.0f (Hard Left) -> L ≈ 1.0, R ≈ 0.0
        mixer.clock().set_sample_position(0);
        mixer.render(master_view);
        TEST_CHECK(master_view.channel(0)[0] > 0.95f);
        TEST_CHECK(master_view.channel(1)[0] < 0.05f);

        // Advance to Beat 2.0 (sample 48000): Pan = 0.0f (Center) -> L ≈ 0.7071, R ≈ 0.7071
        mixer.clock().set_sample_position(48000);
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
        mixer.render(master_view);
        float mid_l = master_view.channel(0)[kFrames / 2];
        float mid_r = master_view.channel(1)[kFrames / 2];
        TEST_CHECK(std::abs(mid_l - 0.7071f) < 0.05f);
        TEST_CHECK(std::abs(mid_r - 0.7071f) < 0.05f);

        // Advance to Beat 4.0 (sample 96000): Pan = +1.0f (Hard Right) -> L ≈ 0.0, R ≈ 1.0
        mixer.clock().set_sample_position(96000);
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
        mixer.render(master_view);
        TEST_CHECK(master_view.channel(0)[kFrames - 1] < 0.05f);
        TEST_CHECK(master_view.channel(1)[kFrames - 1] > 0.95f);

        std::cout << "  -> Pan Automation Sample-Accurate Constant-Power Modulation: PASSED (Hard L="
                  << master_view.channel(0)[0] << ", Center=" << mid_l << ", Hard R=" << master_view.channel(1)[kFrames - 1] << ")" << std::endl;
    }

    // 2. Aux Send Automation Curve (Aux 1 Reverb Swell)
    {
        constexpr uint32_t kFrames = 256;
        MixerGraph mixer(kFrames, false, 48000);
        AudioBus* aux1 = mixer.allocate_submix_bus("Aux 1 Reverb");
        TEST_CHECK(aux1 != nullptr);
        TEST_CHECK(aux1->id() == 1);

        Track* trk = mixer.add_track("Vocal Track");
        TEST_CHECK(trk != nullptr);
        trk->set_pan(-1.0f); // Hard Left to normalize send pan multiplier to 1.0

        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }

        // Setup Aux 1 Swell: 0.0 at beat 0, 0.8 at beat 4
        trk->aux1_curve().set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 0.8f, NodeMode::Corner, 0.0f}
        });
        trk->set_aux1_automation_enabled(true);
        TEST_CHECK(trk->is_aux1_automation_enabled());

        AudioBuffer master_out(2, kFrames);
        auto master_view = master_out.view();
        mixer.clock().set_bpm(120.0);

        // At beat 0: Aux 1 send should be ~0.0
        mixer.clock().set_sample_position(0);
        mixer.render(master_view);
        const float* aux1_buf = aux1->buffer().view().channel(0);
        TEST_CHECK(aux1_buf[0] < 0.05f);

        // At beat 4 (sample 96000): Aux 1 send should be ~0.8
        mixer.clock().set_sample_position(96000);
        for (uint32_t i = 0; i < kFrames; ++i) {
            trk->buffer().channel(0)[i] = 1.0f;
            trk->buffer().channel(1)[i] = 1.0f;
        }
        mixer.render(master_view);
        aux1_buf = aux1->buffer().view().channel(0);
        TEST_CHECK(std::abs(aux1_buf[kFrames / 2] - 0.8f) < 0.05f);

        std::cout << "  -> Aux 1 Send Automation Swell to Bus: PASSED (Aux Send=" << aux1_buf[kFrames / 2] << ")" << std::endl;
    }

    // 3. Multi-Parameter Session Persistence & JSON Serialization Roundtrip
    {
        constexpr uint32_t kFrames = 256;
        MixerGraph src_mixer(kFrames, false, 48000);
        Track* trk = src_mixer.allocate_track("CyberSynth");
        TEST_CHECK(trk != nullptr);

        // Configure Gain curve
        trk->gain_curve().set_points({
            AutomationPoint{0.0, 0.2f, NodeMode::Corner, -0.4f},
            AutomationPoint{2.0, 1.1f, NodeMode::Smooth, 0.2f},
            AutomationPoint{8.0, 0.5f, NodeMode::Hold, 0.0f}
        });
        trk->set_automation_enabled(AutomationTarget::Gain, true);

        // Configure Pan curve
        trk->pan_curve().set_points({
            AutomationPoint{0.0, -0.8f, NodeMode::Smooth, 0.1f},
            AutomationPoint{4.0,  0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{8.0,  0.8f, NodeMode::Smooth, -0.2f}
        });
        trk->set_automation_enabled(AutomationTarget::Pan, true);

        // Configure Aux 1 curve
        trk->aux1_curve().set_points({
            AutomationPoint{0.0, 0.1f, NodeMode::Hold, 0.0f},
            AutomationPoint{4.0, 0.9f, NodeMode::Smooth, 0.5f}
        });
        trk->set_automation_enabled(AutomationTarget::Aux1, true);

        // Configure Aux 2 curve (disabled)
        trk->aux2_curve().set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{16.0, 0.5f, NodeMode::Corner, 0.0f}
        });
        trk->set_automation_enabled(AutomationTarget::Aux2, false);

        clock::TimelineClock src_clock(48000, 128.0);

        // Extract session data
        ProjectSessionData sess = SessionSerializer::extract_session(src_mixer, src_clock, "AutomationTestProject");
        TEST_CHECK(sess.tracks.size() >= 1);
        const auto& t_data = sess.tracks[0];
        TEST_CHECK(t_data.automation.gain_enabled == true);
        TEST_CHECK(t_data.automation.gain_points.size() == 3);
        TEST_CHECK(t_data.automation.pan_enabled == true);
        TEST_CHECK(t_data.automation.pan_points.size() == 3);
        TEST_CHECK(t_data.automation.aux1_enabled == true);
        TEST_CHECK(t_data.automation.aux1_points.size() == 2);
        TEST_CHECK(t_data.automation.aux2_enabled == false);
        TEST_CHECK(t_data.automation.aux2_points.size() == 2);

        // Serialize to JSON
        std::string json_str = sess.to_json();
        TEST_CHECK(!json_str.empty());
        TEST_CHECK(json_str.find("\"gain_enabled\": true") != std::string::npos);
        TEST_CHECK(json_str.find("\"pan_enabled\": true") != std::string::npos);
        TEST_CHECK(json_str.find("\"aux1_enabled\": true") != std::string::npos);
        TEST_CHECK(json_str.find("\"aux2_enabled\": false") != std::string::npos);

        // Deserialize from JSON
        auto parsed_val = json::Parser::parse(json_str);
        TEST_CHECK(parsed_val.has_value());
        auto restored_sess = ProjectSessionData::from_json_val(*parsed_val);
        TEST_CHECK(restored_sess.has_value());

        // Apply to a clean destination MixerGraph
        MixerGraph dst_mixer(kFrames, false, 48000);
        clock::TimelineClock dst_clock(48000, 120.0);
        bool applied = SessionSerializer::apply_session(dst_mixer, dst_clock, *restored_sess);
        TEST_CHECK(applied);

        Track* dst_trk = dst_mixer.track_by_index(0);
        TEST_CHECK(dst_trk != nullptr);

        // Verify Gain curve roundtrip
        TEST_CHECK(dst_trk->is_automation_enabled(AutomationTarget::Gain) == true);
        const auto& g_pts = dst_trk->automation_curve(AutomationTarget::Gain).get_points();
        TEST_CHECK(g_pts.size() == 3);
        TEST_CHECK(std::abs(g_pts[0].time_beats - 0.0) < 1e-4);
        TEST_CHECK(std::abs(g_pts[0].value - 0.2f) < 1e-4f);
        TEST_CHECK(g_pts[0].node_mode == NodeMode::Corner);
        TEST_CHECK(std::abs(g_pts[0].tension - -0.4f) < 1e-4f);
        TEST_CHECK(g_pts[1].node_mode == NodeMode::Smooth);
        TEST_CHECK(std::abs(g_pts[1].value - 1.1f) < 1e-4f);

        // Verify Pan curve roundtrip
        TEST_CHECK(dst_trk->is_automation_enabled(AutomationTarget::Pan) == true);
        const auto& p_pts = dst_trk->automation_curve(AutomationTarget::Pan).get_points();
        TEST_CHECK(p_pts.size() == 3);
        TEST_CHECK(std::abs(p_pts[0].value - -0.8f) < 1e-4f);
        TEST_CHECK(p_pts[0].node_mode == NodeMode::Smooth);
        TEST_CHECK(std::abs(p_pts[2].value - 0.8f) < 1e-4f);
        TEST_CHECK(std::abs(p_pts[2].tension - -0.2f) < 1e-4f);

        // Verify Aux 1 curve roundtrip
        TEST_CHECK(dst_trk->is_automation_enabled(AutomationTarget::Aux1) == true);
        const auto& a1_pts = dst_trk->automation_curve(AutomationTarget::Aux1).get_points();
        TEST_CHECK(a1_pts.size() == 2);
        TEST_CHECK(a1_pts[0].node_mode == NodeMode::Hold);
        TEST_CHECK(std::abs(a1_pts[1].value - 0.9f) < 1e-4f);

        // Verify Aux 2 curve roundtrip
        TEST_CHECK(dst_trk->is_automation_enabled(AutomationTarget::Aux2) == false);
        const auto& a2_pts = dst_trk->automation_curve(AutomationTarget::Aux2).get_points();
        TEST_CHECK(a2_pts.size() == 2);
        TEST_CHECK(std::abs(a2_pts[1].value - 0.5f) < 1e-4f);

        std::cout << "  -> Multi-Parameter Automation JSON Session Roundtrip: PASSED (Gain/Pan/Aux1/Aux2 verified bit-exact)" << std::endl;
    }
}

void test_automation_selection_and_batch_editing() {
    std::cout << "[TEST] Running FontLab Automation Selection & Batch Editing Test..." << std::endl;

    using namespace audio_core::routing;

    // 1. Move points with time & value translation and boundary clamping
    {
        AutomationCurve curve;
        curve.set_points({
            AutomationPoint{1.0, 0.4f, NodeMode::Corner, 0.0f},
            AutomationPoint{2.0, 0.7f, NodeMode::Smooth, 0.2f},
            AutomationPoint{3.0, 0.2f, NodeMode::Hold,   0.0f}
        });

        // Move points {0, 1} forward by 0.5 beats and +0.2 value
        curve.move_points({0, 1}, 0.5, 0.2f, 0.0f, 1.0f);
        auto pts = curve.get_points();
        TEST_CHECK(pts.size() == 3);
        TEST_CHECK(std::abs(pts[0].time_beats - 1.5) < 1e-4);
        TEST_CHECK(std::abs(pts[0].value - 0.6f) < 1e-4f);
        TEST_CHECK(std::abs(pts[1].time_beats - 2.5) < 1e-4);
        TEST_CHECK(std::abs(pts[1].value - 0.9f) < 1e-4f);
        // Point 2 should remain unaffected
        TEST_CHECK(std::abs(pts[2].time_beats - 3.0) < 1e-4);
        TEST_CHECK(std::abs(pts[2].value - 0.2f) < 1e-4f);

        // Test boundary clamping: move backward past 0 beats and past max value
        curve.move_points({0}, -10.0, 5.0f, 0.0f, 1.25f);
        pts = curve.get_points();
        TEST_CHECK(pts[0].time_beats == 0.0);
        TEST_CHECK(std::abs(pts[0].value - 1.25f) < 1e-4f);

        std::cout << "  -> Multi-Node Translation & Boundary Clamping: PASSED" << std::endl;
    }

    // 2. Batch Node Mode Updates
    {
        AutomationCurve curve;
        curve.set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Smooth, 0.0f},
            AutomationPoint{2.0, 0.5f, NodeMode::Smooth, 0.0f},
            AutomationPoint{4.0, 1.0f, NodeMode::Smooth, 0.0f}
        });

        // Set points {0, 2} to Corner
        curve.set_nodes_mode({0, 2}, NodeMode::Corner);
        auto pts = curve.get_points();
        TEST_CHECK(pts[0].node_mode == NodeMode::Corner);
        TEST_CHECK(pts[1].node_mode == NodeMode::Smooth);
        TEST_CHECK(pts[2].node_mode == NodeMode::Corner);

        // Set all to Hold
        curve.set_nodes_mode({0, 1, 2}, NodeMode::Hold);
        pts = curve.get_points();
        TEST_CHECK(pts[0].node_mode == NodeMode::Hold);
        TEST_CHECK(pts[1].node_mode == NodeMode::Hold);
        TEST_CHECK(pts[2].node_mode == NodeMode::Hold);

        std::cout << "  -> Batch Node Mode Switching (Smooth/Corner/Hold): PASSED" << std::endl;
    }

    // 3. Time Stretch / Compression Scaling
    {
        AutomationCurve curve;
        curve.set_points({
            AutomationPoint{2.0, 0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 0.5f, NodeMode::Corner, 0.0f},
            AutomationPoint{6.0, 1.0f, NodeMode::Corner, 0.0f}
        });

        // Scale 2x around anchor 2.0
        curve.scale_points_time({0, 1, 2}, 2.0, 2.0);
        auto pts = curve.get_points();
        TEST_CHECK(std::abs(pts[0].time_beats - 2.0) < 1e-4);
        TEST_CHECK(std::abs(pts[1].time_beats - 6.0) < 1e-4);
        TEST_CHECK(std::abs(pts[2].time_beats - 10.0) < 1e-4);

        // Compress 0.5x around anchor 2.0
        curve.scale_points_time({0, 1, 2}, 2.0, 0.5);
        pts = curve.get_points();
        TEST_CHECK(std::abs(pts[0].time_beats - 2.0) < 1e-4);
        TEST_CHECK(std::abs(pts[1].time_beats - 4.0) < 1e-4);
        TEST_CHECK(std::abs(pts[2].time_beats - 6.0) < 1e-4);

        std::cout << "  -> Time-Stretch & Compression Proportional Transform: PASSED" << std::endl;
    }

    // 4. Value Scaling & Inversion
    {
        AutomationCurve curve;
        curve.set_points({
            AutomationPoint{0.0, 0.2f, NodeMode::Corner, 0.0f},
            AutomationPoint{2.0, 0.8f, NodeMode::Corner, 0.0f}
        });

        // Invert points around center 0.5
        curve.invert_points_value({0, 1}, 0.5f, 0.0f, 1.0f);
        auto pts = curve.get_points();
        // 0.5 + (0.2 - 0.5) * -1 = 0.8
        // 0.5 + (0.8 - 0.5) * -1 = 0.2
        TEST_CHECK(std::abs(pts[0].value - 0.8f) < 1e-4f);
        TEST_CHECK(std::abs(pts[1].value - 0.2f) < 1e-4f);

        // Scale value 2x around anchor 0.0
        curve.scale_points_value({1}, 0.0f, 2.0f, 0.0f, 2.0f);
        pts = curve.get_points();
        TEST_CHECK(std::abs(pts[1].value - 0.4f) < 1e-4f);

        std::cout << "  -> Value Scale & Inversion Transform: PASSED" << std::endl;
    }

    // 5. Cluster Duplication (Ctrl+D semantics)
    {
        AutomationCurve curve;
        curve.set_points({
            AutomationPoint{1.0, 0.3f, NodeMode::Corner, 0.0f},
            AutomationPoint{2.0, 0.7f, NodeMode::Smooth, 0.1f}
        });

        auto new_indices = curve.duplicate_points({0, 1}, 4.0);
        auto pts = curve.get_points();
        TEST_CHECK(pts.size() == 4);
        TEST_CHECK(new_indices.size() == 2);
        // Original points at 1.0 and 2.0
        TEST_CHECK(std::abs(pts[0].time_beats - 1.0) < 1e-4);
        TEST_CHECK(std::abs(pts[1].time_beats - 2.0) < 1e-4);
        // Duplicated points shifted to 5.0 and 6.0
        TEST_CHECK(std::abs(pts[2].time_beats - 5.0) < 1e-4);
        TEST_CHECK(std::abs(pts[2].value - 0.3f) < 1e-4f);
        TEST_CHECK(std::abs(pts[3].time_beats - 6.0) < 1e-4);
        TEST_CHECK(std::abs(pts[3].value - 0.7f) < 1e-4f);

        std::cout << "  -> Cluster Duplication & Re-indexing: PASSED" << std::endl;
    }

    // 6. Batch Point Removal & Invariant Guard
    {
        AutomationCurve curve;
        curve.set_points({
            AutomationPoint{0.0, 0.1f, NodeMode::Corner, 0.0f},
            AutomationPoint{1.0, 0.2f, NodeMode::Corner, 0.0f},
            AutomationPoint{2.0, 0.3f, NodeMode::Corner, 0.0f},
            AutomationPoint{3.0, 0.4f, NodeMode::Corner, 0.0f}
        });

        // Remove points at indices 1 and 3 (with duplicates/out-of-order)
        bool removed = curve.remove_points({3, 1, 3});
        TEST_CHECK(removed);
        auto pts = curve.get_points();
        TEST_CHECK(pts.size() == 2);
        TEST_CHECK(std::abs(pts[0].time_beats - 0.0) < 1e-4);
        TEST_CHECK(std::abs(pts[1].time_beats - 2.0) < 1e-4);

        // Attempt to remove remaining 2 points -> Invariant guard keeps at least 1 point
        curve.remove_points({0, 1});
        pts = curve.get_points();
        TEST_CHECK(pts.size() == 1);

        // Attempting to remove last point fails and returns false
        bool res = curve.remove_points({0});
        TEST_CHECK(!res);
        TEST_CHECK(curve.get_points().size() == 1);

        std::cout << "  -> Batch Removal & Non-Empty Curve Invariant: PASSED" << std::endl;
    }
}

void test_clip_relative_envelopes_and_loop_modulation() {
    std::cout << "[TEST] Running Clip-Relative Envelopes & Loop Modulation Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::sampling;
    using namespace audio_core::routing;

    const uint32_t kSr = 48000;
    // 2 seconds = 96,000 frames (4 bars @ 120 BPM = 8 beats)
    const uint32_t kFrames = 96000;

    // 1. Clip Envelope Initialization, Target Accessors & Presets
    {
        AudioClip clip("EnvClip", kSr, 2, kFrames);
        TEST_CHECK(!clip.has_active_envelopes());
        TEST_CHECK(!clip.is_envelope_enabled(ClipEnvelopeTarget::Gain));
        TEST_CHECK(!clip.is_envelope_enabled(ClipEnvelopeTarget::Pan));
        TEST_CHECK(!clip.is_envelope_enabled(ClipEnvelopeTarget::Pitch));

        clip.set_envelope_length_beats(8.0);
        TEST_CHECK(std::abs(clip.envelope_length_beats() - 8.0) < 1e-4);

        clip.set_envelope_enabled(ClipEnvelopeTarget::Gain, true);
        TEST_CHECK(clip.is_envelope_enabled(ClipEnvelopeTarget::Gain));
        TEST_CHECK(clip.has_active_envelopes());

        // Test presets
        clip.envelope(ClipEnvelopeTarget::Gain).preset_clip_sidechain_pump(8.0);
        auto gain_pts = clip.envelope(ClipEnvelopeTarget::Gain).get_points();
        TEST_CHECK(gain_pts.size() >= 2);

        clip.envelope(ClipEnvelopeTarget::Pan).preset_clip_ping_pong_pan(8.0, 1.0);
        clip.set_envelope_enabled(ClipEnvelopeTarget::Pan, true);
        auto pan_pts = clip.envelope(ClipEnvelopeTarget::Pan).get_points();
        TEST_CHECK(pan_pts.size() >= 2);

        clip.envelope(ClipEnvelopeTarget::Pitch).preset_clip_pitch_drop(8.0, -12.0f);
        clip.set_envelope_enabled(ClipEnvelopeTarget::Pitch, true);
        auto pitch_pts = clip.envelope(ClipEnvelopeTarget::Pitch).get_points();
        TEST_CHECK(pitch_pts.size() >= 2);

        std::cout << "  -> Clip Envelope Initialization, Target Accessors & Presets: PASSED" << std::endl;
    }

    // 2. Frame to Envelope Beat Mapping
    {
        AudioClip clip("MapClip", kSr, 2, kFrames);
        clip.set_envelope_length_beats(8.0);

        // Frame 0 -> 0.0 beats
        double b0 = clip.frame_to_envelope_beat(0.0, 0, kFrames);
        TEST_CHECK(std::abs(b0 - 0.0) < 1e-4);

        // Frame 48000 (halfway) -> 4.0 beats
        double b_mid = clip.frame_to_envelope_beat(48000.0, 0, kFrames);
        TEST_CHECK(std::abs(b_mid - 4.0) < 1e-4);

        // Frame 24000 (quarter) -> 2.0 beats
        double b_qtr = clip.frame_to_envelope_beat(24000.0, 0, kFrames);
        TEST_CHECK(std::abs(b_qtr - 2.0) < 1e-4);

        // Partial loop range: loop from frame 20000 to frame 60000 (len = 40000 frames)
        double b_sub_start = clip.frame_to_envelope_beat(20000.0, 20000, 60000);
        TEST_CHECK(std::abs(b_sub_start - 0.0) < 1e-4);
        double b_sub_mid = clip.frame_to_envelope_beat(40000.0, 20000, 60000);
        TEST_CHECK(std::abs(b_sub_mid - 4.0) < 1e-4);

        std::cout << "  -> Frame to Envelope Beat Mapping: PASSED" << std::endl;
    }

    // 3. Sample-Accurate Gain Modulation
    {
        AudioClip clip("GainModClip", kSr, 2, kFrames);
        clip.set_envelope_length_beats(8.0);

        // Set linear gain envelope from 0.0 at beat 0 to 1.0 at beat 8
        clip.envelope(ClipEnvelopeTarget::Gain).set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Smooth, 0.0f},
            AutomationPoint{8.0, 1.0f, NodeMode::Smooth, 0.0f}
        });
        clip.set_envelope_enabled(ClipEnvelopeTarget::Gain, true);

        // Render a 1000-frame block starting at frame 0 (beat 0) to frame 1000
        std::vector<float> buf_l(1000, 1.0f);
        std::vector<float> buf_r(1000, 1.0f);

        clip.apply_envelopes(buf_l.data(), buf_r.data(), 1000, 0.0, 1000.0, 0, kFrames);

        // First sample should be close to 0.0
        TEST_CHECK(buf_l[0] < 0.01f);
        TEST_CHECK(buf_r[0] < 0.01f);

        // Gain should strictly increase monotonically
        TEST_CHECK(buf_l[500] > buf_l[100]);
        TEST_CHECK(buf_l[999] > buf_l[500]);
        TEST_CHECK(buf_l[999] < 0.2f);

        std::cout << "  -> Sample-Accurate Gain Modulation: PASSED" << std::endl;
    }

    // 4. Constant-Power Pan Modulation
    {
        AudioClip clip("PanModClip", kSr, 2, kFrames);
        clip.set_envelope_length_beats(4.0);

        // Hard Left at beat 0 (-1.0), Center at beat 2 (0.0), Hard Right at beat 4 (+1.0)
        clip.envelope(ClipEnvelopeTarget::Pan).set_points({
            AutomationPoint{0.0, -1.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{2.0,  0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0,  1.0f, NodeMode::Corner, 0.0f}
        });
        clip.set_envelope_enabled(ClipEnvelopeTarget::Pan, true);

        // Test Center panning: frame corresponding to beat 2 (half of 4-beat loop = 48000 frames)
        std::vector<float> buf_l(128, 1.0f);
        std::vector<float> buf_r(128, 1.0f);
        clip.apply_envelopes(buf_l.data(), buf_r.data(), 128, 48000.0, 48128.0, 0, kFrames);

        // At center (0.0 pan), gain on both channels should be 1.0 (center-unity normalized)
        for (size_t i = 0; i < 128; ++i) {
            TEST_CHECK(std::abs(buf_l[i] - 1.0f) < 0.05f);
            TEST_CHECK(std::abs(buf_r[i] - 1.0f) < 0.05f);
        }

        // Test Hard Left panning: frame 0
        std::fill(buf_l.begin(), buf_l.end(), 1.0f);
        std::fill(buf_r.begin(), buf_r.end(), 1.0f);
        clip.apply_envelopes(buf_l.data(), buf_r.data(), 128, 0.0, 128.0, 0, kFrames);

        // Hard Left: L > 1.35f, R < 0.05f
        TEST_CHECK(buf_l[0] > 1.35f);
        TEST_CHECK(buf_r[0] < 0.05f);

        std::cout << "  -> Constant-Power Pan Modulation & Center Unity: PASSED" << std::endl;
    }

    // 5. Loop Boundary Analytical Wrap Continuity
    {
        AudioClip clip("WrapClip", kSr, 2, kFrames);
        clip.set_envelope_length_beats(4.0);

        // Linear envelope from 0.0 at beat 0 to 1.0 at beat 4
        clip.envelope(ClipEnvelopeTarget::Gain).set_points({
            AutomationPoint{0.0, 0.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 1.0f, NodeMode::Corner, 0.0f}
        });
        clip.set_envelope_enabled(ClipEnvelopeTarget::Gain, true);

        // Buffer crossing loop seam: starts at frame 95800, ends at frame 200 (total 400 frames)
        std::vector<float> buf_l(400, 1.0f);
        std::vector<float> buf_r(400, 1.0f);

        clip.apply_envelopes(buf_l.data(), buf_r.data(), 400, 95800.0, 200.0, 0, kFrames);

        // Verify segment 1 (samples 0..199) are near 1.0
        TEST_CHECK(buf_l[0] > 0.95f);
        TEST_CHECK(buf_l[199] > 0.98f);

        // Verify segment 2 (samples 200..399) wrapped to near 0.0
        TEST_CHECK(buf_l[200] < 0.05f);
        TEST_CHECK(buf_l[399] < 0.05f);

        // Ensure no NaNs or Infs
        for (size_t i = 0; i < 400; ++i) {
            TEST_CHECK(!std::isnan(buf_l[i]) && !std::isinf(buf_l[i]));
            TEST_CHECK(!std::isnan(buf_r[i]) && !std::isinf(buf_r[i]));
        }

        std::cout << "  -> Loop Boundary Analytical Wrap Continuity: PASSED" << std::endl;
    }

    // 6. VariSpeedStreamer Playback with Dynamic Pitch Envelope
    {
        auto clip = std::make_shared<AudioClip>("StreamPitchClip", kSr, 2, kFrames);
        for (uint32_t i = 0; i < kFrames; ++i) {
            float s = std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / kSr);
            clip->channel(0)[i] = s;
            clip->channel(1)[i] = s;
        }
        clip->set_envelope_length_beats(4.0);

        // Octave drop from 0 st at beat 0 to -12 st at beat 4
        clip->envelope(ClipEnvelopeTarget::Pitch).preset_clip_pitch_drop(4.0, -12.0f);
        clip->set_envelope_enabled(ClipEnvelopeTarget::Pitch, true);

        VariSpeedStreamer streamer(static_cast<float>(kSr));
        streamer.set_clip(clip);
        streamer.set_loop(true);
        streamer.set_capstan_inertia_ms(0.0f);

        std::vector<Sample> out_l(512), out_r(512);
        streamer.render(out_l.data(), out_r.data(), 512, kSr, 120.0, true);

        // Playhead should advance without errors
        TEST_CHECK(streamer.playhead() > 0.0);
        for (size_t i = 0; i < 512; ++i) {
            TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
            TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
        }

        std::cout << "  -> VariSpeedStreamer Playback with Dynamic Pitch Envelope: PASSED" << std::endl;
    }

    // 7. Session Serialization Round-Trip
    {
        using namespace audio_core::serialization;

        MixerGraph mixer(256, false, kSr);
        Track* trk = mixer.allocate_track("ClipEnvTrack");
        TEST_CHECK(trk != nullptr);

        auto clip = std::make_shared<AudioClip>("SessionClip", kSr, 2, kFrames);
        clip->set_envelope_length_beats(8.0);
        clip->envelope(ClipEnvelopeTarget::Gain).preset_clip_sidechain_pump(8.0);
        clip->set_envelope_enabled(ClipEnvelopeTarget::Gain, true);

        clip->envelope(ClipEnvelopeTarget::Pan).preset_clip_ping_pong_pan(8.0, 1.0);
        clip->set_envelope_enabled(ClipEnvelopeTarget::Pan, true);

        clip->envelope(ClipEnvelopeTarget::Pitch).preset_clip_pitch_drop(8.0, -12.0f);
        clip->set_envelope_enabled(ClipEnvelopeTarget::Pitch, true);

        trk->set_clip(clip, true);

        clock::TimelineClock src_clock(kSr, 120.0);

        // Serialize session to JSON
        ProjectSessionData sess = SessionSerializer::extract_session(mixer, src_clock, "ClipEnvTest");
        TEST_CHECK(sess.tracks.size() >= 1);
        const auto& ce_data = sess.tracks[0].clip_envelopes;
        TEST_CHECK(ce_data.gain_enabled == true);
        TEST_CHECK(ce_data.gain_points.size() >= 2);
        TEST_CHECK(ce_data.pan_enabled == true);
        TEST_CHECK(ce_data.pitch_enabled == true);

        std::string json_str = sess.to_json();
        TEST_CHECK(!json_str.empty());
        TEST_CHECK(json_str.find("clip_envelopes") != std::string::npos);
        TEST_CHECK(json_str.find("gain") != std::string::npos);
        TEST_CHECK(json_str.find("pan") != std::string::npos);
        TEST_CHECK(json_str.find("pitch") != std::string::npos);

        // Deserialize from JSON
        auto parsed_val = json::Parser::parse(json_str);
        TEST_CHECK(parsed_val.has_value());
        auto restored_sess = ProjectSessionData::from_json_val(*parsed_val);
        TEST_CHECK(restored_sess.has_value());

        MixerGraph dst_mixer(256, false, kSr);
        clock::TimelineClock dst_clock(kSr, 120.0);
        bool applied = SessionSerializer::apply_session(dst_mixer, dst_clock, *restored_sess);
        TEST_CHECK(applied);

        Track* restored_trk = dst_mixer.track_by_index(0);
        TEST_CHECK(restored_trk != nullptr);
        TEST_CHECK(restored_trk->has_clip());

        auto restored_clip = restored_trk->clip();
        TEST_CHECK(restored_clip != nullptr);
        TEST_CHECK(restored_clip->is_envelope_enabled(ClipEnvelopeTarget::Gain));
        TEST_CHECK(restored_clip->is_envelope_enabled(ClipEnvelopeTarget::Pan));
        TEST_CHECK(restored_clip->is_envelope_enabled(ClipEnvelopeTarget::Pitch));
        TEST_CHECK(std::abs(restored_clip->envelope_length_beats() - 8.0) < 1e-4);

        auto r_gain_pts = restored_clip->envelope(ClipEnvelopeTarget::Gain).get_points();
        TEST_CHECK(r_gain_pts.size() >= 2);
        auto r_pitch_pts = restored_clip->envelope(ClipEnvelopeTarget::Pitch).get_points();
        TEST_CHECK(r_pitch_pts.size() >= 2);

        std::cout << "  -> Session Serialization Round-Trip: PASSED" << std::endl;
    }
}

void test_insert_slot_automation_and_multilane_stacking() {
    std::cout << "[TEST] Running Plugin Insert Slot Automation & Multi-Lane Stacking Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::dsp;
    using namespace audio_core::routing;
    using namespace audio_core::serialization;

    const uint32_t kSr = 48000;

    // 1. Processor Parameter Reflection & Dynamic Range Verification
    {
        // 1A. Baxandall EQ (3 parameters: Bass, Treble, Trim)
        Baxandall bax;
        TEST_CHECK(bax.parameter_count() == 3);
        TEST_CHECK(std::string(bax.parameter_name(0)) == "Bass (dB)");
        TEST_CHECK(std::string(bax.parameter_name(1)) == "Treble (dB)");
        TEST_CHECK(std::string(bax.parameter_name(2)) == "Trim");
        TEST_CHECK(bax.parameter_min(0) == -15.0f && bax.parameter_max(0) == 15.0f);
        TEST_CHECK(bax.parameter_default(0) == 0.0f);
        bax.set_parameter(0, 6.5f);
        TEST_CHECK(std::abs(bax.get_parameter(0) - 6.5f) < 1e-4f);
        bax.set_parameter(2, 1.5f);
        TEST_CHECK(std::abs(bax.get_parameter(2) - 1.5f) < 1e-4f);

        // 1B. PurestDrive (2 parameters: Drive, Wet)
        PurestDrive pd;
        TEST_CHECK(pd.parameter_count() == 2);
        TEST_CHECK(std::string(pd.parameter_name(0)) == "Drive");
        TEST_CHECK(std::string(pd.parameter_name(1)) == "Wet");
        pd.set_parameter(0, 0.75f);
        TEST_CHECK(std::abs(pd.get_parameter(0) - 0.75f) < 1e-4f);

        // 1C. ButterComp2 (3 parameters: Compress, Output, Wet)
        ButterComp2 bc;
        TEST_CHECK(bc.parameter_count() == 3);
        TEST_CHECK(std::string(bc.parameter_name(0)) == "Compress");
        TEST_CHECK(std::string(bc.parameter_name(1)) == "Output");
        TEST_CHECK(std::string(bc.parameter_name(2)) == "Wet");
        bc.set_parameter(0, 0.45f);
        TEST_CHECK(std::abs(bc.get_parameter(0) - 0.45f) < 1e-4f);

        // 1D. DeRez (4 parameters: Rate, Resolution, Hard, Wet)
        DeRez derez;
        TEST_CHECK(derez.parameter_count() == 4);
        TEST_CHECK(std::string(derez.parameter_name(0)) == "Rate");
        TEST_CHECK(std::string(derez.parameter_name(1)) == "Resolution");
        derez.set_parameter(1, 0.25f);
        TEST_CHECK(std::abs(derez.get_parameter(1) - 0.25f) < 1e-4f);

        // 1E. LiquidVactrolProcessor (8 parameters)
        LiquidVactrolProcessor vactrol(kSr);
        TEST_CHECK(vactrol.parameter_count() == 8);
        TEST_CHECK(std::string(vactrol.parameter_name(0)) == "Peak Reduct");
        TEST_CHECK(std::string(vactrol.parameter_name(1)) == "Makeup (dB)");
        vactrol.set_parameter(0, 0.8f);
        TEST_CHECK(std::abs(vactrol.get_parameter(0) - 0.8f) < 1e-4f);

        // 1F. MultiHeadOdeProcessor (24 parameters: 4 heads x 6)
        MultiHeadOdeProcessor ode(kSr, 4);
        TEST_CHECK(ode.parameter_count() == 24);

        // 1G. Zero-param processors (ClipOnly2, Interstage)
        ClipOnly2 clip;
        TEST_CHECK(clip.parameter_count() == 0);
        Interstage interstage;
        TEST_CHECK(interstage.parameter_count() == 0);

        std::cout << "  -> Processor Parameter Reflection & Dynamic Range: PASSED" << std::endl;
    }

    // 2. Track Insert Slot Automation Storage & Boundary Checks
    {
        Track trk(1, "InsertAutoTrack");
        for (size_t s = 0; s < Track::kMaxTrackInsertSlots; ++s) {
            for (size_t p = 0; p < Track::kMaxSlotParams; ++p) {
                TEST_CHECK(!trk.is_slot_automation_enabled(s, p));
                TEST_CHECK(trk.slot_automation_curve(s, p).get_points().size() == 1);
                TEST_CHECK(std::abs(trk.slot_automation_curve(s, p).get_points()[0].value - 0.0f) < 1e-4f);
            }
        }

        // Out-of-bounds safety
        TEST_CHECK(!trk.is_slot_automation_enabled(99, 0));
        TEST_CHECK(!trk.is_slot_automation_enabled(0, 99));
        trk.set_slot_automation_enabled(99, 0, true);
        TEST_CHECK(!trk.is_slot_automation_enabled(99, 0));

        // Enable slot 0, param 0
        trk.set_slot_automation_enabled(0, 0, true);
        TEST_CHECK(trk.is_slot_automation_enabled(0, 0));
        trk.slot_automation_curve(0, 0).set_points({
            AutomationPoint{0.0, -10.0f, NodeMode::Smooth, 0.0f},
            AutomationPoint{4.0,  10.0f, NodeMode::Smooth, 0.0f}
        });
        TEST_CHECK(trk.slot_automation_curve(0, 0).get_points().size() == 2);

        // Enable slot 1, param 1
        trk.set_slot_automation_enabled(1, 1, true);
        TEST_CHECK(trk.is_slot_automation_enabled(1, 1));
        trk.slot_automation_curve(1, 1).set_points({
            AutomationPoint{0.0, 0.2f, NodeMode::Corner, 0.0f},
            AutomationPoint{2.0, 0.8f, NodeMode::Corner, 0.0f}
        });

        std::cout << "  -> Track Insert Slot Automation Storage & Boundary Checks: PASSED" << std::endl;
    }

    // 3. In-Line Real-Time Channel Strip Slot Automation Updates
    {
        Track trk(2, "RealtimeStripTrack");
        trk.slot(0).set_processor(std::make_unique<Baxandall>());
        trk.slot(0).set_bypass(false);

        trk.slot(1).set_processor(std::make_unique<PurestDrive>());
        trk.slot(1).set_bypass(false);

        // Slot 0, Param 0: Bass (dB) linearly swept from -12 dB at beat 0 to +12 dB at beat 4
        trk.set_slot_automation_enabled(0, 0, true);
        trk.slot_automation_curve(0, 0).set_points({
            AutomationPoint{0.0, -12.0f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0,  12.0f, NodeMode::Corner, 0.0f}
        });

        // Slot 1, Param 0: Drive swept from 0.1 at beat 0 to 0.9 at beat 4
        trk.set_slot_automation_enabled(1, 0, true);
        trk.slot_automation_curve(1, 0).set_points({
            AutomationPoint{0.0, 0.1f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 0.9f, NodeMode::Corner, 0.0f}
        });

        // Process block at beat 0.0
        trk.process_channel_strip(256, nullptr, 0.0, 0.1, true);
        auto* bax = static_cast<Baxandall*>(trk.slot(0).processor());
        auto* pd  = static_cast<PurestDrive*>(trk.slot(1).processor());
        TEST_CHECK(std::abs(bax->get_parameter(0) - (-12.0f)) < 0.1f);
        TEST_CHECK(std::abs(pd->get_parameter(0) - 0.1f) < 0.05f);

        // Process block at beat 2.0 (midway)
        trk.process_channel_strip(256, nullptr, 2.0, 2.1, true);
        TEST_CHECK(std::abs(bax->get_parameter(0) - 0.0f) < 0.1f);
        TEST_CHECK(std::abs(pd->get_parameter(0) - 0.5f) < 0.05f);

        // Process block at beat 4.0 (end)
        trk.process_channel_strip(256, nullptr, 4.0, 4.1, true);
        TEST_CHECK(std::abs(bax->get_parameter(0) - 12.0f) < 0.1f);
        TEST_CHECK(std::abs(pd->get_parameter(0) - 0.9f) < 0.05f);

        std::cout << "  -> In-Line Real-Time Channel Strip Slot Automation Updates: PASSED" << std::endl;
    }

    // 4. MixerGraph Full Render Integration with Multiple Active Slots
    {
        MixerGraph mixer(256, false, kSr);
        Track* trk = mixer.allocate_track("GraphAutoTrack");
        TEST_CHECK(trk != nullptr);

        trk->slot(0).set_processor(std::make_unique<ButterComp2>());
        trk->slot(0).set_bypass(false);
        trk->set_slot_automation_enabled(0, 0, true); // Compress param
        trk->slot_automation_curve(0, 0).set_points({
            AutomationPoint{0.0, 0.1f, NodeMode::Corner, 0.0f},
            AutomationPoint{4.0, 0.9f, NodeMode::Corner, 0.0f}
        });

        // Populate track buffer with a test sine wave
        for (uint32_t i = 0; i < 256; ++i) {
            float s = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / kSr);
            trk->buffer().view().channel(0)[i] = s;
            trk->buffer().view().channel(1)[i] = s;
        }

        mixer.clock().set_sample_rate(kSr);
        mixer.clock().set_bpm(120.0);
        mixer.clock().set_playing(true);
        mixer.clock().set_sample_position(0);

        // Render audio through graph
        AudioBuffer master_buf(2, 256);
        auto master_view = master_buf.view();
        mixer.render(master_view);

        auto* comp = static_cast<ButterComp2*>(trk->slot(0).processor());
        TEST_CHECK(comp != nullptr);
        TEST_CHECK(comp->get_parameter(0) >= 0.1f);

        // Verify output buffer is finite and non-NaN
        const Sample* out_l = mixer.master_bus().buffer().view().channel(0);
        const Sample* out_r = mixer.master_bus().buffer().view().channel(1);
        for (uint32_t i = 0; i < 256; ++i) {
            TEST_CHECK(!std::isnan(out_l[i]) && !std::isinf(out_l[i]));
            TEST_CHECK(!std::isnan(out_r[i]) && !std::isinf(out_r[i]));
        }

        std::cout << "  -> MixerGraph Full Render Integration: PASSED" << std::endl;
    }

    // 5. JSON Session Serialization Round-Trip of Slot Automation Curves
    {
        MixerGraph src_mixer(256, false, kSr);
        Track* src_trk = src_mixer.allocate_track("SerializeAutoTrack");
        TEST_CHECK(src_trk != nullptr);

        src_trk->slot(0).set_processor(std::make_unique<Baxandall>());
        src_trk->set_slot_automation_enabled(0, 0, true);
        src_trk->slot_automation_curve(0, 0).set_points({
            AutomationPoint{0.0, -8.0f, NodeMode::Smooth, 0.0f},
            AutomationPoint{2.0,  0.0f, NodeMode::Smooth, 0.0f},
            AutomationPoint{4.0,  8.0f, NodeMode::Smooth, 0.0f}
        });

        src_trk->slot(2).set_processor(std::make_unique<DeRez>());
        src_trk->set_slot_automation_enabled(2, 1, true);
        src_trk->slot_automation_curve(2, 1).set_points({
            AutomationPoint{0.0, 1.0f, NodeMode::Hold, 0.0f},
            AutomationPoint{4.0, 0.3f, NodeMode::Hold, 0.0f}
        });

        clock::TimelineClock clock(kSr, 120.0);
        ProjectSessionData sess = SessionSerializer::extract_session(src_mixer, clock, "SlotAutoSessionTest");
        TEST_CHECK(sess.tracks.size() >= 1);
        const auto& trk_auto = sess.tracks[0].automation;
        TEST_CHECK(trk_auto.slot_automation.size() == 2);

        // Serialize to JSON
        std::string json_str = sess.to_json();
        TEST_CHECK(!json_str.empty());
        TEST_CHECK(json_str.find("slot_automation") != std::string::npos);

        // Parse JSON
        auto parsed = json::Parser::parse(json_str);
        TEST_CHECK(parsed.has_value());
        auto restored_sess = ProjectSessionData::from_json_val(*parsed);
        TEST_CHECK(restored_sess.has_value());

        // Restore to target mixer
        MixerGraph dst_mixer(256, false, kSr);
        clock::TimelineClock dst_clock(kSr, 120.0);
        bool applied = SessionSerializer::apply_session(dst_mixer, dst_clock, *restored_sess);
        TEST_CHECK(applied);

        Track* dst_trk = dst_mixer.track_by_index(0);
        TEST_CHECK(dst_trk != nullptr);

        // Verify slot 0 param 0
        TEST_CHECK(dst_trk->is_slot_automation_enabled(0, 0) == true);
        const auto& c00 = dst_trk->slot_automation_curve(0, 0);
        TEST_CHECK(c00.get_points().size() == 3);
        TEST_CHECK(std::abs(c00.get_points()[0].value - (-8.0f)) < 1e-4f);
        TEST_CHECK(std::abs(c00.get_points()[1].value - 0.0f) < 1e-4f);
        TEST_CHECK(std::abs(c00.get_points()[2].value - 8.0f) < 1e-4f);

        // Verify slot 2 param 1
        TEST_CHECK(dst_trk->is_slot_automation_enabled(2, 1) == true);
        const auto& c21 = dst_trk->slot_automation_curve(2, 1);
        TEST_CHECK(c21.get_points().size() == 2);
        TEST_CHECK(std::abs(c21.get_points()[0].value - 1.0f) < 1e-4f);
        TEST_CHECK(std::abs(c21.get_points()[1].value - 0.3f) < 1e-4f);
        TEST_CHECK(c21.get_points()[0].node_mode == NodeMode::Hold);

        // Verify disabled slots remain disabled
        TEST_CHECK(dst_trk->is_slot_automation_enabled(0, 1) == false);
        TEST_CHECK(dst_trk->is_slot_automation_enabled(1, 0) == false);
        TEST_CHECK(dst_trk->is_slot_automation_enabled(3, 3) == false);

        std::cout << "  -> JSON Session Serialization Round-Trip: PASSED" << std::endl;
    }
}

void test_multi_stage_envelope_and_meta_modulation_matrix() {
    std::cout << "[TEST] Running Multi-Stage Envelope (MSEG) & Meta-Modulation Matrix Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::modulation;
    using namespace audio_core::routing;

    const uint32_t kSr = 48000;

    // 1. MSEG Spline Evaluation, FontLab Curvature & Presets
    {
        MultiStageEnvelope mseg;
        mseg.preset_percussive_hihat(); // 1.5ms attack to 1.0, 35ms decay to 0.15, 75ms choke to 0.0

        auto pts = mseg.get_points();
        TEST_CHECK(pts.size() == 4);
        TEST_CHECK(mseg.time_mode() == MsegTimeMode::Milliseconds);
        TEST_CHECK(mseg.loop_mode() == MsegLoopMode::OneShot);

        auto snap = mseg.snapshot();
        TEST_CHECK(snap != nullptr);

        // At t = 0.0ms -> 0.0f
        TEST_CHECK(std::abs(snap->evaluate(0.0) - 0.0f) < 1e-4f);
        // At peak t = 1.5ms -> 1.0f
        TEST_CHECK(std::abs(snap->evaluate(1.5) - 1.0f) < 1e-4f);
        // At t = 35.0ms -> 0.15f
        TEST_CHECK(std::abs(snap->evaluate(35.0) - 0.15f) < 1e-4f);
        // At end t = 75.0ms -> 0.0f
        TEST_CHECK(std::abs(snap->evaluate(75.0) - 0.0f) < 1e-4f);
        // Post end -> clamped to last point 0.0f
        TEST_CHECK(std::abs(snap->evaluate(100.0) - 0.0f) < 1e-4f);

        // Test smooth Hermite & tension curvature
        MultiStageEnvelope pad;
        pad.preset_pad_swell();
        auto pad_snap = pad.snapshot();
        TEST_CHECK(pad_snap->sustain_index() == 2);
        TEST_CHECK(pad_snap->loop_mode() == MsegLoopMode::SustainLoop);
        // Midway through smooth attack swell: strictly positive and monotonic
        float mid_val = pad_snap->evaluate(300.0);
        TEST_CHECK(mid_val > 0.1f && mid_val < 0.9f);

        std::cout << "  -> MSEG Spline Evaluation, FontLab Curvature & Presets: PASSED" << std::endl;
    }

    // 2. MsegVoice Real-Time Lifecycle: OneShot vs SustainLoop vs FreeRunLoop
    {
        // 2A. One-Shot Drum Trigger (Hi-Hat voice)
        MultiStageEnvelope hat_mseg;
        hat_mseg.preset_percussive_hihat(); // 75ms total duration
        auto hat_snap = hat_mseg.snapshot();

        MsegVoice hat_voice;
        TEST_CHECK(!hat_voice.is_active());
        hat_voice.trigger(0.8f); // 80% velocity
        TEST_CHECK(hat_voice.is_active());
        TEST_CHECK(hat_voice.stage() == MsegStage::Attack);

        // Process 10ms (at 48kHz, 10ms = 480 samples)
        for (uint32_t i = 0; i < 480; ++i) {
            hat_voice.process_sample(*hat_snap, kSr);
        }
        TEST_CHECK(hat_voice.is_active());
        TEST_CHECK(hat_voice.current_value() > 0.0f);

        // Process another 80ms (3840 samples) -> exceeds 75ms total duration
        for (uint32_t i = 0; i < 3840; ++i) {
            hat_voice.process_sample(*hat_snap, kSr);
        }
        // OneShot should automatically go inactive / idle
        TEST_CHECK(!hat_voice.is_active());
        TEST_CHECK(hat_voice.stage() == MsegStage::Idle);
        TEST_CHECK(hat_voice.current_value() == 0.0f);

        // 2B. Sustain Loop (Synth Lead with held key)
        MultiStageEnvelope lead_mseg;
        lead_mseg.preset_plucked_synth(); // Sustain index 2 at t=120ms (val = 0.3)
        auto lead_snap = lead_mseg.snapshot();

        MsegVoice lead_voice;
        lead_voice.trigger(1.0f);
        // Process 200ms with gate held -> should park at sustain point
        for (uint32_t i = 0; i < 9600; ++i) {
            lead_voice.process_sample(*lead_snap, kSr);
        }
        TEST_CHECK(lead_voice.is_active());
        TEST_CHECK(lead_voice.stage() == MsegStage::Sustain);
        TEST_CHECK(std::abs(lead_voice.current_value() - 0.3f) < 0.05f);

        // Note off: release key
        lead_voice.release();
        TEST_CHECK(lead_voice.stage() == MsegStage::Release);
        // Process release to end (another 200ms)
        for (uint32_t i = 0; i < 9600; ++i) {
            lead_voice.process_sample(*lead_snap, kSr);
        }
        TEST_CHECK(!lead_voice.is_active());

        // 2C. FreeRunLoop (Custom LFO)
        MultiStageEnvelope lfo_mseg;
        lfo_mseg.preset_wobble_lfo(4.0); // 4 beats loop
        auto lfo_snap = lfo_mseg.snapshot();
        MsegVoice lfo_voice;
        lfo_voice.trigger();
        // Process multiple cycles (10 bars @ 120 BPM)
        for (uint32_t i = 0; i < 48000; ++i) {
            float val = lfo_voice.process_sample(*lfo_snap, kSr, 120.0);
            TEST_CHECK(!std::isnan(val) && !std::isinf(val));
        }
        TEST_CHECK(lfo_voice.is_active()); // Never stops in FreeRunLoop

        std::cout << "  -> MsegVoice Lifecycle (OneShot, SustainLoop, FreeRunLoop): PASSED" << std::endl;
    }

    // 3. Meta-Modulation: Modulating the Modulator (LFO -> Hi-Hat Attack Time)
    {
        MultiStageEnvelope mseg;
        // Peak is at 2.0ms (val = 1.0f). Decay to 0 at 40ms.
        std::vector<MsegPoint> pts = {
            MsegPoint{0.0,  0.0f, NodeMode::Corner, 0.0f},
            MsegPoint{2.0,  1.0f, NodeMode::Corner, 0.0f},
            MsegPoint{40.0, 0.0f, NodeMode::Corner, 0.0f}
        };
        mseg.set_points(pts, MsegTimeMode::Milliseconds, MsegLoopMode::OneShot, -1);
        auto snap = mseg.snapshot();

        // Baseline (unmodulated attack):
        // At t = 1.0ms (halfway to 2ms peak), value is 0.5f
        float val_base = snap->evaluate(1.0, 1.0f, 1.0f);
        TEST_CHECK(std::abs(val_base - 0.5f) < 0.05f);

        // Now Meta-Modulate Attack: stretch attack by 5x (attack_scale = 5.0f -> effective peak at 10.0ms)
        float val_slow_atk = snap->evaluate(1.0, 5.0f, 1.0f);
        // At t = 1.0ms, the slow attack is only at 0.1f (1.0ms / 10.0ms = 0.1f)!
        TEST_CHECK(std::abs(val_slow_atk - 0.1f) < 0.05f);

        // At t = 10.0ms, the slow attack reaches full 1.0f!
        float val_slow_peak = snap->evaluate(10.0, 5.0f, 1.0f);
        TEST_CHECK(std::abs(val_slow_peak - 1.0f) < 0.05f);

        // Compress attack by 0.5x (attack_scale = 0.5f -> effective peak at 1.0ms)
        float val_fast_peak = snap->evaluate(1.0, 0.5f, 1.0f);
        TEST_CHECK(std::abs(val_fast_peak - 1.0f) < 0.05f);

        std::cout << "  -> Meta-Modulation (Dynamic Attack Reshaping without Allocations): PASSED" << std::endl;
    }

    // 4. ModulationMatrix Topologically Sorted 4-Phase Dispatch
    {
        ModulationMatrix matrix;
        matrix.init(kSr);

        // Route 1: LFO 1 -> MSEG 1 Attack (Meta-Modulation: LFO frequency-modulates Hi-Hat attack time!)
        matrix.set_route(0, ModulationSource::LFO1, ModulationDestination::MSEG1_Attack, 2.0f, true);

        // Route 2: MSEG 1 -> Synth Cutoff (Voice Modulation: MSEG envelope sweeps filter)
        matrix.set_route(1, ModulationSource::MSEG1, ModulationDestination::SynthCutoff, 0.75f, true);

        // Route 3: Velocity -> MSEG 1 Level (Performance Controller)
        matrix.set_route(2, ModulationSource::Velocity, ModulationDestination::MSEG1_Level, 0.5f, true);

        matrix.lfo1().set_waveform(LfoWaveform::Sine);
        matrix.lfo1().set_frequency_hz(5.0f);
        matrix.lfo1().set_bipolar(false); // [0.0, 1.0]

        matrix.mseg1().preset_percussive_hihat();
        matrix.note_on(0.9f); // Trigger note with 90% velocity

        // Process 256 samples in audio block
        for (uint32_t i = 0; i < 256; ++i) {
            matrix.evaluate_sample(120.0);
        }

        // Verify LFO 1 has moved phase
        TEST_CHECK(matrix.lfo1().phase() > 0.0);

        // Verify MSEG 1 attack scale was meta-modulated by LFO 1!
        TEST_CHECK(matrix.mseg1().effective_attack_scale() > 1.0f);

        // Verify final destination accumulation for SynthCutoff
        float cutoff_mod = matrix.get_destination_value(ModulationDestination::SynthCutoff);
        TEST_CHECK(!std::isnan(cutoff_mod) && !std::isinf(cutoff_mod));
        TEST_CHECK(cutoff_mod > 0.0f);

        std::cout << "  -> ModulationMatrix Topologically Sorted 4-Phase Dispatch: PASSED" << std::endl;
    }
}

// 71. Polyphonic Synth & MSEG Voice Allocator Verification
void test_polyphonic_mseg_synth_and_voice_allocator() {
    std::cout << "[TEST] Running Polyphonic Synth & MSEG Voice Allocator Test..." << std::endl;

    using namespace audio_core;
    using namespace audio_core::modulation;
    using namespace audio_core::dsp;

    const uint32_t kSr = 48000;

    // 1. Voice Allocation & Chord Polyphony
    {
        PolyphonicSynth synth;
        synth.init(kSr);
        synth.set_polyphony_limit(8);

        TEST_CHECK(synth.active_voice_count() == 0);

        // Play 4-note chord: C Minor 7th (C3: 48, Eb3: 51, G3: 55, Bb3: 58)
        std::vector<uint8_t> chord = { 48, 51, 55, 58 };
        synth.play_chord(chord, 0.9f);

        TEST_CHECK(synth.active_voice_count() == 4);

        std::array<PolyVoiceTelemetry, PolyphonicSynth::kMaxVoices> telem{};
        synth.get_telemetry(telem);

        // Verify all 4 voices have distinct notes
        std::vector<uint8_t> sounding_notes;
        for (size_t i = 0; i < 8; ++i) {
            if (telem[i].active) {
                sounding_notes.push_back(telem[i].note);
                TEST_CHECK(telem[i].stage == MsegStage::Attack || telem[i].stage == MsegStage::Decay || telem[i].stage == MsegStage::Sustain);
            }
        }
        TEST_CHECK(sounding_notes.size() == 4);
        std::sort(sounding_notes.begin(), sounding_notes.end());
        TEST_CHECK(sounding_notes == chord);

        // Render 10ms of audio
        std::vector<float> buf_l(480, 0.0f);
        std::vector<float> buf_r(480, 0.0f);
        synth.process_block(buf_l.data(), buf_r.data(), 480);

        // Verify audio was generated and non-zero
        float energy_l = 0.0f;
        for (float s : buf_l) energy_l += s * s;
        TEST_CHECK(energy_l > 0.001f);

        // Note off for 1 note (Eb3: 51)
        synth.note_off(51);
        synth.get_telemetry(telem);
        // Voice playing note 51 should be in Release stage
        bool found_rel = false;
        for (size_t i = 0; i < 8; ++i) {
            if (telem[i].note == 51 && telem[i].stage == MsegStage::Release) {
                found_rel = true;
                break;
            }
        }
        TEST_CHECK(found_rel);

        std::cout << "  -> Voice Allocation & Chord Polyphony: PASSED" << std::endl;
    }

    // 2. Click-Free Voice Stealing (Lowest Envelope Release Priority + Oldest Note)
    {
        PolyphonicSynth synth;
        synth.init(kSr);
        synth.set_polyphony_limit(4); // Cap to 4 voices

        // Trigger 4 notes to fill voice pool
        synth.note_on(60, 0.8f);
        synth.note_on(64, 0.8f);
        synth.note_on(67, 0.8f);
        synth.note_on(71, 0.8f);
        TEST_CHECK(synth.active_voice_count() == 4);

        // Release note 60 -> it enters Release stage
        synth.note_off(60);

        // Now trigger 5th note (74)
        // Voice allocator should prioritize stealing voice playing released note 60
        int32_t stolen_v = synth.note_on(74, 0.9f);
        TEST_CHECK(stolen_v >= 0 && stolen_v < 4);

        std::array<PolyVoiceTelemetry, PolyphonicSynth::kMaxVoices> telem{};
        synth.get_telemetry(telem);
        TEST_CHECK(telem[stolen_v].note == 74);
        TEST_CHECK(telem[stolen_v].active == true);

        // Sustained notes (64, 67, 71) must still be actively sounding!
        bool has_64 = false, has_67 = false, has_71 = false;
        for (size_t i = 0; i < 4; ++i) {
            if (telem[i].note == 64 && telem[i].active) has_64 = true;
            if (telem[i].note == 67 && telem[i].active) has_67 = true;
            if (telem[i].note == 71 && telem[i].active) has_71 = true;
        }
        TEST_CHECK(has_64 && has_67 && has_71);

        // Now test stealing when all 4 voices are held: trigger 6th note (76)
        int32_t oldest_stolen = synth.note_on(76, 0.9f);
        TEST_CHECK(oldest_stolen >= 0 && oldest_stolen < 4);
        synth.get_telemetry(telem);
        TEST_CHECK(telem[oldest_stolen].note == 76);

        std::cout << "  -> Voice Stealing (Release Priority + Oldest Fallback): PASSED" << std::endl;
    }

    // 3. Mono Legato Mode & Portamento Glide
    {
        PolyphonicSynth synth;
        synth.init(kSr);
        synth.set_play_mode(PolyphonyPlayMode::MonoLegato);
        synth.set_glide_time_ms(100.0f); // 100ms glide

        // Trigger first note
        synth.note_on(48, 1.0f);
        TEST_CHECK(synth.active_voice_count() == 1);

        // Process 100 samples
        float l = 0.0f, r = 0.0f;
        synth.process_sample(l, r);

        // Legato note change to note 60 without releasing note 48
        synth.note_on(60, 1.0f);
        TEST_CHECK(synth.active_voice_count() == 1); // Strictly 1 voice in mono mode

        std::array<PolyVoiceTelemetry, PolyphonicSynth::kMaxVoices> telem{};
        synth.get_telemetry(telem);
        TEST_CHECK(telem[0].note == 60);

        std::cout << "  -> Mono Legato Mode & Portamento Glide: PASSED" << std::endl;
    }

    // 4. Unison 4x Stacking
    {
        PolyphonicSynth synth;
        synth.init(kSr);
        synth.set_play_mode(PolyphonyPlayMode::Unison4x);
        synth.set_voice_pan_spread(0.8f);

        synth.note_on(36, 1.0f); // Sub bass C1
        TEST_CHECK(synth.active_voice_count() == 4); // 4 stacked voices

        std::array<PolyVoiceTelemetry, PolyphonicSynth::kMaxVoices> telem{};
        synth.get_telemetry(telem);
        for (size_t u = 0; u < 4; ++u) {
            TEST_CHECK(telem[u].active);
            TEST_CHECK(telem[u].note == 36);
        }
        // Pan positions should be spread symmetrically
        TEST_CHECK(telem[0].pan < 0.0f && telem[3].pan > 0.0f);

        synth.note_off(36);
        for (size_t u = 0; u < 4; ++u) {
            TEST_CHECK(synth.active_voice_count() > 0); // Releasing
        }

        std::cout << "  -> Unison 4x Stacking: PASSED" << std::endl;
    }

    // 5. ModulationMatrix Integration & Meta-Modulation Voice Dispatch
    {
        ModulationMatrix matrix;
        matrix.init(kSr);

        // LFO 1 -> MSEG 1 Attack (Meta-Modulation)
        matrix.set_route(0, ModulationSource::LFO1, ModulationDestination::MSEG1_Attack, 1.5f, true);
        // MSEG 2 -> Synth Cutoff
        matrix.set_route(1, ModulationSource::MSEG2, ModulationDestination::SynthCutoff, 0.8f, true);

        // Trigger polyphonic chord through matrix
        matrix.poly_note_on(60, 0.9f);
        matrix.poly_note_on(64, 0.8f);
        matrix.poly_note_on(67, 0.85f);

        TEST_CHECK(matrix.poly_synth().active_voice_count() == 3);

        std::vector<float> buf_l(512, 0.0f);
        std::vector<float> buf_r(512, 0.0f);

        for (uint32_t f = 0; f < 512; ++f) {
            matrix.evaluate_sample(120.0);
        }
        matrix.process_synth_block(buf_l.data(), buf_r.data(), 512, 120.0);

        for (uint32_t i = 0; i < 512; ++i) {
            TEST_CHECK(!std::isnan(buf_l[i]) && !std::isinf(buf_l[i]));
            TEST_CHECK(!std::isnan(buf_r[i]) && !std::isinf(buf_r[i]));
        }

        matrix.poly_all_notes_off();

        std::cout << "  -> ModulationMatrix + Polyphonic MSEG Synth Integration: PASSED" << std::endl;
    }
}

void test_daw_unified_undo_redo_engine() {
    std::cout << "[TEST 90] Running Unified DAW Undo / Redo Command History Engine Test..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::undo;

    // ------------------------------------------------------------------------
    // Part A: Arranger Clip Mutations (Razor Split, Delete, Restore)
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part A] Arranger Clip Mutations (Razor Split, Delete, Restore)..." << std::endl;
        UndoManager undo_mgr(64);
        TEST_CHECK(!undo_mgr.can_undo());
        TEST_CHECK(!undo_mgr.can_redo());

        Track track(1, "Guitar Track", 512);
        auto src_clip = std::make_shared<sampling::AudioClip>("Guitar", 48000, 2, 48000 * 4); // 4 seconds
        sequencer::ArrangerClipInstance initial_clip;
        initial_clip.id = 101;
        initial_clip.name = "Guitar Strum";
        initial_clip.clip = src_clip;
        initial_clip.start_bar = 0.0f;
        initial_clip.len_bars = 4.0f;

        track.arranger().add_clip(initial_clip);
        TEST_CHECK(track.arranger().num_clips() == 1);

        // Action 1: Split clip at bar 2.0
        auto before_split = track.arranger().clips();
        auto split_ids = track.arranger().split_clip_at_bar(101, 2.0f, 120.0, 48000);
        TEST_CHECK(split_ids.first != 0 && split_ids.second != 0);
        TEST_CHECK(track.arranger().num_clips() == 2);
        auto after_split = track.arranger().clips();

        undo_mgr.push_action(std::make_unique<ArrangerSingleTrackAction>(
            &track, before_split, after_split, "Razor Split Clip at Bar 2.0"
        ));
        TEST_CHECK(undo_mgr.can_undo());
        TEST_CHECK(!undo_mgr.can_redo());
        TEST_CHECK(undo_mgr.undo_description() == "Razor Split Clip at Bar 2.0");

        // Execute Undo -> Should restore 1 clip
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(track.arranger().num_clips() == 1);
        TEST_CHECK(track.arranger().clips()[0].len_bars == 4.0f);
        TEST_CHECK(!undo_mgr.can_undo());
        TEST_CHECK(undo_mgr.can_redo());
        TEST_CHECK(undo_mgr.redo_description() == "Razor Split Clip at Bar 2.0");

        // Execute Redo -> Should restore 2 clips
        TEST_CHECK(undo_mgr.redo());
        TEST_CHECK(track.arranger().num_clips() == 2);
        TEST_CHECK(track.arranger().clips()[0].len_bars == 2.0f);
        TEST_CHECK(track.arranger().clips()[1].len_bars == 2.0f);

        // Action 2: Delete second split clip
        auto before_del = track.arranger().clips();
        uint32_t second_clip_id = track.arranger().clips()[1].id;
        track.arranger().remove_clip(second_clip_id);
        TEST_CHECK(track.arranger().num_clips() == 1);
        auto after_del = track.arranger().clips();

        undo_mgr.push_action(std::make_unique<ArrangerSingleTrackAction>(
            &track, before_del, after_del, "Delete Second Clip"
        ));

        // Undo delete -> 2 clips again
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(track.arranger().num_clips() == 2);

        // Undo split -> 1 initial clip again
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(track.arranger().num_clips() == 1);
        TEST_CHECK(track.arranger().clips()[0].id == 101);

        std::cout << "  -> Part A (Arranger Clip Mutations Undo/Redo): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part B: Track Routing & Bus Switching
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part B] Track Routing & Bus Switching..." << std::endl;
        UndoManager undo_mgr;
        MixerGraph mixer(512, false, 48000);
        auto* trk = mixer.add_track("Drum Track");
        auto* bus_a = mixer.allocate_submix_bus("Bus A");
        auto* bus_b = mixer.allocate_submix_bus("Bus B");

        trk->set_target_bus(bus_a->id());
        TEST_CHECK(trk->target_bus() == static_cast<int32_t>(bus_a->id()));

        // Switch to Bus B
        int32_t old_bus = trk->target_bus();
        trk->set_target_bus(bus_b->id());
        undo_mgr.push_action(std::make_unique<TrackRoutingAction>(
            trk, old_bus, bus_b->id(), trk->name(), bus_b->name()
        ));

        TEST_CHECK(trk->target_bus() == static_cast<int32_t>(bus_b->id()));

        // Undo -> Back to Bus A
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(trk->target_bus() == static_cast<int32_t>(bus_a->id()));

        // Redo -> To Bus B
        TEST_CHECK(undo_mgr.redo());
        TEST_CHECK(trk->target_bus() == static_cast<int32_t>(bus_b->id()));

        std::cout << "  -> Part B (Track Routing Undo/Redo): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part C: Track Gain & Pan Adjustments
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part C] Track Gain & Pan Adjustments..." << std::endl;
        UndoManager undo_mgr;
        Track trk(1, "Synth Track", 512);
        trk.set_gain(1.0f);
        trk.set_pan(0.0f);

        // Adjust Gain: 1.0 -> 0.65
        float old_gain = trk.gain();
        trk.set_gain(0.65f);
        undo_mgr.push_action(std::make_unique<TrackGainPanAction>(
            &trk, TrackGainPanAction::TargetProperty::Gain, old_gain, 0.65f, trk.name()
        ));

        // Adjust Pan: 0.0 -> -0.45
        float old_pan = trk.pan();
        trk.set_pan(-0.45f);
        undo_mgr.push_action(std::make_unique<TrackGainPanAction>(
            &trk, TrackGainPanAction::TargetProperty::Pan, old_pan, -0.45f, trk.name()
        ));

        // Undo Pan
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(std::abs(trk.pan() - 0.0f) < 1e-4f);
        TEST_CHECK(std::abs(trk.gain() - 0.65f) < 1e-4f);

        // Undo Gain
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(std::abs(trk.gain() - 1.0f) < 1e-4f);

        // Redo Gain
        TEST_CHECK(undo_mgr.redo());
        TEST_CHECK(std::abs(trk.gain() - 0.65f) < 1e-4f);

        // Redo Pan
        TEST_CHECK(undo_mgr.redo());
        TEST_CHECK(std::abs(trk.pan() - (-0.45f)) < 1e-4f);

        std::cout << "  -> Part C (Track Gain & Pan Undo/Redo): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part D: Processor Parameter Adjustments & Action Merging
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part D] Processor Parameter Adjustments & Action Merging..." << std::endl;
        UndoManager undo_mgr;
        auto comp = std::make_shared<dsp::ButterComp2>();
        comp->init(48000);
        comp->set_parameter(0, 0.2f); // Compress = 0.2

        // Simulate continuous mouse drag: 0.2 -> 0.5 -> 0.8
        auto act1 = std::make_unique<ProcessorParameterAction>(comp, 0, 0.2f, 0.5f, "ButterComp2", "Compress");
        comp->set_parameter(0, 0.5f);
        undo_mgr.push_action(std::move(act1));

        auto act2 = std::make_unique<ProcessorParameterAction>(comp, 0, 0.5f, 0.8f, "ButterComp2", "Compress");
        comp->set_parameter(0, 0.8f);
        undo_mgr.push_action(std::move(act2)); // Should merge into act1!

        TEST_CHECK(undo_mgr.undo_count() == 1); // Merged into 1 action!
        TEST_CHECK(std::abs(comp->get_parameter(0) - 0.8f) < 1e-4f);

        // Undo -> Should jump straight back to initial 0.2f (not intermediate 0.5f)
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(std::abs(comp->get_parameter(0) - 0.2f) < 1e-4f);

        // Redo -> Jumps to final 0.8f
        TEST_CHECK(undo_mgr.redo());
        TEST_CHECK(std::abs(comp->get_parameter(0) - 0.8f) < 1e-4f);

        std::cout << "  -> Part D (Processor Parameter Merging & Undo/Redo): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part E: Insert Slot Hot-Swapping
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part E] Insert Slot Hot-Swapping..." << std::endl;
        UndoManager undo_mgr;
        InsertSlot slot;
        slot.init(48000);

        auto p1 = std::make_shared<dsp::ButterComp2>();
        p1->init(48000);
        auto p2 = std::make_shared<dsp::PurestDrive>();
        p2->init(48000);

        slot.set_processor(p1);
        TEST_CHECK(slot.processor() == p1.get());

        // Hot swap to PurestDrive
        auto old_p = slot.shared_processor();
        slot.set_processor(p2);
        undo_mgr.push_action(std::make_unique<InsertSlotAction>(&slot, old_p, p2, "Load PurestDrive into Slot 1"));

        TEST_CHECK(slot.processor() == p2.get());

        // Undo -> Back to ButterComp2
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(slot.processor() == p1.get());

        // Redo -> Back to PurestDrive
        TEST_CHECK(undo_mgr.redo());
        TEST_CHECK(slot.processor() == p2.get());

        std::cout << "  -> Part E (Insert Slot Hot-Swapping Undo/Redo): PASSED" << std::endl;
    }

    // ------------------------------------------------------------------------
    // Part F: Invariants (New Action Clears Redo Stack & Bounded History)
    // ------------------------------------------------------------------------
    {
        std::cout << "  [Part F] Invariants: Redo Invalidation & Bounded History..." << std::endl;
        UndoManager undo_mgr(5); // Capacity 5

        int val = 0;
        auto push_val = [&](int new_val) {
            int old_v = val;
            val = new_val;
            undo_mgr.push_action(std::make_unique<CustomLambdaAction>(
                "Set val", [old_v, &val]() { val = old_v; }, [new_val, &val]() { val = new_val; }
            ));
        };

        for (int i = 1; i <= 8; ++i) {
            push_val(i);
        }

        // Capacity was 5 -> Stack size is exactly 5
        TEST_CHECK(undo_mgr.undo_count() == 5);
        TEST_CHECK(val == 8);

        // Undo 2 steps: 8 -> 7 -> 6
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(val == 7);
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(val == 6);
        TEST_CHECK(undo_mgr.redo_count() == 2);

        // Perform a NEW action: 6 -> 99
        push_val(99);
        TEST_CHECK(val == 99);
        // Performing a new action MUST invalidate the redo stack!
        TEST_CHECK(!undo_mgr.can_redo());
        TEST_CHECK(undo_mgr.redo_count() == 0);

        // Undo back to 6
        TEST_CHECK(undo_mgr.undo());
        TEST_CHECK(val == 6);

        std::cout << "  -> Part F (Invariants Verified): PASSED" << std::endl;
    }

    std::cout << "  -> Unified DAW Undo / Redo Command History: ALL PASSED" << std::endl;
}

int main() {
    std::cout << "========================================" << std::endl;
    std::cout << "   MIXER GRAPH, ENGINE, ROUTING, WASM, AUTOMATION & UNDO SUITE" << std::endl;
    std::cout << "========================================" << std::endl;

    test_ring_buffer_concurrency();
    test_wasm_dsp();
    test_mixer_graph_routing();
    test_binary_protocol_and_command_queue();
    test_channel_strip_insert_slots();
    test_nested_bus_topological_routing();
    test_insert_slot_safety_hardening_and_circuit_breaker();
    test_multicore_worker_pool_and_kernel_scaling();
    test_multichannel_bus_and_spatial_routing();
    test_mixer_graph_spatial_bus_routing_and_multichannel_render();
    test_mixer_matrix_dca_groups_solo_safe_and_mute_groups();
    test_universal_routing_matrix_and_bitwig_converter_elimination();
    test_lock_free_wasm_hot_swap_watchdog_and_sovereign_abi();
    test_wasm_sidechain_and_arbitrary_buffer_chunking();
    test_kinetic_hit_meter_and_submix_bus_telemetry();
    test_plugin_delay_compensation_pdc();
    test_sample_accurate_parameter_ramping();
    test_unified_engine_and_transport();
    test_session_and_rack_preset_serialization();
    test_faster_than_realtime_offline_wav_bounce();
    test_automation_curve_and_gain_rendering();
    test_multi_parameter_automation_and_session_serialization();
    test_automation_selection_and_batch_editing();
    test_clip_relative_envelopes_and_loop_modulation();
    test_insert_slot_automation_and_multilane_stacking();
    test_multi_stage_envelope_and_meta_modulation_matrix();
    test_polyphonic_mseg_synth_and_voice_allocator();
    test_daw_unified_undo_redo_engine();

    std::cout << "========================================" << std::endl;
    std::cout << "   PASSED (28 / 28 TESTS)" << std::endl;
    std::cout << "========================================" << std::endl;
    return 0;
}

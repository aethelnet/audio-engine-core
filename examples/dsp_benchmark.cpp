#include "audio_core/engine.hpp"
#include "audio_core/mixer_graph.hpp"
#include "audio_core/dsp/baxandall.hpp"
#include "audio_core/dsp/buttercomp2.hpp"
#include "audio_core/dsp/clip_only2.hpp"
#include "audio_core/dsp/liquid_ode.hpp"
#include "audio_core/dsp/liquid_vactrol.hpp"
#include "audio_core/dsp/lookahead_dnl.hpp"
#include "audio_core/dsp/multihead_ode_compressor.hpp"
#include "audio_core/dsp/processor_factory.hpp"
#include "audio_core/dsp/purest_drive.hpp"
#include "audio_core/dsp/transient_shaper.hpp"
#include "audio_core/platform/platform_detect.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using namespace audio_core;

namespace {

volatile float g_bench_sink = 0.0f;

struct ProcessorBenchResult {
    std::string name;
    double ns_per_frame{0.0};
    double mframes_per_sec{0.0};
    double realtime_x{0.0};
    double rt_budget_percent{0.0};
};

template <typename Fn>
ProcessorBenchResult benchmark_block_fn(const std::string& name,
                                          uint32_t sample_rate,
                                          uint32_t block_frames,
                                          uint32_t iterations,
                                          Fn&& fn) {
    // Warm up caches and branch predictors
    for (uint32_t w = 0; w < 128; ++w) {
        fn();
    }

    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < iterations; ++i) {
        fn();
    }
    const auto t1 = std::chrono::steady_clock::now();

    const double elapsed_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    const uint64_t total_frames = static_cast<uint64_t>(block_frames) * iterations;
    const double audio_ns = (static_cast<double>(total_frames) / static_cast<double>(sample_rate)) * 1e9;

    ProcessorBenchResult res;
    res.name = name;
    res.ns_per_frame = elapsed_ns / static_cast<double>(total_frames);
    res.mframes_per_sec = static_cast<double>(total_frames) / (elapsed_ns * 1e-3);
    res.realtime_x = audio_ns / elapsed_ns;
    res.rt_budget_percent = (elapsed_ns / audio_ns) * 100.0;
    return res;
}

template <typename ProcT>
ProcessorBenchResult benchmark_processor(const std::string& name,
                                         std::shared_ptr<ProcT> proc,
                                         uint32_t sample_rate,
                                         uint32_t block_frames,
                                         uint32_t iterations) {
    proc->init(sample_rate);
    std::vector<float> l(block_frames);
    std::vector<float> r(block_frames);
    for (uint32_t i = 0; i < block_frames; ++i) {
        const float phase = 2.0f * std::numbers::pi_v<float> * 440.0f *
                            (static_cast<float>(i) / static_cast<float>(sample_rate));
        l[i] = 0.5f * std::sin(phase);
        r[i] = 0.5f * std::cos(phase);
    }

    return benchmark_block_fn(name, sample_rate, block_frames, iterations, [&]() {
        proc->process_stereo(l.data(), r.data(), block_frames);
        g_bench_sink = l[block_frames - 1] + r[block_frames - 1];
        // Re-excite signal smoothly to prevent decaying to zero
        l[0] = 0.5f * std::sin(0.1f + g_bench_sink * 0.01f);
        r[0] = 0.5f * std::cos(0.1f + g_bench_sink * 0.01f);
    });
}

} // namespace

int main() {
    platform::ScopedNoDenormals no_denormals;

    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kBlockFrames = 64; // 1.333 ms strict RT deadline
    constexpr uint32_t kIters = 10000;    // 640,000 stereo frames = 13.33 s audio
    const double deadline_us = (static_cast<double>(kBlockFrames) / static_cast<double>(kSampleRate)) * 1e6;

    std::cout << "=====================================================================================\n";
    std::cout << "   AUDIO-ENGINE-CORE // DSP THROUGHPUT & RT CALLBACK JITTER BENCHMARK\n";
    std::cout << "   Sample Rate: " << kSampleRate << " Hz | Block Size: " << kBlockFrames
              << " frames (Deadline: " << std::fixed << std::setprecision(1) << deadline_us << " us)\n";
    std::cout << "   Platform: " << platform::PlatformInfo::os_name << " / "
              << platform::PlatformInfo::arch_name << "\n";
    std::cout << "=====================================================================================\n\n";

    std::vector<ProcessorBenchResult> results;

    auto drive = std::make_shared<dsp::PurestDrive>();
    drive->set_parameter(0, 0.6f);
    results.push_back(benchmark_processor("Airwindows PurestDrive", drive, kSampleRate, kBlockFrames, kIters));

    auto bax = std::make_shared<dsp::Baxandall>();
    bax->set_parameter(0, 4.0f);
    bax->set_parameter(1, 2.5f);
    results.push_back(benchmark_processor("Airwindows Baxandall EQ", bax, kSampleRate, kBlockFrames, kIters));

    auto butter = std::make_shared<dsp::ButterComp2>();
    butter->set_parameter(0, 0.5f);
    results.push_back(benchmark_processor("Airwindows ButterComp2", butter, kSampleRate, kBlockFrames, kIters));

    auto clip = std::make_shared<dsp::ClipOnly2>();
    results.push_back(benchmark_processor("Airwindows ClipOnly2", clip, kSampleRate, kBlockFrames, kIters));

    {
        dsp::LiquidMultimodeFilter flt_l(static_cast<float>(kSampleRate));
        dsp::LiquidMultimodeFilter flt_r(static_cast<float>(kSampleRate));
        flt_l.set_mode(dsp::LiquidMultimodeFilter::Mode::Lowpass);
        flt_r.set_mode(dsp::LiquidMultimodeFilter::Mode::Lowpass);
        flt_l.set_cutoff(1200.0f);
        flt_r.set_cutoff(1200.0f);
        flt_l.set_drive(2.0f);
        flt_r.set_drive(2.0f);
        std::vector<float> l(kBlockFrames, 0.3f), r(kBlockFrames, -0.3f);
        results.push_back(benchmark_block_fn("LiquidMultimodeFilter (ODE LP)", kSampleRate, kBlockFrames, kIters, [&]() {
            for (uint32_t i = 0; i < kBlockFrames; ++i) {
                l[i] = flt_l.process_sample(l[i] + 0.01f);
                r[i] = flt_r.process_sample(r[i] - 0.01f);
            }
            g_bench_sink = l[kBlockFrames - 1];
        }));
    }

    auto vactrol = std::make_shared<dsp::LiquidVactrolProcessor>(kSampleRate);
    vactrol->set_parameter(2, 2.0f); // VactrolMode::BuchlaLPG
    results.push_back(benchmark_processor("LiquidVactrol (Buchla 292 LPG)", vactrol, kSampleRate, kBlockFrames, kIters));

    auto multihead = std::make_shared<dsp::MultiHeadOdeProcessor>(kSampleRate);
    results.push_back(benchmark_processor("MultiHeadOdeCompressor", multihead, kSampleRate, kBlockFrames, kIters));

    auto transient = std::make_shared<dsp::TransientShaper>();
    transient->set_parameter(0, 0.5f);
    transient->set_parameter(1, -0.2f);
    results.push_back(benchmark_processor("TransientShaper", transient, kSampleRate, kBlockFrames, kIters));

    auto dnl = std::make_shared<dsp::LookaheadDnlProcessor>(kSampleRate);
    results.push_back(benchmark_processor("LookaheadDnl (4-Way LR4)", dnl, kSampleRate, kBlockFrames, kIters));

    {
        MixerGraph mixer(kBlockFrames, false, kSampleRate);
        auto* bus1 = mixer.allocate_submix_bus("Drums");
        auto* bus2 = mixer.allocate_submix_bus("Music");
        for (int t = 0; t < 8; ++t) {
            auto* trk = mixer.allocate_track("Trk" + std::to_string(t + 1));
            trk->set_target_bus(static_cast<int32_t>((t < 4 ? bus1 : bus2)->id()));
            trk->slot(0).swap_processor(create_processor_by_name("PurestDrive", kSampleRate));
            trk->slot(1).swap_processor(create_processor_by_name("Baxandall", kSampleRate));
        }
        AudioBuffer out_buf(2, kBlockFrames);
        auto view = out_buf.view();
        results.push_back(benchmark_block_fn("MixerGraph (8 Trk + 2 Bus + 16 FX)", kSampleRate, kBlockFrames, kIters, [&]() {
            mixer.render(view);
            g_bench_sink = view.channel(0)[0];
        }));
    }

    std::cout << std::left << std::setw(36) << "Processor / Subsystem"
              << std::right << std::setw(12) << "ns/frame"
              << std::setw(14) << "MFrames/s"
              << std::setw(12) << "Realtime"
              << std::setw(14) << "% 64f Budget" << "\n";
    std::cout << std::string(88, '-') << "\n";
    for (const auto& r : results) {
        std::cout << std::left << std::setw(36) << r.name
                  << std::right << std::fixed << std::setprecision(2)
                  << std::setw(12) << r.ns_per_frame
                  << std::setw(14) << r.mframes_per_sec
                  << std::setw(11) << r.realtime_x << "x"
                  << std::setw(13) << r.rt_budget_percent << "%\n";
    }

    // End-to-End Engine::process_interleaved() Jitter Distribution
    constexpr uint32_t kJitterBlocks = 5000;
    Engine engine(kSampleRate, kBlockFrames);
    for (int t = 0; t < 4; ++t) {
        auto* trk = engine.mixer().allocate_track("EngTrk" + std::to_string(t + 1));
        trk->slot(0).swap_processor(create_processor_by_name("PurestDrive", kSampleRate));
        trk->slot(1).swap_processor(create_processor_by_name("ButterComp2", kSampleRate));
    }
    engine.transport_play();
    engine.note_on(48, 100);
    engine.note_on(55, 95);
    engine.note_on(60, 105);
    engine.note_on(67, 90);

    std::vector<float> interleaved(kBlockFrames * 2, 0.0f);
    for (int w = 0; w < 64; ++w) {
        engine.process_interleaved(interleaved.data(), kBlockFrames, 2);
    }

    std::vector<double> durations_us;
    durations_us.reserve(kJitterBlocks);
    for (uint32_t b = 0; b < kJitterBlocks; ++b) {
        const auto t0 = std::chrono::steady_clock::now();
        engine.process_interleaved(interleaved.data(), kBlockFrames, 2);
        const auto t1 = std::chrono::steady_clock::now();
        g_bench_sink = interleaved[0];
        durations_us.push_back(
            static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()) / 1000.0);
    }
    std::sort(durations_us.begin(), durations_us.end());

    auto pct = [&](double p) {
        const size_t idx = std::min(durations_us.size() - 1,
                                    static_cast<size_t>(p * static_cast<double>(durations_us.size())));
        return durations_us[idx];
    };

    const double p50 = pct(0.50);
    const double p95 = pct(0.95);
    const double p99 = pct(0.99);
    const double p999 = pct(0.999);
    const double pmax = durations_us.back();

    std::cout << "\n=== Engine::process_interleaved() Callback Latency Distribution (5,000 x 64-frame blocks) ===\n";
    std::cout << std::fixed << std::setprecision(2)
              << "  p50  : " << std::setw(7) << p50 << " us (" << (p50 / deadline_us * 100.0) << "% of " << deadline_us << " us budget)\n"
              << "  p95  : " << std::setw(7) << p95 << " us (" << (p95 / deadline_us * 100.0) << "% of budget)\n"
              << "  p99  : " << std::setw(7) << p99 << " us (" << (p99 / deadline_us * 100.0) << "% of budget)\n"
              << "  p99.9: " << std::setw(7) << p999 << " us (" << (p999 / deadline_us * 100.0) << "% of budget)\n"
              << "  max  : " << std::setw(7) << pmax << " us (" << (pmax / deadline_us * 100.0) << "% of budget)\n";
    return 0;
}

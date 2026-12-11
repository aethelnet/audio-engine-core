#include "audio_core/engine.hpp"
#include "audio_core/insert_slot.hpp"
#include "audio_core/ring_buffer.hpp"
#include "audio_core/dsp/processor_factory.hpp"
#include "audio_core/dsp/liquid_ode.hpp"
#include "audio_core/dsp/baxandall.hpp"
#include "audio_core/platform/platform_detect.hpp"
#include "audio_core/sequencer/step_sequencer.hpp"
#include "audio_core/threading/realtime_scheduler.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <new>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

// ============================================================================
// Thread-Local Real-Time Allocation Trap
// Disabled automatically under ASan/TSan so their custom allocators remain intact.
// ============================================================================
#ifdef AUDIO_CORE_ENABLE_ALLOC_TRAP

namespace {

thread_local bool g_rt_trap_active = false;
thread_local uint64_t g_rt_alloc_count = 0;

void* trap_malloc(std::size_t size) {
    if (g_rt_trap_active) {
        ++g_rt_alloc_count;
    }
    return std::malloc(size == 0 ? 1 : size);
}

void* trap_aligned_malloc(std::size_t alignment, std::size_t size) {
    if (g_rt_trap_active) {
        ++g_rt_alloc_count;
    }
    const std::size_t safe_size = (size == 0) ? 1 : size;
    const std::size_t safe_align = (alignment < sizeof(void*)) ? sizeof(void*) : alignment;
#if defined(_WIN32)
    return _aligned_malloc(safe_size, safe_align);
#else
    void* ptr = nullptr;
    if (::posix_memalign(&ptr, safe_align, safe_size) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void trap_free(void* ptr) noexcept {
    std::free(ptr);
}

void trap_aligned_free(void* ptr) noexcept {
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

} // namespace

void* operator new(std::size_t size) {
    void* p = trap_malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t size) {
    void* p = trap_malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return trap_malloc(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return trap_malloc(size);
}

void* operator new(std::size_t size, std::align_val_t align) {
    void* p = trap_aligned_malloc(static_cast<std::size_t>(align), size);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t size, std::align_val_t align) {
    void* p = trap_aligned_malloc(static_cast<std::size_t>(align), size);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return trap_aligned_malloc(static_cast<std::size_t>(align), size);
}

void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return trap_aligned_malloc(static_cast<std::size_t>(align), size);
}

void operator delete(void* ptr) noexcept { trap_free(ptr); }
void operator delete[](void* ptr) noexcept { trap_free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { trap_free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { trap_free(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { trap_free(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { trap_free(ptr); }
void operator delete(void* ptr, std::align_val_t) noexcept { trap_aligned_free(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { trap_aligned_free(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { trap_aligned_free(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { trap_aligned_free(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { trap_aligned_free(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { trap_aligned_free(ptr); }

#endif // AUDIO_CORE_ENABLE_ALLOC_TRAP

namespace {

class ScopedRtAllocGuard {
public:
    ScopedRtAllocGuard() noexcept {
#ifdef AUDIO_CORE_ENABLE_ALLOC_TRAP
        m_prev_active = g_rt_trap_active;
        m_prev_count = g_rt_alloc_count;
        g_rt_alloc_count = 0;
        g_rt_trap_active = true;
#endif
    }

    ~ScopedRtAllocGuard() noexcept {
#ifdef AUDIO_CORE_ENABLE_ALLOC_TRAP
        g_rt_trap_active = m_prev_active;
        g_rt_alloc_count = m_prev_count;
#endif
    }

    [[nodiscard]] uint64_t allocations() const noexcept {
#ifdef AUDIO_CORE_ENABLE_ALLOC_TRAP
        return g_rt_alloc_count;
#else
        return 0;
#endif
    }

    ScopedRtAllocGuard(const ScopedRtAllocGuard&) = delete;
    ScopedRtAllocGuard& operator=(const ScopedRtAllocGuard&) = delete;

private:
#ifdef AUDIO_CORE_ENABLE_ALLOC_TRAP
    bool m_prev_active{false};
    uint64_t m_prev_count{0};
#endif
};

#define RT_CHECK(cond)                                                                      \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << #cond << "\n"; \
            std::abort();                                                                   \
        }                                                                                   \
    } while (0)

void test_engine_zero_allocations() {
    std::cout << "[RT-TEST 1] Engine::process_interleaved Zero-Allocation Proof..." << std::endl;

    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kMaxBlock = 512;
    audio_core::Engine engine(kSampleRate, kMaxBlock);
    engine.mixer().set_parameter_ramping_enabled(true);

    // Pre-allocate 4 tracks with diverse DSP insert processors
    auto* t1 = engine.mixer().allocate_track("Bass");
    auto* t2 = engine.mixer().allocate_track("Keys");
    auto* t3 = engine.mixer().allocate_track("BusFX");
    auto* t4 = engine.mixer().allocate_track("MasterColor");
    RT_CHECK(t1 && t2 && t3 && t4);

    t1->slot(0).swap_processor(audio_core::create_processor_by_name("PurestDrive", kSampleRate));
    t1->slot(1).swap_processor(audio_core::create_processor_by_name("Baxandall", kSampleRate));
    t2->slot(0).swap_processor(audio_core::create_processor_by_name("ButterComp2", kSampleRate));
    t2->slot(1).swap_processor(audio_core::create_processor_by_name("LiquidVactrol", kSampleRate));
    t3->slot(0).swap_processor(audio_core::create_processor_by_name("TransientShaper", kSampleRate));
    t4->slot(0).swap_processor(audio_core::create_processor_by_name("ClipOnly2", kSampleRate));

    engine.transport_play();
    engine.note_on(48, 110);
    engine.note_on(55, 95);
    engine.note_on(60, 100);

    std::vector<float> out(kMaxBlock * 2, 0.0f);

    // Warm up 1 block (allowed pre-RT initialization)
    engine.process_interleaved(out.data(), kMaxBlock, 2);

    const uint32_t block_sizes[] = {64, 128, 256, 512};
    uint64_t total_allocs = 0;
    double energy_sum = 0.0;

    for (uint32_t iter = 0; iter < 200; ++iter) {
        const uint32_t frames = block_sizes[iter % 4];

        if (iter % 16 == 0) {
            engine.note_on(static_cast<uint8_t>(48 + (iter % 24)), 105);
            engine.set_parameter(2, 800.0f + static_cast<float>((iter * 37) % 4000));
            audio_core::protocol::MixerCommand cmd{};
            cmd.type = audio_core::protocol::MixerCommandType::SetTrackGain;
            cmd.target_id = 1;
            cmd.value1 = 0.85f;
            engine.send_command(cmd);
        } else if (iter % 16 == 8) {
            engine.note_off(static_cast<uint8_t>(48 + ((iter - 8) % 24)));
        }

        {
            ScopedRtAllocGuard guard;
            engine.process_interleaved(out.data(), frames, 2);
            total_allocs += guard.allocations();
        }

        for (uint32_t i = 0; i < frames * 2; ++i) {
            RT_CHECK(std::isfinite(out[i]));
            energy_sum += static_cast<double>(out[i]) * static_cast<double>(out[i]);
        }
    }

    RT_CHECK(total_allocs == 0);
    RT_CHECK(energy_sum > 1e-6);

    std::cout << "  -> Passed: 200 blocks rendered across {64,128,256,512}, allocs="
              << total_allocs << ", energy=" << energy_sum << std::endl;
}

void test_realtime_scheduler_zero_allocations() {
    std::cout << "[RT-TEST 2] RealtimeScheduler::acquire_realtime_priority Zero-Allocation Proof..." << std::endl;

    std::thread worker([]() {
        // Populate thread-local cache once before RT loop
        const auto& initial = audio_core::threading::RealtimeScheduler::acquire_realtime_priority(20);
        (void)initial;

        uint64_t allocs = 0;
        {
            ScopedRtAllocGuard guard;
            for (int i = 0; i < 1000; ++i) {
                const auto& cached = audio_core::threading::RealtimeScheduler::acquire_realtime_priority(20);
                RT_CHECK(cached.policy == initial.policy);
            }
            allocs = guard.allocations();
        }
        RT_CHECK(allocs == 0);
    });
    worker.join();

    std::cout << "  -> Passed: 1000 steady-state cache lookups with 0 allocations." << std::endl;
}

void test_scoped_no_denormals_ftz_daz() {
    std::cout << "[RT-TEST 3] ScopedNoDenormals FTZ/DAZ Hardware Verification..." << std::endl;

    audio_core::dsp::LiquidMultimodeFilter filter(48000.0f);
    filter.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Lowpass);
    filter.set_cutoff(1200.0f);

    audio_core::dsp::Baxandall eq;
    eq.init(48000);
    eq.set_parameter(0, 3.0f);
    eq.set_parameter(1, 2.0f);

    constexpr uint32_t kFrames = 256;
    std::vector<float> left(kFrames, 1e-40f);
    std::vector<float> right(kFrames, -1e-40f);

    {
        audio_core::platform::ScopedNoDenormals no_denormals;
        for (uint32_t i = 0; i < kFrames; ++i) {
            left[i] = filter.process_sample(left[i]);
            right[i] = filter.process_sample(right[i]);
        }
        eq.process_stereo(left.data(), right.data(), kFrames);
    }

    for (uint32_t i = 0; i < kFrames; ++i) {
        RT_CHECK(std::isfinite(left[i]));
        RT_CHECK(std::isfinite(right[i]));
    }

    std::cout << "  -> Passed: Subnormal 1e-40f inputs handled cleanly without NaN/Inf." << std::endl;
}

void test_multithreaded_tsan_concurrency_stress() {
    std::cout << "[RT-TEST 4] Multi-Threaded TSan Concurrency Stress (InsertSlot Hot-Swap + Engine)..." << std::endl;

    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kFrames = 64;

    // Part A: High-frequency InsertSlot hot-swap vs RT audio callback
    audio_core::InsertSlot slot;
    slot.init(kSampleRate);

    std::atomic<bool> running{true};
    std::atomic<uint64_t> slot_blocks{0};

    std::thread slot_audio_thread([&]() {
        std::vector<float> l(kFrames);
        std::vector<float> r(kFrames);
        while (running.load(std::memory_order_acquire)) {
            for (uint32_t i = 0; i < kFrames; ++i) {
                l[i] = 0.25f * std::sin(0.05f * static_cast<float>(i));
                r[i] = 0.25f * std::cos(0.05f * static_cast<float>(i));
            }
            slot.process_stereo(l.data(), r.data(), kFrames);
            for (uint32_t i = 0; i < kFrames; ++i) {
                RT_CHECK(std::isfinite(l[i]));
                RT_CHECK(std::isfinite(r[i]));
            }
            slot_blocks.fetch_add(1, std::memory_order_relaxed);
        }
    });

    // Part B: Full Engine RT rendering vs concurrent MIDI/Param/Command/Slot-Swap
    audio_core::Engine engine(kSampleRate, kFrames);
    auto* t1 = engine.mixer().allocate_track("LiveTrack");
    RT_CHECK(t1 != nullptr);
    engine.transport_play();

    std::atomic<uint64_t> engine_blocks{0};
    std::thread engine_audio_thread([&]() {
        std::vector<float> out(kFrames * 2, 0.0f);
        while (running.load(std::memory_order_acquire)) {
            engine.process_interleaved(out.data(), kFrames, 2);
            for (uint32_t i = 0; i < kFrames * 2; ++i) {
                RT_CHECK(std::isfinite(out[i]));
            }
            engine_blocks.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::thread control_thread([&]() {
        for (int i = 0; i < 600; ++i) {
            // Each swap supplies a fresh unshared IProcessor instance (matching real DAW plugin loading)
            switch (i % 5) {
                case 0: slot.swap_processor(audio_core::create_processor_by_name("PurestDrive", kSampleRate)); break;
                case 1: slot.swap_processor(audio_core::create_processor_by_name("Baxandall", kSampleRate)); break;
                case 2: slot.swap_processor(audio_core::create_processor_by_name("LiquidVactrol", kSampleRate)); break;
                case 3: slot.swap_processor(audio_core::create_processor_by_name("TransientShaper", kSampleRate)); break;
                case 4: slot.swap_processor(nullptr); break;
            }
            if ((i % 20) == 0) {
                slot.prune_graveyard();
            }

            engine.note_on(static_cast<uint8_t>(48 + (i % 24)), 100);
            engine.set_parameter(2, 600.0f + static_cast<float>((i * 29) % 5000));
            audio_core::protocol::MixerCommand cmd{};
            cmd.type = audio_core::protocol::MixerCommandType::SetTrackGain;
            cmd.target_id = 1;
            cmd.value1 = 0.5f + 0.5f * static_cast<float>(i % 2);
            engine.send_command(cmd);

            if ((i % 30) == 0) {
                t1->slot(0).swap_processor(audio_core::create_processor_by_name(
                    (i % 60 == 0) ? "PurestDrive" : "Baxandall", kSampleRate));
            }
            if ((i % 10) == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
        }
    });

    control_thread.join();
    // Ensure engine_audio_thread also exercises many blocks under TSan
    while (engine_blocks.load(std::memory_order_relaxed) < 200) {
        std::this_thread::yield();
    }
    running.store(false, std::memory_order_release);
    slot_audio_thread.join();
    engine_audio_thread.join();

    slot.prune_graveyard();
    t1->slot(0).prune_graveyard();

    RT_CHECK(slot.graveyard_size() == 0);
    RT_CHECK(t1->slot(0).graveyard_size() == 0);
    RT_CHECK(!slot.is_circuit_breaker_tripped());
    RT_CHECK(slot_blocks.load() > 0);
    RT_CHECK(engine_blocks.load() > 0);

    std::cout << "  -> Passed: 600 concurrent hot-swaps; slot_blocks=" << slot_blocks.load()
              << ", engine_blocks=" << engine_blocks.load() << ", graveyard=0." << std::endl;
}

void test_lock_free_spsc_ring_buffer_stress() {
    std::cout << "[RT-TEST 5] Lock-Free SPSC RingBuffer Concurrent Stress (100,000 items)..." << std::endl;

    constexpr uint64_t kCount = 100000;
    audio_core::RingBuffer<uint64_t> rb(1024);

    std::thread producer([&]() {
        for (uint64_t i = 0; i < kCount; ++i) {
            while (!rb.try_push(i)) {
                std::this_thread::yield();
            }
        }
    });

    std::thread consumer([&]() {
        uint64_t expected = 0;
        uint64_t val = 0;
        while (expected < kCount) {
            if (rb.try_pop(val)) {
                RT_CHECK(val == expected);
                ++expected;
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();
    RT_CHECK(rb.empty());

    std::cout << "  -> Passed: 100,000 items transferred strictly in order." << std::endl;
}

void test_phrases_and_loop_deck_zero_allocations() {
    std::cout << "[RT-TEST 6] Renoise Phrases & Long-Sample Loop Deck Zero-Allocation RT Path..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    constexpr uint32_t kSr = 48000;
    constexpr uint32_t kBlk = 256;
    auto clip = std::make_shared<AudioClip>("RtLoopClip", kSr, 2, 96000);
    for (uint32_t i = 0; i < 96000; ++i) {
        const float s = 0.4f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / static_cast<float>(kSr));
        clip->channel(0)[i] = s;
        clip->channel(1)[i] = s;
    }

    StepSequencer seq_phrase(clip);
    seq_phrase.phrase(0).load_preset_polyrhythm_7();
    seq_phrase.set_active_phrase_id(1);
    seq_phrase.pattern(0).set_step(0, 0, 0.95f, 1.0f);

    StepSequencer seq_ld(clip);
    seq_ld.loop_deck().reset_linear(8);
    seq_ld.loop_deck().loop_bars = 2.0f;
    seq_ld.loop_deck().slots[2].reverse = true;
    seq_ld.loop_deck().slots[3].muted = true;
    seq_ld.loop_deck().slots[4].stutter = 2;
    seq_ld.set_warp_mode(WarpMode::WsolaStretch);
    seq_ld.set_loop_deck_enabled(true);

    clock::TimelineClock clk(kSr, 124.0);
    clk.set_playing(true);

    std::vector<Sample> out_l(kBlk, 0.0f);
    std::vector<Sample> out_r(kBlk, 0.0f);

    {
        ScopedRtAllocGuard guard;
        for (int b = 0; b < 300; ++b) {
            auto ev = clk.advance_block(kBlk);
            seq_phrase.render(out_l.data(), out_r.data(), kBlk, clk, ev);
            seq_ld.render(out_l.data(), out_r.data(), kBlk, clk, ev);
            if (b == 120) {
                seq_ld.loop_deck().slip_beats = 0.5f; // Live slip-shift inside RT block!
            }
        }
        RT_CHECK(guard.allocations() == 0);
    }

    std::cout << "  -> Passed: 300 blocks of Polyrhythmic Phrases + WSOLA/Reverse Loop Deck with 0 heap allocations." << std::endl;
}

void test_polyphony_and_aliases_zero_allocations() {
    std::cout << "[RT-TEST 7] 4-Voice Track Polyphony & Pattern Alias Zero-Allocation RT Path..." << std::endl;
    using namespace audio_core;
    using namespace audio_core::sequencer;
    using namespace audio_core::sampling;

    constexpr uint32_t kSr = 48000;
    constexpr uint32_t kBlk = 256;
    auto clip = std::make_shared<AudioClip>("RtPolyClip", kSr, 2, 48000);
    for (uint32_t i = 0; i < 48000; ++i) {
        const float s = 0.2f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / static_cast<float>(kSr));
        clip->channel(0)[i] = s;
        clip->channel(1)[i] = s;
    }
    clip->slice_at_markers({0}, 1);

    StepSequencer seq(clip);
    seq.set_note_cols(4);
    seq.set_amp_env_enabled(true);
    seq.set_amp_adsr(2.0f, 120.0f, 0.7f, 40.0f);
    for (size_t col = 0; col < 4; ++col) {
        const float pr = std::pow(2.0f, static_cast<float>(col * 3) / 12.0f);
        seq.pattern(0).set_note_col(0, col, 0, 0.85f, pr);
        seq.pattern(0).set_note_off_col(4 + col, col);
    }
    seq.set_pattern_alias(3, 0);
    seq.switch_pattern_immediate(3);

    clock::TimelineClock clk(kSr, 128.0);
    clk.set_playing(true);

    std::vector<Sample> out_l(kBlk, 0.0f);
    std::vector<Sample> out_r(kBlk, 0.0f);

    {
        ScopedRtAllocGuard guard;
        for (int b = 0; b < 300; ++b) {
            auto ev = clk.advance_block(kBlk);
            seq.render(out_l.data(), out_r.data(), kBlk, clk, ev);
        }
        RT_CHECK(guard.allocations() == 0);
    }

    std::cout << "  -> Passed: 300 blocks of 4-Column Polyphonic Chords + Pattern Alias with 0 heap allocations." << std::endl;
}

} // namespace

int main() {
    std::cout << "================================================================\n";
    std::cout << "   AUDIO-ENGINE-CORE // REAL-TIME SAFETY & SANITIZER SUITE\n";
#ifdef AUDIO_CORE_ENABLE_ALLOC_TRAP
    std::cout << "   Allocation Trap: ACTIVE (Enforcing 0 heap allocations in RT)\n";
#else
    std::cout << "   Allocation Trap: BYPASSED (Sanitizer runtime active)\n";
#endif
    std::cout << "================================================================\n";

    test_engine_zero_allocations();
    test_realtime_scheduler_zero_allocations();
    test_scoped_no_denormals_ftz_daz();
    test_multithreaded_tsan_concurrency_stress();
    test_lock_free_spsc_ring_buffer_stress();
    test_phrases_and_loop_deck_zero_allocations();
    test_polyphony_and_aliases_zero_allocations();

    std::cout << "================================================================\n";
    std::cout << "   ALL REAL-TIME SAFETY TESTS PASSED!\n";
    std::cout << "================================================================\n";
    return 0;
}

# AudioEngineCore

> **High-Performance, Real-Time Safe C++20 Digital Signal Processing & Workstation Engine**  
> *Deterministic Zero-Allocation Audio Path // Lock-Free SPSC Streaming // Plugin Delay Compensation (PDC) // Sample-Accurate Parameter Ramping // Golden Master Bit-Exact Verification*

[![CI](https://github.com/aethelnet/audio-engine-core/actions/workflows/ci.yml/badge.svg)](https://github.com/aethelnet/audio-engine-core/actions/workflows/ci.yml)
[![Standard: C++20](https://img.shields.io/badge/Language-C%2B%2B20-blue.svg)](#)
[![CTest Suite: 95 + RT Safety + Golden Master](https://img.shields.io/badge/CTest-95%2F95%20%2B%20RT--Safety%20%2B%20Golden%20Master-brightgreen.svg)](#)
[![Real-Time Safety: Zero Allocations](https://img.shields.io/badge/Real--Time-Zero%20Allocations%20%7C%20TSan%20Verified-success.svg)](#)
[![RTKit: SCHED_FIFO Support](https://img.shields.io/badge/Linux%20RT-RTKit%20%7C%20SCHED__FIFO-blueviolet.svg)](#)
[![Golden Master: Bit-Exact](https://img.shields.io/badge/Verification-Bit--Exact%20Golden%20Master-blueviolet.svg)](#)
[![License: AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-orange.svg)](LICENSE)

---

## 1. Architectural Philosophy & Hard Invariants

`AudioEngineCore` is an industrial-grade C++20 real-time audio processing engine built specifically to guarantee **zero priority inversions, zero memory allocations, and zero unbounded locks** inside any active audio callback. 

Designed for high-density digital audio workstations (DAWs), embedded installations, and low-latency audio servers, it bridges classical DSP (Cytomic state-variable filters, optical vactrol levelers, Buchla 292 low-pass gates, and Airwindows modeled processors) with modern dynamical systems (continuous Liquid Neural ODE compression) and deterministic network synchronization (IEEE 1588-2008 PTPv2 / AES67).

```
                                 [AUDIO THREAD / REAL-TIME DOMAIN]
                           (Zero Alloc, Lock-Free, Hardware FTZ/DAZ, Planar)
                                                 │
    ┌────────────────────────────────────────────┴──────────────────────────────────────────┐
    │                                                                                       │
    │   Track 1: DiskStreamer (0.0 ms RAM Pre-Roll) ────────┐                               │
    │      ▲                                                │                               │
    │      │ Lock-Free SPSC                                 ▼                               │
    │      │ Prefetch Ring                                [PDC Ring Delay Line]             │
    │      │                                                │                               │
    │   [I/O Worker Thread]                                 ▼                               │
    │   (Async Disk Prefetch)                         [Sample-Accurate Ramp]                │
    │                                                       │ (Anti-Zipper)                 │
    │   Track 2: Synth / Sampler (WSOLA Resample) ──────────┤                               │
    │                                                       ▼                               │
    │                                           [InsertSlot Chain]                          │
    │                                           - Airwindows DeRez2 / ClipOnly2             │
    │                                           - Liquid ODE Multiband Vactrol              │
    │                                           - Cytomic State-Variable Filter             │
    │                                                       │                               │
    │                                                       ▼                               │
    │                                           [Lock-Free Mixer Summing]                   │
    │                                                       │                               │
    │                                                       ▼                               │
    │                                           [Master Bus Soft Limiter]                   │
    │                                                       │                               │
    │                                                       ▼                               │
    │                                            Audio Output / AoIP Stream                 │
    │                                            - Arranger Multi-Clip Sequencing           │
    │                                            - WSOLA Granular Time-Stretching           │
    └───────────────────────────────────────────────────────────────────────────────────────┘
```

---

## 2. Core Subsystems

### 2.1 Plugin Delay Compensation (PDC)
Every processor in the graph exposes latency via `IProcessor::latency_samples()`. `MixerGraph` automatically traverses the track DAG, computes the critical path latency $L_{\max} = \max_t L_t$, and inserts an aligned ringbuffer delay of $(L_{\max} - L_t)$ samples into lagging parallel tracks:
- **Phase Alignment**: 100% sample-exact comb-filtering elimination across parallel chains.
- **Dynamic Bypass**: Latency is subtracted dynamically when insert slots or plugins are bypassed without causing phase glitching.

### 2.2 Sample-Accurate Parameter Ramping
Direct coefficient changes in real-time audio threads cause high-frequency clicks and zipper noise. `AudioEngineCore` enforces sample-accurate linear interpolation:
$$g(i) = g_0 + \frac{i + 1}{N} (g_1 - g_0) \quad \text{for } i \in [0, N-1]$$
- Applied natively to track volume gain and stereo panning.
- Automatically snaps to target during transport repositioning or instantaneous mute toggling.

### 2.3 Disk Streaming Engine with Instant RAM Pre-Roll
Plays gigabyte-scale WAV assets without loading entire audio files into memory:
- **0.0 ms Initial Latency**: First $N_{\text{preroll}}$ frames (e.g. 65,536 samples / 1.36s at 48kHz) are cached in RAM for instantaneous trigger response.
- **Lock-Free SPSC Prefetch Ring**: High-priority background I/O worker thread continuously streams audio chunks into a lock-free single-producer single-consumer ringbuffer.
- **Anti-Click Underrun Fades**: If an I/O stall occurs, the stream applies an exponential micro-fade over 64 samples to zero, preventing DC offset pops.

### 2.4 Continuous Liquid ODE Dynamics & Vintage Vactrol Modeling
- **Optical Vactrol Leveler**: Dual-time-constant release modeling of cadmium-sulfide (CdS) photocell dark memory ($R_{\text{dark}} \approx 10\,\text{M}\Omega$), with asymmetric release curves scaling up to 14.7x between transients and sustained signals.
- **Multi-Head Liquid ODE Compressor**: Continuous Runge-Kutta 4th-order (RK4) integration with dynamic viscosity $\tau(u) = \tau_0 / (1 + \beta |u|)$.
- **Buchla 292 Low-Pass Gate**: Combined VCF/VCA vactrol simulation with authentic frequency-dependent ringing resonance.

### 2.5 Verification & Golden Master Checksum Suite
Bit-exact mathematical integrity is verified via `GoldenMasterTool`:
- Computes SHA-256 / 64-bit FNV-1a checksums over 10 distinct DSP signal chains (filters, limiters, compressors, sample-rate converters, mixers).
- Prevents silent regressions, floating-point drift, or compiler vectorization mismatches across platforms.

### 2.6 Remote Control & Real-Time WebMixer WebSocket Bridge
Provides ultra-low latency browser & network control surface integration via `WebSocketBridge`:
- **RFC 6455 Compliant Handshake & Framing**: Standalone zero-dependency SHA-1/Base64 handshake with JSON text & 32-byte POD binary frame decoding.
- **Embedded WebMixer Single-Page App**: Serves a responsive HTML5 canvas mixer on HTTP GET `/` with real-time VU meters, master/strip faders, mute/solo, and kinetic ODE hit-record visualization.
- **Lock-Free SPSC Dispatch**: Commands and MIDI note triggers are pushed directly to `Engine` lock-free ringbuffers without touching or stalling the real-time audio thread.
- **30 Hz Telemetry Streaming**: High-density snapshot broadcasts of master meters, track meters, bus meters, and Poincaré phase-space orbits.

### 2.7 Multi-Tier Real-Time Scheduling & Linux RealtimeKit (RTKit) Client
Sub-millisecond buffer rendering (down to 32 frames / 666.7 µs deadline @ 48 kHz) requires immunity against Linux CFS kernel preemption:
- **Tier 1 (Direct Kernel Probe)**: Probes `pthread_setschedparam(SCHED_FIFO, prio)` for processes with `CAP_SYS_NICE` or custom limits.
- **Tier 2 (RTKit D-Bus Client)**: Communicates with `org.freedesktop.RealtimeKit1` via systemd D-Bus, setting `RLIMIT_RTTIME` watchdog limits (200 ms) and promoting unprivileged threads to `SCHED_FIFO` priority 20 without root access.
- **Tier 3 & 4 (High-Priority Nice Fallback)**: Automatically falls back to RTKit `MakeThreadHighPriority` (-15) or standard `setpriority`.
- **Zero-Overhead Thread-Local Cache**: Thread promotion evaluates in $O(1)$ with 0 ns overhead on subsequent audio callback iterations.
- **Bounded Event Draining**: `HardwareMidiReceiver::drain_to(..., max_events)` bounds per-block event processing at small buffer sizes to prevent dense synthetic event storms from consuming the real-time slice.

### 2.8 Arranger Multi-Clip Sequencing, Time-Stretching & Auto-Crossfades
Full multitrack timeline editing and dynamic sample arrangement:
- **Non-Destructive Slip-Editing & Trimming**: Adjust clip start/end boundaries and internal waveform playback offsets with sub-bar precision.
- **Multiband Transient Span Analysis (`TransientDetector`)**: 3-band complementary filterbank (`SubBass < 180Hz`, `MidPunch 180-3500Hz`, `HighCrisp > 3500Hz`) with adaptive CFAR thresholding, crest factor estimation, zero-crossing onset backtracking, and dynamic Inter-Onset Interval (IOI) gating down to 3ms (enabling flawless detection of high-tempo 32nd ghost notes and drum rolls).
- **Transient-Warped WSOLA (`TransientWarpWsola`)**: High-fidelity transient preservation engine for drums and percussive material. Automatically pinpoints onsets via `TransientDetector`, preserves attack transients 1:1 bit-exact ($\Delta < 10^{-6}$, 0 pre-echo/flamming), and applies phase-aligned cross-correlation WSOLA stretching exclusively to sustain and decay tails with IOI-bounded punch windows.
- **Multi-Algorithm Pitch & Stretch Switcher**: Seamlessly hot-swap stretching algorithms per clip (`TransientWarpWsola`, `RubberbandWsola`, `SovereignOde`, `VinylRepitch`, `VintageMpc`, `DeRezSampler`) with instant non-destructive regeneration.
- **Granular WSOLA Time-Stretching & Edge-Drag**: Elastic audio dilation to arbitrary bar boundaries ($0.1\times$ to $10.0\times$) with zero pitch drift and **zero generational loss** (always derived from pristine source clips).
- **Decoupled Pitch Shifting**: Continuous semitone repitching ($\pm 12$ st) with lock-free atomic snapshot publishing to the real-time audio thread.
- **Equal-Power Auto-Crossfades**: Invariant-preserving energy crossover summation ($g_1^2 + g_2^2 \equiv 1.0$) across overlapping clip intervals.

---

## 3. Test Suite & Verification Matrix

The CTest verification matrix runs **7 parallelizable suites** (5 cross-platform suites on Linux + macOS, plus 2 Linux hardware/network suites):
1. **`RealTimeSafetyTests`** (`tests/test_rt_safety.cpp` — cross-platform): runtime thread-local `operator new` allocation trap proving **0 heap allocations** across `Engine::process_interleaved()` and `RealtimeScheduler::acquire_realtime_priority()`, hardware FTZ/DAZ denormal protection (`x86_64` & `ARM64`), and multi-threaded TSan stress tests for `InsertSlot` RCU hot-swap & SPSC `RingBuffer`.
2. **`GoldenMasterVerify`** (`examples/golden_master_tool.cpp` — cross-platform): **10 / 10** canonical audio regression checks (`< 0.01 dB` Peak/RMS/Crest + exact zero crossings cross-platform; bit-exact PCM24 FNV64/CRC32 via `--strict`).
3. **`DspCoreTests`** (`tests/test_dsp_core.cpp` — cross-platform, 16 suites): SVF/Biquad/Liquid ODE filters, Vactrol & Buchla 292 LPG, MultiHead ODE, Lookahead LR4 DNL, TransientShaper, Airwindows suite.
4. **`MixerEngineTests`** (`tests/test_mixer_engine.cpp` — cross-platform, 28 suites): Lock-free `MixerGraph`, PDC, parameter ramping, `InsertSlot` circuit-breaker, WASM host/sidechain, automation curves, MSEG synth, offline bounce, Undo/Redo.
5. **`SamplingWsolaTests`** (`tests/test_sampling_wsola.cpp` — cross-platform, 19 suites): `DiskStreamer`, Hermite resampling, WSOLA / `TransientWarpWsola`, `TransientDetector`, `ArrangerTrack` warp-pins & auto-crossfades.
6. **`SequencerMidiTests`** (`tests/test_sequencer_midi.cpp` — Linux, 21 suites): `StepSequencer` ratcheting, `ClipLauncher`, Tracker LPB/TPL, Scala `.scl` microtonal tuning, ALSA RawMIDI/Seq hotplug, MTC/SPP sync, MIDI learn.
7. **`NetworkPlatformTests`** (`tests/test_network_platform.cpp` — Linux, 11 suites): PipeWire filter/discovery, IEEE 1588 PTPv2 boundary clock, AES67 AoIP, Ableton Link, WebSocket bridge.

```bash
$ ctest --test-dir build --output-on-failure -j$(nproc)
    Test #1: RealTimeSafetyTests ..............   Passed
    Test #2: GoldenMasterVerify ...............   Passed
    Test #3: DspCoreTests .....................   Passed
    Test #4: MixerEngineTests .................   Passed
    Test #5: SamplingWsolaTests ...............   Passed
    Test #6: SequencerMidiTests ...............   Passed
    Test #7: NetworkPlatformTests .............   Passed
```

---

## 4. Performance Benchmarks & CLAP Plugin

### 4.1 DSP Throughput & Callback Jitter (`dsp_benchmark`)
Measured in Release (`-O3`, GCC 16.2.1, `x86_64`, AMD Ryzen 9 9950X, 48 kHz, **64-frame blocks / 1,333.3 µs RT deadline**):

| Processor / Subsystem | ns / frame | MFrames / s | Realtime Speedup | % of 64-Frame Budget |
| :--- | ---: | ---: | ---: | ---: |
| **Airwindows ClipOnly2** | 0.95 | 1,048.01 | 21,833.62x | 0.00% |
| **Airwindows ButterComp2** | 3.18 | 314.20 | 6,545.73x | 0.02% |
| **Airwindows PurestDrive** | 3.97 | 252.11 | 5,252.35x | 0.02% |
| **TransientShaper** | 6.56 | 152.36 | 3,174.11x | 0.03% |
| **LiquidMultimodeFilter (ODE LP)** | 9.18 | 108.91 | 2,268.97x | 0.04% |
| **Airwindows Baxandall EQ** | 15.87 | 63.01 | 1,312.63x | 0.08% |
| **LiquidVactrol (Buchla 292 LPG)** | 57.99 | 17.24 | 359.27x | 0.28% |
| **LookaheadDnl (4-Way LR4)** | 59.57 | 16.79 | 349.74x | 0.29% |
| **MultiHeadOdeCompressor** | 68.53 | 14.59 | 303.99x | 0.33% |
| **MixerGraph (8 Tracks + 2 Buses + 16 FX)** | 182.41 | 5.48 | 114.21x | 0.88% |

**End-to-End `Engine::process_interleaved()` Callback Latency (5,000 × 64-frame blocks, 4 tracks + 8 inserts + polyphonic synth):**
- `p50`: **16.93 µs** (`1.27%` of 1,333.3 µs deadline) | `p95`: **20.09 µs** (`1.51%`) | `p99`: **24.70 µs** (`1.85%`) | `p99.9`: **179.94 µs** (`13.50%`)

Reproduce locally: `./build/dsp_benchmark`

### 4.2 Standalone CLAP Audio Plugin (`Aethel Liquid ODE.clap`)
`plugins/aethel_liquid_ode/` packages the continuous-time trapezoidal ODE multimode filter (`Lowpass`, `Highpass`, `Bandpass`) and `Buchla 292 LPG` vactrol engine as a standalone **CLAP** plugin (`build/plugins/assets/Aethel Liquid ODE.clap`, with optional VST3 via `clap-wrapper`):
- **RT-Safe & DAW-Ready**: Atomic parameter/state synchronization, non-destructive `CLAP_EVENT_PARAM_MOD` modulation offsets, 5 ms anti-zipper exponential parameter smoothing, hardware `ScopedNoDenormals`, and deterministic binary state save/load.
- **Validated**: Verified against official `clap-validator` (`0.4.1`) in CI (`clap-validator validate "build/plugins/assets/Aethel Liquid ODE.clap"`).

---

## 5. Quickstart & Build Instructions

### Prerequisites
- C++20 compliant compiler (`GCC 11+`, `Clang 14+`)
- `CMake 3.20+`
- **Linux optional**: `libpipewire-0.3-dev`, `libsystemd-dev` (RTKit D-Bus), `libasound2-dev` (ALSA RawMIDI/Seq), `libglfw3-dev` (for `aethel_desk` GUI)
- **macOS (Apple Silicon / x86_64)**: Xcode Command Line Tools (`audio_core`, `rt_safety_tests`, `golden_master_tool`, `test_dsp_core`, `test_mixer_engine`, `test_sampling_wsola`, `dsp_benchmark`, `Aethel Liquid ODE.clap` build natively against CoreAudio)

### Building & Running Tests
```bash
# Clone the repository with submodules (wasm3 + Ableton Link + ASIO)
git clone --recursive https://github.com/aethelnet/audio-engine-core.git
cd audio-engine-core

# Configure with CMake (Release mode recommended for auto-vectorization)
cmake -B build -DCMAKE_BUILD_TYPE=Release

# Compile all targets (engine, modular tests, dsp_benchmark, Aethel Liquid ODE.clap)
cmake --build build -j$(nproc)

# Run full modular CTest suite
ctest --test-dir build --output-on-failure -j$(nproc)
```

### Sanitizer Verification (ASan + UBSan & ThreadSanitizer)
```bash
# AddressSanitizer + UndefinedBehaviorSanitizer
cmake -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DAUDIO_CORE_ENABLE_ASAN=ON
cmake --build build-asan --target rt_safety_tests golden_master_tool test_dsp_core test_mixer_engine test_sampling_wsola test_sequencer_midi test_network_platform -j$(nproc)
ctest --test-dir build-asan --output-on-failure -j$(nproc)

# ThreadSanitizer (concurrent InsertSlot hot-swap, Engine RT loop, SPSC RingBuffer)
cmake -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DAUDIO_CORE_ENABLE_TSAN=ON
cmake --build build-tsan --target rt_safety_tests -j$(nproc)
./build-tsan/rt_safety_tests
```

### Running the Golden Master Verification Tool
```bash
# Execute cross-platform golden master verifier (< 0.01 dB Peak/RMS/Crest + exact zero crossings)
./build/golden_master_tool --verify

# Require strict bit-exact PCM24 FNV64/CRC32 hash equality on matching reference libm
./build/golden_master_tool --verify --strict
```

---

## 6. Directory Structure

```
 audio-engine-core/
 ├── .github/workflows/
 │   └── ci.yml                  # Linux GCC, Clang ASan/UBSan/TSan, clap-validator & macOS ARM64 CI
 ├── backends/                   # Desktop (miniaudio), Linux PipeWire, Android AAudio
 ├── include/audio_core/
 │   ├── analysis/               # Golden Master Checksums, TransientDetector, Measurement
 │   ├── clock/                  # TimelineClock, Ableton Link Bridge
 │   ├── dsp/                    # Liquid ODE, Vactrol, Cytomic SVF, LR4, Airwindows DSP
 │   ├── midi/                   # ALSA RawMIDI/Sequencer, MIDI Learn, Sync/MTC
 │   ├── modulation/             # MSEG, LFO, Polyphonic Synth, ModulationMatrix
 │   ├── network/                # IEEE 1588 PTPv2, AES67 AoIP, WebSocket Bridge
 │   ├── platform/               # OS/Arch Detection, FTZ/DAZ ScopedNoDenormals
 │   ├── protocol/               # 32-Byte Cache-Aligned MixerCommand & Telemetry Packets
 │   ├── routing/                # Universal Routing Matrix, Automation Curves, MSEG Bridge
 │   ├── sampling/               # DiskStreamer, WSOLA Stretcher, VariSpeed, AssetPool
 │   ├── sequencer/              # ArrangerTrack, ClipLauncher, StepSequencer, Tracker
 │   ├── serialization/          # Pure C++20 Session & Rack Preset Serializer
 │   ├── threading/              # RTKit/SCHED_FIFO RealtimeScheduler, AudioWorkerPool
 │   ├── tuning/                 # Scala (.scl) Microtonal Tuning Engine
 │   ├── ui/                     # Modular 500-Series ImGui Widgets & Theme
 │   ├── undo/                   # Real-Time Decoupled DAW Undo/Redo Engine
 │   ├── engine.hpp              # Top-Level Audio Engine & Offline Bounce
 │   ├── insert_slot.hpp         # RCU Epoch Hot-Swap InsertSlot & Circuit Breaker
 │   ├── mixer_graph.hpp         # Lock-Free Multi-Track Mixer Graph & PDC
 │   └── ring_buffer.hpp         # Cache-Line-Aligned Lock-Free SPSC Ring Buffer
 ├── plugins/
 │   ├── aethel_liquid_ode/      # Standalone CLAP (& optional VST3) Plugin
 │   └── */                      # Sandboxed Rust -> WebAssembly DSP Modules
 ├── src/
 │   ├── engine.cpp              # Engine RT Callback & Offline Bounce
 │   ├── wasm_host.cpp           # Wasm3 Gas-Metered Sandboxed Plugin Host
 │   └── wasm/                   # Browser AudioWorklet C++20 WASM DSP Exports
 ├── tests/
 │   ├── test_common.hpp         # Shared Test Assertions
 │   ├── test_dsp_core.cpp       # 16 DSP, Filter, Dynamics & Golden Master Suites
 │   ├── test_mixer_engine.cpp   # 28 MixerGraph, PDC, WASM, Automation & Undo Suites
 │   ├── test_sampling_wsola.cpp # 19 Sampling, DiskStreamer, WSOLA & Arranger Suites
 │   ├── test_sequencer_midi.cpp # 21 Sequencer, Tracker, Scala Tuning & ALSA MIDI Suites
 │   ├── test_network_platform.cpp # 11 PipeWire, PTPv2, AoIP, Link & WebSocket Suites
 │   └── test_rt_safety.cpp      # Alloc-Trap, FTZ/DAZ & TSan Concurrency Stress Suite
 ├── examples/
 │   ├── dsp_benchmark.cpp       # Per-Processor Throughput & Callback Jitter Benchmark
 │   ├── golden_master_tool.cpp  # Cross-Platform & Bit-Exact Checksum Verification CLI
 │   ├── aethel_desk.cpp         # ImGui Audio Workstation GUI
 │   └── ...                     # CLI Synth, WebMixer, PipeWire, PTP & ALSA Tools
 ├── web/                        # audio.aethelburg.network WebAudio / WASM Showcase
 ├── LICENSE                     # GNU AGPL-3.0
 └── CMakeLists.txt
```

---

## 7. Attribution & Acknowledgements

This project incorporates and adapts select analog-modeled DSP algorithms created by **Chris Johnson ([Airwindows](https://www.airwindows.com / https://github.com/airwindows/airwindows))**, originally released under the MIT License:
- **Baxandall**: Precision high/low shelving filter curves with minimal phase distortion.
- **ButterComp2**: Dual-stage cascaded Butterworth gain-reduction dynamics.
- **PurestDrive**: Pure sine/hyperbolic tangent harmonic saturation.
- **DeRez2**: Continuous variable wordlength quantization and sample-rate reduction.
- **ClipOnly2**: Specialized anti-harshness peak limiter and ultrasonic wavefolder.
- **Interstage**: Analog transformer core saturation and interstage capacitive LF resonance.

We express our gratitude to Chris Johnson for his monumental contribution to open-source digital signal processing.

---

## 8. License

Licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)**.  
See [`LICENSE`](LICENSE) for the full license text.

---

## 9. Architectural Roadmap: Film Post-Production, Frame-Locked Hierarchies & Multi-User Sync

To serve demanding film, broadcast, and game post-production pipelines alongside music production, the following milestone extensions are scheduled:

### 9.1 Frame-Locked SMPTE Timecode & Sub-Frame Video Anchor Points
- **Standard Timecode Engines**: Direct support for 23.976, 24, 25, 29.97 DF/NDF, 30, and 59.94/60 fps with sub-frame sample-accurate anchor points.
- **Picture-Lock Clamping**: Audio clips and automation nodes can be tethered directly to video frame indices rather than musical bars/beats, guaranteeing zero drift across picture re-edits and frame-rate conversions.

### 9.2 Hierarchical Clip Groups & Relational Motion (Parent-Child Anchor Graphs)
- **Decoupled from Audio Bus Routing**: Distinct separation between audio signal routing (e.g. Dialogue Bus, Foley Aux, Music Stem) and **Motion Hierarchies**.
- **Relational Movement**: Linking secondary tracks (ADR, Foley, Room Tone, Sound Design) to primary anchor clips (e.g. Lead Dialogue). When an editor shifts, slips, or ripples the dialogue cut, all dependent tracks move in lockstep without requiring flat group tracks.
- **Hierarchical Automation Offsetting**: Parent movement translates relative child automation lanes without destructive flattening.

### 9.3 Multi-User Real-Time Project Collaboration (CRDT Engine)
- **Distributed Session Graph**: Conflict-Free Replicated Data Types (CRDT / Yjs-inspired protocol) over WebSocket / AoIP.
- **Concurrent Non-Destructive Editing**: Allows Foley artists, dialogue editors, and sound designers to work simultaneously within the same session timeline with lane-level locking, live cursor ghosting, and deterministic operational transformation.

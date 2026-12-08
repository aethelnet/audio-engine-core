#pragma once
// ============================================================================
// Aethel Engine — Sovereign WASM3 DSP Plugin SDK (Zero-Dependency Standalone ABI)
// ============================================================================
// Compile any plugin using scripts/build_wasm_plugins.sh (pure standalone .wasm,
// zero WASI/JS imports, runs bit-identically on Linux, macOS, Windows, Android,
// iOS & Web inside wasm3 or any WebAssembly runtime!).
//
// Host Planar Buffer Contract (src/wasm_host.cpp):
//   - Input buffer:  float[2048] -> [0..1023] = Left,  [1024..2047] = Right
//   - Output buffer: float[2048] -> [0..1023] = Left,  [1024..2047] = Right
//   - Parameters: normalized float [0.0f .. 1.0f]
// ============================================================================

#include <stdint.h>

#define AETHEL_EXPORT(name) __attribute__((export_name(name))) __attribute__((used))

static constexpr uint32_t kAethelMaxBlock = 1024;
static float g_in_buf[kAethelMaxBlock * 2];
static float g_out_buf[kAethelMaxBlock * 2];

static inline float aethel_clamp(float x, float lo, float hi) noexcept {
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

static inline float aethel_abs(float x) noexcept {
    return (x < 0.0f) ? -x : x;
}

// Fast Pade approximation for tanh(x): smooth, monotonic, zero libc calls!
static inline float aethel_tanh(float x) noexcept {
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

// Fast smooth sine approximation for phase in [0.0, 1.0)
static inline float aethel_sin01(float p) noexcept {
    p -= (float)(int)p;
    if (p < 0.0f) p += 1.0f;
    // Map [0, 1) -> [-1, 1) then parabolic sine + correction
    const float x = (p * 2.0f) - 1.0f; // [-1, 1)
    const float y = 4.0f * x * (1.0f - aethel_abs(x));
    return 0.225f * (y * aethel_abs(y) - y) + y;
}

static inline float aethel_cos01(float p) noexcept {
    return aethel_sin01(p + 0.25f);
}

// Fast PolyBLEP residual for anti-aliased oscillators (zero libc calls)
static inline float aethel_polyblep(float t, float dt) noexcept {
    if (dt <= 0.0f) return 0.0f;
    if (t < dt) {
        t /= dt;
        return (t + t) - (t * t) - 1.0f;
    }
    if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return (t * t) + (t + t) + 1.0f;
    }
    return 0.0f;
}

// Fast exponential decay approximation for smooth envelopes (x <= 0, zero libc)
static inline float aethel_exp_neg(float x) noexcept {
    if (x >= 0.0f) return 1.0f;
    if (x < -12.0f) return 0.0f;
    // 4-step squaring: (1 + x/16)^16
    float y = 1.0f + x * 0.0625f;
    if (y < 0.0f) y = 0.0f;
    y *= y; y *= y; y *= y; y *= y;
    return y;
}

// Lightweight deterministic xorshift32 PRNG for noise & Karplus-Strong exciters
static inline float aethel_rand_bipolar(uint32_t& state) noexcept {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return ((float)(state & 0xFFFFu) / 32767.5f) - 1.0f;
}

// ============================================================================
// Sovereign WASM3 Synth Instrument Optional Exports:
//   AETHEL_EXPORT("sov_note_on")       void sov_note_on(float freq_hz, float velocity);
//   AETHEL_EXPORT("sov_note_off")      void sov_note_off();
//   AETHEL_EXPORT("sov_all_notes_off") void sov_all_notes_off();
// Any plugin exporting "sov_note_on" is automatically detected as an Instrument!
// ============================================================================

extern "C" {

AETHEL_EXPORT("sov_get_input_buffer")
uint32_t sov_get_input_buffer() {
    return (uint32_t)(uintptr_t)g_in_buf;
}

AETHEL_EXPORT("sov_get_output_buffer")
uint32_t sov_get_output_buffer() {
    return (uint32_t)(uintptr_t)g_out_buf;
}

} // extern "C"

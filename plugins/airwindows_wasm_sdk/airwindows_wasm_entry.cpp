// ============================================================================
// Sovereign WASM3 Entry Bridge for Unmodified Airwindows MIT Plugins
// Included at the bottom of the single-TU staged build file where
// AW_PLUGIN_CLASS is defined as the concrete Airwindows class name.
// ============================================================================
#include "aethel_wasm_abi.h"

// Zero-libc freestanding runtime primitives (pure WebAssembly, zero WASI imports)
extern "C" {

static int g_aw_errno = 0;
int* __errno_location() { return &g_aw_errno; }
void __cxa_pure_virtual() {}

void* memset(void* dst, int c, size_t n) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    const uint8_t v = static_cast<uint8_t>(c);
    for (size_t i = 0; i < n; ++i) p[i] = v;
    return dst;
}

void* memcpy(void* dst, const void* src, size_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    if (d < s) {
        for (size_t i = 0; i < n; ++i) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; --i) d[i - 1] = s[i - 1];
    }
    return dst;
}

} // extern "C"

// Compile-time exact-sized static arena for the plugin instance (0 bytes on disk in .bss!)
static constexpr size_t kAwArenaSize = sizeof(AW_PLUGIN_CLASS) + 4096u;
alignas(16) static uint8_t g_aw_arena[kAwArenaSize];
static size_t g_aw_arena_pos = 0;

void* operator new(size_t sz) {
    const size_t aligned = (g_aw_arena_pos + 15u) & ~static_cast<size_t>(15u);
    if (aligned + sz > kAwArenaSize) return g_aw_arena;
    void* ptr = g_aw_arena + aligned;
    g_aw_arena_pos = aligned + sz;
    return ptr;
}

void* operator new[](size_t sz) { return operator new(sz); }
void operator delete(void*) noexcept {}
void operator delete[](void*) noexcept {}
void operator delete(void*, size_t) noexcept {}
void operator delete[](void*, size_t) noexcept {}

static AudioEffect* g_aw_effect = nullptr;
static char g_aw_name_buf[64];
static char g_aw_param_buf[64];
static constexpr int kAwMaxSavedParams = 64;

static inline void aw_trim_right(char* s) noexcept {
    size_t len = 0;
    while (s[len] != '\0' && len < 63u) ++len;
    while (len > 0u && (s[len - 1u] == ' ' || s[len - 1u] == '\t' || s[len - 1u] == '\r' || s[len - 1u] == '\n')) {
        s[--len] = '\0';
    }
}

static inline void aw_ensure_initialized() noexcept {
    if (g_aw_effect) return;
    memset(g_aw_arena, 0, sizeof(g_aw_arena));
    g_aw_arena_pos = 0;
    aw_wasm_detail::g_rng_state = 0x5A17C3E9u;
    g_aw_effect = createEffectInstance(nullptr);
}

extern "C" {

AETHEL_EXPORT("sov_init")
void sov_init(uint32_t sample_rate) {
    const float new_sr = (sample_rate > 8000u) ? static_cast<float>(sample_rate) : 48000.0f;
    float saved_params[kAwMaxSavedParams];
    int saved_count = 0;
    if (g_aw_effect) {
        saved_count = static_cast<int>(kNumParameters);
        if (saved_count > kAwMaxSavedParams) saved_count = kAwMaxSavedParams;
        for (int i = 0; i < saved_count; ++i) {
            saved_params[i] = g_aw_effect->getParameter(static_cast<VstInt32>(i));
        }
    }
    aw_wasm_detail::g_sample_rate = new_sr;
    memset(g_aw_arena, 0, sizeof(g_aw_arena));
    g_aw_arena_pos = 0;
    aw_wasm_detail::g_rng_state = 0x5A17C3E9u;
    g_aw_effect = createEffectInstance(nullptr);
    if (g_aw_effect && saved_count > 0) {
        for (int i = 0; i < saved_count; ++i) {
            g_aw_effect->setParameter(static_cast<VstInt32>(i), saved_params[i]);
        }
    }
}

AETHEL_EXPORT("sov_get_plugin_name")
uint32_t sov_get_plugin_name() {
    aw_ensure_initialized();
    memset(g_aw_name_buf, 0, sizeof(g_aw_name_buf));
    if (g_aw_effect) {
        g_aw_effect->getEffectName(g_aw_name_buf);
        g_aw_name_buf[63] = '\0';
        aw_trim_right(g_aw_name_buf);
    }
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_aw_name_buf));
}

AETHEL_EXPORT("sov_get_num_params")
uint32_t sov_get_num_params() {
    return static_cast<uint32_t>(kNumParameters);
}

AETHEL_EXPORT("sov_get_param_name")
uint32_t sov_get_param_name(uint32_t id) {
    aw_ensure_initialized();
    memset(g_aw_param_buf, 0, sizeof(g_aw_param_buf));
    if (g_aw_effect && id < static_cast<uint32_t>(kNumParameters)) {
        g_aw_effect->getParameterName(static_cast<VstInt32>(id), g_aw_param_buf);
        g_aw_param_buf[63] = '\0';
        aw_trim_right(g_aw_param_buf);
    }
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_aw_param_buf));
}

AETHEL_EXPORT("sov_set_param")
void sov_set_param(uint32_t id, float value) {
    aw_ensure_initialized();
    if (g_aw_effect && id < static_cast<uint32_t>(kNumParameters)) {
        g_aw_effect->setParameter(static_cast<VstInt32>(id), aethel_clamp(value, 0.0f, 1.0f));
    }
}

AETHEL_EXPORT("sov_get_param")
float sov_get_param(uint32_t id) {
    aw_ensure_initialized();
    if (g_aw_effect && id < static_cast<uint32_t>(kNumParameters)) {
        return aethel_clamp(g_aw_effect->getParameter(static_cast<VstInt32>(id)), 0.0f, 1.0f);
    }
    return 0.0f;
}

AETHEL_EXPORT("sov_process")
void sov_process(uint32_t num_frames) {
    aw_ensure_initialized();
    if (num_frames > kAethelMaxBlock) num_frames = kAethelMaxBlock;
    if (!g_aw_effect || num_frames == 0u) return;
    float* ins[2] = { g_in_buf, g_in_buf + kAethelMaxBlock };
    float* outs[2] = { g_out_buf, g_out_buf + kAethelMaxBlock };
    g_aw_effect->processReplacing(ins, outs, static_cast<VstInt32>(num_frames));
    // Defense-in-depth NaN/Inf sanitizer inside the WASM boundary
    for (uint32_t i = 0; i < num_frames; ++i) {
        const float l = outs[0][i];
        const float r = outs[1][i];
        if (!(l == l) || l > 1e6f || l < -1e6f) outs[0][i] = 0.0f;
        if (!(r == r) || r > 1e6f || r < -1e6f) outs[1][i] = 0.0f;
    }
}

} // extern "C"

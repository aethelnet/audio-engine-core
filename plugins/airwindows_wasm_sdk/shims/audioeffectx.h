#pragma once
// ============================================================================
// Clean-Room MIT AudioEffectX Shim for Airwindows -> Sovereign WASM3 Plugins
// Zero Steinberg SDK dependencies, zero WASI/libc imports, 100% RT-safe.
// ============================================================================
#ifndef __audioeffect__
#define __audioeffect__
#endif

#include <stddef.h>
#include <stdint.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef UINT32_MAX
#define UINT32_MAX 0xFFFFFFFFu
#endif
#ifndef RAND_MAX
#define RAND_MAX 0x7FFFFFFF
#endif

using VstInt32 = int32_t;
using audioMasterCallback = void*;

enum VstPlugCategory {
    kPlugCategUnknown = 0,
    kPlugCategEffect = 1,
    kPlugCategSynth = 2,
    kPlugCategAnalysis = 3,
    kPlugCategMastering = 4,
    kPlugCategSpacializer = 5,
    kPlugCategRoomFx = 6,
    kPlugCategSurroundFx = 7,
    kPlugCategRestoration = 8,
    kPlugCategOfflineProcess = 9,
    kPlugCategShell = 10,
    kPlugCategGenerator = 11
};

enum {
    kVstMaxProgNameLen   = 24,
    kVstMaxParamStrLen   = 32,
    kVstMaxVendorStrLen  = 64,
    kVstMaxProductStrLen = 64,
    kVstMaxEffectNameLen = 64
};

// Deterministic zero-libc PRNG for Airwindows FPD (Floating Point Dither) seeding
namespace aw_wasm_detail {
inline uint32_t g_rng_state = 0x5A17C3E9u;
inline float g_sample_rate = 48000.0f;

inline int aw_rand() noexcept {
    uint32_t x = g_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x == 0u) x = 0x9E3779B9u;
    g_rng_state = x;
    int r = static_cast<int>(x & 0x7FFFFFFFu);
    return (r == 0) ? 1 : r;
}

inline void* aw_calloc(size_t, size_t) noexcept {
    return nullptr;
}
} // namespace aw_wasm_detail

#ifdef rand
#undef rand
#endif
#define rand aw_wasm_detail::aw_rand

#ifdef calloc
#undef calloc
#endif
#define calloc aw_wasm_detail::aw_calloc

static inline char* vst_strncpy(char* dst, const char* src, size_t max_len) noexcept {
    if (!dst || max_len == 0) return dst;
    if (!src) {
        dst[0] = '\0';
        return dst;
    }
    size_t i = 0;
    for (; i < max_len && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
    return dst;
}

static inline void int2string(VstInt32 value, char* text, VstInt32 max_len) noexcept {
    if (!text || max_len <= 0) return;
    char tmp[16];
    int n = 0;
    bool neg = value < 0;
    uint32_t v = neg ? static_cast<uint32_t>(-static_cast<int64_t>(value)) : static_cast<uint32_t>(value);
    if (v == 0) tmp[n++] = '0';
    while (v > 0 && n < 15) {
        tmp[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    }
    VstInt32 o = 0;
    if (neg && o < max_len) text[o++] = '-';
    while (n > 0 && o < max_len) text[o++] = tmp[--n];
    text[o] = '\0';
}

static inline void float2string(float value, char* text, VstInt32 max_len) noexcept {
    if (!text || max_len <= 0) return;
    int32_t scaled = static_cast<int32_t>(value * 100.0f);
    int2string(scaled / 100, text, max_len);
}

static inline void dB2string(float value, char* text, VstInt32 max_len) noexcept {
    if (!text || max_len <= 0) return;
    if (value <= 0.00001f) {
        vst_strncpy(text, "-oo", static_cast<size_t>(max_len));
    } else {
        float2string(20.0f * static_cast<float>(log10(static_cast<double>(value))), text, max_len);
    }
}

class AudioEffect {
public:
    AudioEffect(audioMasterCallback = nullptr, VstInt32 = 0, VstInt32 num_params = 0) noexcept
        : m_num_params(num_params) {}
    virtual ~AudioEffect() = default;

    virtual void processReplacing(float** inputs, float** outputs, VstInt32 sampleFrames) = 0;
    virtual void processDoubleReplacing(double**, double**, VstInt32) {}
    virtual void setParameter(VstInt32, float) {}
    virtual float getParameter(VstInt32) { return 0.0f; }
    virtual void getParameterName(VstInt32, char* text) { if (text) text[0] = '\0'; }
    virtual void getParameterDisplay(VstInt32, char* text) { if (text) text[0] = '\0'; }
    virtual void getParameterLabel(VstInt32, char* text) { if (text) text[0] = '\0'; }
    virtual bool getEffectName(char* name) { if (name) name[0] = '\0'; return false; }

    float getSampleRate() const noexcept { return aw_wasm_detail::g_sample_rate; }
    VstInt32 getNumParams() const noexcept { return m_num_params; }

    void setNumInputs(VstInt32) noexcept {}
    void setNumOutputs(VstInt32) noexcept {}
    void setUniqueID(VstInt32) noexcept {}
    void setUniqueID(unsigned long) noexcept {}
    void canProcessReplacing(bool = true) noexcept {}
    void canDoubleReplacing(bool = true) noexcept {}
    void programsAreChunks(bool = true) noexcept {}
    void setInitialDelay(VstInt32) noexcept {}

protected:
    VstInt32 m_num_params{0};
};

class AudioEffectX : public AudioEffect {
public:
    AudioEffectX(audioMasterCallback cb, VstInt32 num_progs, VstInt32 num_params) noexcept
        : AudioEffect(cb, num_progs, num_params) {}
    ~AudioEffectX() override = default;
};

AudioEffect* createEffectInstance(audioMasterCallback audioMaster);

#include "aethel_liquid_ode_dsp.hpp"
#include "audio_core/platform/platform_detect.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// Minimal self-contained LV2 1.0 Core C ABI (binary-compatible with lv2/core/lv2.h)
extern "C" {

typedef void *LV2_Handle;

typedef struct LV2_Feature {
    const char *URI;
    void *data;
} LV2_Feature;

typedef struct LV2_Descriptor {
    const char *URI;
    LV2_Handle (*instantiate)(const struct LV2_Descriptor *descriptor,
                              double sample_rate,
                              const char *bundle_path,
                              const LV2_Feature *const *features);
    void (*connect_port)(LV2_Handle instance, uint32_t port, void *data_location);
    void (*activate)(LV2_Handle instance);
    void (*run)(LV2_Handle instance, uint32_t sample_count);
    void (*deactivate)(LV2_Handle instance);
    void (*cleanup)(LV2_Handle instance);
    const void *(*extension_data)(const char *uri);
} LV2_Descriptor;

} // extern "C"

namespace {

static constexpr const char *kAethelLiquidOdeUri = "https://aethelburg.network/lv2/aethel-liquid-ode";

enum Lv2PortIndex : uint32_t {
    PORT_IN_L = 0,
    PORT_IN_R = 1,
    PORT_OUT_L = 2,
    PORT_OUT_R = 3,
    PORT_CUTOFF = 4,
    PORT_DRIVE = 5,
    PORT_MODE = 6,
    PORT_VISCOSITY = 7,
    PORT_MEMORY_PCT = 8,
    PORT_MIX_PCT = 9,
    PORT_OUTPUT_TRIM = 10
};

struct AethelLiquidOdeLv2 {
    double sample_rate{48000.0};

    // Audio ports
    const float *in_l{nullptr};
    const float *in_r{nullptr};
    float *out_l{nullptr};
    float *out_r{nullptr};

    // Control ports
    const float *p_cutoff{nullptr};
    const float *p_drive{nullptr};
    const float *p_mode{nullptr};
    const float *p_viscosity{nullptr};
    const float *p_memory_pct{nullptr};
    const float *p_mix_pct{nullptr};
    const float *p_output_trim{nullptr};

    // Smoothed parameter state (5 ms anti-zipper)
    float smooth_cutoff{1000.0f};
    float smooth_drive{1.0f};
    float smooth_viscosity{1.0f};
    float smooth_memory{0.5f};
    float smooth_mix{1.0f};
    float smooth_trim_gain{1.0f};
    float smooth_coeff{0.00416f};
    bool need_snap{true};

    aethel_plugin::AethelLiquidOdeDsp dsp;

    void read_targets(float &cutoff, float &drive, int32_t &mode,
                      float &viscosity, float &memory, float &mix,
                      float &trim_gain) const noexcept {
        using namespace aethel_plugin;
        cutoff = clamp_param(pid_CUTOFF, p_cutoff ? static_cast<double>(*p_cutoff) : 1000.0);
        drive = clamp_param(pid_DRIVE, p_drive ? static_cast<double>(*p_drive) : 1.0);
        mode = static_cast<int32_t>(clamp_param(pid_MODE, p_mode ? static_cast<double>(*p_mode) : 0.0));
        viscosity = clamp_param(pid_VISCOSITY, p_viscosity ? static_cast<double>(*p_viscosity) : 1.0);
        memory = clamp_param(pid_MEMORY, p_memory_pct ? (static_cast<double>(*p_memory_pct) * 0.01) : 0.5);
        mix = clamp_param(pid_MIX, p_mix_pct ? (static_cast<double>(*p_mix_pct) * 0.01) : 1.0);
        const float trim_db = clamp_param(pid_OUTPUT_TRIM, p_output_trim ? static_cast<double>(*p_output_trim) : 0.0);
        trim_gain = std::pow(10.0f, trim_db / 20.0f);
    }
};

LV2_Handle lv2_instantiate(const LV2_Descriptor * /*descriptor*/,
                           double sample_rate,
                           const char * /*bundle_path*/,
                           const LV2_Feature *const * /*features*/) {
    auto *self = new AethelLiquidOdeLv2();
    self->sample_rate = (sample_rate > 1.0 && std::isfinite(sample_rate)) ? sample_rate : 48000.0;
    self->dsp.set_sample_rate(self->sample_rate);
    self->dsp.reset();
    const float tau_samples = 0.005f * static_cast<float>(self->sample_rate);
    self->smooth_coeff = 1.0f - std::exp(-1.0f / std::max(1.0f, tau_samples));
    self->need_snap = true;
    return static_cast<LV2_Handle>(self);
}

void lv2_connect_port(LV2_Handle instance, uint32_t port, void *data_location) {
    auto *self = static_cast<AethelLiquidOdeLv2 *>(instance);
    if (!self) return;

    switch (port) {
        case PORT_IN_L:        self->in_l = static_cast<const float *>(data_location); break;
        case PORT_IN_R:        self->in_r = static_cast<const float *>(data_location); break;
        case PORT_OUT_L:       self->out_l = static_cast<float *>(data_location); break;
        case PORT_OUT_R:       self->out_r = static_cast<float *>(data_location); break;
        case PORT_CUTOFF:      self->p_cutoff = static_cast<const float *>(data_location); break;
        case PORT_DRIVE:       self->p_drive = static_cast<const float *>(data_location); break;
        case PORT_MODE:        self->p_mode = static_cast<const float *>(data_location); break;
        case PORT_VISCOSITY:   self->p_viscosity = static_cast<const float *>(data_location); break;
        case PORT_MEMORY_PCT:  self->p_memory_pct = static_cast<const float *>(data_location); break;
        case PORT_MIX_PCT:     self->p_mix_pct = static_cast<const float *>(data_location); break;
        case PORT_OUTPUT_TRIM: self->p_output_trim = static_cast<const float *>(data_location); break;
        default: break;
    }
}

void lv2_activate(LV2_Handle instance) {
    auto *self = static_cast<AethelLiquidOdeLv2 *>(instance);
    if (!self) return;
    self->dsp.reset();
    self->need_snap = true;
}

void lv2_run(LV2_Handle instance, uint32_t sample_count) {
    audio_core::platform::ScopedNoDenormals no_denormals;

    auto *self = static_cast<AethelLiquidOdeLv2 *>(instance);
    if (!self || sample_count == 0 || !self->in_l || !self->out_l) return;

    const float *in_l = self->in_l;
    const float *in_r = self->in_r ? self->in_r : in_l;
    float *out_l = self->out_l;
    float *out_r = self->out_r ? self->out_r : out_l;

    float target_cutoff = 1000.0f;
    float target_drive = 1.0f;
    int32_t eff_mode = aethel_plugin::MODE_LOWPASS;
    float target_viscosity = 1.0f;
    float target_memory = 0.5f;
    float target_mix = 1.0f;
    float target_trim_gain = 1.0f;

    self->read_targets(target_cutoff, target_drive, eff_mode,
                       target_viscosity, target_memory, target_mix, target_trim_gain);

    if (self->need_snap) {
        self->smooth_cutoff = target_cutoff;
        self->smooth_drive = target_drive;
        self->smooth_viscosity = target_viscosity;
        self->smooth_memory = target_memory;
        self->smooth_mix = target_mix;
        self->smooth_trim_gain = target_trim_gain;
        self->need_snap = false;
    }

    const float c = self->smooth_coeff;
    for (uint32_t i = 0; i < sample_count; ++i) {
        self->smooth_cutoff += c * (target_cutoff - self->smooth_cutoff);
        self->smooth_drive += c * (target_drive - self->smooth_drive);
        self->smooth_viscosity += c * (target_viscosity - self->smooth_viscosity);
        self->smooth_memory += c * (target_memory - self->smooth_memory);
        self->smooth_mix += c * (target_mix - self->smooth_mix);
        self->smooth_trim_gain += c * (target_trim_gain - self->smooth_trim_gain);

        float s_out_l = 0.0f;
        float s_out_r = 0.0f;
        self->dsp.process_sample(
            in_l[i],
            in_r[i],
            self->smooth_cutoff,
            self->smooth_drive,
            eff_mode,
            self->smooth_viscosity,
            self->smooth_memory,
            self->smooth_mix,
            self->smooth_trim_gain,
            s_out_l,
            s_out_r
        );

        out_l[i] = s_out_l;
        if (out_r != out_l) {
            out_r[i] = s_out_r;
        }
    }
}

void lv2_deactivate(LV2_Handle /*instance*/) {
}

void lv2_cleanup(LV2_Handle instance) {
    auto *self = static_cast<AethelLiquidOdeLv2 *>(instance);
    delete self;
}

const void *lv2_extension_data(const char * /*uri*/) {
    return nullptr;
}

static const LV2_Descriptor s_lv2_descriptor = {
    kAethelLiquidOdeUri,
    lv2_instantiate,
    lv2_connect_port,
    lv2_activate,
    lv2_run,
    lv2_deactivate,
    lv2_cleanup,
    lv2_extension_data
};

} // anonymous namespace

extern "C" {

#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const LV2_Descriptor *lv2_descriptor(uint32_t index) {
    return (index == 0) ? &s_lv2_descriptor : nullptr;
}

} // extern "C"

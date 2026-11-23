#include <clap/clap.h>
#ifdef AETHEL_HAS_CLAP_WRAPPER
#include "clapwrapper/vst3.h"
#endif
#include "aethel_liquid_ode_entry.h"

#include "audio_core/dsp/liquid_ode.hpp"
#include "audio_core/dsp/liquid_vactrol.hpp"
#include "audio_core/platform/platform_detect.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

static const char *s_plugin_features[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT,
    CLAP_PLUGIN_FEATURE_FILTER,
    CLAP_PLUGIN_FEATURE_DISTORTION,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr
};

static const clap_plugin_descriptor_t s_aethel_liquid_ode_desc = {
    CLAP_VERSION_INIT,
    "org.aethel.audio.liquid-ode",
    "Aethel Liquid ODE",
    "Aethel Audio",
    "https://github.com/aethelnet/audio-engine-core",
    "",
    "",
    "1.0.0",
    "Continuous-Time Liquid ODE Nonlinear Filter & Buchla LPG Saturator",
    s_plugin_features
};

enum ParamIds : clap_id {
    pid_CUTOFF = 0,
    pid_DRIVE = 1,
    pid_MODE = 2,
    pid_VISCOSITY = 3,
    pid_MEMORY = 4,
    pid_MIX = 5,
    pid_OUTPUT_TRIM = 6
};

constexpr uint32_t kParamCount = 7;

enum FilterMode : int32_t {
    MODE_LOWPASS = 0,
    MODE_HIGHPASS = 1,
    MODE_BANDPASS = 2,
    MODE_BUCHLA_LPG = 3
};

struct ParamRange {
    float min_v;
    float max_v;
    float def_v;
};

constexpr ParamRange kParamRanges[kParamCount] = {
    {20.0f, 20000.0f, 1000.0f}, // pid_CUTOFF
    {0.1f, 10.0f, 1.0f},        // pid_DRIVE
    {0.0f, 3.0f, 0.0f},         // pid_MODE
    {0.1f, 5.0f, 1.0f},         // pid_VISCOSITY
    {0.0f, 1.0f, 0.5f},         // pid_MEMORY
    {0.0f, 1.0f, 1.0f},         // pid_MIX
    {-24.0f, 24.0f, 0.0f}       // pid_OUTPUT_TRIM
};

inline float clamp_param(uint32_t id, double val) noexcept {
    if (id >= kParamCount || !std::isfinite(val)) {
        return (id < kParamCount) ? kParamRanges[id].def_v : 0.0f;
    }
    const auto &r = kParamRanges[id];
    if (id == pid_MODE) {
        return static_cast<float>(std::clamp(static_cast<int32_t>(std::round(val)), 0, 3));
    }
    return std::clamp(static_cast<float>(val), r.min_v, r.max_v);
}

inline bool contains_ci(const char *haystack, const char *needle) noexcept {
    if (!haystack || !needle || !*needle) return false;
    const size_t nlen = std::strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               std::tolower(static_cast<unsigned char>(p[i])) ==
                   std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

struct AethelLiquidOdePlug {
    clap_plugin_t plugin{};
    const clap_host_t *host{nullptr};
    const clap_host_log_t *host_log{nullptr};
    const clap_host_params_t *host_params{nullptr};

    double sample_rate{48000.0};
    uint32_t channels{2};
    bool active{false};

    // Thread-safe atomic base parameters (readable from main/audio threads)
    std::atomic<float> cutoff_hz{1000.0f};
    std::atomic<float> drive{1.0f};
    std::atomic<int32_t> mode{MODE_LOWPASS};
    std::atomic<float> viscosity{1.0f};
    std::atomic<float> memory_depth{0.5f};
    std::atomic<float> mix{1.0f};
    std::atomic<float> output_trim_db{0.0f};
    std::atomic<bool> state_dirty{false};

    // Audio-thread non-destructive modulation offsets (CLAP_EVENT_PARAM_MOD)
    float mod_cutoff{0.0f};
    float mod_drive{0.0f};
    float mod_viscosity{0.0f};
    float mod_memory{0.0f};
    float mod_mix{0.0f};
    float mod_trim{0.0f};

    // Audio-thread smoothed parameter state (anti-zipper)
    float smooth_cutoff{1000.0f};
    float smooth_drive{1.0f};
    float smooth_viscosity{1.0f};
    float smooth_memory{0.5f};
    float smooth_mix{1.0f};
    float smooth_trim_gain{1.0f};
    float smooth_coeff{0.00416f}; // ~5ms @ 48kHz

    // DSP Engine (owned exclusively by audio thread when active)
    audio_core::dsp::LiquidMultimodeFilter filter_l;
    audio_core::dsp::LiquidMultimodeFilter filter_r;
    audio_core::dsp::LiquidVactrol vactrol;

    void reset_modulation_offsets() noexcept {
        mod_cutoff = 0.0f;
        mod_drive = 0.0f;
        mod_viscosity = 0.0f;
        mod_memory = 0.0f;
        mod_mix = 0.0f;
        mod_trim = 0.0f;
    }

    void update_smoothing_coeff() noexcept {
        const float sr = (sample_rate > 1.0) ? static_cast<float>(sample_rate) : 48000.0f;
        const float tau_samples = 0.005f * sr; // 5 ms exponential smoothing
        smooth_coeff = 1.0f - std::exp(-1.0f / std::max(1.0f, tau_samples));
    }

    void snap_smoothed_targets() noexcept {
        smooth_cutoff = clamp_param(pid_CUTOFF, cutoff_hz.load(std::memory_order_acquire) + mod_cutoff);
        smooth_drive = clamp_param(pid_DRIVE, drive.load(std::memory_order_acquire) + mod_drive);
        smooth_viscosity = clamp_param(pid_VISCOSITY, viscosity.load(std::memory_order_acquire) + mod_viscosity);
        smooth_memory = clamp_param(pid_MEMORY, memory_depth.load(std::memory_order_acquire) + mod_memory);
        smooth_mix = clamp_param(pid_MIX, mix.load(std::memory_order_acquire) + mod_mix);
        const float trim_db = clamp_param(pid_OUTPUT_TRIM, output_trim_db.load(std::memory_order_acquire) + mod_trim);
        smooth_trim_gain = std::pow(10.0f, trim_db / 20.0f);
    }

    void apply_dsp_coefficients(float eff_cutoff, float eff_drive, int32_t eff_mode,
                                float eff_viscosity, float eff_memory) noexcept {
        const float nyquist_guard = static_cast<float>(sample_rate * 0.49);
        const float active_fc = std::clamp(eff_cutoff * eff_viscosity, 10.0f, nyquist_guard);
        filter_l.set_cutoff(active_fc);
        filter_r.set_cutoff(active_fc);
        filter_l.set_drive(eff_drive);
        filter_r.set_drive(eff_drive);

        switch (eff_mode) {
            case MODE_LOWPASS:
                filter_l.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Lowpass);
                filter_r.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Lowpass);
                break;
            case MODE_HIGHPASS:
                filter_l.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Highpass);
                filter_r.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Highpass);
                break;
            case MODE_BANDPASS:
                filter_l.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Bandpass);
                filter_r.set_mode(audio_core::dsp::LiquidMultimodeFilter::Mode::Bandpass);
                filter_l.set_bandpass_corners(std::max(20.0f, active_fc * 0.5f),
                                              std::min(active_fc * 2.0f, nyquist_guard));
                filter_r.set_bandpass_corners(std::max(20.0f, active_fc * 0.5f),
                                              std::min(active_fc * 2.0f, nyquist_guard));
                break;
            case MODE_BUCHLA_LPG:
                vactrol.set_mode(audio_core::dsp::VactrolMode::BuchlaLPG);
                vactrol.set_peak_reduction(std::clamp(eff_drive * 0.15f, 0.0f, 1.0f));
                vactrol.set_memory_depth(eff_memory);
                break;
            default:
                break;
        }
    }
};

// ============================================================================
// Parameter Management
// ============================================================================

uint32_t plug_param_count(const clap_plugin_t * /*plugin*/) {
    return kParamCount;
}

bool plug_param_get_info(const clap_plugin_t * /*plugin*/, uint32_t param_index, clap_param_info_t *info) {
    if (!info) return false;
    std::memset(info, 0, sizeof(*info));

    switch (param_index) {
        case pid_CUTOFF:
            info->id = pid_CUTOFF;
            std::strncpy(info->name, "Cutoff", sizeof(info->name) - 1);
            std::strncpy(info->module, "Filter", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_CUTOFF].min_v;
            info->max_value = kParamRanges[pid_CUTOFF].max_v;
            info->default_value = kParamRanges[pid_CUTOFF].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            return true;

        case pid_DRIVE:
            info->id = pid_DRIVE;
            std::strncpy(info->name, "Drive", sizeof(info->name) - 1);
            std::strncpy(info->module, "Nonlinear", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_DRIVE].min_v;
            info->max_value = kParamRanges[pid_DRIVE].max_v;
            info->default_value = kParamRanges[pid_DRIVE].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            return true;

        case pid_MODE:
            info->id = pid_MODE;
            std::strncpy(info->name, "Mode", sizeof(info->name) - 1);
            std::strncpy(info->module, "Topology", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_MODE].min_v;
            info->max_value = kParamRanges[pid_MODE].max_v;
            info->default_value = kParamRanges[pid_MODE].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_STEPPED;
            return true;

        case pid_VISCOSITY:
            info->id = pid_VISCOSITY;
            std::strncpy(info->name, "Viscosity / Tau", sizeof(info->name) - 1);
            std::strncpy(info->module, "Liquid Core", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_VISCOSITY].min_v;
            info->max_value = kParamRanges[pid_VISCOSITY].max_v;
            info->default_value = kParamRanges[pid_VISCOSITY].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            return true;

        case pid_MEMORY:
            info->id = pid_MEMORY;
            std::strncpy(info->name, "Vactrol Trap Memory", sizeof(info->name) - 1);
            std::strncpy(info->module, "Liquid Core", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_MEMORY].min_v;
            info->max_value = kParamRanges[pid_MEMORY].max_v;
            info->default_value = kParamRanges[pid_MEMORY].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            return true;

        case pid_MIX:
            info->id = pid_MIX;
            std::strncpy(info->name, "Dry/Wet Mix", sizeof(info->name) - 1);
            std::strncpy(info->module, "Master", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_MIX].min_v;
            info->max_value = kParamRanges[pid_MIX].max_v;
            info->default_value = kParamRanges[pid_MIX].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            return true;

        case pid_OUTPUT_TRIM:
            info->id = pid_OUTPUT_TRIM;
            std::strncpy(info->name, "Output Trim", sizeof(info->name) - 1);
            std::strncpy(info->module, "Master", sizeof(info->module) - 1);
            info->min_value = kParamRanges[pid_OUTPUT_TRIM].min_v;
            info->max_value = kParamRanges[pid_OUTPUT_TRIM].max_v;
            info->default_value = kParamRanges[pid_OUTPUT_TRIM].def_v;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE | CLAP_PARAM_IS_MODULATABLE;
            return true;

        default:
            return false;
    }
}

bool plug_param_get_value(const clap_plugin_t *plugin, clap_id param_id, double *value) {
    if (!plugin || !value) return false;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return false;

    switch (param_id) {
        case pid_CUTOFF:
            *value = plug->cutoff_hz.load(std::memory_order_acquire);
            return true;
        case pid_DRIVE:
            *value = plug->drive.load(std::memory_order_acquire);
            return true;
        case pid_MODE:
            *value = static_cast<double>(plug->mode.load(std::memory_order_acquire));
            return true;
        case pid_VISCOSITY:
            *value = plug->viscosity.load(std::memory_order_acquire);
            return true;
        case pid_MEMORY:
            *value = plug->memory_depth.load(std::memory_order_acquire);
            return true;
        case pid_MIX:
            *value = plug->mix.load(std::memory_order_acquire);
            return true;
        case pid_OUTPUT_TRIM:
            *value = plug->output_trim_db.load(std::memory_order_acquire);
            return true;
        default:
            return false;
    }
}

bool plug_param_value_to_text(const clap_plugin_t * /*plugin*/, clap_id param_id, double value,
                              char *display, uint32_t size) {
    if (!display || size == 0 || !std::isfinite(value)) return false;

    switch (param_id) {
        case pid_CUTOFF:
            std::snprintf(display, size, "%.1f Hz", value);
            return true;
        case pid_DRIVE:
            std::snprintf(display, size, "%.2fx", value);
            return true;
        case pid_MODE: {
            const int m = std::clamp(static_cast<int>(std::round(value)), 0, 3);
            switch (m) {
                case MODE_LOWPASS:
                    std::snprintf(display, size, "Lowpass (ODE)");
                    break;
                case MODE_HIGHPASS:
                    std::snprintf(display, size, "Highpass (Complement)");
                    break;
                case MODE_BANDPASS:
                    std::snprintf(display, size, "Bandpass (Subtractive)");
                    break;
                case MODE_BUCHLA_LPG:
                    std::snprintf(display, size, "Buchla LPG (Vactrol)");
                    break;
                default:
                    std::snprintf(display, size, "Mode %d", m);
                    break;
            }
            return true;
        }
        case pid_VISCOSITY:
            std::snprintf(display, size, "%.2fx", value);
            return true;
        case pid_MEMORY:
            std::snprintf(display, size, "%.1f %%", value * 100.0);
            return true;
        case pid_MIX:
            std::snprintf(display, size, "%.1f %%", value * 100.0);
            return true;
        case pid_OUTPUT_TRIM:
            std::snprintf(display, size, "%+.1f dB", value);
            return true;
        default:
            return false;
    }
}

bool plug_param_text_to_value(const clap_plugin_t * /*plugin*/, clap_id param_id, const char *display, double *value) {
    if (!display || !value || param_id >= kParamCount) return false;

    if (param_id == pid_MODE) {
        if (contains_ci(display, "buchla") || contains_ci(display, "lpg") || contains_ci(display, "vactrol")) {
            *value = static_cast<double>(MODE_BUCHLA_LPG);
            return true;
        }
        if (contains_ci(display, "highpass")) {
            *value = static_cast<double>(MODE_HIGHPASS);
            return true;
        }
        if (contains_ci(display, "bandpass")) {
            *value = static_cast<double>(MODE_BANDPASS);
            return true;
        }
        if (contains_ci(display, "lowpass")) {
            *value = static_cast<double>(MODE_LOWPASS);
            return true;
        }
    }

    char *endptr = nullptr;
    const double raw = std::strtod(display, &endptr);
    if (endptr == display || !std::isfinite(raw)) return false;

    double scaled = raw;
    if (param_id == pid_MEMORY || param_id == pid_MIX) {
        scaled = raw / 100.0;
    }
    *value = static_cast<double>(clamp_param(param_id, scaled));
    return true;
}

static void plug_process_event(AethelLiquidOdePlug *plug, const clap_event_header_t *hdr) noexcept {
    if (!hdr || hdr->space_id != CLAP_CORE_EVENT_SPACE_ID) return;

    if (hdr->type == CLAP_EVENT_PARAM_VALUE) {
        const auto *ev = reinterpret_cast<const clap_event_param_value_t*>(hdr);
        const float clamped = clamp_param(ev->param_id, ev->value);
        switch (ev->param_id) {
            case pid_CUTOFF:      plug->cutoff_hz.store(clamped, std::memory_order_relaxed); break;
            case pid_DRIVE:       plug->drive.store(clamped, std::memory_order_relaxed); break;
            case pid_MODE:        plug->mode.store(static_cast<int32_t>(clamped), std::memory_order_relaxed); break;
            case pid_VISCOSITY:   plug->viscosity.store(clamped, std::memory_order_relaxed); break;
            case pid_MEMORY:      plug->memory_depth.store(clamped, std::memory_order_relaxed); break;
            case pid_MIX:         plug->mix.store(clamped, std::memory_order_relaxed); break;
            case pid_OUTPUT_TRIM: plug->output_trim_db.store(clamped, std::memory_order_relaxed); break;
            default: break;
        }
    } else if (hdr->type == CLAP_EVENT_PARAM_MOD) {
        const auto *ev = reinterpret_cast<const clap_event_param_mod_t*>(hdr);
        const float amt = std::isfinite(ev->amount) ? static_cast<float>(ev->amount) : 0.0f;
        switch (ev->param_id) {
            case pid_CUTOFF:      plug->mod_cutoff = amt; break;
            case pid_DRIVE:       plug->mod_drive = amt; break;
            case pid_VISCOSITY:   plug->mod_viscosity = amt; break;
            case pid_MEMORY:      plug->mod_memory = amt; break;
            case pid_MIX:         plug->mod_mix = amt; break;
            case pid_OUTPUT_TRIM: plug->mod_trim = amt; break;
            default: break;
        }
    }
}

void plug_flush(const clap_plugin_t *plugin, const clap_input_events_t *in, const clap_output_events_t * /*out*/) {
    if (!plugin) return;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return;

    if (in) {
        const uint32_t size = in->size(in);
        for (uint32_t i = 0; i < size; ++i) {
            const clap_event_header_t *hdr = in->get(in, i);
            plug_process_event(plug, hdr);
        }
    }

    if (plug->state_dirty.exchange(false, std::memory_order_acq_rel) || !plug->active) {
        plug->snap_smoothed_targets();
        plug->apply_dsp_coefficients(
            plug->smooth_cutoff,
            plug->smooth_drive,
            plug->mode.load(std::memory_order_acquire),
            plug->smooth_viscosity,
            plug->smooth_memory
        );
    }
}

static const clap_plugin_params_t s_plug_params = {
    plug_param_count,
    plug_param_get_info,
    plug_param_get_value,
    plug_param_value_to_text,
    plug_param_text_to_value,
    plug_flush
};

// ============================================================================
// Audio Ports
// ============================================================================

uint32_t plug_audio_ports_count(const clap_plugin_t * /*plugin*/, bool /*is_input*/) {
    return 1;
}

bool plug_audio_ports_get(const clap_plugin_t *plugin, uint32_t index, bool is_input, clap_audio_port_info_t *info) {
    if (!plugin || index > 0 || !info) return false;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return false;

    std::memset(info, 0, sizeof(*info));
    info->id = is_input ? 0 : 1;
    std::strncpy(info->name, is_input ? "Stereo In" : "Stereo Out", sizeof(info->name) - 1);
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = plug->channels;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = is_input ? 1 : 0;
    return true;
}

static const clap_plugin_audio_ports_t s_plug_audio_ports = {
    plug_audio_ports_count,
    plug_audio_ports_get
};

// ============================================================================
// State Save / Load
// ============================================================================

#pragma pack(push, 1)
struct AethelPluginState {
    uint32_t magic;      // 'AODE'
    uint32_t version;    // 1
    float cutoff_hz;
    float drive;
    int32_t mode;
    float viscosity;
    float memory_depth;
    float mix;
    float output_trim_db;
};
#pragma pack(pop)

bool plug_state_save(const clap_plugin_t *plugin, const clap_ostream_t *stream) {
    if (!plugin || !stream) return false;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return false;

    AethelPluginState state{};
    state.magic = 0x414F4445; // 'AODE'
    state.version = 1;
    state.cutoff_hz = plug->cutoff_hz.load(std::memory_order_acquire);
    state.drive = plug->drive.load(std::memory_order_acquire);
    state.mode = plug->mode.load(std::memory_order_acquire);
    state.viscosity = plug->viscosity.load(std::memory_order_acquire);
    state.memory_depth = plug->memory_depth.load(std::memory_order_acquire);
    state.mix = plug->mix.load(std::memory_order_acquire);
    state.output_trim_db = plug->output_trim_db.load(std::memory_order_acquire);

    const char *ptr = reinterpret_cast<const char*>(&state);
    int64_t remaining = sizeof(state);
    while (remaining > 0) {
        int64_t written = stream->write(stream, ptr, remaining);
        if (written <= 0) return false;
        ptr += written;
        remaining -= written;
    }
    return true;
}

bool plug_state_load(const clap_plugin_t *plugin, const clap_istream_t *stream) {
    if (!plugin || !stream) return false;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return false;

    AethelPluginState state{};
    char *ptr = reinterpret_cast<char*>(&state);
    int64_t remaining = sizeof(state);
    while (remaining > 0) {
        int64_t bytes_read = stream->read(stream, ptr, remaining);
        if (bytes_read <= 0) return false;
        ptr += bytes_read;
        remaining -= bytes_read;
    }

    if (state.magic != 0x414F4445 || state.version != 1) {
        return false;
    }

    plug->cutoff_hz.store(clamp_param(pid_CUTOFF, state.cutoff_hz), std::memory_order_relaxed);
    plug->drive.store(clamp_param(pid_DRIVE, state.drive), std::memory_order_relaxed);
    plug->mode.store(static_cast<int32_t>(clamp_param(pid_MODE, state.mode)), std::memory_order_relaxed);
    plug->viscosity.store(clamp_param(pid_VISCOSITY, state.viscosity), std::memory_order_relaxed);
    plug->memory_depth.store(clamp_param(pid_MEMORY, state.memory_depth), std::memory_order_relaxed);
    plug->mix.store(clamp_param(pid_MIX, state.mix), std::memory_order_relaxed);
    plug->output_trim_db.store(clamp_param(pid_OUTPUT_TRIM, state.output_trim_db), std::memory_order_relaxed);
    plug->state_dirty.store(true, std::memory_order_release);

    if (plug->host && plug->host_params) {
        plug->host_params->rescan(plug->host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
        plug->host_params->request_flush(plug->host);
    }
    return true;
}

static const clap_plugin_state_t s_plug_state = {
    plug_state_save,
    plug_state_load
};

// ============================================================================
// Latency: Zero Latency Continuous-Time Dynamical System
// ============================================================================

uint32_t plug_latency_get(const clap_plugin_t * /*plugin*/) {
    return 0; // Pure zero-latency continuous ODE
}

static const clap_plugin_latency_t s_plug_latency = {
    plug_latency_get
};

// ============================================================================
// Lifecycle & Audio Processing
// ============================================================================

bool plug_init(const struct clap_plugin *plugin) {
    if (!plugin) return false;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug || !plug->host) return false;

    plug->host_log = static_cast<const clap_host_log_t*>(plug->host->get_extension(plug->host, CLAP_EXT_LOG));
    plug->host_params = static_cast<const clap_host_params_t*>(plug->host->get_extension(plug->host, CLAP_EXT_PARAMS));
    plug->channels = 2;

    if (plug->host_log) {
        plug->host_log->log(plug->host, CLAP_LOG_INFO, "Aethel Liquid ODE plugin initialized successfully.");
    }
    return true;
}

void plug_destroy(const struct clap_plugin *plugin) {
    if (!plugin) return;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    delete plug;
}

bool plug_activate(const struct clap_plugin *plugin, double sample_rate,
                   uint32_t /*min_frames_count*/, uint32_t /*max_frames_count*/) {
    if (!plugin) return false;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return false;

    plug->sample_rate = (sample_rate > 0.0 && std::isfinite(sample_rate)) ? sample_rate : 48000.0;
    plug->filter_l.set_sample_rate(static_cast<float>(plug->sample_rate));
    plug->filter_r.set_sample_rate(static_cast<float>(plug->sample_rate));
    plug->vactrol.set_sample_rate(static_cast<uint32_t>(plug->sample_rate));
    plug->filter_l.reset();
    plug->filter_r.reset();
    plug->vactrol.reset();
    plug->reset_modulation_offsets();
    plug->update_smoothing_coeff();
    plug->snap_smoothed_targets();
    plug->state_dirty.store(false, std::memory_order_release);
    plug->apply_dsp_coefficients(
        plug->smooth_cutoff,
        plug->smooth_drive,
        plug->mode.load(std::memory_order_acquire),
        plug->smooth_viscosity,
        plug->smooth_memory
    );
    plug->active = true;
    return true;
}

void plug_deactivate(const struct clap_plugin *plugin) {
    if (!plugin) return;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (plug) {
        plug->active = false;
    }
}

bool plug_start_processing(const struct clap_plugin * /*plugin*/) {
    return true;
}

void plug_stop_processing(const struct clap_plugin * /*plugin*/) {
}

void plug_reset(const struct clap_plugin *plugin) {
    if (!plugin) return;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return;

    plug->filter_l.reset();
    plug->filter_r.reset();
    plug->vactrol.reset();
    plug->reset_modulation_offsets();
    plug->snap_smoothed_targets();
    plug->state_dirty.store(false, std::memory_order_release);
    plug->apply_dsp_coefficients(
        plug->smooth_cutoff,
        plug->smooth_drive,
        plug->mode.load(std::memory_order_acquire),
        plug->smooth_viscosity,
        plug->smooth_memory
    );
}

clap_process_status plug_process(const struct clap_plugin *plugin, const clap_process_t *process) {
    audio_core::platform::ScopedNoDenormals no_denormals;

    if (!plugin || !process) return CLAP_PROCESS_ERROR;
    auto *plug = static_cast<AethelLiquidOdePlug*>(plugin->plugin_data);
    if (!plug) return CLAP_PROCESS_ERROR;

    if (plug->state_dirty.exchange(false, std::memory_order_acq_rel)) {
        plug->snap_smoothed_targets();
    }

    const uint32_t nframes = process->frames_count;
    const uint32_t nev = process->in_events ? process->in_events->size(process->in_events) : 0;

    if (nframes == 0) {
        for (uint32_t ev_i = 0; ev_i < nev; ++ev_i) {
            plug_process_event(plug, process->in_events->get(process->in_events, ev_i));
        }
        return CLAP_PROCESS_CONTINUE;
    }

    if (process->audio_inputs_count == 0 || process->audio_outputs_count == 0 ||
        !process->audio_inputs || !process->audio_outputs) {
        return CLAP_PROCESS_CONTINUE;
    }

    const uint32_t in_chans = process->audio_inputs[0].channel_count;
    const uint32_t out_chans = process->audio_outputs[0].channel_count;
    if (in_chans == 0 || out_chans == 0 ||
        !process->audio_inputs[0].data32 || !process->audio_outputs[0].data32) {
        return CLAP_PROCESS_CONTINUE;
    }

    const float *in_l = process->audio_inputs[0].data32[0];
    const float *in_r = (in_chans > 1 && process->audio_inputs[0].data32[1])
                            ? process->audio_inputs[0].data32[1]
                            : in_l;
    float *out_l = process->audio_outputs[0].data32[0];
    float *out_r = (out_chans > 1 && process->audio_outputs[0].data32[1])
                       ? process->audio_outputs[0].data32[1]
                       : out_l;
    if (!in_l || !out_l) return CLAP_PROCESS_CONTINUE;

    uint32_t ev_index = 0;
    uint32_t next_ev_frame = nframes;
    if (nev > 0) {
        const clap_event_header_t *first_hdr = process->in_events->get(process->in_events, 0);
        next_ev_frame = first_hdr ? std::min(first_hdr->time, nframes) : nframes;
    }

    const float c = plug->smooth_coeff;

    for (uint32_t i = 0; i < nframes;) {
        // Dispatch all events scheduled at or before frame i
        while (ev_index < nev && next_ev_frame <= i) {
            const clap_event_header_t *hdr = process->in_events->get(process->in_events, ev_index);
            if (hdr && hdr->time > i) {
                next_ev_frame = std::min(hdr->time, nframes);
                break;
            }
            plug_process_event(plug, hdr);
            ++ev_index;
            if (ev_index == nev) {
                next_ev_frame = nframes;
                break;
            }
            const clap_event_header_t *next_hdr = process->in_events->get(process->in_events, ev_index);
            next_ev_frame = next_hdr ? std::min(next_hdr->time, nframes) : nframes;
        }

        const uint32_t end_frame = std::max(i + 1, std::min(next_ev_frame, nframes));
        const float target_cutoff = clamp_param(pid_CUTOFF, plug->cutoff_hz.load(std::memory_order_relaxed) + plug->mod_cutoff);
        const float target_drive = clamp_param(pid_DRIVE, plug->drive.load(std::memory_order_relaxed) + plug->mod_drive);
        const int32_t eff_mode = plug->mode.load(std::memory_order_relaxed);
        const float target_viscosity = clamp_param(pid_VISCOSITY, plug->viscosity.load(std::memory_order_relaxed) + plug->mod_viscosity);
        const float target_memory = clamp_param(pid_MEMORY, plug->memory_depth.load(std::memory_order_relaxed) + plug->mod_memory);
        const float target_mix = clamp_param(pid_MIX, plug->mix.load(std::memory_order_relaxed) + plug->mod_mix);
        const float target_trim_db = clamp_param(pid_OUTPUT_TRIM, plug->output_trim_db.load(std::memory_order_relaxed) + plug->mod_trim);
        const float target_trim_gain = std::pow(10.0f, target_trim_db / 20.0f);

        for (; i < end_frame; ++i) {
            plug->smooth_cutoff += c * (target_cutoff - plug->smooth_cutoff);
            plug->smooth_drive += c * (target_drive - plug->smooth_drive);
            plug->smooth_viscosity += c * (target_viscosity - plug->smooth_viscosity);
            plug->smooth_memory += c * (target_memory - plug->smooth_memory);
            plug->smooth_mix += c * (target_mix - plug->smooth_mix);
            plug->smooth_trim_gain += c * (target_trim_gain - plug->smooth_trim_gain);

            plug->apply_dsp_coefficients(
                plug->smooth_cutoff,
                plug->smooth_drive,
                eff_mode,
                plug->smooth_viscosity,
                plug->smooth_memory
            );

            const float s_in_l = in_l[i];
            const float s_in_r = in_r[i];

            float proc_l = s_in_l;
            float proc_r = s_in_r;

            if (eff_mode == MODE_BUCHLA_LPG) {
                float b_l[1] = {s_in_l};
                float b_r[1] = {s_in_r};
                plug->vactrol.process_stereo(b_l, b_r, 1);
                proc_l = b_l[0];
                proc_r = b_r[0];
            } else {
                proc_l = plug->filter_l.process_sample(s_in_l);
                proc_r = plug->filter_r.process_sample(s_in_r);
            }

            const float wet = plug->smooth_mix;
            const float dry = 1.0f - wet;
            float s_out_l = ((dry * s_in_l) + (wet * proc_l)) * plug->smooth_trim_gain;
            float s_out_r = ((dry * s_in_r) + (wet * proc_r)) * plug->smooth_trim_gain;

            if (!std::isfinite(s_out_l) || std::abs(s_out_l) < 1e-18f) s_out_l = 0.0f;
            if (!std::isfinite(s_out_r) || std::abs(s_out_r) < 1e-18f) s_out_r = 0.0f;

            out_l[i] = s_out_l;
            if (out_chans > 1 && out_r != out_l) {
                out_r[i] = s_out_r;
            }
        }
    }

    return CLAP_PROCESS_CONTINUE;
}

const void *plug_get_extension(const struct clap_plugin * /*plugin*/, const char *id) {
    if (!id) return nullptr;
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &s_plug_audio_ports;
    if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &s_plug_params;
    if (!std::strcmp(id, CLAP_EXT_STATE)) return &s_plug_state;
    if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &s_plug_latency;
    return nullptr;
}

void plug_on_main_thread(const struct clap_plugin * /*plugin*/) {
}

const clap_plugin_t *aethel_create_plugin(const clap_host_t *host) {
    auto *plug = new AethelLiquidOdePlug();
    plug->host = host;
    plug->plugin.desc = &s_aethel_liquid_ode_desc;
    plug->plugin.plugin_data = plug;
    plug->plugin.init = plug_init;
    plug->plugin.destroy = plug_destroy;
    plug->plugin.activate = plug_activate;
    plug->plugin.deactivate = plug_deactivate;
    plug->plugin.start_processing = plug_start_processing;
    plug->plugin.stop_processing = plug_stop_processing;
    plug->plugin.reset = plug_reset;
    plug->plugin.process = plug_process;
    plug->plugin.get_extension = plug_get_extension;
    plug->plugin.on_main_thread = plug_on_main_thread;
    return &plug->plugin;
}

// ============================================================================
// Factory Implementation
// ============================================================================

uint32_t factory_get_plugin_count(const struct clap_plugin_factory * /*factory*/) {
    return 1;
}

const clap_plugin_descriptor_t *factory_get_plugin_descriptor(const struct clap_plugin_factory * /*factory*/, uint32_t index) {
    return (index == 0) ? &s_aethel_liquid_ode_desc : nullptr;
}

const clap_plugin_t *factory_create_plugin(const struct clap_plugin_factory * /*factory*/,
                                           const clap_host_t *host,
                                           const char *plugin_id) {
    if (!host || !plugin_id) return nullptr;
    if (!clap_version_is_compatible(host->clap_version)) return nullptr;
    if (!std::strcmp(plugin_id, s_aethel_liquid_ode_desc.id)) {
        return aethel_create_plugin(host);
    }
    return nullptr;
}

static const clap_plugin_factory_t s_plugin_factory = {
    factory_get_plugin_count,
    factory_get_plugin_descriptor,
    factory_create_plugin
};

#ifdef AETHEL_HAS_CLAP_WRAPPER
// VST3 Compatibility JSON
const char *factory_get_vst3_compatibility(const clap_plugin_factory_as_vst3 * /*factory*/) {
    return "[]";
}

static const clap_plugin_factory_as_vst3_t s_plugin_factory_as_vst3 = {
    nullptr, // vendor
    nullptr, // vendor_url
    nullptr, // email_contact
    nullptr, // get_vst3_info
    factory_get_vst3_compatibility
};
#endif

} // anonymous namespace

// ============================================================================
// Exported Entry Functions
// ============================================================================

bool aethel_liquid_ode_init(const char * /*plugin_path*/) {
    return true;
}

void aethel_liquid_ode_deinit(void) {
}

const void *aethel_liquid_ode_get_factory(const char *factory_id) {
    if (!factory_id) return nullptr;
    if (!std::strcmp(factory_id, CLAP_PLUGIN_FACTORY_ID)) return &s_plugin_factory;
#ifdef AETHEL_HAS_CLAP_WRAPPER
    if (!std::strcmp(factory_id, CLAP_PLUGIN_FACTORY_INFO_VST3)) return &s_plugin_factory_as_vst3;
    if (!std::strcmp(factory_id, CLAP_PLUGIN_FACTORY_INFO_VST3_V1)) return &s_plugin_factory_as_vst3;
#endif
    return nullptr;
}

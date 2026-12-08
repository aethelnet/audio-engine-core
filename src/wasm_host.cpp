#include "audio_core/wasm_host.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#include "third_party/wasm3/source/wasm3.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include <fstream>
#include <iostream>
#include <cstring>
#include <algorithm>

namespace audio_core {

struct WasmDspPlugin::Impl {
    IM3Environment env{nullptr};
    IM3Runtime runtime{nullptr};
    IM3Module module{nullptr};

    std::vector<uint8_t> wasm_bytecode;

    IM3Function fn_init{nullptr};
    IM3Function fn_process{nullptr};
    IM3Function fn_process_sc{nullptr};
    IM3Function fn_set_param{nullptr};
    IM3Function fn_get_param{nullptr};
    IM3Function fn_get_in_buf{nullptr};
    IM3Function fn_get_out_buf{nullptr};
    IM3Function fn_get_sc_buf{nullptr};
    IM3Function fn_supports_sc{nullptr};
    IM3Function fn_get_num_params{nullptr};
    IM3Function fn_get_param_name{nullptr};
    IM3Function fn_note_on{nullptr};
    IM3Function fn_note_off{nullptr};
    IM3Function fn_all_notes_off{nullptr};

    uint32_t in_buf_offset{0};
    uint32_t out_buf_offset{0};
    uint32_t sc_buf_offset{0};
    bool sidechain_supported{false};
    bool is_instrument{false};
    bool loaded{false};

    bool has_fault{false};
    uint64_t trap_count{0};
    uint32_t consecutive_traps{0};
    const char* last_error{""};
    double gas_limit_per_frame{25.0};

    ~Impl() {
        cleanup();
    }

    void cleanup() {
        if (runtime) {
            m3_FreeRuntime(runtime);
            runtime = nullptr;
            module = nullptr;
        }
        if (env) {
            m3_FreeEnvironment(env);
            env = nullptr;
        }
        loaded = false;
        is_instrument = false;
        fn_init = nullptr;
        fn_process = nullptr;
        fn_process_sc = nullptr;
        fn_set_param = nullptr;
        fn_get_param = nullptr;
        fn_get_in_buf = nullptr;
        fn_get_out_buf = nullptr;
        fn_get_sc_buf = nullptr;
        fn_supports_sc = nullptr;
        fn_get_num_params = nullptr;
        fn_get_param_name = nullptr;
        fn_note_on = nullptr;
        fn_note_off = nullptr;
        fn_all_notes_off = nullptr;
        in_buf_offset = 0;
        out_buf_offset = 0;
        sc_buf_offset = 0;
        sidechain_supported = false;
        has_fault = false;
        trap_count = 0;
        consecutive_traps = 0;
        last_error = "";
    }
};

WasmDspPlugin::WasmDspPlugin() : m_impl(std::make_unique<Impl>()) {}
WasmDspPlugin::~WasmDspPlugin() = default;

WasmDspPlugin::WasmDspPlugin(WasmDspPlugin&&) noexcept = default;
WasmDspPlugin& WasmDspPlugin::operator=(WasmDspPlugin&&) noexcept = default;

bool WasmDspPlugin::load_from_memory(std::span<const uint8_t> wasm_bytes) {
    m_impl->cleanup();

    if (wasm_bytes.empty()) {
        return false;
    }

    m_impl->wasm_bytecode.assign(wasm_bytes.begin(), wasm_bytes.end());

    m_impl->env = m3_NewEnvironment();
    if (!m_impl->env) {
        std::cerr << "[WasmHost] Failed to allocate WASM environment" << std::endl;
        return false;
    }

    // 64 KB stack size
    m_impl->runtime = m3_NewRuntime(m_impl->env, 64 * 1024, nullptr);
    if (!m_impl->runtime) {
        std::cerr << "[WasmHost] Failed to allocate WASM runtime" << std::endl;
        return false;
    }
    // Arm runtime for gas metering before compiling module
    m3_SetGasLimit(m_impl->runtime, 10000000.0);

    M3Result res = m3_ParseModule(m_impl->env, &m_impl->module, m_impl->wasm_bytecode.data(), static_cast<uint32_t>(m_impl->wasm_bytecode.size()));
    if (res) {
        std::cerr << "[WasmHost] ParseModule error: " << res << std::endl;
        return false;
    }

    res = m3_LoadModule(m_impl->runtime, m_impl->module);
    if (res) {
        std::cerr << "[WasmHost] LoadModule error: " << res << std::endl;
        return false;
    }

    auto find_fn = [&](IM3Function* fn, const char* primary, const char* fallback) {
        M3Result r = m3_FindFunction(fn, m_impl->runtime, primary);
        if (r != m3Err_none && fallback) {
            m3_FindFunction(fn, m_impl->runtime, fallback);
        }
    };

    find_fn(&m_impl->fn_init, "sov_init", "dsp_init");
    find_fn(&m_impl->fn_process, "sov_process", "dsp_process");
    find_fn(&m_impl->fn_process_sc, "sov_process_sidechain", "dsp_process_sidechain");
    find_fn(&m_impl->fn_set_param, "sov_set_param", "dsp_set_param");
    find_fn(&m_impl->fn_get_param, "sov_get_param", "dsp_get_param");
    find_fn(&m_impl->fn_get_in_buf, "sov_get_input_buffer", "dsp_get_input_buffer");
    find_fn(&m_impl->fn_get_out_buf, "sov_get_output_buffer", "dsp_get_output_buffer");
    find_fn(&m_impl->fn_get_sc_buf, "sov_get_sidechain_buffer", "dsp_get_sidechain_buffer");
    find_fn(&m_impl->fn_supports_sc, "sov_supports_sidechain", "dsp_supports_sidechain");
    find_fn(&m_impl->fn_get_num_params, "sov_get_num_params", "dsp_get_num_params");
    find_fn(&m_impl->fn_get_param_name, "sov_get_param_name", "dsp_get_param_name");
    find_fn(&m_impl->fn_note_on, "sov_note_on", "dsp_note_on");
    find_fn(&m_impl->fn_note_off, "sov_note_off", "dsp_note_off");
    find_fn(&m_impl->fn_all_notes_off, "sov_all_notes_off", "dsp_all_notes_off");
    m_impl->is_instrument = (m_impl->fn_note_on != nullptr);

    if (!m_impl->fn_process || !m_impl->fn_get_in_buf || !m_impl->fn_get_out_buf) {
        std::cerr << "[WasmHost] Missing required DSP exports (process, get_input_buffer, get_output_buffer)" << std::endl;
        return false;
    }

    // Retrieve linear buffer offsets
    if (m3_CallV(m_impl->fn_get_in_buf) == m3Err_none) {
        m3_GetResultsV(m_impl->fn_get_in_buf, &m_impl->in_buf_offset);
    }
    if (m3_CallV(m_impl->fn_get_out_buf) == m3Err_none) {
        m3_GetResultsV(m_impl->fn_get_out_buf, &m_impl->out_buf_offset);
    }

    // Sidechain detection
    if (m_impl->fn_get_sc_buf) {
        if (m3_CallV(m_impl->fn_get_sc_buf) == m3Err_none) {
            m3_GetResultsV(m_impl->fn_get_sc_buf, &m_impl->sc_buf_offset);
            m_impl->sidechain_supported = true;
        }
    }
    if (m_impl->fn_supports_sc) {
        if (m3_CallV(m_impl->fn_supports_sc) == m3Err_none) {
            uint32_t sup = 0;
            m3_GetResultsV(m_impl->fn_supports_sc, &sup);
            m_impl->sidechain_supported = (sup != 0);
        }
    }

    m_impl->loaded = true;
    return true;
}

bool WasmDspPlugin::load_from_file(const std::string& filepath) {
    std::ifstream file(filepath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        std::cerr << "[WasmHost] Failed to open file: " << filepath << std::endl;
        return false;
    }

    const auto size = file.tellg();
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
        std::cerr << "[WasmHost] Failed to read file bytes: " << filepath << std::endl;
        return false;
    }

    return load_from_memory(buffer);
}

bool WasmDspPlugin::init(uint32_t sample_rate) {
    if (!m_impl->loaded) return false;
    if (m_impl->fn_init) {
        M3Result r = m3_CallV(m_impl->fn_init, sample_rate);
        return r == m3Err_none;
    }
    return true;
}

void WasmDspPlugin::process_stereo(const Sample* in_left, const Sample* in_right,
                                   Sample* out_left, Sample* out_right,
                                   uint32_t num_frames) noexcept {
    if (!m_impl->loaded || !m_impl->fn_process || num_frames == 0) {
        if (in_left != out_left) std::memcpy(out_left, in_left, num_frames * sizeof(Sample));
        if (in_right != out_right) std::memcpy(out_right, in_right, num_frames * sizeof(Sample));
        return;
    }

    size_t mem_size = 0;
    uint8_t* mem = m3_GetMemory(m_impl->module, &mem_size, 0);
    if (!mem) return;

    constexpr uint32_t kMaxPluginFrames = 1024;
    auto* wasm_in = reinterpret_cast<Sample*>(mem + m_impl->in_buf_offset);
    const auto* wasm_out = reinterpret_cast<const Sample*>(mem + m_impl->out_buf_offset);

    uint32_t frames_processed = 0;
    while (frames_processed < num_frames) {
        const uint32_t chunk = std::min(num_frames - frames_processed, kMaxPluginFrames);

        // Linear memory safety bounds check
        if (m_impl->in_buf_offset + chunk * 2 * sizeof(Sample) > mem_size ||
            m_impl->out_buf_offset + chunk * 2 * sizeof(Sample) > mem_size) {
            m_impl->has_fault = true;
            m_impl->last_error = "buffer_out_of_bounds";
            std::memset(out_left + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            std::memset(out_right + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            return;
        }

        // Copy planar channels into WASM memory
        std::memcpy(wasm_in, in_left + frames_processed, chunk * sizeof(Sample));
        std::memcpy(wasm_in + kMaxPluginFrames, in_right + frames_processed, chunk * sizeof(Sample));

        // Arm gas limit watchdog
        m3_SetGasLimit(m_impl->runtime, static_cast<double>(chunk) * m_impl->gas_limit_per_frame);

        // Execute sandboxed DSP
        M3Result res = m3_CallV(m_impl->fn_process, chunk);
        if (res != m3Err_none) {
            m_impl->has_fault = true;
            m_impl->trap_count++;
            m_impl->consecutive_traps++;
            m_impl->last_error = res;

            std::memset(out_left + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            std::memset(out_right + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            return;
        }

        m_impl->has_fault = false;
        m_impl->consecutive_traps = 0;

        // Copy processed samples back
        std::memcpy(out_left + frames_processed, wasm_out, chunk * sizeof(Sample));
        std::memcpy(out_right + frames_processed, wasm_out + kMaxPluginFrames, chunk * sizeof(Sample));

        frames_processed += chunk;
    }
}

void WasmDspPlugin::process_stereo_sidechain(const Sample* in_left, const Sample* in_right,
                                             const Sample* sc_left, const Sample* sc_right,
                                             Sample* out_left, Sample* out_right,
                                             uint32_t num_frames) noexcept {
    if (!m_impl->loaded || num_frames == 0) {
        if (in_left != out_left) std::memcpy(out_left, in_left, num_frames * sizeof(Sample));
        if (in_right != out_right) std::memcpy(out_right, in_right, num_frames * sizeof(Sample));
        return;
    }

    if (!m_impl->sidechain_supported || !sc_left || !sc_right) {
        // Fallback to standard process_stereo if sidechain not active/supported
        process_stereo(in_left, in_right, out_left, out_right, num_frames);
        return;
    }

    size_t mem_size = 0;
    uint8_t* mem = m3_GetMemory(m_impl->module, &mem_size, 0);
    if (!mem) return;

    constexpr uint32_t kMaxPluginFrames = 1024;
    auto* wasm_in = reinterpret_cast<Sample*>(mem + m_impl->in_buf_offset);
    auto* wasm_sc = reinterpret_cast<Sample*>(mem + m_impl->sc_buf_offset);
    const auto* wasm_out = reinterpret_cast<const Sample*>(mem + m_impl->out_buf_offset);

    IM3Function fn_to_call = m_impl->fn_process_sc ? m_impl->fn_process_sc : m_impl->fn_process;

    uint32_t frames_processed = 0;
    while (frames_processed < num_frames) {
        const uint32_t chunk = std::min(num_frames - frames_processed, kMaxPluginFrames);

        // Linear memory safety bounds check
        if (m_impl->in_buf_offset + chunk * 2 * sizeof(Sample) > mem_size ||
            m_impl->sc_buf_offset + chunk * 2 * sizeof(Sample) > mem_size ||
            m_impl->out_buf_offset + chunk * 2 * sizeof(Sample) > mem_size) {
            m_impl->has_fault = true;
            m_impl->last_error = "buffer_out_of_bounds";
            std::memset(out_left + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            std::memset(out_right + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            return;
        }

        // Copy audio and sidechain channels into WASM memory
        std::memcpy(wasm_in, in_left + frames_processed, chunk * sizeof(Sample));
        std::memcpy(wasm_in + kMaxPluginFrames, in_right + frames_processed, chunk * sizeof(Sample));

        std::memcpy(wasm_sc, sc_left + frames_processed, chunk * sizeof(Sample));
        std::memcpy(wasm_sc + kMaxPluginFrames, sc_right + frames_processed, chunk * sizeof(Sample));

        // Arm gas limit watchdog
        m3_SetGasLimit(m_impl->runtime, static_cast<double>(chunk) * m_impl->gas_limit_per_frame);

        // Execute sandboxed sidechain DSP
        M3Result res = m3_CallV(fn_to_call, chunk);
        if (res != m3Err_none) {
            m_impl->has_fault = true;
            m_impl->trap_count++;
            m_impl->consecutive_traps++;
            m_impl->last_error = res;

            std::memset(out_left + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            std::memset(out_right + frames_processed, 0, (num_frames - frames_processed) * sizeof(Sample));
            return;
        }

        m_impl->has_fault = false;
        m_impl->consecutive_traps = 0;

        // Copy processed samples back
        std::memcpy(out_left + frames_processed, wasm_out, chunk * sizeof(Sample));
        std::memcpy(out_right + frames_processed, wasm_out + kMaxPluginFrames, chunk * sizeof(Sample));

        frames_processed += chunk;
    }
}

bool WasmDspPlugin::supports_sidechain() const noexcept {
    return m_impl && m_impl->sidechain_supported;
}

uint32_t WasmDspPlugin::max_internal_buffer_frames() const noexcept {
    return 1024;
}

bool WasmDspPlugin::is_instrument() const noexcept {
    return m_impl && m_impl->loaded && m_impl->is_instrument;
}

void WasmDspPlugin::note_on(float freq_hz, float velocity) noexcept {
    if (!m_impl->loaded || !m_impl->fn_note_on) return;
    m3_SetGasLimit(m_impl->runtime, 200000.0);
    M3Result r = m3_CallV(m_impl->fn_note_on, freq_hz, velocity);
    if (r != m3Err_none) {
        m_impl->has_fault = true;
        m_impl->trap_count++;
        m_impl->last_error = r;
    }
}

void WasmDspPlugin::note_off() noexcept {
    if (!m_impl->loaded || !m_impl->fn_note_off) return;
    m3_SetGasLimit(m_impl->runtime, 100000.0);
    M3Result r = m3_CallV(m_impl->fn_note_off);
    if (r != m3Err_none) {
        m_impl->has_fault = true;
        m_impl->trap_count++;
        m_impl->last_error = r;
    }
}

void WasmDspPlugin::all_notes_off() noexcept {
    if (!m_impl->loaded) return;
    if (m_impl->fn_all_notes_off) {
        m3_SetGasLimit(m_impl->runtime, 100000.0);
        M3Result r = m3_CallV(m_impl->fn_all_notes_off);
        if (r != m3Err_none) {
            m_impl->has_fault = true;
            m_impl->trap_count++;
            m_impl->last_error = r;
        }
    } else if (m_impl->fn_note_off) {
        note_off();
    }
}

void WasmDspPlugin::set_parameter(uint32_t param_id, float value) noexcept {
    if (!m_impl->loaded || !m_impl->fn_set_param) return;
    m3_SetGasLimit(m_impl->runtime, 50000.0);
    m3_CallV(m_impl->fn_set_param, param_id, value);
}

float WasmDspPlugin::get_parameter(uint32_t param_id) noexcept {
    if (!m_impl->loaded || !m_impl->fn_get_param) return 0.0f;
    M3Result r = m3_CallV(m_impl->fn_get_param, param_id);
    if (r != m3Err_none) return 0.0f;

    float val = 0.0f;
    m3_GetResultsV(m_impl->fn_get_param, &val);
    return val;
}

uint32_t WasmDspPlugin::get_num_parameters() const noexcept {
    if (!m_impl->loaded || !m_impl->fn_get_num_params) return 0;
    M3Result r = m3_CallV(m_impl->fn_get_num_params);
    if (r != m3Err_none) return 0;
    uint32_t count = 0;
    m3_GetResultsV(m_impl->fn_get_num_params, &count);
    return count;
}

std::string WasmDspPlugin::get_parameter_name(uint32_t param_id) const {
    if (!m_impl->loaded || !m_impl->fn_get_param_name) return "";
    M3Result r = m3_CallV(m_impl->fn_get_param_name, param_id);
    if (r != m3Err_none) return "";
    uint32_t str_offset = 0;
    m3_GetResultsV(m_impl->fn_get_param_name, &str_offset);
    size_t mem_size = 0;
    uint8_t* mem = m3_GetMemory(m_impl->module, &mem_size, 0);
    if (!mem || str_offset >= mem_size) return "";
    const char* str = reinterpret_cast<const char*>(mem + str_offset);
    size_t max_len = mem_size - str_offset;
    size_t len = strnlen(str, max_len);
    return std::string(str, len);
}

bool WasmDspPlugin::is_loaded() const noexcept {
    return m_impl->loaded;
}

bool WasmDspPlugin::has_fault() const noexcept {
    return m_impl->has_fault;
}

const char* WasmDspPlugin::last_error() const noexcept {
    return m_impl->last_error;
}

uint64_t WasmDspPlugin::trap_count() const noexcept {
    return m_impl->trap_count;
}

void WasmDspPlugin::clear_fault() noexcept {
    m_impl->has_fault = false;
    m_impl->consecutive_traps = 0;
    m_impl->last_error = "";
}

void WasmDspPlugin::set_gas_limit_per_frame(double gas) noexcept {
    if (gas > 0.0) m_impl->gas_limit_per_frame = gas;
}

double WasmDspPlugin::gas_limit_per_frame() const noexcept {
    return m_impl->gas_limit_per_frame;
}

} // namespace audio_core

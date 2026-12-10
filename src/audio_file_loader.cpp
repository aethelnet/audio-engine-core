#include "audio_core/sampling/audio_file_loader.hpp"
#include "audio_core/sampling/wav_reader.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif
#include "third_party/miniaudio/miniaudio.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace audio_core::sampling {

namespace {

std::string lowercase_ext(const std::string& filepath) {
    std::string ext = std::filesystem::path(filepath).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

uint16_t read_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

// IEEE 754 80-bit extended precision float -> double (used for AIFF COMM sampleRate)
double parse_ieee_extended_80(const uint8_t b[10]) noexcept {
    const int sign = (b[0] & 0x80) ? -1 : 1;
    const int exp = ((static_cast<int>(b[0] & 0x7F) << 8) | b[1]) - 16383;
    uint64_t mantissa = 0;
    for (int i = 2; i < 10; ++i) {
        mantissa = (mantissa << 8) | b[i];
    }
    if (exp == -16383 && mantissa == 0) return 0.0;
    const double val = std::ldexp(static_cast<double>(mantissa), exp - 63);
    return (sign < 0) ? -val : val;
}

// Native zero-dependency AIFF / AIFC reader (8/16/24/32-bit PCM & IEEE fl32, BE or sowt LE)
bool load_aiff_file(const std::string& filepath,
                    std::vector<std::vector<float>>& out_channels,
                    uint32_t& out_sample_rate) {
    std::ifstream f(filepath, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const std::streamsize file_sz = f.tellg();
    if (file_sz < 24 || file_sz > 512LL * 1024 * 1024) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(file_sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), file_sz)) return false;

    if (std::memcmp(buf.data(), "FORM", 4) != 0) return false;
    const bool is_aiff = (std::memcmp(buf.data() + 8, "AIFF", 4) == 0);
    const bool is_aifc = (std::memcmp(buf.data() + 8, "AIFC", 4) == 0);
    if (!is_aiff && !is_aifc) return false;

    uint16_t num_ch = 0;
    uint32_t num_frames = 0;
    uint16_t bits = 0;
    uint32_t sr = 0;
    char comp_id[5] = {'N', 'O', 'N', 'E', '\0'};
    bool has_comm = false;

    const uint8_t* ssnd_data = nullptr;
    size_t ssnd_bytes = 0;

    size_t pos = 12;
    while (pos + 8 <= buf.size()) {
        const uint8_t* id = buf.data() + pos;
        const uint32_t ck_sz = read_be32(buf.data() + pos + 4);
        const size_t data_pos = pos + 8;
        if (data_pos + ck_sz > buf.size()) break;

        if (std::memcmp(id, "COMM", 4) == 0 && ck_sz >= 18) {
            num_ch = read_be16(buf.data() + data_pos);
            num_frames = read_be32(buf.data() + data_pos + 2);
            bits = read_be16(buf.data() + data_pos + 6);
            const double sr_d = parse_ieee_extended_80(buf.data() + data_pos + 8);
            sr = (sr_d >= 4000.0 && sr_d <= 384000.0) ? static_cast<uint32_t>(std::llround(sr_d)) : 44100u;
            if (is_aifc && ck_sz >= 22) {
                std::memcpy(comp_id, buf.data() + data_pos + 18, 4);
            }
            has_comm = true;
        } else if (std::memcmp(id, "SSND", 4) == 0 && ck_sz >= 8) {
            const uint32_t offset = read_be32(buf.data() + data_pos);
            const size_t pcm_start = data_pos + 8 + offset;
            if (pcm_start <= data_pos + ck_sz) {
                ssnd_data = buf.data() + pcm_start;
                ssnd_bytes = (data_pos + ck_sz) - pcm_start;
            }
        }
        pos = data_pos + ck_sz + (ck_sz & 1u); // IFF 2-byte word alignment
    }

    if (!has_comm || !ssnd_data || num_ch == 0 || num_ch > 16 || num_frames == 0 || sr == 0) {
        return false;
    }

    const bool little_endian = (std::memcmp(comp_id, "sowt", 4) == 0);
    const bool is_float32 = (std::memcmp(comp_id, "fl32", 4) == 0 || std::memcmp(comp_id, "FL32", 4) == 0);
    const bool is_pcm = (std::memcmp(comp_id, "NONE", 4) == 0 || little_endian);
    if (!is_pcm && !is_float32) return false;

    const uint32_t bytes_per_sample = is_float32 ? 4u : ((bits + 7u) / 8u);
    if (bytes_per_sample < 1 || bytes_per_sample > 4) return false;

    const size_t max_avail_frames = ssnd_bytes / (static_cast<size_t>(num_ch) * bytes_per_sample);
    const uint32_t frames = static_cast<uint32_t>(std::min<size_t>(num_frames, max_avail_frames));
    if (frames == 0) return false;

    out_sample_rate = sr;
    out_channels.assign(num_ch, std::vector<float>(frames, 0.0f));

    const uint8_t* p = ssnd_data;
    for (uint32_t fr = 0; fr < frames; ++fr) {
        for (uint16_t ch = 0; ch < num_ch; ++ch) {
            float s = 0.0f;
            if (is_float32) {
                uint32_t u = read_be32(p);
                std::memcpy(&s, &u, sizeof(float));
                if (!std::isfinite(s)) s = 0.0f;
            } else if (bytes_per_sample == 1) {
                s = static_cast<float>(static_cast<int8_t>(p[0])) / 128.0f;
            } else if (bytes_per_sample == 2) {
                const uint16_t u = little_endian
                    ? static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8))
                    : read_be16(p);
                s = static_cast<float>(static_cast<int16_t>(u)) / 32768.0f;
            } else if (bytes_per_sample == 3) {
                int32_t v = 0;
                if (little_endian) {
                    v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) | (static_cast<int32_t>(p[2]) << 16);
                } else {
                    v = (static_cast<int32_t>(p[0]) << 16) | (static_cast<int32_t>(p[1]) << 8) | static_cast<int32_t>(p[2]);
                }
                if (v & 0x00800000) v |= ~0x00FFFFFF;
                s = static_cast<float>(v) / 8388608.0f;
            } else if (bytes_per_sample == 4) {
                const uint32_t u = little_endian
                    ? (static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                       (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24))
                    : read_be32(p);
                s = static_cast<float>(static_cast<int32_t>(u)) / 2147483648.0f;
            }
            out_channels[ch][fr] = s;
            p += bytes_per_sample;
        }
    }
    return true;
}

// Universal WAV / FLAC / MP3 decoder powered by vendored miniaudio (zero external deps!)
bool load_with_miniaudio(const std::string& filepath,
                         std::vector<std::vector<float>>& out_channels,
                         uint32_t& out_sample_rate) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_decoder decoder;
    if (ma_decoder_init_file(filepath.c_str(), &cfg, &decoder) != MA_SUCCESS) {
        return false;
    }

    const uint32_t nch = decoder.outputChannels;
    const uint32_t sr = decoder.outputSampleRate;
    if (nch == 0 || nch > 16 || sr == 0) {
        ma_decoder_uninit(&decoder);
        return false;
    }

    ma_uint64 est_frames = 0;
    const bool has_len = (ma_decoder_get_length_in_pcm_frames(&decoder, &est_frames) == MA_SUCCESS &&
                          est_frames > 0 && est_frames < 100ULL * 1024 * 1024);

    out_channels.assign(nch, {});
    if (has_len) {
        for (uint32_t c = 0; c < nch; ++c) {
            out_channels[c].reserve(static_cast<size_t>(est_frames));
        }
    }

    constexpr ma_uint64 kChunkFrames = 4096;
    std::vector<float> interleaved(static_cast<size_t>(kChunkFrames * nch));

    while (true) {
        ma_uint64 frames_read = 0;
        const ma_result res = ma_decoder_read_pcm_frames(&decoder, interleaved.data(), kChunkFrames, &frames_read);
        if (frames_read > 0) {
            for (ma_uint64 i = 0; i < frames_read; ++i) {
                const float* base = interleaved.data() + static_cast<size_t>(i * nch);
                for (uint32_t c = 0; c < nch; ++c) {
                    const float v = base[c];
                    out_channels[c].push_back(std::isfinite(v) ? v : 0.0f);
                }
            }
        }
        if (res != MA_SUCCESS || frames_read < kChunkFrames) {
            break;
        }
    }

    ma_decoder_uninit(&decoder);

    if (out_channels.empty() || out_channels[0].empty()) {
        out_channels.clear();
        return false;
    }
    out_sample_rate = sr;
    return true;
}

} // namespace

bool is_supported_audio_extension(const std::string& ext_lower) noexcept {
    return ext_lower == ".wav" || ext_lower == ".flac" || ext_lower == ".mp3" ||
           ext_lower == ".aif" || ext_lower == ".aiff";
}

bool is_sfz_extension(const std::string& ext_lower) noexcept {
    return ext_lower == ".sfz";
}

bool load_audio_file(const std::string& filepath,
                     std::vector<std::vector<float>>& out_channels,
                     uint32_t& out_sample_rate) {
    out_channels.clear();
    out_sample_rate = 0;
    if (filepath.empty()) return false;

    const std::string ext = lowercase_ext(filepath);

    // 1. Fast native WAV reader first (supports standard PCM 16/24/32 & float32)
    if (ext == ".wav") {
        if (WavReader::load_wav(filepath, out_channels, out_sample_rate) &&
            !out_channels.empty() && !out_channels[0].empty()) {
            return true;
        }
        out_channels.clear();
        // Fallback to miniaudio for exotic WAV subformats (WAVE_FORMAT_EXTENSIBLE, u-law, ADPCM, 8-bit)
        return load_with_miniaudio(filepath, out_channels, out_sample_rate);
    }

    // 2. Native AIFF / AIFC reader
    if (ext == ".aif" || ext == ".aiff") {
        if (load_aiff_file(filepath, out_channels, out_sample_rate)) {
            return true;
        }
        out_channels.clear();
    }

    // 3. Universal miniaudio decoder (FLAC, MP3, WAV fallback)
    return load_with_miniaudio(filepath, out_channels, out_sample_rate);
}

std::shared_ptr<AudioClip> load_audio_clip(const std::string& filepath, bool build_overview) {
    std::vector<std::vector<float>> channels;
    uint32_t sr = 48000;
    if (!load_audio_file(filepath, channels, sr) || channels.empty()) {
        return nullptr;
    }
    const uint32_t frames = static_cast<uint32_t>(channels[0].size());
    if (frames == 0) return nullptr;

    std::string label = std::filesystem::path(filepath).filename().string();
    auto clip = std::make_shared<AudioClip>(label, sr, 2, frames);
    std::copy(channels[0].begin(), channels[0].end(), clip->channel(0));
    const auto& src_r = (channels.size() > 1) ? channels[1] : channels[0];
    std::copy(src_r.begin(), src_r.end(), clip->channel(1));
    clip->slices().clear();
    clip->slices().push_back({0, 0, frames, 1.0f, 0});
    if (build_overview) {
        clip->rebuild_overview();
    }
    return clip;
}

} // namespace audio_core::sampling

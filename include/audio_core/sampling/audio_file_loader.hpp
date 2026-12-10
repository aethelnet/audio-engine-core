#pragma once

#include "audio_core/sampling/audio_clip.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace audio_core::sampling {

// Returns true for supported standalone audio file extensions (lowercase, with leading dot):
// .wav, .flac, .mp3, .aif, .aiff
[[nodiscard]] bool is_supported_audio_extension(const std::string& ext_lower) noexcept;

// Returns true for ".sfz" (lowercase)
[[nodiscard]] bool is_sfz_extension(const std::string& ext_lower) noexcept;

// Decodes WAV, FLAC, MP3, or AIFF/AIFC into planar float channels [-1.0 .. +1.0]
// preserving the file's native channel count and sample rate.
[[nodiscard]] bool load_audio_file(const std::string& filepath,
                                   std::vector<std::vector<float>>& out_channels,
                                   uint32_t& out_sample_rate);

// High-level helper: decodes any supported audio file into a stereo (2-channel) AudioClip.
// Set build_overview = false for fast bulk multisample loading (e.g. 500-region SFZ kits);
// call clip->rebuild_overview() lazily when displaying in the Sample Editor.
[[nodiscard]] std::shared_ptr<AudioClip> load_audio_clip(const std::string& filepath,
                                                         bool build_overview = true);

} // namespace audio_core::sampling

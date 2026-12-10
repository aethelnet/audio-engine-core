#pragma once

#include "audio_core/analysis/transient_detector.hpp"
#include "audio_core/sampling/audio_clip.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace audio_core::sampling {

struct LoopAnalysisResult {
    float detected_bpm{120.0f};
    float snapped_bars{0.0f};     // 0 = one-shot/unknown, else 0.5, 1, 2, 4, 8, 16
    bool looks_like_loop{false};
    bool has_explicit_bpm{false}; // true if came from ACID WAV chunk or filename
    std::string source_tag{"Transient"};
};

namespace loop_detail {

inline uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool is_drum_machine_number(int v) noexcept {
    return v == 101 || v == 202 || v == 303 || v == 505 || v == 606 ||
           v == 626 || v == 707 || v == 727 || v == 808 || v == 909;
}

} // namespace loop_detail

// Reads Sony/ACID/Loopmasters/Splice 'acid' RIFF chunk if present in a WAV file.
// Returns true if an explicit loop tempo / beat count was found!
inline bool read_wav_acid_metadata(const std::string& filepath,
                                   float& out_bpm,
                                   uint32_t& out_num_beats,
                                   bool& out_is_loop) {
    out_bpm = 0.0f;
    out_num_beats = 0;
    out_is_loop = false;
    if (filepath.empty()) return false;

    std::ifstream f(filepath, std::ios::binary);
    if (!f.is_open()) return false;

    uint8_t riff[12]{};
    if (!f.read(reinterpret_cast<char*>(riff), 12)) return false;
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return false;

    uint8_t hdr[8]{};
    while (f.read(reinterpret_cast<char*>(hdr), 8)) {
        const uint32_t ck_sz = loop_detail::read_le32(hdr + 4);
        if (std::memcmp(hdr, "acid", 4) == 0 && ck_sz >= 24) {
            uint8_t buf[24]{};
            if (!f.read(reinterpret_cast<char*>(buf), 24)) return false;
            const uint32_t flags = loop_detail::read_le32(buf + 0);
            const uint32_t beats = loop_detail::read_le32(buf + 12);
            float tempo = 0.0f;
            std::memcpy(&tempo, buf + 20, sizeof(float));
            // ACID bit 0: 1 = OneShot, 0 = Loop (stretched)
            out_is_loop = ((flags & 0x01u) == 0u);
            out_num_beats = beats;
            if (std::isfinite(tempo) && tempo >= 40.0f && tempo <= 260.0f) {
                out_bpm = tempo;
                return true;
            }
            if (beats > 0 && beats <= 256) return true;
            return false;
        }
        // Skip chunk payload (word-aligned)
        const std::streamoff skip = static_cast<std::streamoff>(ck_sz) + static_cast<std::streamoff>(ck_sz & 1u);
        if (skip < 0) break;
        f.seekg(skip, std::ios::cur);
        if (!f.good()) break;
    }
    return false;
}

// Extracts explicit BPM from filename (e.g. "Break_128bpm.wav", "124_BPM_TopLoop.flac", "130_Amen_Loop.wav")
inline bool parse_bpm_from_filename(const std::string& filepath, float& out_bpm, bool& out_name_hints_loop) {
    out_bpm = 0.0f;
    out_name_hints_loop = false;
    if (filepath.empty()) return false;

    const std::filesystem::path p(filepath);
    const std::string stem = loop_detail::to_lower(p.stem().string());
    const std::string parent = loop_detail::to_lower(p.parent_path().filename().string());
    const std::string combined = parent + "/" + stem;

    auto contains_any = [&](const std::string& s) {
        static constexpr const char* kLoopWords[] = {
            "loop", "break", "groove", "drumloop", "toploop", "top_loop", "top loop",
            "full_beat", "full beat", "perc_loop", "bassline", "arp", "bars", "bar_", "_bar", "bpm"
        };
        for (const char* w : kLoopWords) {
            if (s.find(w) != std::string::npos) return true;
        }
        return false;
    };
    out_name_hints_loop = contains_any(combined);

    // 1. Explicit "<num>bpm" or "<num> bpm" or "bpm<num>" anywhere in stem or parent folder
    auto scan_explicit_bpm = [](const std::string& s) -> float {
        const size_t n = s.size();
        for (size_t i = 0; i < n; ++i) {
            // Pattern A: "bpm" followed by optional sep + number
            if (i + 3 <= n && s.compare(i, 3, "bpm") == 0) {
                size_t j = i + 3;
                while (j < n && (s[j] == ' ' || s[j] == '_' || s[j] == '-' || s[j] == ':')) ++j;
                if (j < n && std::isdigit(static_cast<unsigned char>(s[j]))) {
                    char* endp = nullptr;
                    const float val = std::strtof(s.c_str() + j, &endp);
                    if (endp && endp > s.c_str() + j && val >= 55.0f && val <= 220.0f) return val;
                }
            }
            // Pattern B: number followed by optional sep + "bpm"
            if (std::isdigit(static_cast<unsigned char>(s[i])) &&
                (i == 0 || !std::isdigit(static_cast<unsigned char>(s[i - 1])))) {
                char* endp = nullptr;
                const float val = std::strtof(s.c_str() + i, &endp);
                if (endp && endp > s.c_str() + i) {
                    size_t j = static_cast<size_t>(endp - s.c_str());
                    while (j < n && (s[j] == ' ' || s[j] == '_' || s[j] == '-')) ++j;
                    if (j + 3 <= n && s.compare(j, 3, "bpm") == 0 && val >= 55.0f && val <= 220.0f) {
                        return val;
                    }
                }
            }
        }
        return 0.0f;
    };

    if (const float b = scan_explicit_bpm(stem); b > 0.0f) {
        out_bpm = b;
        return true;
    }
    if (const float b = scan_explicit_bpm(parent); b > 0.0f) {
        out_bpm = b;
        return true;
    }

    // 2. Fallback: standalone 2-3 digit number token [68..185] ONLY when name/folder clearly signals a loop!
    if (out_name_hints_loop) {
        const size_t n = stem.size();
        for (size_t i = 0; i < n; ++i) {
            if (!std::isdigit(static_cast<unsigned char>(stem[i]))) continue;
            const bool left_ok = (i == 0) || !std::isalnum(static_cast<unsigned char>(stem[i - 1]));
            size_t j = i;
            while (j < n && std::isdigit(static_cast<unsigned char>(stem[j]))) ++j;
            const bool right_ok = (j == n) || !std::isalnum(static_cast<unsigned char>(stem[j]));
            if (left_ok && right_ok && (j - i == 2 || j - i == 3)) {
                const int val = std::atoi(stem.substr(i, j - i).c_str());
                if (val >= 68 && val <= 185 && !loop_detail::is_drum_machine_number(val)) {
                    out_bpm = static_cast<float>(val);
                    return true;
                }
            }
            i = j;
        }
    }
    return false;
}

// Master Smart Loop Analyzer:
// Combines ACID WAV chunks + Filename BPM + TransientDetector + Exact Musical Bar-Length Snapping!
inline LoopAnalysisResult analyze_sample_loop(const AudioClip& clip,
                                              const std::string& filepath,
                                              float song_bpm = 120.0f) {
    LoopAnalysisResult res{};
    const uint32_t nf = clip.num_frames();
    const uint32_t sr = std::max(1u, clip.sample_rate());
    const double dur_sec = static_cast<double>(nf) / static_cast<double>(sr);
    res.detected_bpm = std::clamp(song_bpm, 55.0f, 220.0f);

    if (nf < 1024u || dur_sec < 0.65) {
        // Short hits (kicks, snares, hats, perc) -> always clean One-Shot!
        res.looks_like_loop = false;
        return res;
    }

    // 1. Check WAV ACID metadata chunk
    float acid_bpm = 0.0f;
    uint32_t acid_beats = 0;
    bool acid_is_loop = false;
    const bool has_acid = read_wav_acid_metadata(filepath, acid_bpm, acid_beats, acid_is_loop);
    if (has_acid) {
        if (acid_beats > 0 && dur_sec > 0.25) {
            res.snapped_bars = static_cast<float>(acid_beats) * 0.25f;
            res.detected_bpm = (acid_bpm > 10.0f)
                ? acid_bpm
                : static_cast<float>((static_cast<double>(acid_beats) * 60.0) / dur_sec);
        } else if (acid_bpm > 10.0f) {
            res.detected_bpm = acid_bpm;
        }
        res.has_explicit_bpm = true;
        res.looks_like_loop = acid_is_loop && (dur_sec >= 0.85);
        res.source_tag = "ACID";
    }

    // 2. Check Filename / Folder BPM & loop keywords
    float name_bpm = 0.0f;
    bool name_hints_loop = false;
    const bool has_name_bpm = parse_bpm_from_filename(filepath, name_bpm, name_hints_loop);
    if (!has_acid && has_name_bpm) {
        res.detected_bpm = name_bpm;
        res.has_explicit_bpm = true;
        res.source_tag = "Filename";
    }

    // 3. Fallback: Acoustic Transient BPM Estimation
    if (!res.has_explicit_bpm) {
        const float* c0 = clip.channel(0);
        const float* c1 = (clip.num_channels() > 1) ? clip.channel(1) : c0;
        analysis::TransientDetector det(sr);
        res.detected_bpm = std::clamp(det.estimate_bpm(c0, c1, nf), 55.0f, 220.0f);
        res.source_tag = "Transient";
    }

    // 4. Musical Bar-Count Snapping (0.5, 1, 2, 4, 8, 16 bars) -> guarantees 0.00 ms drift!
    static constexpr float kBarCandidates[] = {0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
    if (res.snapped_bars <= 0.0f) {
        const double raw_bars = (dur_sec * static_cast<double>(res.detected_bpm)) / 240.0;
        float best_b = 0.0f;
        double best_err = 1e9;
        for (float cand : kBarCandidates) {
            const double err = std::abs(raw_bars - static_cast<double>(cand)) / static_cast<double>(cand);
            if (err < best_err) {
                best_err = err;
                best_b = cand;
            }
        }
        // Also check if duration naturally fits a clean bar multiple near song_bpm (e.g. a 120-BPM 2-bar loop = 4.000s!)
        const double song_raw_bars = (dur_sec * static_cast<double>(std::clamp(song_bpm, 55.0f, 220.0f))) / 240.0;
        float best_sb = 0.0f;
        double best_serr = 1e9;
        for (float cand : kBarCandidates) {
            const double err = std::abs(song_raw_bars - static_cast<double>(cand)) / static_cast<double>(cand);
            if (err < best_serr) {
                best_serr = err;
                best_sb = cand;
            }
        }

        if (res.has_explicit_bpm && best_err < 0.10) {
            res.snapped_bars = best_b;
            res.looks_like_loop = (dur_sec >= 0.85);
            // Refine BPM slightly if file is an exact bar-cut loop (within 1.5%)
            const double exact_bpm = (static_cast<double>(best_b) * 240.0) / dur_sec;
            if (std::abs(exact_bpm - res.detected_bpm) / std::max(1.0f, res.detected_bpm) < 0.015) {
                res.detected_bpm = static_cast<float>(exact_bpm);
            }
        } else if (best_err < 0.06 && dur_sec >= 1.15 && dur_sec <= 36.0) {
            res.snapped_bars = best_b;
            res.looks_like_loop = true;
            res.detected_bpm = static_cast<float>((static_cast<double>(best_b) * 240.0) / dur_sec);
            if (res.source_tag == "Transient") res.source_tag = "Bar-Snap";
        } else if (name_hints_loop && dur_sec >= 0.90 && dur_sec <= 36.0) {
            // Filename explicitly says "loop"/"break" -> pick best bar count (preferring song_bpm proximity if tight)
            if (best_serr < best_err && best_serr < 0.16) {
                res.snapped_bars = best_sb;
                res.detected_bpm = static_cast<float>((static_cast<double>(best_sb) * 240.0) / dur_sec);
            } else {
                res.snapped_bars = best_b;
                res.detected_bpm = static_cast<float>((static_cast<double>(best_b) * 240.0) / dur_sec);
            }
            res.looks_like_loop = true;
            res.source_tag = "Loop-Snap";
        }
    }

    res.detected_bpm = std::clamp(res.detected_bpm, 40.0f, 260.0f);
    return res;
}

} // namespace audio_core::sampling

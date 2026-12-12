#pragma once

#include "audio_core/sequencer/step_sequencer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(AETHEL_HAS_ZLIB)
#include <zlib.h>
#endif

namespace aethel_groove {

// ============================================================================
// Native Renoise (.xrns Song & .xrni Instrument) ZIP + XML Importer
// - Pure C++ ZIP Central Directory reader (Stored + ZLIB Deflate)
// - Lightweight recursive-descent XML DOM (safe nested tag parsing)
// - Extracts embedded .flac/.wav/.aif/.mp3 samples to persistent cache + SFZ
// - Reconstructs Renoise Slice Markers, Keyzones, Loops, Mute Groups,
//   Instrument FX Chains (0..3 -> SFZ output=1..4), Instrument Phrases (Z01..Z08),
//   Track Airwindows Plugins + exact Parameter knob values, Multi-Stage FX Racks,
//   Polyphonic Patterns (auto-splitting >64-line patterns) & Song Sequence Chain!
// ============================================================================
namespace renoise_detail {

inline uint16_t rd16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t rd32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline std::string trim_ws(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

inline std::string sanitize_slug(const std::string& s, size_t max_len = 36) {
    std::string out;
    out.reserve(std::min(s.size(), max_len));
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ' || c == '.') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        }
        if (out.size() >= max_len) break;
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string("renoise") : out;
}

inline uint64_t fnv1a_64(const std::string& s) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

inline std::string unescape_xml(const std::string& s) {
    if (s.find('&') == std::string::npos) return s;
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            const size_t semi = s.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 10) {
                const std::string ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi; continue; }
                if (!ent.empty() && ent[0] == '#') {
                    int cp = 0;
                    if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')) {
                        cp = static_cast<int>(std::strtol(ent.c_str() + 2, nullptr, 16));
                    } else {
                        cp = std::atoi(ent.c_str() + 1);
                    }
                    if (cp >= 0x20 && cp <= 0x7E) {
                        out.push_back(static_cast<char>(cp));
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

// Decode Base64 to raw bytes (for VST2 <ParameterChunk> fallback)
inline std::vector<uint8_t> decode_base64(const std::string& in) {
    static constexpr int8_t kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    std::vector<uint8_t> out;
    out.reserve((in.size() * 3) / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (c == '=') break;
        const int8_t v = kDec[c];
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

// ============================================================================
// Pure C++ ZIP Archive Reader (Stored + ZLIB Raw Deflate)
// ============================================================================
class RenoiseZipArchive {
public:
    struct Entry {
        std::string name;
        uint16_t method{0};
        uint32_t comp_size{0};
        uint32_t uncomp_size{0};
        uint32_t local_header_off{0};
    };

    bool open(const std::string& filepath) {
        m_entries.clear();
        m_data.clear();
        std::ifstream f(filepath, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const auto sz = f.tellg();
        if (sz < 22 || sz > (512LL * 1024LL * 1024LL)) return false;
        f.seekg(0, std::ios::beg);
        m_data.resize(static_cast<size_t>(sz));
        if (!f.read(reinterpret_cast<char*>(m_data.data()), sz)) return false;

        // Locate End-of-Central-Directory signature (0x06054b50)
        const size_t min_pos = (m_data.size() > 65557u) ? (m_data.size() - 65557u) : 0u;
        size_t eocd = std::string::npos;
        for (size_t p = m_data.size() - 22u; ; --p) {
            if (rd32_le(m_data.data() + p) == 0x06054b50u) {
                eocd = p;
                break;
            }
            if (p == min_pos) break;
        }
        if (eocd == std::string::npos) return false;

        const uint16_t total_entries = rd16_le(m_data.data() + eocd + 10);
        const uint32_t cd_size = rd32_le(m_data.data() + eocd + 12);
        const uint32_t cd_off = rd32_le(m_data.data() + eocd + 16);
        if (static_cast<size_t>(cd_off) + static_cast<size_t>(cd_size) > m_data.size()) return false;

        size_t pos = cd_off;
        for (uint16_t i = 0; i < total_entries && pos + 46 <= m_data.size(); ++i) {
            if (rd32_le(m_data.data() + pos) != 0x02014b50u) break;
            Entry e{};
            e.method = rd16_le(m_data.data() + pos + 10);
            e.comp_size = rd32_le(m_data.data() + pos + 20);
            e.uncomp_size = rd32_le(m_data.data() + pos + 24);
            const uint16_t name_len = rd16_le(m_data.data() + pos + 28);
            const uint16_t extra_len = rd16_le(m_data.data() + pos + 30);
            const uint16_t comment_len = rd16_le(m_data.data() + pos + 32);
            e.local_header_off = rd32_le(m_data.data() + pos + 42);
            if (pos + 46u + name_len > m_data.size()) break;
            e.name.assign(reinterpret_cast<const char*>(m_data.data() + pos + 46), name_len);
            for (char& ch : e.name) {
                if (ch == '\\') ch = '/';
            }
            m_entries.push_back(std::move(e));
            pos += 46u + name_len + extra_len + comment_len;
        }
        return !m_entries.empty();
    }

    const std::vector<Entry>& entries() const noexcept { return m_entries; }

    const Entry* find(const std::string& name) const noexcept {
        for (const auto& e : m_entries) {
            if (e.name == name) return &e;
        }
        return nullptr;
    }

    bool extract_bytes(const Entry& e, std::vector<uint8_t>& out) const {
        out.clear();
        const size_t lh = e.local_header_off;
        if (lh + 30u > m_data.size()) return false;
        if (rd32_le(m_data.data() + lh) != 0x04034b50u) return false;
        const uint16_t fn_len = rd16_le(m_data.data() + lh + 26);
        const uint16_t ex_len = rd16_le(m_data.data() + lh + 28);
        const size_t data_off = lh + 30u + fn_len + ex_len;
        if (data_off + e.comp_size > m_data.size()) return false;

        if (e.method == 0u) {
            out.assign(m_data.begin() + static_cast<std::ptrdiff_t>(data_off),
                       m_data.begin() + static_cast<std::ptrdiff_t>(data_off + e.comp_size));
            return true;
        }
        if (e.method == 8u) {
#if defined(AETHEL_HAS_ZLIB)
            z_stream zs{};
            zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(m_data.data() + data_off));
            zs.avail_in = static_cast<uInt>(e.comp_size);
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;

            out.resize(std::max<size_t>(e.uncomp_size, 256u));
            size_t total_out = 0;
            int ret = Z_OK;
            while (ret == Z_OK) {
                if (total_out >= out.size()) {
                    out.resize(out.size() * 2u + 4096u);
                }
                zs.next_out = reinterpret_cast<Bytef*>(out.data() + total_out);
                zs.avail_out = static_cast<uInt>(out.size() - total_out);
                ret = inflate(&zs, Z_NO_FLUSH);
                total_out = zs.total_out;
                if (ret == Z_STREAM_END) break;
                if (ret != Z_OK && ret != Z_BUF_ERROR) {
                    inflateEnd(&zs);
                    out.clear();
                    return false;
                }
                if (zs.avail_in == 0 && ret == Z_BUF_ERROR) break;
            }
            inflateEnd(&zs);
            out.resize(total_out);
            return (ret == Z_STREAM_END || total_out == e.uncomp_size);
#else
            return false;
#endif
        }
        return false;
    }

    bool extract_string(const std::string& name, std::string& out) const {
        const Entry* e = find(name);
        if (!e) return false;
        std::vector<uint8_t> bytes;
        if (!extract_bytes(*e, bytes)) return false;
        out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return true;
    }

    bool extract_to_file(const Entry& e, const std::filesystem::path& dst) const {
        std::vector<uint8_t> bytes;
        if (!extract_bytes(e, bytes)) return false;
        std::error_code ec;
        std::filesystem::create_directories(dst.parent_path(), ec);
        std::ofstream f(dst, std::ios::binary);
        if (!f.is_open()) return false;
        if (!bytes.empty()) {
            f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        return f.good();
    }

private:
    std::vector<uint8_t> m_data;
    std::vector<Entry> m_entries;
};

// ============================================================================
// Lightweight Safe Recursive-Descent XML DOM
// ============================================================================
struct XmlNode {
    std::string tag;
    std::unordered_map<std::string, std::string> attrs;
    std::string text;
    std::vector<XmlNode> children;

    const XmlNode* child(const char* name) const noexcept {
        for (const auto& c : children) {
            if (c.tag == name) return &c;
        }
        return nullptr;
    }

    const XmlNode* path(const char* slash_path) const noexcept {
        const XmlNode* cur = this;
        const char* p = slash_path;
        while (cur && p && *p) {
            const char* sl = std::strchr(p, '/');
            const std::string seg = sl ? std::string(p, static_cast<size_t>(sl - p)) : std::string(p);
            const XmlNode* nxt = nullptr;
            for (const auto& c : cur->children) {
                if (c.tag == seg) { nxt = &c; break; }
            }
            cur = nxt;
            if (!sl) break;
            p = sl + 1;
        }
        return cur;
    }

    std::string child_text(const char* name, const std::string& def = "") const {
        const XmlNode* c = child(name);
        return c ? trim_ws(c->text) : def;
    }

    std::string path_text(const char* slash_path, const std::string& def = "") const {
        const XmlNode* c = path(slash_path);
        return c ? trim_ws(c->text) : def;
    }

    std::string attr(const char* name, const std::string& def = "") const {
        auto it = attrs.find(name);
        return (it != attrs.end()) ? it->second : def;
    }
};

class XmlParser {
public:
    explicit XmlParser(const std::string& src) : m_src(src) {}

    bool parse(XmlNode& root) {
        m_pos = 0;
        skip_misc();
        if (m_pos >= m_src.size() || m_src[m_pos] != '<') return false;
        return parse_element(root, 0);
    }

private:
    static constexpr int kMaxDepth = 64;
    const std::string& m_src;
    size_t m_pos{0};

    void skip_ws() noexcept {
        while (m_pos < m_src.size() && std::isspace(static_cast<unsigned char>(m_src[m_pos]))) ++m_pos;
    }

    void skip_misc() noexcept {
        while (m_pos < m_src.size()) {
            skip_ws();
            if (m_pos + 1 < m_src.size() && m_src[m_pos] == '<' && m_src[m_pos + 1] == '?') {
                const size_t end = m_src.find("?>", m_pos + 2);
                m_pos = (end == std::string::npos) ? m_src.size() : (end + 2);
            } else if (m_pos + 3 < m_src.size() && m_src.compare(m_pos, 4, "<!--") == 0) {
                const size_t end = m_src.find("-->", m_pos + 4);
                m_pos = (end == std::string::npos) ? m_src.size() : (end + 3);
            } else if (m_pos + 8 < m_src.size() && m_src.compare(m_pos, 9, "<!DOCTYPE") == 0) {
                const size_t end = m_src.find('>', m_pos + 9);
                m_pos = (end == std::string::npos) ? m_src.size() : (end + 1);
            } else {
                break;
            }
        }
    }

    std::string read_name() {
        const size_t start = m_pos;
        while (m_pos < m_src.size()) {
            const unsigned char c = static_cast<unsigned char>(m_src[m_pos]);
            if (std::isalnum(c) || c == '_' || c == '-' || c == ':' || c == '.') ++m_pos;
            else break;
        }
        return m_src.substr(start, m_pos - start);
    }

    bool parse_element(XmlNode& node, int depth) {
        if (depth > kMaxDepth || m_pos >= m_src.size() || m_src[m_pos] != '<') return false;
        ++m_pos; // '<'
        node.tag = read_name();
        if (node.tag.empty()) return false;

        // Parse attributes
        while (m_pos < m_src.size()) {
            skip_ws();
            if (m_pos >= m_src.size()) return false;
            if (m_src[m_pos] == '/' && m_pos + 1 < m_src.size() && m_src[m_pos + 1] == '>') {
                m_pos += 2;
                return true;
            }
            if (m_src[m_pos] == '>') {
                ++m_pos;
                break;
            }
            std::string k = read_name();
            if (k.empty()) { ++m_pos; continue; }
            skip_ws();
            std::string v;
            if (m_pos < m_src.size() && m_src[m_pos] == '=') {
                ++m_pos;
                skip_ws();
                if (m_pos < m_src.size() && (m_src[m_pos] == '"' || m_src[m_pos] == '\'')) {
                    const char q = m_src[m_pos++];
                    const size_t vs = m_pos;
                    const size_t ve = m_src.find(q, vs);
                    if (ve == std::string::npos) return false;
                    v = unescape_xml(m_src.substr(vs, ve - vs));
                    m_pos = ve + 1;
                }
            }
            node.attrs[std::move(k)] = std::move(v);
        }

        // Parse children & text until matching </tag>
        while (m_pos < m_src.size()) {
            const size_t lt = m_src.find('<', m_pos);
            if (lt == std::string::npos) {
                node.text += unescape_xml(m_src.substr(m_pos));
                m_pos = m_src.size();
                return true;
            }
            if (lt > m_pos) {
                node.text += unescape_xml(m_src.substr(m_pos, lt - m_pos));
                m_pos = lt;
            }
            if (m_pos + 1 < m_src.size() && m_src[m_pos + 1] == '/') {
                const size_t gt = m_src.find('>', m_pos + 2);
                m_pos = (gt == std::string::npos) ? m_src.size() : (gt + 1);
                return true;
            }
            if (m_pos + 3 < m_src.size() && m_src.compare(m_pos, 4, "<!--") == 0) {
                const size_t end = m_src.find("-->", m_pos + 4);
                m_pos = (end == std::string::npos) ? m_src.size() : (end + 3);
                continue;
            }
            if (m_pos + 8 < m_src.size() && m_src.compare(m_pos, 9, "<![CDATA[") == 0) {
                const size_t end = m_src.find("]]>", m_pos + 9);
                if (end == std::string::npos) { m_pos = m_src.size(); return true; }
                node.text += m_src.substr(m_pos + 9, end - (m_pos + 9));
                m_pos = end + 3;
                continue;
            }
            if (m_pos + 1 < m_src.size() && m_src[m_pos + 1] == '?') {
                const size_t end = m_src.find("?>", m_pos + 2);
                m_pos = (end == std::string::npos) ? m_src.size() : (end + 2);
                continue;
            }
            XmlNode child_node;
            if (!parse_element(child_node, depth + 1)) return false;
            node.children.push_back(std::move(child_node));
        }
        return true;
    }
};

// Parse Renoise note token ("C-4" -> 48, "D#3" -> 39, "OFF" -> -2, "---" -> -1)
inline int parse_renoise_note_token(const std::string& tok) noexcept {
    if (tok.size() < 3) return -1;
    if (tok == "OFF") return -2;
    if (tok == "---" || tok == "...") return -1;
    int pc = -1;
    switch (std::toupper(static_cast<unsigned char>(tok[0]))) {
        case 'C': pc = 0; break; case 'D': pc = 2; break; case 'E': pc = 4; break;
        case 'F': pc = 5; break; case 'G': pc = 7; break; case 'A': pc = 9; break;
        case 'B': pc = 11; break; default: return -1;
    }
    if (tok[1] == '#') pc += 1;
    else if (tok[1] == 'b') pc -= 1;
    if (!std::isdigit(static_cast<unsigned char>(tok[2]))) return -1;
    const int oct = tok[2] - '0';
    return std::clamp(oct * 12 + pc, 0, 127);
}

inline int parse_hex_opt(const std::string& tok, int def = -1) noexcept {
    if (tok.empty() || tok == ".." || tok == "--") return def;
    char* endp = nullptr;
    const long v = std::strtol(tok.c_str(), &endp, 16);
    if (!endp || endp == tok.c_str()) return def;
    return static_cast<int>(v);
}

} // namespace renoise_detail

// ============================================================================
// Parsed Renoise Song / Instrument Intermediate Model
// ============================================================================
struct RenoisePluginRef {
    std::string tag;          // AudioPluginDevice, DelayDevice, ReverbDevice, ...
    std::string identifier;   // e.g. "DrumSlam", "ToTape6", "Gatelope", "PocketVerbs"
    std::string display_name; // e.g. "VST: airwindows: DrumSlam"
    bool active{true};
    std::vector<float> params;
};

struct RenoiseSampleDef {
    int sample_idx{0};
    std::string name;
    std::string extracted_path;
    bool is_alias{false};
    float volume{1.0f};
    float pan{0.5f};
    int transpose{0};
    int finetune{0};
    int lokey{0};
    int hikey{119};
    int base_note{48};
    int lovel{0};
    int hivel{127};
    bool one_shot{false};
    std::string loop_mode{"Off"};
    uint32_t loop_start{0};
    uint32_t loop_end{0};
    int mute_group{-1};
    int device_chain_idx{-1};
    std::vector<uint32_t> slice_markers;
};

struct RenoiseFxChainDef {
    std::string name;
    bool muted{false};
    float volume{1.0f};
    float pan{0.5f};
    std::vector<RenoisePluginRef> plugins;
};

struct RenoiseInstrumentDef {
    int index{0};
    std::string name;
    std::vector<RenoiseSampleDef> samples;
    std::vector<RenoiseFxChainDef> fx_chains;
    std::vector<audio_core::sequencer::RtPhrase> phrases;
    std::string generated_sfz_path;
};

struct RenoiseTrackDef {
    int index{0};
    std::string name;
    bool muted{false};
    bool solo{false};
    float volume{1.0f};
    float pan{0.5f};
    int visible_cols{1};
    std::vector<RenoisePluginRef> plugins;
};

struct RenoiseNoteEv {
    int line{0};
    int col{0};
    int note{-1};       // -2 = OFF, >=0 = Renoise MIDI (C-4 = 48)
    int instrument{-1};
    float velocity{0.90f};
    float delay{0.0f};
};

struct RenoisePatternDef {
    int num_lines{64};
    std::vector<std::vector<RenoiseNoteEv>> track_events;
};

struct RenoiseSongDef {
    std::string name;
    float bpm{120.0f};
    int lpb{4};
    std::string cache_dir;
    std::vector<RenoiseInstrumentDef> instruments;
    std::vector<RenoiseTrackDef> tracks;
    std::vector<RenoisePluginRef> master_plugins;
    std::vector<RenoisePatternDef> patterns;
    std::vector<int> sequence;
};

namespace renoise_detail {

inline void parse_devices_node(const XmlNode* devices_node, std::vector<RenoisePluginRef>& out) {
    if (!devices_node) return;
    for (const auto& d : devices_node->children) {
        if (d.tag == "TrackMixerDevice" || d.tag == "MasterTrackMixerDevice" ||
            d.tag == "SendTrackMixerDevice" || d.tag == "SampleMixerDevice") {
            continue;
        }
        RenoisePluginRef ref{};
        ref.tag = d.tag;
        const std::string act_s = d.path_text("IsActive/Value", "1.0");
        ref.active = (std::strtof(act_s.c_str(), nullptr) > 0.5f);

        if (d.tag == "AudioPluginDevice") {
            ref.identifier = d.child_text("PluginIdentifier");
            ref.display_name = d.child_text("PluginDisplayName");
            if (const XmlNode* pnode = d.child("Parameters")) {
                for (const auto& p : pnode->children) {
                    if (p.tag == "Parameter") {
                        const std::string vs = p.child_text("Value");
                        if (!vs.empty()) {
                            ref.params.push_back(std::clamp(std::strtof(vs.c_str(), nullptr), 0.0f, 1.0f));
                        }
                    }
                }
            }
            // Fallback: decode Airwindows VST2 raw little-endian float[] ParameterChunk
            if (ref.params.empty()) {
                const std::string chunk_b64 = d.child_text("ParameterChunk");
                if (!chunk_b64.empty()) {
                    const auto raw = decode_base64(chunk_b64);
                    if (raw.size() >= 4 && (raw.size() % 4 == 0) && raw.size() <= 256) {
                        const size_t nf = raw.size() / 4u;
                        bool all_unit = true;
                        std::vector<float> vals(nf, 0.0f);
                        for (size_t i = 0; i < nf; ++i) {
                            float v = 0.0f;
                            std::memcpy(&v, raw.data() + i * 4u, 4u);
                            if (!std::isfinite(v) || v < -0.05f || v > 1.05f) { all_unit = false; break; }
                            vals[i] = std::clamp(v, 0.0f, 1.0f);
                        }
                        if (all_unit) ref.params = std::move(vals);
                    }
                }
            }
        } else {
            ref.identifier = d.tag;
            ref.display_name = d.child_text("CustomDeviceName", d.tag);
        }
        out.push_back(std::move(ref));
    }
}

inline audio_core::sequencer::RtPhrase parse_phrase_node(const XmlNode& ph_node) {
    audio_core::sequencer::RtPhrase out{};
    out.clear();
    const std::string nm = ph_node.child_text("Name", "RenoisePhrase");
    out.set_name(nm.c_str());
    const int nl = std::atoi(ph_node.child_text("NumberOfLines", "16").c_str());
    const int lpb = std::atoi(ph_node.child_text("LPB", "4").c_str());
    const std::string loop_s = ph_node.child_text("Looping", "true");
    const int cols = std::atoi(ph_node.child_text("VisibleNoteColumns", "1").c_str());
    const int base_note = std::clamp(std::atoi(ph_node.child_text("BaseNote", "48").c_str()), 0, 127);
    const bool is_direct = (ph_node.child_text("KeyTracking", "Transpose") == "None");

    out.num_lines = std::clamp<uint32_t>(nl > 0 ? static_cast<uint32_t>(nl) : 16u, 1u, audio_core::sequencer::RtPhrase::kMaxLines);
    out.lpb = std::clamp<uint8_t>(lpb > 0 ? static_cast<uint8_t>(lpb) : 4u, 1u, 16u);
    out.loop = (loop_s != "false" && loop_s != "0");
    out.num_cols = std::clamp<uint8_t>(cols > 0 ? static_cast<uint8_t>(cols) : 1u, 1u, 4u);
    out.mode = is_direct ? audio_core::sequencer::PhraseMode::Direct : audio_core::sequencer::PhraseMode::Transposed;
    out.gate = 0.90f;

    uint8_t max_col = out.num_cols;
    if (const XmlNode* lines_n = ph_node.child("Lines")) {
        for (const auto& ln : lines_n->children) {
            if (ln.tag != "Line") continue;
            const int li = std::atoi(ln.attr("index", "-1").c_str());
            if (li < 0 || static_cast<uint32_t>(li) >= out.num_lines) continue;
            if (const XmlNode* ncs = ln.child("NoteColumns")) {
                size_t col = 0;
                for (const auto& nc : ncs->children) {
                    if (nc.tag != "NoteColumn") continue;
                    if (col >= audio_core::sequencer::PhraseSlotLine::kMaxCols) break;
                    const int parsed = parse_renoise_note_token(nc.child_text("Note"));
                    if (parsed == -2) {
                        out.set_off(static_cast<uint32_t>(li), col);
                    } else if (parsed >= 0) {
                        float vel = 0.90f;
                        const int hv = parse_hex_opt(nc.child_text("Volume"), -1);
                        if (hv >= 0) vel = std::clamp(static_cast<float>(hv) / 128.0f, 0.08f, 1.0f);
                        float dly = 0.0f;
                        const int hd = parse_hex_opt(nc.child_text("Delay"), -1);
                        if (hd >= 0) dly = std::clamp(static_cast<float>(hd) / 256.0f, 0.0f, 0.88f);
                        const int ref_n = is_direct ? 48 : base_note;
                        const int8_t off = static_cast<int8_t>(std::clamp(parsed - ref_n, -36, 36));
                        out.set_note(static_cast<uint32_t>(li), col, off, vel, 100, 1, false, dly);
                        max_col = std::max<uint8_t>(max_col, static_cast<uint8_t>(col + 1u));
                    }
                    ++col;
                }
            }
        }
    }
    out.num_cols = max_col;
    return out;
}

inline const RenoiseZipArchive::Entry* find_sample_zip_entry(const RenoiseZipArchive& zip,
                                                             int inst_idx, int samp_idx,
                                                             bool is_xrni) {
    char inst_pfx[32]{};
    char samp_pfx[32]{};
    std::snprintf(inst_pfx, sizeof(inst_pfx), "SampleData/Instrument%02d", inst_idx);
    std::snprintf(samp_pfx, sizeof(samp_pfx), "Sample%02d", samp_idx);
    const std::string ip(inst_pfx);
    const std::string sp(samp_pfx);

    for (const auto& e : zip.entries()) {
        if (e.name.compare(0, 11, "SampleData/") != 0) continue;
        if (!is_xrni) {
            if (e.name.compare(0, ip.size(), ip) != 0) continue;
            const size_t slash = e.name.rfind('/');
            if (slash == std::string::npos) continue;
            const std::string fn = e.name.substr(slash + 1);
            if (fn.compare(0, sp.size(), sp) == 0) return &e;
        } else {
            const size_t slash = e.name.rfind('/');
            const std::string fn = (slash == std::string::npos) ? e.name : e.name.substr(slash + 1);
            if (fn.compare(0, sp.size(), sp) == 0) return &e;
        }
    }
    return nullptr;
}

inline bool write_sfz_for_renoise_instrument(RenoiseInstrumentDef& inst,
                                             const std::filesystem::path& cache_dir) {
    if (inst.samples.empty()) return false;
    // Locate Sample[0] extracted path for slice aliases
    std::string base_sample_rel;
    std::vector<uint32_t> base_slices;
    uint32_t base_loop_end = 0;
    if (!inst.samples[0].extracted_path.empty()) {
        base_sample_rel = std::filesystem::path(inst.samples[0].extracted_path).filename().string();
        base_slices = inst.samples[0].slice_markers;
        base_loop_end = inst.samples[0].loop_end;
    }

    char sfz_name[96];
    std::snprintf(sfz_name, sizeof(sfz_name), "inst_%02d_%s.sfz",
                  inst.index, sanitize_slug(inst.name, 28).c_str());
    const std::filesystem::path sfz_path = cache_dir / sfz_name;

    std::ofstream out(sfz_path);
    if (!out.is_open()) return false;
    out << "// Auto-imported from Renoise Instrument: " << inst.name << "\n";
    out << "<global>\n";
    out << "ampeg_attack=0.001\n";
    out << "ampeg_release=0.035\n\n";

    int regions_written = 0;
    int alias_counter = 0;
    for (size_t si = 0; si < inst.samples.size(); ++si) {
        const auto& s = inst.samples[si];
        std::string sample_rel;
        uint32_t offset = 0;
        uint32_t end_smp = 0;
        bool use_slice_bounds = false;

        if (s.is_alias) {
            if (base_sample_rel.empty() || base_slices.empty()) continue;
            sample_rel = base_sample_rel;
            if (static_cast<size_t>(alias_counter) < base_slices.size()) {
                offset = base_slices[static_cast<size_t>(alias_counter)];
                if (static_cast<size_t>(alias_counter + 1) < base_slices.size()) {
                    const uint32_t nxt = base_slices[static_cast<size_t>(alias_counter + 1)];
                    end_smp = (nxt > offset) ? (nxt - 1u) : offset;
                } else if (base_loop_end > offset) {
                    end_smp = base_loop_end;
                }
                use_slice_bounds = true;
            }
            ++alias_counter;
        } else {
            if (s.extracted_path.empty()) continue;
            sample_rel = std::filesystem::path(s.extracted_path).filename().string();
        }

        out << "<region>\n";
        out << "sample=" << sample_rel << "\n";
        out << "lokey=" << std::clamp(s.lokey, 0, 127) << "\n";
        out << "hikey=" << std::clamp(s.hikey, 0, 127) << "\n";
        out << "pitch_keycenter=" << std::clamp(s.base_note, 0, 127) << "\n";
        if (s.lovel > 0 || s.hivel < 127) {
            out << "lovel=" << std::clamp(s.lovel, 0, 127) << "\n";
            out << "hivel=" << std::clamp(s.hivel, 0, 127) << "\n";
        }
        if (use_slice_bounds) {
            if (offset > 0) out << "offset=" << offset << "\n";
            if (end_smp > offset) out << "end=" << end_smp << "\n";
        }
        if (s.one_shot) {
            out << "loop_mode=one_shot\n";
        } else if (s.loop_mode == "Forward" || s.loop_mode == "PingPong") {
            out << "loop_mode=loop_continuous\n";
            if (s.loop_start > 0) out << "loop_start=" << s.loop_start << "\n";
            if (s.loop_end > s.loop_start) out << "loop_end=" << s.loop_end << "\n";
        } else {
            out << "loop_mode=no_loop\n";
        }
        if (s.volume > 0.0001f && std::abs(s.volume - 1.0f) > 0.01f) {
            const float db = std::clamp(20.0f * std::log10(s.volume), -48.0f, 12.0f);
            out << "volume=" << std::fixed << std::setprecision(2) << db << "\n";
        }
        if (std::abs(s.pan - 0.5f) > 0.01f) {
            const float pan_pct = std::clamp((s.pan - 0.5f) * 200.0f, -100.0f, 100.0f);
            out << "pan=" << std::fixed << std::setprecision(1) << pan_pct << "\n";
        }
        if (s.transpose != 0) {
            out << "transpose=" << std::clamp(s.transpose, -48, 48) << "\n";
        }
        if (s.finetune != 0) {
            const int cents = std::clamp(static_cast<int>(std::lround(static_cast<float>(s.finetune) * (100.0f / 128.0f))), -100, 100);
            if (cents != 0) out << "tune=" << cents << "\n";
        }
        if (s.mute_group >= 0) {
            const int grp = s.mute_group + 1;
            out << "group=" << grp << "\noff_by=" << grp << "\n";
        }
        if (s.device_chain_idx >= 0 && s.device_chain_idx < 4) {
            out << "output=" << (s.device_chain_idx + 1) << "\n";
        }
        out << "\n";
        ++regions_written;
    }

    out.close();
    if (regions_written == 0) {
        std::error_code ec;
        std::filesystem::remove(sfz_path, ec);
        return false;
    }
    inst.generated_sfz_path = sfz_path.string();
    return true;
}

inline void parse_instrument_node(const XmlNode& inst_node, int inst_idx,
                                  const RenoiseZipArchive& zip,
                                  const std::filesystem::path& cache_dir,
                                  bool is_xrni,
                                  RenoiseInstrumentDef& out) {
    out.index = inst_idx;
    out.name = inst_node.child_text("Name");
    if (out.name.empty()) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "Inst %02d", inst_idx);
        out.name = buf;
    }

    const XmlNode* sg = inst_node.child("SampleGenerator");
    if (!sg) sg = &inst_node;

    // 1. Parse Samples & extract non-alias audio files from ZIP
    if (const XmlNode* samps = sg->child("Samples")) {
        int sidx = 0;
        for (const auto& sn : samps->children) {
            if (sn.tag != "Sample") continue;
            RenoiseSampleDef s{};
            s.sample_idx = sidx;
            s.name = sn.child_text("Name");
            s.is_alias = (sn.child_text("IsAlias", "false") == "true");
            s.volume = std::strtof(sn.child_text("Volume", "1.0").c_str(), nullptr);
            s.pan = std::strtof(sn.child_text("Panning", "0.5").c_str(), nullptr);
            s.transpose = std::atoi(sn.child_text("Transpose", "0").c_str());
            s.finetune = std::atoi(sn.child_text("Finetune", "0").c_str());
            s.one_shot = (sn.child_text("OneShotTrigger", "false") == "true");
            s.loop_mode = sn.child_text("LoopMode", "Off");
            s.loop_start = static_cast<uint32_t>(std::max<long long>(0LL, std::strtoll(sn.child_text("LoopStart", "0").c_str(), nullptr, 10)));
            s.loop_end = static_cast<uint32_t>(std::max<long long>(0LL, std::strtoll(sn.child_text("LoopEnd", "0").c_str(), nullptr, 10)));
            s.mute_group = std::atoi(sn.child_text("MuteGroupIndex", "-1").c_str());
            s.device_chain_idx = std::atoi(sn.child_text("DeviceChainIndex", "-1").c_str());

            if (const XmlNode* mp = sn.child("Mapping")) {
                s.lokey = std::atoi(mp->child_text("NoteStart", "0").c_str());
                s.hikey = std::atoi(mp->child_text("NoteEnd", "119").c_str());
                s.base_note = std::atoi(mp->child_text("BaseNote", "48").c_str());
                s.lovel = std::atoi(mp->child_text("VelocityStart", "0").c_str());
                s.hivel = std::atoi(mp->child_text("VelocityEnd", "127").c_str());
            }
            if (const XmlNode* sms = sn.child("SliceMarkers")) {
                for (const auto& sm : sms->children) {
                    if (sm.tag == "SliceMarker") {
                        const uint32_t pos = static_cast<uint32_t>(
                            std::max<long long>(0LL, std::strtoll(sm.child_text("SamplePosition", "0").c_str(), nullptr, 10)));
                        s.slice_markers.push_back(pos);
                    }
                }
            }

            if (!s.is_alias) {
                if (const auto* ze = find_sample_zip_entry(zip, inst_idx, sidx, is_xrni)) {
                    std::string ext = std::filesystem::path(ze->name).extension().string();
                    if (ext.empty()) ext = ".flac";
                    char dst_name[96];
                    std::snprintf(dst_name, sizeof(dst_name), "i%02d_s%02d_%s%s",
                                  inst_idx, sidx, sanitize_slug(s.name, 20).c_str(), ext.c_str());
                    const std::filesystem::path dst_path = cache_dir / dst_name;
                    if (std::filesystem::exists(dst_path) || zip.extract_to_file(*ze, dst_path)) {
                        s.extracted_path = dst_path.string();
                    }
                }
            }

            out.samples.push_back(std::move(s));
            ++sidx;
        }
    }

    // 2. Parse Instrument-internal SampleDeviceChains (mapped to SFZ FX Chains 1..4!)
    if (const XmlNode* chains = sg->child("SampleDeviceChains")) {
        for (const auto& chn : chains->children) {
            if (chn.tag != "SampleDeviceChain") continue;
            RenoiseFxChainDef fc{};
            fc.name = chn.child_text("Name", "FX");
            fc.muted = (chn.child_text("State", "Active") == "Muted");
            if (const XmlNode* devs = chn.path("Devices")) {
                for (const auto& d : devs->children) {
                    if (d.tag == "SampleMixerDevice") {
                        fc.volume = std::strtof(d.path_text("Volume/Value", "1.0").c_str(), nullptr);
                        fc.pan = std::strtof(d.path_text("Panning/Value", "0.5").c_str(), nullptr);
                    }
                }
                parse_devices_node(devs, fc.plugins);
            }
            out.fx_chains.push_back(std::move(fc));
        }
    }

    // 3. Parse Instrument Phrases (<Phrases><InstrumentPhrase>)
    if (const XmlNode* phrs = sg->child("Phrases")) {
        for (const auto& phn : phrs->children) {
            if (phn.tag == "InstrumentPhrase") {
                auto ph = parse_phrase_node(phn);
                if (ph.has_any_active()) out.phrases.push_back(std::move(ph));
            }
        }
    }

    // 4. Generate companion persistent .sfz in cache dir
    write_sfz_for_renoise_instrument(out, cache_dir);
}

} // namespace renoise_detail

// ============================================================================
// High-Level Entry Points: parse_renoise_xrns() & parse_renoise_xrni()
// ============================================================================
inline bool parse_renoise_xrns(const std::string& xrns_path,
                               const std::string& cache_root,
                               RenoiseSongDef& out,
                               std::string& err_out) {
    out = RenoiseSongDef{};
    renoise_detail::RenoiseZipArchive zip;
    if (!zip.open(xrns_path)) {
        err_out = "Could not open ZIP archive (.xrns)";
        return false;
    }
    std::string xml_str;
    if (!zip.extract_string("Song.xml", xml_str) || xml_str.empty()) {
        err_out = "Missing Song.xml inside .xrns";
        return false;
    }

    renoise_detail::XmlNode root;
    renoise_detail::XmlParser parser(xml_str);
    if (!parser.parse(root)) {
        err_out = "Failed to parse Song.xml";
        return false;
    }

    const std::string stem = std::filesystem::path(xrns_path).stem().string();
    const uint64_t h = renoise_detail::fnv1a_64(xrns_path);
    char hash_hex[20];
    std::snprintf(hash_hex, sizeof(hash_hex), "%08llx", static_cast<unsigned long long>(h & 0xFFFFFFFFULL));
    const std::filesystem::path song_cache = std::filesystem::path(cache_root) /
        (renoise_detail::sanitize_slug(stem, 24) + "_" + hash_hex);
    std::error_code ec;
    std::filesystem::create_directories(song_cache, ec);
    out.cache_dir = song_cache.string();

    if (const auto* g = root.child("GlobalSongData")) {
        out.name = g->child_text("SongName");
        if (out.name.empty() || out.name == "Untitled") out.name = stem;
        const float b = std::strtof(g->child_text("BeatsPerMin", "120").c_str(), nullptr);
        if (b >= 30.0f && b <= 300.0f) out.bpm = b;
        const int l = std::atoi(g->child_text("LinesPerBeat", "4").c_str());
        if (l >= 1 && l <= 16) out.lpb = l;
    } else {
        out.name = stem;
    }

    // 1. Instruments
    if (const auto* insts = root.child("Instruments")) {
        int ii = 0;
        for (const auto& in : insts->children) {
            if (in.tag != "Instrument") continue;
            RenoiseInstrumentDef idef{};
            renoise_detail::parse_instrument_node(in, ii, zip, song_cache, false, idef);
            out.instruments.push_back(std::move(idef));
            ++ii;
        }
    }

    // 2. Sequencer Tracks + Master Track Devices
    if (const auto* trks = root.child("Tracks")) {
        int ti = 0;
        for (const auto& tn : trks->children) {
            if (tn.tag == "SequencerTrack") {
                RenoiseTrackDef td{};
                td.index = ti;
                td.name = tn.child_text("Name");
                const std::string st = tn.child_text("State", "Active");
                td.muted = (st == "Muted" || st == "Off");
                td.visible_cols = std::clamp(std::atoi(tn.child_text("NumberOfVisibleNoteColumns", "1").c_str()), 1, 4);
                if (const auto* devs = tn.path("FilterDevices/Devices")) {
                    for (const auto& d : devs->children) {
                        if (d.tag == "TrackMixerDevice") {
                            td.volume = std::strtof(d.path_text("Volume/Value", "1.0").c_str(), nullptr);
                            td.pan = std::strtof(d.path_text("Panning/Value", "0.5").c_str(), nullptr);
                        }
                    }
                    renoise_detail::parse_devices_node(devs, td.plugins);
                }
                out.tracks.push_back(std::move(td));
                ++ti;
            } else if (tn.tag == "SequencerMasterTrack") {
                renoise_detail::parse_devices_node(tn.path("FilterDevices/Devices"), out.master_plugins);
            }
        }
    }

    // 3. Pattern Pool
    if (const auto* pats = root.path("PatternPool/Patterns")) {
        for (const auto& pn : pats->children) {
            if (pn.tag != "Pattern") continue;
            RenoisePatternDef pd{};
            pd.num_lines = std::clamp(std::atoi(pn.child_text("NumberOfLines", "64").c_str()), 1, 512);
            if (const auto* ptrks = pn.child("Tracks")) {
                for (const auto& pt : ptrks->children) {
                    if (pt.tag != "PatternTrack") continue;
                    std::vector<RenoiseNoteEv> evs;
                    if (const auto* lns = pt.child("Lines")) {
                        for (const auto& ln : lns->children) {
                            if (ln.tag != "Line") continue;
                            const int li = std::atoi(ln.attr("index", "-1").c_str());
                            if (li < 0 || li >= pd.num_lines) continue;
                            if (const auto* ncs = ln.child("NoteColumns")) {
                                int ci = 0;
                                for (const auto& nc : ncs->children) {
                                    if (nc.tag != "NoteColumn") continue;
                                    if (ci >= 4) break;
                                    const int note = renoise_detail::parse_renoise_note_token(nc.child_text("Note"));
                                    if (note != -1) {
                                        RenoiseNoteEv ev{};
                                        ev.line = li;
                                        ev.col = ci;
                                        ev.note = note;
                                        ev.instrument = renoise_detail::parse_hex_opt(nc.child_text("Instrument"), -1);
                                        const int hv = renoise_detail::parse_hex_opt(nc.child_text("Volume"), -1);
                                        if (hv >= 0) ev.velocity = std::clamp(static_cast<float>(hv) / 128.0f, 0.08f, 1.0f);
                                        const int hd = renoise_detail::parse_hex_opt(nc.child_text("Delay"), -1);
                                        if (hd >= 0) ev.delay = std::clamp(static_cast<float>(hd) / 256.0f, 0.0f, 0.48f);
                                        evs.push_back(ev);
                                    }
                                    ++ci;
                                }
                            }
                        }
                    }
                    pd.track_events.push_back(std::move(evs));
                }
            }
            out.patterns.push_back(std::move(pd));
        }
    }

    // 4. Pattern Sequence (Song Chain)
    if (const auto* seqs = root.path("PatternSequence/SequenceEntries")) {
        for (const auto& se : seqs->children) {
            if (se.tag == "SequenceEntry") {
                const int pidx = std::atoi(se.child_text("Pattern", "-1").c_str());
                if (pidx >= 0 && static_cast<size_t>(pidx) < out.patterns.size()) {
                    out.sequence.push_back(pidx);
                }
            }
        }
    }
    if (out.sequence.empty() && !out.patterns.empty()) {
        out.sequence.push_back(0);
    }

    return !out.tracks.empty() || !out.instruments.empty();
}

inline bool parse_renoise_xrni(const std::string& xrni_path,
                               const std::string& cache_root,
                               RenoiseInstrumentDef& out,
                               std::string& err_out) {
    out = RenoiseInstrumentDef{};
    renoise_detail::RenoiseZipArchive zip;
    if (!zip.open(xrni_path)) {
        err_out = "Could not open ZIP archive (.xrni)";
        return false;
    }
    std::string xml_str;
    if (!zip.extract_string("Instrument.xml", xml_str) || xml_str.empty()) {
        err_out = "Missing Instrument.xml inside .xrni";
        return false;
    }
    renoise_detail::XmlNode root;
    renoise_detail::XmlParser parser(xml_str);
    if (!parser.parse(root)) {
        err_out = "Failed to parse Instrument.xml";
        return false;
    }

    const std::string stem = std::filesystem::path(xrni_path).stem().string();
    const uint64_t h = renoise_detail::fnv1a_64(xrni_path);
    char hash_hex[20];
    std::snprintf(hash_hex, sizeof(hash_hex), "%08llx", static_cast<unsigned long long>(h & 0xFFFFFFFFULL));
    const std::filesystem::path inst_cache = std::filesystem::path(cache_root) /
        ("xrni_" + renoise_detail::sanitize_slug(stem, 24) + "_" + hash_hex);
    std::error_code ec;
    std::filesystem::create_directories(inst_cache, ec);

    renoise_detail::parse_instrument_node(root, 0, zip, inst_cache, true, out);
    if (out.name.empty() || out.name == "Inst 00") out.name = stem;
    if (out.generated_sfz_path.empty()) {
        err_out = "No audio samples found in .xrni";
        return false;
    }
    return true;
}

} // namespace aethel_groove

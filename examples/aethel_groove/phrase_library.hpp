#pragma once

#include "audio_core/sequencer/step_sequencer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace aethel_groove {

// ============================================================================
// Universal Studio Phrase, Groove, Polyrhythm, Melody & Amen-Break Archive
// + Native Standard MIDI File (.mid) & Renoise Phrase (.xrnp) Importers
// ============================================================================
enum class PhraseCat : uint8_t {
    All        = 0,
    DrumClub   = 1, // Techno, House, Electro, UKG, Motorik, Industrial
    DrumGroove = 2, // Boom-Bap, Dilla, Trap, Drill, Dub, Reggae, Afrobeat, Latin
    Breaks     = 3, // Amen Break (GM + Slice), Think, Funky Drummer, Apache, Jungle, IDM
    Polyrhythm = 4, // Euclidean, 3:4, 5/16, 7/16, 5/4, 7/8, 9/16, 11/16
    Bass       = 5, // Acid 303, Dub Sub, Detroit, Electro, Garage, Funk, Krautrock
    Chords     = 6, // Dub Techno Min9, House, Skank, Jazz II-V-I, Neo-Soul, Ambient
    Melody     = 7, // Berlin School, Buchla, Arps, Dub Melodica, IDM, Leads
    UserFiles  = 8  // Scanned local .mid & .xrnp files
};

inline const char* phrase_cat_label(PhraseCat c) noexcept {
    switch (c) {
        case PhraseCat::All:        return "All";
        case PhraseCat::DrumClub:   return "Club";
        case PhraseCat::DrumGroove: return "Groove";
        case PhraseCat::Breaks:     return "Breaks";
        case PhraseCat::Polyrhythm: return "Poly";
        case PhraseCat::Bass:       return "Bass";
        case PhraseCat::Chords:     return "Chords";
        case PhraseCat::Melody:     return "Melody";
        case PhraseCat::UserFiles:  return "Files";
    }
    return "All";
}

// Short 3-char GM Drum Tag for readable Drum Phrase Editing (offset relative to C-3 = 48)
inline const char* gm_drum_short_tag(int midi_note) noexcept {
    switch (midi_note) {
        case 35: return "KK2";
        case 36: return "KCK";
        case 37: return "RIM";
        case 38: return "SNR";
        case 39: return "CLP";
        case 40: return "SN2";
        case 41: return "LTM";
        case 42: return "CHH";
        case 43: return "TML";
        case 44: return "PHH";
        case 45: return "MTM";
        case 46: return "OHH";
        case 47: return "HTM";
        case 48: return "LCG";
        case 49: return "CRS";
        case 50: return "HCG";
        case 51: return "RDE";
        case 52: return "CYM";
        case 53: return "BEL";
        case 54: return "TMB";
        case 55: return "SHK";
        case 56: return "COW";
        case 57: return "CLV";
        case 58: return "PRC";
        default: return nullptr;
    }
}

struct PhrasePreset {
    const char* name;
    PhraseCat category;
    const char* tags;       // Lowercase search keywords (genre, feel, meter, artist style)
    const char* meter_tag;  // Compact UI pill e.g. "16·4LPB", "32·4LPB", "7/16", "Slices"
    bool is_drum_gm{false}; // True = Direct GM MIDI notes (36=Kick, 38=Snare, 42=CH, 46=OH...)
    bool is_slices{false};  // True = Sample Slice indices (0S01..0S16)
    bool is_melodic{false}; // True = Scale-Lock fitting applies cleanly!
    std::function<void(audio_core::sequencer::RtPhrase&, uint16_t num_slices)> build;
};

namespace phrase_lib_detail {

using audio_core::sequencer::RtPhrase;
using audio_core::sequencer::PhraseMode;

// GM Drum MIDI constants (stored as offset from kRootMidiNote = 48 in Direct mode!)
constexpr int8_t d_off(int gm_midi) noexcept { return static_cast<int8_t>(gm_midi - 48); }
constexpr int8_t K2  = d_off(35); // Kick 2
constexpr int8_t K   = d_off(36); // Kick
constexpr int8_t RM  = d_off(37); // Rimshot
constexpr int8_t S   = d_off(38); // Snare
constexpr int8_t CP  = d_off(39); // Clap
constexpr int8_t S2  = d_off(40); // Snare 2 / Ghost
constexpr int8_t LT  = d_off(41); // Low Tom
constexpr int8_t CH  = d_off(42); // Closed Hi-Hat
constexpr int8_t PH  = d_off(44); // Pedal Hi-Hat
constexpr int8_t MT  = d_off(45); // Mid Tom
constexpr int8_t OH  = d_off(46); // Open Hi-Hat
constexpr int8_t HT  = d_off(47); // High Tom
constexpr int8_t LC  = d_off(48); // Low Conga
constexpr int8_t CR  = d_off(49); // Crash
constexpr int8_t HC  = d_off(50); // High Conga
constexpr int8_t RD  = d_off(51); // Ride
constexpr int8_t BEL = d_off(53); // Ride Bell
constexpr int8_t TB  = d_off(54); // Tambourine
constexpr int8_t SH  = d_off(55); // Shaker
constexpr int8_t CB  = d_off(56); // Cowbell
constexpr int8_t CV  = d_off(57); // Clave

inline void init_drum(RtPhrase& ph, const char* nm, uint32_t lines, uint8_t lpb, float swing = 0.0f, uint8_t cols = 4) noexcept {
    ph.clear();
    ph.set_name(nm);
    ph.num_lines = lines;
    ph.lpb = lpb;
    ph.num_cols = cols;
    ph.loop = true;
    ph.swing = swing;
    ph.gate = 0.99f; // One-shot drums ring out cleanly!
    ph.mode = PhraseMode::Direct;
}

inline void init_mel(RtPhrase& ph, const char* nm, uint32_t lines, uint8_t lpb, float swing = 0.0f,
                     float gate = 0.80f, uint8_t cols = 1, PhraseMode mode = PhraseMode::Transposed) noexcept {
    ph.clear();
    ph.set_name(nm);
    ph.num_lines = lines;
    ph.lpb = lpb;
    ph.num_cols = cols;
    ph.loop = true;
    ph.swing = swing;
    ph.gate = gate;
    ph.mode = mode;
}

// Write a single character-encoded drum lane into column `col`:
// 'X'=1.0, 'x'=0.82, 'o'=0.64, 'g'=0.38 (ghost), '2'=0.75 ratchet2, '3'=0.72 ratchet3, '4'=0.68 ratchet4, '?'=0.72 65%prob
inline void lane(RtPhrase& ph, size_t col, int8_t drum_off, const char* pat, float delay = 0.0f) noexcept {
    for (uint32_t i = 0; pat[i] != '\0' && i < ph.num_lines && i < RtPhrase::kMaxLines; ++i) {
        const char ch = pat[i];
        if (ch == '.' || ch == ' ' || ch == '-') continue;
        float v = 0.88f;
        uint8_t prob = 100;
        uint8_t rat = 1;
        if (ch == 'X') v = 0.98f;
        else if (ch == 'x') v = 0.84f;
        else if (ch == 'o') v = 0.66f;
        else if (ch == 'g') v = 0.36f;
        else if (ch == '2') { v = 0.78f; rat = 2; }
        else if (ch == '3') { v = 0.74f; rat = 3; }
        else if (ch == '4') { v = 0.70f; rat = 4; }
        else if (ch == '?') { v = 0.70f; prob = 62; }
        else if (ch == 'p') { v = 0.45f; prob = 55; }
        ph.set_note(i, col, drum_off, v, prob, rat, false, delay);
    }
}

// Place a chord (up to 4 semitone offsets) at `line`
inline void chord(RtPhrase& ph, uint32_t line, std::initializer_list<int8_t> notes, float vel = 0.85f,
                  float cutoff = 20000.0f, float delay = 0.0f) noexcept {
    size_t c = 0;
    for (int8_t n : notes) {
        if (c >= 4) break;
        ph.set_note(line, c, n, std::max(0.25f, vel - static_cast<float>(c) * 0.04f), 100, 1, false, delay, cutoff);
        ++c;
    }
}

// Bjorklund / Euclidean rhythm generator E(pulses, steps)
inline void fill_euclidean(RtPhrase& ph, size_t col, int8_t note_off, int pulses, int steps, int rot = 0, float vel = 0.88f) noexcept {
    if (steps <= 0 || pulses <= 0) return;
    const int n = std::min(steps, static_cast<int>(RtPhrase::kMaxLines));
    const int k = std::min(pulses, n);
    for (int i = 0; i < n; ++i) {
        if (((i * k) % n) < k) {
            const uint32_t pos = static_cast<uint32_t>((i + rot + n) % n);
            ph.set_note(pos, col, note_off, (pos == 0) ? std::min(1.0f, vel + 0.1f) : vel);
        }
    }
}

} // namespace phrase_lib_detail

// ============================================================================
// Master Curated Catalog (76 Studio Presets across 7 Musical Categories)
// ============================================================================
inline const std::vector<PhrasePreset>& get_phrase_library() {
    static const std::vector<PhrasePreset> kLib = []() {
        using namespace phrase_lib_detail;
        std::vector<PhrasePreset> v;
        v.reserve(112);

        // ====================================================================
        // 1. DRUMS — CLUB & TECHNO (12)
        // ====================================================================
        v.push_back({"Berlin Hypnotic Techno", PhraseCat::DrumClub, "techno berlin 4/4 club driving 909", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Berlin Techno", 16, 4, 0.04f);
                lane(ph, 0, K,  "X...X...X...X...");
                lane(ph, 1, CH, "g.x.g.x.g.x.g.x?");
                lane(ph, 2, OH, "..X...X...X...X.");
                lane(ph, 3, RM, "......o....?..?g");
            }});

        v.push_back({"Detroit Electro", PhraseCat::DrumClub, "electro detroit drexciya kraftwerk 808", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Detroit Electro", 16, 4, 0.0f);
                lane(ph, 0, K,  "X.....X...X.....");
                lane(ph, 1, S,  "....X.......X...");
                lane(ph, 2, CH, "x.x.x.x.x.x.x.2.");
                lane(ph, 3, CB, "..o...o...o..o..");
            }});

        v.push_back({"Deep House 909", PhraseCat::DrumClub, "house deep 909 club swing 4/4", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Deep House", 16, 4, 0.22f);
                lane(ph, 0, K,  "X...X...X...X...");
                lane(ph, 1, CP, "....X.......X...");
                lane(ph, 2, OH, "..x...x...x...x.");
                lane(ph, 3, SH, "g.g.o.g.g.g.o.g.");
            }});

        v.push_back({"Minimal Microhouse", PhraseCat::DrumClub, "minimal microhouse clicks subtle techno", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Microhouse", 16, 4, 0.14f);
                lane(ph, 0, K,  "X...X...X...X..g");
                lane(ph, 1, RM, "....x..g....x.p.");
                lane(ph, 2, CH, "..o...g?..o..g..");
                lane(ph, 3, CV, ".p....o....p...o");
            }});

        v.push_back({"UK Garage / 2-Step", PhraseCat::DrumClub, "ukg garage 2step shuffle swing uk", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "UKG 2-Step", 16, 4, 0.36f);
                lane(ph, 0, K,  "X.........X....g");
                lane(ph, 1, S,  "....X.......X...");
                lane(ph, 2, CH, "..x.g.x...x.g.o.");
                lane(ph, 3, SH, ".g.o.g.o.g.o.g.o");
            }});

        v.push_back({"Big Beat / Funk Break", PhraseCat::DrumClub, "breakbeat bigbeat funk 90s club", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Big Beat Break", 16, 4, 0.10f);
                lane(ph, 0, K,  "X..x..X...X.....");
                lane(ph, 1, S,  "....X..g.g..X..g");
                lane(ph, 2, CH, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, OH, "..............x.");
            }});

        v.push_back({"Motorik Krautrock (2-Bar)", PhraseCat::DrumClub, "krautrock motorik neu can apache driving", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Motorik Beat", 32, 4, 0.0f);
                lane(ph, 0, K,  "X.x.X.x.X.x.X.x.X.x.X.x.X.x.X.x.");
                lane(ph, 1, S,  "....X.......X.......X.......X.g.");
                lane(ph, 2, CH, "x.o.x.o.x.o.x.o.x.o.x.o.x.o.x.o.");
                lane(ph, 3, MT, "...........................o..o.");
            }});

        v.push_back({"Industrial / EBM Stomp", PhraseCat::DrumClub, "industrial ebm dark techno stomp hard", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "EBM Stomp", 16, 4, 0.0f);
                lane(ph, 0, K,  "X...X...X..xX...");
                lane(ph, 1, S,  "....X.......X..o");
                lane(ph, 2, RD, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, CP, "....o.......o...");
            }});

        v.push_back({"Chicago Acid Jack", PhraseCat::DrumClub, "acid house chicago 808 707 jack", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Acid Jack", 16, 4, 0.12f);
                lane(ph, 0, K,  "X...X...X...X...");
                lane(ph, 1, CP, "....X..o....X...");
                lane(ph, 2, CH, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, CB, "o..o..o...o.o...");
            }});

        v.push_back({"Halftime Bass / Beats", PhraseCat::DrumClub, "halftime dnb bass heavy slow club", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Halftime Bass", 16, 4, 0.06f);
                lane(ph, 0, K,  "X.....x...x....g");
                lane(ph, 1, S,  "........X.......");
                lane(ph, 2, CH, "x.g.x.2.x.g.x.3.");
                lane(ph, 3, RM, "....o.......o..p");
            }});

        v.push_back({"Techno 2-Bar Tension Fill", PhraseCat::DrumClub, "techno fill build roll ratchet transition", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Techno Fill", 32, 4, 0.0f);
                lane(ph, 0, K,  "X...X...X...X...X...X...X.......");
                lane(ph, 1, S,  "....x.......x.......x...o.o.x2X3");
                lane(ph, 2, OH, "..x...x...x...x...x...x.........");
                lane(ph, 3, LT, "..........................o.o.x.");
            }});

        v.push_back({"Electro Funk (808)", PhraseCat::DrumClub, "electro funk 808 boogie oldschool", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Electro Funk", 16, 4, 0.05f);
                lane(ph, 0, K,  "X..x..X...X..x..");
                lane(ph, 1, CP, "....X.......X...");
                lane(ph, 2, CH, "x.x.o.x.x.x.o.x.");
                lane(ph, 3, CB, "x..x..x...x..x..");
            }});

        // ====================================================================
        // 2. DRUMS — HIP-HOP, DUB & WORLD (12)
        // ====================================================================
        v.push_back({"Boom-Bap 90s Classic", PhraseCat::DrumGroove, "hiphop boombap 90s mpc swing", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Boom-Bap 90s", 16, 4, 0.24f);
                lane(ph, 0, K,  "X......x..X..g..");
                lane(ph, 1, S,  "....X.......X..g");
                lane(ph, 2, CH, "x.o.x.o.x.o.x.o.");
                lane(ph, 3, OH, "..............o.");
            }});

        v.push_back({"J Dilla Unquantized Pocket", PhraseCat::DrumGroove, "dilla hiphop drunk swing unquantized lofi", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Dilla Pocket", 16, 4, 0.32f);
                // Real micro-timing push/pull across voices!
                ph.set_note(0,  0, K,  0.96f, 100, 1, false, 0.00f);
                ph.set_note(7,  0, K,  0.76f, 100, 1, false, 0.22f);
                ph.set_note(10, 0, K,  0.90f, 100, 1, false, 0.14f);
                ph.set_note(13, 0, K,  0.52f,  75, 1, false, 0.28f);
                ph.set_note(4,  1, S,  0.92f, 100, 1, false, 0.18f); // Late laid-back snare!
                ph.set_note(12, 1, S,  0.95f, 100, 1, false, 0.24f);
                ph.set_note(15, 1, S2, 0.34f,  70, 1, false, 0.12f);
                for (uint32_t i = 0; i < 16; i += 2) {
                    ph.set_note(i, 2, CH, (i % 4 == 0) ? 0.78f : 0.54f, 100, 1, false, (i % 4 == 2) ? 0.15f : 0.04f);
                }
                ph.set_note(14, 3, OH, 0.58f, 100, 1, false, 0.10f);
            }});

        v.push_back({"Trap 808 + 32nd Rolls", PhraseCat::DrumGroove, "trap hiphop 808 rolls ratchet hihat", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Trap Rolls", 16, 4, 0.0f);
                lane(ph, 0, K,  "X.....X...X..x..");
                lane(ph, 1, S,  "........X.......");
                lane(ph, 2, CH, "x.x.2.x.x.3.x.4.");
                lane(ph, 3, OH, "......o.......o.");
            }});

        v.push_back({"UK Drill Syncopated", PhraseCat::DrumGroove, "drill uk hiphop grime syncopated rolls", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "UK Drill", 16, 4, 0.0f);
                lane(ph, 0, K,  "X..........X..x.");
                lane(ph, 1, S,  "......X.......X.");
                lane(ph, 2, CH, "x..x..x.x..2..3.");
                lane(ph, 3, RM, "...o......o.....");
            }});

        v.push_back({"Dub One-Drop (Tubby)", PhraseCat::DrumGroove, "dub reggae onedrop tubby scientist roots", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Dub One-Drop", 16, 4, 0.28f);
                // Classic One-Drop: beat 1 open/empty, heavy kick+rim drop on beat 3!
                lane(ph, 0, K,  "........X.......");
                lane(ph, 1, RM, "........X...o..g");
                lane(ph, 2, CH, "x.o.x.o.x.o.x.o.");
                lane(ph, 3, OH, "....o.......o...");
            }});

        v.push_back({"UK Dub Steppers", PhraseCat::DrumGroove, "dub steppers soundsystem uk reggae 4/4", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Dub Steppers", 16, 4, 0.16f);
                lane(ph, 0, K,  "X...X...X...X...");
                lane(ph, 1, RM, "........X.....g.");
                lane(ph, 2, CH, "..x...x...x..2x.");
                lane(ph, 3, SH, "x.o.x.o.x.o.x.o.");
            }});

        v.push_back({"Roots Rockers Reggae", PhraseCat::DrumGroove, "reggae rockers dub roots jamaica", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Roots Rockers", 16, 4, 0.24f);
                lane(ph, 0, K,  "X.....x.X.....x.");
                lane(ph, 1, RM, "....o...X...o...");
                lane(ph, 2, CH, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, LT, "..............o.");
            }});

        v.push_back({"Afrobeat (Tony Allen 2-Bar)", PhraseCat::DrumGroove, "afrobeat tony allen funk africa world 2bar", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Afrobeat 2-Bar", 32, 4, 0.12f);
                lane(ph, 0, K,  "X.....X...X.....X.....X...X..x..");
                lane(ph, 1, S,  "..g.o..x..g.o.g...g.o..x..g.X.g.");
                lane(ph, 2, CH, "x.x.o.x.x.x.o.x.x.x.o.x.x.x.o.x.");
                lane(ph, 3, SH, "x.g.x.g.x.g.x.g.x.g.x.g.x.g.x.g.");
            }});

        v.push_back({"Son Clave 3-2 + Tumbao", PhraseCat::DrumGroove, "latin cuba clave 3-2 conga world salsa", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Son Clave 3-2", 16, 4, 0.0f);
                lane(ph, 0, CV, "X..X..X...X.X...");
                lane(ph, 1, LC, "......x.......x.");
                lane(ph, 2, HC, "..o.o.....o.o...");
                lane(ph, 3, SH, "x.g.x.g.x.g.x.g.");
            }});

        v.push_back({"Rumba Clave 2-3 + Bell", PhraseCat::DrumGroove, "latin rumba clave 2-3 cowbell afro cuban", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Rumba Clave 2-3", 16, 4, 0.0f);
                lane(ph, 0, CV, "..X.X...X..X...X");
                lane(ph, 1, CB, "X...o.x.X...o.x.");
                lane(ph, 2, LC, "......X.......X.");
                lane(ph, 3, HC, "...o.......o....");
            }});

        v.push_back({"Bossa Nova (2-Bar Rio)", PhraseCat::DrumGroove, "bossa nova brazil jazz rim latin 2bar", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Bossa Nova", 32, 4, 0.04f);
                lane(ph, 0, K,  "X..oX..oX..oX..oX..oX..oX..oX..o");
                lane(ph, 1, RM, "X..x..x...x..x....x..x...x..x...");
                lane(ph, 2, CH, "o.g.o.g.o.g.o.g.o.g.o.g.o.g.o.g.");
                lane(ph, 3, SH, "g.o.g.o.g.o.g.o.g.o.g.o.g.o.g.o.");
            }});

        v.push_back({"Gnawa / 12/8 Triplet Shuffle", PhraseCat::DrumGroove, "gnawa 6/8 12/8 triplet shuffle africa world", "12·3LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Gnawa 12/8", 12, 3, 0.0f);
                lane(ph, 0, K,  "X..x..X..x..");
                lane(ph, 1, RM, "..o..X..o..X");
                lane(ph, 2, CH, "x.ox.ox.ox.o");
                lane(ph, 3, TB, "X..o..X..o..");
            }});

        // ====================================================================
        // 3. BREAKS — AMEN BREAK & CLASSIC BREAKBEATS (12: 8 GM + 4 Slices!)
        // ====================================================================
        v.push_back({"Amen Break — Classic 1-Bar (GM)", PhraseCat::Breaks, "amen break jungle dnb breakbeat classic gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Amen Classic", 16, 4, 0.04f);
                // Iconic Gregory Coleman Amen 1-bar groove: K.K. S..gS .gS KK S..gS
                lane(ph, 0, K,  "X.x.......X.x...");
                lane(ph, 1, S,  "....X..g.g..X..g");
                lane(ph, 2, RD, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, OH, "..........o.....");
            }});

        v.push_back({"Amen Break — Full 2-Bar Fill (GM)", PhraseCat::Breaks, "amen break jungle dnb 2bar fill iconic gm", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Amen 2-Bar", 32, 4, 0.04f);
                lane(ph, 0, K,  "X.x.......X.x...X.x.......X.....");
                lane(ph, 1, S,  "....X..g.g..X..g....X..g.g....X.");
                lane(ph, 2, RD, "x.x.x.x.x.x.x.x.x.x.x.x.x.x.x.x.");
                lane(ph, 3, CR, "..........................X.....");
            }});

        v.push_back({"Amen Break — 94 Jungle Chop (GM)", PhraseCat::Breaks, "amen jungle 94 dnb chop hardcore rave gm", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Amen Jungle 94", 32, 4, 0.02f);
                lane(ph, 0, K,  "X.x...X...X.x...X.....X.x.X.....");
                lane(ph, 1, S,  "....X..g.g..X..g....X..g..X2..X.");
                lane(ph, 2, RD, "x.x.x.x.x.x.x.x.x.x.x.x.x.x.x.x.");
                lane(ph, 3, CR, "X...............X.........x.....");
            }});

        v.push_back({"Amen Break — IDM / Drill Tearout (GM)", PhraseCat::Breaks, "amen idm aphex squarepusher breakcore drill 8lpb gm", "32·8LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Amen IDM 8LPB", 32, 8, 0.0f);
                lane(ph, 0, K,  "X...x.......X.x.X.....x...X.....");
                lane(ph, 1, S,  "........X..g..g.....X.2.3.X..gX4");
                lane(ph, 2, CH, "x.x.x.x.x.x.2.x.x.x.x.x.x.3.x.x.");
                lane(ph, 3, CR, "X.........................X.....");
            }});

        v.push_back({"Think Break (Lyn Collins, GM)", PhraseCat::Breaks, "think break jungle funk dnb classic gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Think Break", 16, 4, 0.06f);
                lane(ph, 0, K,  "X..g..x...X.....");
                lane(ph, 1, S,  "....X..g.g..X..g");
                lane(ph, 2, TB, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, CH, "o.g.o.g.o.g.o.g.");
            }});

        v.push_back({"Funky Drummer (James Brown, GM)", PhraseCat::Breaks, "funky drummer funk breakbeat hiphop ghost snare gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Funky Drummer", 16, 4, 0.10f);
                lane(ph, 0, K,  "X.x...X...x..x..");
                lane(ph, 1, S,  "....X..g.g..X..g");
                lane(ph, 2, CH, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, OH, ".......o.....o..");
            }});

        v.push_back({"Apache Break (Bongo Funk, GM)", PhraseCat::Breaks, "apache break bongo funk hiphop jungle gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Apache Break", 16, 4, 0.08f);
                lane(ph, 0, K,  "X.....X...X.....");
                lane(ph, 1, S,  "....X.......X..g");
                lane(ph, 2, HC, "x..o.x..x..o.x..");
                lane(ph, 3, LC, "..x...o...x...o.");
            }});

        v.push_back({"Liquid DnB 2-Step Roller (GM)", PhraseCat::Breaks, "dnb liquid roller 2step drum and bass 174 gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Liquid DnB", 16, 4, 0.08f);
                lane(ph, 0, K,  "X.........X.....");
                lane(ph, 1, S,  "....X..g.g..X..g");
                lane(ph, 2, CH, "x.o.x.o.x.o.x.o.");
                lane(ph, 3, RD, "x...x...x...x...");
            }});

        // Sample-Slice Amen & Break Chops (for chopped break WAVs on Sample tracks!)
        v.push_back({"Amen Slices — Straight (0S01..16)", PhraseCat::Breaks, "amen slices break sample chop linear 0s", "16·Slices", false, true, false,
            [](RtPhrase& ph, uint16_t n_sl) {
                init_mel(ph, "Amen Straight", 16, 4, 0.0f, 0.99f, 1, PhraseMode::Slices);
                const uint16_t ns = std::max<uint16_t>(1, n_sl);
                for (uint16_t i = 0; i < 16; ++i) ph.set_slice(i, 0, i % ns, 0.94f);
            }});

        v.push_back({"Amen Slices — 94 Jungle Roller", PhraseCat::Breaks, "amen slices jungle 94 chop dnb rave 0s", "16·Slices", false, true, false,
            [](RtPhrase& ph, uint16_t n_sl) {
                init_mel(ph, "Amen Jungle", 16, 4, 0.04f, 0.99f, 1, PhraseMode::Slices);
                const uint16_t ns = std::max<uint16_t>(1, n_sl);
                const uint16_t ord[16] = {0, 1, 4, 5, 4, 6, 7, 4, 10, 11, 4, 5, 12, 13, 4, 15};
                for (uint16_t i = 0; i < 16; ++i) {
                    ph.set_slice(i, 0, ord[i] % ns, (i == 0 || i == 4 || i == 12) ? 0.98f : 0.85f,
                                 100, (i == 14) ? 2 : 1, (i == 15));
                }
            }});

        v.push_back({"Amen Slices — Halftime Dub Chop", PhraseCat::Breaks, "amen slices halftime dub jungle reverse 0s", "16·Slices", false, true, false,
            [](RtPhrase& ph, uint16_t n_sl) {
                init_mel(ph, "Amen Halftime", 16, 4, 0.12f, 0.99f, 1, PhraseMode::Slices);
                const uint16_t ns = std::max<uint16_t>(1, n_sl);
                const uint16_t ord[8] = {0, 2, 4, 6, 4, 10, 12, 14};
                for (uint16_t i = 0; i < 8; ++i) {
                    ph.set_slice(i * 2, 0, ord[i] % ns, 0.94f, 100, (i == 7) ? 2 : 1, (i == 6));
                }
            }});

        v.push_back({"Amen Slices — Breakcore / IDM Glitch", PhraseCat::Breaks, "amen slices breakcore idm glitch ratchet 8lpb 0s", "16·8LPB", false, true, false,
            [](RtPhrase& ph, uint16_t n_sl) {
                init_mel(ph, "Amen Glitch", 16, 8, 0.0f, 0.96f, 1, PhraseMode::Slices);
                const uint16_t ns = std::max<uint16_t>(1, n_sl);
                const uint16_t ord[16] = {0, 0, 4, 7, 4, 4, 10, 11, 12, 4, 2, 4, 12, 12, 15, 4};
                for (uint16_t i = 0; i < 16; ++i) {
                    const uint8_t rat = (i == 13) ? 3 : ((i == 5 || i == 15) ? 2 : 1);
                    const bool rev = (i == 7 || i == 14);
                    ph.set_slice(i, 0, ord[i] % ns, 0.92f, (i == 10) ? 75 : 100, rat, rev);
                }
            }});

        // ====================================================================
        // 4. POLYRHYTHMS & ODD METERS (10)
        // ====================================================================
        v.push_back({"Euclidean E(5,16) Pulse", PhraseCat::Polyrhythm, "euclidean polyrhythm 5/16 techno modular", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Euclid E(5,16)", 16, 4, 0.0f);
                fill_euclidean(ph, 0, K,  5, 16, 0, 0.94f);
                fill_euclidean(ph, 1, RM, 3, 16, 2, 0.78f);
                fill_euclidean(ph, 2, CH, 9, 16, 1, 0.65f);
            }});

        v.push_back({"Euclidean E(7,16) West-African", PhraseCat::Polyrhythm, "euclidean polyrhythm 7/16 african clave", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Euclid E(7,16)", 16, 4, 0.0f);
                fill_euclidean(ph, 0, K,  4, 16, 0, 0.94f);
                fill_euclidean(ph, 1, CB, 7, 16, 0, 0.80f);
                fill_euclidean(ph, 2, CH, 11, 16, 1, 0.64f);
            }});

        v.push_back({"3-against-4 Cross-Rhythm", PhraseCat::Polyrhythm, "polyrhythm 3:4 triplet cross rhythm", "12·3LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Poly 3 vs 4", 12, 3, 0.0f);
                lane(ph, 0, K,  "X...X...X..."); // 3 evenly spaced across 12
                lane(ph, 1, RM, "x..x..x..x.."); // 4 evenly spaced across 12
                lane(ph, 2, CH, "o.go.go.go.g");
            }});

        v.push_back({"5/16 Polymetric Phasing", PhraseCat::Polyrhythm, "polyrhythm 5/16 polymeter modular reich phasing", "5·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Poly 5/16", 5, 4, 0.0f);
                lane(ph, 0, K,  "X....");
                lane(ph, 1, RM, "..x..");
                lane(ph, 2, CH, "o.g.x");
            }});

        v.push_back({"7/16 Polymetric Phasing", PhraseCat::Polyrhythm, "polyrhythm 7/16 polymeter idm autechre", "7·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Poly 7/16", 7, 4, 0.0f);
                lane(ph, 0, K,  "X...x..");
                lane(ph, 1, S,  "..X....");
                lane(ph, 2, CH, "x.o.x.o");
                lane(ph, 3, CV, ".....o.");
            }});

        v.push_back({"5/4 Take-Five Groove", PhraseCat::Polyrhythm, "5/4 odd meter jazz prog polyrhythm", "20·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "5/4 Groove", 20, 4, 0.16f);
                lane(ph, 0, K,  "X.....X.....X.......");
                lane(ph, 1, S,  "....X.......X...X...");
                lane(ph, 2, RD, "x.o.x.o.x.o.x.o.x.o.");
                lane(ph, 3, OH, "............o.......");
            }});

        v.push_back({"7/8 Balkan / IDM (2+2+3)", PhraseCat::Polyrhythm, "7/8 odd meter balkan idm prog math", "14·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "7/8 IDM", 14, 4, 0.0f);
                lane(ph, 0, K,  "X...x...X.....");
                lane(ph, 1, S,  "....X.....X..g");
                lane(ph, 2, CH, "x.o.x.o.x.o.x.");
                lane(ph, 3, RM, "..o...o...o...");
            }});

        v.push_back({"9/16 Asymmetric (2+2+2+3)", PhraseCat::Polyrhythm, "9/16 odd meter aksak turkish prog", "9·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "9/16 Aksak", 9, 4, 0.0f);
                lane(ph, 0, K,  "X...x....");
                lane(ph, 1, RM, "..x...X..");
                lane(ph, 2, CH, "xoxoxoxox");
            }});

        v.push_back({"11/16 Modular Drift", PhraseCat::Polyrhythm, "11/16 odd meter polymeter modular idm", "11·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "11/16 Drift", 11, 4, 0.0f);
                lane(ph, 0, K,  "X....x.....");
                lane(ph, 1, S,  "...X....x..");
                lane(ph, 2, CH, "x.o.x.o.x.o");
                lane(ph, 3, MT, "......o...o");
            }});

        v.push_back({"3:5 Interlocking Perc (15st)", PhraseCat::Polyrhythm, "polyrhythm 3:5 15 steps percussion modular", "15·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Poly 3:5 Perc", 15, 4, 0.0f);
                lane(ph, 0, LC, "X....x....x...."); // Every 5
                lane(ph, 1, HC, "x..o..x..o..x.."); // Every 3
                lane(ph, 2, SH, "g.g.o.g.g.o.g.g");
            }});

        // ====================================================================
        // 5. BASSLINES & ACID (10 — Transposed, Scale-Aware!)
        // ====================================================================
        v.push_back({"Acid 303 Squelch (Minor)", PhraseCat::Bass, "acid 303 bassline techno squelch octave", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                ph.load_preset_acid_303();
            }});

        v.push_back({"Dub Sub-Bass Riddim", PhraseCat::Bass, "dub bass sub reggae soundsystem spacious", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Dub Sub", 16, 4, 0.14f, 0.88f, 1);
                ph.set_note(0,  0,  0, 0.98f, 100, 1, false, 0.0f, 680.0f);
                ph.set_off(3, 0);
                ph.set_note(6,  0,  0, 0.86f, 100, 1, false, 0.0f, 620.0f);
                ph.set_note(8,  0, -5, 0.92f, 100, 1, false, 0.0f, 540.0f);
                ph.set_off(11, 0);
                ph.set_note(14, 0, -2, 0.80f, 100, 1, false, 0.0f, 700.0f);
            }});

        v.push_back({"Detroit Rolling 16th Bass", PhraseCat::Bass, "detroit techno rolling 16th hypnotic bass", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Detroit Roll", 16, 4, 0.0f, 0.65f, 1);
                const int8_t seq[16] = {0, 0, 12, 0, 0, 7, 0, 0, 10, 0, 0, 7, 0, 3, 0, 7};
                for (uint32_t i = 0; i < 16; ++i) {
                    const bool acc = (i % 3 == 0);
                    ph.set_note(i, 0, seq[i], acc ? 0.96f : 0.68f, 100, 1, false, 0.0f, acc ? 2600.0f : 950.0f);
                }
            }});

        v.push_back({"Italo / Electro Octave Pump", PhraseCat::Bass, "italo disco electro octave pump synthwave bass", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Electro Octave", 16, 4, 0.0f, 0.72f, 1);
                for (uint32_t i = 0; i < 16; i += 2) {
                    ph.set_note(i, 0, (i % 4 == 0) ? 0 : 12, (i % 4 == 0) ? 0.95f : 0.80f);
                }
                ph.set_note(15, 0, 10, 0.72f);
            }});

        v.push_back({"UK Garage / Reese Bounce", PhraseCat::Bass, "ukg garage reese bass 2step bounce", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "UKG Bounce", 16, 4, 0.30f, 0.76f, 1);
                ph.set_note(0,  0,  0, 0.96f);
                ph.set_note(3,  0,  3, 0.80f);
                ph.set_note(6,  0,  0, 0.88f);
                ph.set_note(10, 0,  7, 0.92f);
                ph.set_note(12, 0,  5, 0.84f);
                ph.set_note(14, 0,  3, 0.78f);
            }});

        v.push_back({"Funk / Boogie Syncopation", PhraseCat::Bass, "funk boogie bass groove syncopated minor7", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Funk Boogie", 16, 4, 0.14f, 0.68f, 1);
                ph.set_note(0,  0,  0, 0.98f);
                ph.set_note(3,  0,  0, 0.70f);
                ph.set_note(6,  0,  3, 0.88f);
                ph.set_note(7,  0,  5, 0.84f);
                ph.set_note(8,  0,  7, 0.94f);
                ph.set_note(11, 0, 10, 0.86f);
                ph.set_note(13, 0, 12, 0.90f);
                ph.set_note(15, 0, 10, 0.74f);
            }});

        v.push_back({"House Organ / M1 Bass", PhraseCat::Bass, "house m1 organ bass 90s deep classic", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "House M1 Bass", 16, 4, 0.18f, 0.70f, 1);
                ph.set_note(0,  0,  0, 0.96f);
                ph.set_note(3,  0,  0, 0.88f);
                ph.set_note(6,  0,  3, 0.90f);
                ph.set_note(10, 0,  7, 0.94f);
                ph.set_note(12, 0,  5, 0.84f);
                ph.set_note(14, 0,  3, 0.82f);
            }});

        v.push_back({"Krautrock Motorik 8th Bass", PhraseCat::Bass, "krautrock motorik neu bass pulse hypnotic", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Motorik Bass", 16, 4, 0.0f, 0.84f, 1);
                const int8_t ns[8] = {0, 0, 0, 0, 0, 0, -2, 0};
                for (uint32_t i = 0; i < 8; ++i) {
                    ph.set_note(i * 2, 0, ns[i], (i % 2 == 0) ? 0.94f : 0.78f);
                }
            }});

        v.push_back({"DnB / Jungle Sub Drop", PhraseCat::Bass, "dnb jungle sub bass heavy low", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Jungle Sub", 32, 4, 0.0f, 0.96f, 1);
                ph.set_note(0,  0,  0, 0.98f);
                ph.set_off(10, 0);
                ph.set_note(12, 0,  3, 0.90f);
                ph.set_off(15, 0);
                ph.set_note(16, 0,  0, 0.96f);
                ph.set_note(26, 0, -2, 0.92f);
                ph.set_note(30, 0, -5, 0.88f);
            }});

        v.push_back({"Polymetric 7-Step Acid Bass", PhraseCat::Bass, "polyrhythm 7/16 acid bass modular hypnotic", "7·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                ph.load_preset_polyrhythm_7();
            }});

        // ====================================================================
        // 6. CHORDS & STABS — POLYPHONIC 3-4 COLS (10)
        // ====================================================================
        v.push_back({"Dub Techno Min9 Stabs", PhraseCat::Chords, "dub techno basic channel min9 chord stab poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Dub Min9 Stabs", 16, 4, 0.08f, 0.52f, 4);
                chord(ph, 0,  {0, 3, 7, 14}, 0.92f, 1900.0f);
                chord(ph, 6,  {0, 3, 7, 10}, 0.74f, 1300.0f);
                chord(ph, 12, {0, 3, 7, 14}, 0.82f, 2400.0f);
            }});

        v.push_back({"Deep House Min7 Syncopation", PhraseCat::Chords, "house deep chord min7 stabs syncopated poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "House Min7", 16, 4, 0.22f, 0.62f, 4);
                chord(ph, 0,  {0, 3, 7, 10}, 0.88f);
                chord(ph, 3,  {0, 3, 7, 10}, 0.76f);
                chord(ph, 10, {2, 5, 9, 12}, 0.84f);
                chord(ph, 14, {0, 3, 7, 10}, 0.72f);
            }});

        v.push_back({"Dub / Reggae Offbeat Skank", PhraseCat::Chords, "dub reggae skank offbeat chord poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                ph.load_preset_dub_skank();
            }});

        v.push_back({"Jazz II-V-I Voicings (2-Bar)", PhraseCat::Chords, "jazz ii-v-i 2-5-1 chords neo soul poly", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Jazz II-V-I", 32, 4, 0.20f, 0.90f, 4);
                chord(ph, 0,  {2, 5, 9, 12},  0.86f); // Dm7
                chord(ph, 8,  {7, 11, 14, 17},0.84f); // G7
                chord(ph, 16, {0, 4, 7, 11},  0.90f); // Cmaj7
                chord(ph, 24, {0, 4, 7, 14},  0.82f); // Cadd9
            }});

        v.push_back({"Neo-Soul Min11 / Maj9 Swell", PhraseCat::Chords, "neosoul rnb jazz chords min11 maj9 poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Neo-Soul Chords", 16, 4, 0.26f, 0.92f, 4);
                chord(ph, 0,  {0, 3, 7, 10},  0.86f, 20000.0f, 0.04f);
                chord(ph, 6,  {5, 8, 12, 15}, 0.80f, 20000.0f, 0.08f);
                chord(ph, 10, {3, 7, 10, 14}, 0.88f, 20000.0f, 0.05f);
            }});

        v.push_back({"Ambient Sus2 / Fifths Drift", PhraseCat::Chords, "ambient pad sus2 drone fifths slow poly", "32·2LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Ambient Sus2", 32, 2, 0.0f, 0.98f, 4);
                chord(ph, 0,  {0, 7, 14, 19}, 0.78f);
                chord(ph, 8,  {-2, 5, 12, 14},0.74f);
                chord(ph, 16, {-4, 3, 10, 14},0.76f);
                chord(ph, 24, {-5, 2, 7, 12}, 0.72f);
            }});

        v.push_back({"Detroit Parallel Min7 Planing", PhraseCat::Chords, "detroit techno house parallel min7 chords poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Detroit Min7", 16, 4, 0.06f, 0.70f, 4);
                chord(ph, 0,  {0, 3, 7, 10},  0.90f);
                chord(ph, 6,  {3, 6, 10, 13}, 0.82f);
                chord(ph, 10, {5, 8, 12, 15}, 0.88f);
                chord(ph, 14, {2, 5, 9, 12},  0.80f);
            }});

        v.push_back({"UK Garage Organ Chords", PhraseCat::Chords, "ukg garage organ chords 2step stabs poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "UKG Organ", 16, 4, 0.34f, 0.48f, 3);
                chord(ph, 0,  {0, 3, 7},  0.90f);
                chord(ph, 3,  {0, 3, 7},  0.76f);
                chord(ph, 6,  {5, 8, 12}, 0.84f);
                chord(ph, 11, {3, 7, 10}, 0.86f);
                chord(ph, 14, {0, 3, 7},  0.78f);
            }});

        v.push_back({"Rhythmic Triad Pulse", PhraseCat::Chords, "triad chord pulse 16th stabs synth pop", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Triad Pulse", 16, 4, 0.0f, 0.45f, 3);
                for (uint32_t s : {0u, 2u, 3u, 6u, 8u, 10u, 11u, 14u}) {
                    chord(ph, s, {0, 3, 7}, (s % 4 == 0) ? 0.92f : 0.72f);
                }
            }});

        v.push_back({"Phrygian Dark Warehouse Stabs", PhraseCat::Chords, "phrygian dark techno industrial stabs poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Phrygian Stabs", 16, 4, 0.0f, 0.56f, 3);
                chord(ph, 0,  {0, 7, 12},  0.96f, 2200.0f);
                chord(ph, 6,  {1, 8, 13},  0.84f, 1600.0f);
                chord(ph, 12, {0, 3, 7},   0.90f, 2800.0f);
                chord(ph, 15, {1, 5, 8},   0.72f, 1400.0f);
            }});

        // ====================================================================
        // 7. MELODIES, ARPS & MODULAR OSTINATOS (10)
        // ====================================================================
        v.push_back({"Berlin School 8-Step Sequence", PhraseCat::Melody, "berlin school tangerine dream schulze analog arp", "8·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Berlin School", 8, 4, 0.0f, 0.72f, 1);
                const int8_t ns[8] = {0, 7, 12, 3, 7, 10, 12, 7};
                for (uint32_t i = 0; i < 8; ++i) {
                    ph.set_note(i, 0, ns[i], (i % 3 == 0) ? 0.94f : 0.76f, 100, 1, false, 0.0f, (i % 3 == 0) ? 3600.0f : 1500.0f);
                }
            }});

        v.push_back({"Buchla West-Coast 7-Step Pluck", PhraseCat::Melody, "buchla westcoast modular 7/16 pluck lpg polyrhythm", "7·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Buchla 7-Step", 7, 4, 0.0f, 0.65f, 1);
                const int8_t ns[7] = {0, 12, 7, 14, 3, 10, 19};
                const float cuts[7] = {3800.0f, 1400.0f, 2600.0f, 5200.0f, 1100.0f, 3000.0f, 4400.0f};
                for (uint32_t i = 0; i < 7; ++i) {
                    ph.set_note(i, 0, ns[i], (i == 0 || i == 3) ? 0.94f : 0.74f, (i == 6) ? 78 : 100, 1, false, 0.0f, cuts[i]);
                }
            }});

        v.push_back({"Min9 Triplet Arp (6 LPB)", PhraseCat::Melody, "arp min9 triplet 6lpb synth melody", "8·6LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                ph.load_preset_chord_arp();
            }});

        v.push_back({"IDM / Lo-Fi Nostalgia Melody", PhraseCat::Melody, "idm boc boards of canada lofi warm melody", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "IDM Nostalgia", 16, 4, 0.14f, 0.86f, 1);
                ph.set_note(0,  0, 12, 0.86f);
                ph.set_note(3,  0, 10, 0.72f);
                ph.set_note(6,  0,  7, 0.84f);
                ph.set_note(8,  0,  3, 0.78f);
                ph.set_note(11, 0,  5, 0.68f, 80);
                ph.set_note(14, 0,  7, 0.82f);
            }});

        v.push_back({"Electro Synth Lead Hook", PhraseCat::Melody, "electro lead hook synth melody riff", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Electro Hook", 16, 4, 0.0f, 0.74f, 1);
                ph.set_note(0,  0,  0, 0.94f);
                ph.set_note(2,  0,  3, 0.84f);
                ph.set_note(4,  0,  7, 0.92f);
                ph.set_note(7,  0, 10, 0.88f);
                ph.set_note(10, 0, 12, 0.96f);
                ph.set_note(12, 0, 10, 0.84f);
                ph.set_note(14, 0,  7, 0.86f);
            }});

        v.push_back({"Dub Melodica / Delay Call", PhraseCat::Melody, "dub melodica augustus pablo echo sparse melody", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Dub Melodica", 32, 4, 0.16f, 0.88f, 1);
                ph.set_note(0,  0,  7, 0.88f);
                ph.set_note(2,  0, 10, 0.82f);
                ph.set_note(4,  0, 12, 0.92f);
                ph.set_off(8, 0);
                ph.set_note(18, 0, 10, 0.80f);
                ph.set_note(20, 0,  7, 0.86f);
                ph.set_note(22, 0,  3, 0.84f);
                ph.set_off(26, 0);
            }});

        v.push_back({"Acid High Counter-Melody", PhraseCat::Melody, "acid counterpoint melody ratchet high techno", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Acid Counter", 16, 4, 0.04f, 0.62f, 1);
                ph.set_note(2,  0, 12, 0.88f, 100, 1, false, 0.0f, 3200.0f);
                ph.set_note(5,  0, 15, 0.82f, 100, 1, false, 0.0f, 2400.0f);
                ph.set_note(8,  0, 19, 0.92f, 100, 2, false, 0.0f, 4400.0f);
                ph.set_note(11, 0, 17, 0.78f,  85, 1, false, 0.0f, 2000.0f);
                ph.set_note(14, 0, 15, 0.90f, 100, 1, false, 0.0f, 3600.0f);
            }});

        v.push_back({"Euphoric 16th Gate Arp", PhraseCat::Melody, "arp trance euphoric 16th gate synth", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "16th Gate Arp", 16, 4, 0.0f, 0.55f, 1);
                const int8_t ns[16] = {0, 7, 12, 0, 7, 12, 15, 12, 0, 7, 12, 0, 10, 14, 19, 14};
                for (uint32_t i = 0; i < 16; ++i) {
                    ph.set_note(i, 0, ns[i], (i % 4 == 0) ? 0.95f : 0.78f);
                }
            }});

        v.push_back({"Krautrock 5-Step Ostinato", PhraseCat::Melody, "krautrock 5/16 ostinato polyrhythm modal melody", "5·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Kraut 5-Step", 5, 4, 0.0f, 0.78f, 1);
                const int8_t ns[5] = {0, 3, 7, 10, 5};
                for (uint32_t i = 0; i < 5; ++i) ph.set_note(i, 0, ns[i], (i == 0) ? 0.94f : 0.78f);
            }});

        v.push_back({"Pentatonic Call & Response (2-Bar)", PhraseCat::Melody, "pentatonic melody call response 2bar lead", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Call & Response", 32, 4, 0.08f, 0.80f, 1);
                // Bar 1: Call
                ph.set_note(0,  0,  0, 0.92f);
                ph.set_note(3,  0,  3, 0.82f);
                ph.set_note(6,  0,  7, 0.90f);
                ph.set_note(8,  0, 10, 0.86f);
                ph.set_off(12, 0);
                // Bar 2: Response
                ph.set_note(16, 0, 12, 0.94f);
                ph.set_note(19, 0, 10, 0.84f);
                ph.set_note(22, 0,  7, 0.88f);
                ph.set_note(24, 0,  5, 0.80f);
                ph.set_note(26, 0,  3, 0.86f);
                ph.set_note(28, 0,  0, 0.92f);
            }});

        // ====================================================================
        // 8. DEEP UNDERGROUND, WORLD & EXPERIMENTAL BANGERS (+28 -> 104 CLIPS!)
        // ====================================================================

        // --- DEEP CLUB & UNDERGROUND (6) ---
        v.push_back({"Bristol UK Bass / Timedance", PhraseCat::DrumClub, "bristol uk bass timedance batu sparse dubstep club", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Bristol UK Bass", 16, 4, 0.24f);
                lane(ph, 0, K,  "X.....x...X....g");
                lane(ph, 1, RM, "......o.....X..?");
                lane(ph, 2, CH, "..g.x...g.o...2.");
                lane(ph, 3, LT, "...o.......g..x.");
            }});

        v.push_back({"Chicago Footwork / Juke (160)", PhraseCat::DrumClub, "footwork juke chicago 160 rashad 3-3-2 rapid", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Footwork Juke", 16, 4, 0.0f);
                lane(ph, 0, K,  "X..X..X...X..X..");
                lane(ph, 1, CP, "....x.......x..2");
                lane(ph, 2, CH, "x.x.2.x.x.x.3.x.");
                lane(ph, 3, RM, "..o.....o.....o.");
            }});

        v.push_back({"Durban Gqom Broken Tom", PhraseCat::DrumClub, "gqom durban south africa dark broken tom hypnotic", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Durban Gqom", 16, 4, 0.14f);
                lane(ph, 0, K,  "X...x..X....x...");
                lane(ph, 1, LT, "..X...o...X..o.g");
                lane(ph, 2, RM, "....X.....o...x.");
                lane(ph, 3, SH, "g.o.g.o.g.o.g.o.");
            }});

        v.push_back({"West London Broken Beat (2-Bar)", PhraseCat::DrumClub, "broken beat bruk west london ig culture jazz club 2bar", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Bruk 2-Bar", 32, 4, 0.30f);
                lane(ph, 0, K,  "X.....X...x.....X.....X..g..x...");
                lane(ph, 1, S,  "....g..X....X.......g..X.....X.g");
                lane(ph, 2, CH, "x.o.x.g.x.o.x.g.x.o.x.g.x.o.x.2.");
                lane(ph, 3, CP, "............o...............o...");
            }});

        v.push_back({"Amapiano Log-Drum Pocket (2-Bar)", PhraseCat::DrumClub, "amapiano south africa shaker log drum deep 2bar", "32·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Amapiano Pocket", 32, 4, 0.18f);
                lane(ph, 0, K,  "X...X...X...X...X...X...X...X...");
                lane(ph, 1, SH, "o.x.o.x.o.x.o.x.o.x.o.x.o.x.o.x.");
                lane(ph, 2, RM, "......o.......o.......o....o..o.");
                lane(ph, 3, LT, "................X..x..X...x.X.x.");
            }});

        v.push_back({"Hardgroove / Tribal Techno Loop", PhraseCat::DrumClub, "hardgroove tribal techno rolling conga 909 club", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Hardgroove 909", 16, 4, 0.08f);
                lane(ph, 0, K,  "X...X...X...X...");
                lane(ph, 1, LC, ".o.X..o..o.X..o.");
                lane(ph, 2, HC, "..g..x.g..g..x.2");
                lane(ph, 3, OH, "..X...X...X...X.");
            }});

        // --- DEEP WORLD & GROOVE (4) ---
        v.push_back({"Baile Funk / Tamborzão", PhraseCat::DrumGroove, "baile funk brazil rio tamborzao club bounce", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Baile Tamborzao", 16, 4, 0.06f);
                lane(ph, 0, K,  "X..x..X...x..X..");
                lane(ph, 1, LT, "...X.....X....x.");
                lane(ph, 2, S,  "....x.......x..g");
                lane(ph, 3, CP, "......o.......o.");
            }});

        v.push_back({"Dancehall / Dem Bow (90s)", PhraseCat::DrumGroove, "dancehall dembow kingston jamaica riddim reggaeton", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Dem Bow 90s", 16, 4, 0.08f);
                lane(ph, 0, K,  "X...X...X...X...");
                lane(ph, 1, S,  "...X..X....X..X.");
                lane(ph, 2, RM, "...o..o....o..o.");
                lane(ph, 3, CH, "g.x.g.x.g.x.g.2.");
            }});

        v.push_back({"West African 6/8 Bembé Bell", PhraseCat::DrumGroove, "bembe 6/8 12/8 west africa bell afrocuban world", "12·3LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Bembe 6/8 Bell", 12, 3, 0.0f);
                lane(ph, 0, CB, "X.X.XX.X.X.X");
                lane(ph, 1, K,  "X.....x..o..");
                lane(ph, 2, LC, "..o..X...o.x");
                lane(ph, 3, HC, "....x..o..g.");
            }});

        v.push_back({"Cumbia Rebajada (Hypnotic)", PhraseCat::DrumGroove, "cumbia rebajada monterrey slow latin hypnotic dub", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Cumbia Rebajada", 16, 4, 0.22f);
                lane(ph, 0, K,  "X.....x.X.....x.");
                lane(ph, 1, SH, "X.o.g.X.X.o.g.X.");
                lane(ph, 2, LC, "..o.x.....o.x...");
                lane(ph, 3, HC, "......o.......x.");
            }});

        // --- DEEP BREAKS & SLICES (4) ---
        v.push_back({"Hot Pants Break (Bobby Byrd, GM)", PhraseCat::Breaks, "hot pants break bobby byrd funk jungle tambourine gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Hot Pants (GM)", 16, 4, 0.14f);
                lane(ph, 0, K,  "X.........X.x...");
                lane(ph, 1, S,  "....X..g.g..X..g");
                lane(ph, 2, TB, "x.x.x.x.x.x.x.x.");
                lane(ph, 3, OH, "..o.......o.....");
            }});

        v.push_back({"Cold Sweat / Stubblefield (GM)", PhraseCat::Breaks, "cold sweat clyde stubblefield james brown funk break gm", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Cold Sweat (GM)", 16, 4, 0.16f);
                lane(ph, 0, K,  "X.....x...X.....");
                lane(ph, 1, S,  "....X..g.g...X.g");
                lane(ph, 2, CH, "x.o.x.o.x.o.x.o.");
                lane(ph, 3, OH, "..............x.");
            }});

        v.push_back({"Footwork / Jungle Slice Flip", PhraseCat::Breaks, "footwork jungle slices chop 3-3-2 jump cut 0s", "16·Slices", false, true, false,
            [](RtPhrase& ph, uint16_t n_sl) {
                init_mel(ph, "Footwork Slices", 16, 4, 0.0f, 0.98f, 1, PhraseMode::Slices);
                const uint16_t ns = std::max<uint16_t>(1, n_sl);
                const uint16_t ord[16] = {0, 0, 4, 0, 4, 4, 10, 4, 0, 12, 4, 12, 14, 4, 15, 4};
                for (uint16_t i = 0; i < 16; ++i) {
                    const uint8_t rat = (i == 11 || i == 15) ? 2 : 1;
                    ph.set_slice(i, 0, ord[i] % ns, (i % 3 == 0) ? 0.98f : 0.82f, 100, rat, (i == 14));
                }
            }});

        v.push_back({"IDM Reverse & Ratchet Micro-Chop", PhraseCat::Breaks, "idm aphex autechre slices reverse ratchet micro chop 0s", "16·Slices", false, true, false,
            [](RtPhrase& ph, uint16_t n_sl) {
                init_mel(ph, "IDM Micro-Chop", 16, 4, 0.08f, 0.95f, 1, PhraseMode::Slices);
                const uint16_t ns = std::max<uint16_t>(1, n_sl);
                const uint16_t ord[16] = {0, 7, 4, 2, 12, 5, 4, 15, 0, 11, 4, 13, 6, 4, 14, 1};
                for (uint16_t i = 0; i < 16; ++i) {
                    const uint8_t rat = (i == 6) ? 3 : ((i == 11 || i == 15) ? 2 : 1);
                    const bool rev = (i == 1 || i == 7 || i == 14);
                    const uint8_t prob = (i == 3 || i == 9) ? 72 : 100;
                    ph.set_slice(i, 0, ord[i] % ns, 0.90f, prob, rat, rev);
                }
            }});

        // --- DEEP POLYRHYTHMS & MODULAR (4) ---
        v.push_back({"Gamelan Kotekan Interlock (16st)", PhraseCat::Polyrhythm, "gamelan bali kotekan hocket interlock polyrhythm world", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Kotekan Interlock", 16, 4, 0.0f);
                lane(ph, 0, HT, "X.x..x.X.x..x.X.");
                lane(ph, 1, MT, ".x.X.x..X.x..x.x");
                lane(ph, 2, LT, "X.......o.......");
                lane(ph, 3, BEL, "....o.......o...");
            }});

        v.push_back({"13/16 Prime-Step Polymeter", PhraseCat::Polyrhythm, "13/16 prime odd meter polymeter modular autechre", "13·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "13/16 Polymeter", 13, 4, 0.0f);
                lane(ph, 0, K,  "X....x..X....");
                lane(ph, 1, RM, "..x....o...x.");
                lane(ph, 2, CH, "x.o.x.o.x.o.2");
                lane(ph, 3, MT, "...o......o..");
            }});

        v.push_back({"5:4 Polyrhythm Grid (20st)", PhraseCat::Polyrhythm, "polyrhythm 5:4 20 steps tension modular prog", "20·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "5:4 Grid (20st)", 20, 4, 0.0f);
                lane(ph, 0, K,  "X...x...X...x...X...");
                lane(ph, 1, RM, "X....o....X....o....");
                lane(ph, 2, CH, "..g...g...g...g...2.");
            }});

        v.push_back({"Euclidean Triple E(5)+E(7)+E(9)", PhraseCat::Polyrhythm, "euclidean triple bjorklund polyrhythm modular techno", "16·4LPB", true, false, false,
            [](RtPhrase& ph, uint16_t) {
                init_drum(ph, "Euclid 5+7+9", 16, 4, 0.0f);
                fill_euclidean(ph, 0, K,  5, 16, 0, 0.96f);
                fill_euclidean(ph, 1, RM, 7, 16, 2, 0.80f);
                fill_euclidean(ph, 2, CH, 9, 16, 1, 0.64f);
            }});

        // --- DEEP BASSLINES (4) ---
        v.push_back({"Bristol Sub-Weight / Halfstep", PhraseCat::Bass, "bristol dubstep timedance sub bass weight halfstep dark", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Bristol Sub", 16, 4, 0.14f, 0.95f, 1);
                ph.set_note(0,  0,  0, 0.98f, 100, 1, false, 0.0f, 380.0f);
                ph.set_note(6,  0,  3, 0.88f, 100, 1, false, 0.0f, 520.0f);
                ph.set_note(9,  0, -2, 0.94f, 100, 1, false, 0.0f, 320.0f);
                ph.set_note(14, 0,  7, 0.78f,  75, 1, false, 0.0f, 640.0f);
            }});

        v.push_back({"SH-101 Minimal Acid Bounce", PhraseCat::Bass, "sh101 roland acid bounce electro techno funky bass", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "SH-101 Bounce", 16, 4, 0.12f, 0.62f, 1);
                ph.set_note(0,  0,  0, 0.96f, 100, 1, false, 0.0f, 2400.0f);
                ph.set_note(2,  0, 12, 0.82f, 100, 1, false, 0.0f, 4200.0f);
                ph.set_note(5,  0,  7, 0.84f, 100, 1, false, 0.0f, 1900.0f);
                ph.set_note(6,  0,  0, 0.90f, 100, 1, false, 0.0f, 1600.0f);
                ph.set_note(10, 0, 10, 0.88f, 100, 1, false, 0.0f, 3600.0f);
                ph.set_note(12, 0,  0, 0.94f, 100, 1, false, 0.0f, 2100.0f);
                ph.set_note(14, 0,  3, 0.86f, 100, 1, false, 0.0f, 2900.0f);
                ph.set_note(15, 0,  5, 0.78f,  80, 1, false, 0.0f, 3200.0f);
            }});

        v.push_back({"Amapiano Log-Drum Bass (2-Bar)", PhraseCat::Bass, "amapiano log drum sub bass percussive bounce 2bar", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Log-Drum Bass", 32, 4, 0.16f, 0.55f, 1);
                ph.set_note(0,  0,  0, 0.96f);
                ph.set_note(14, 0,  0, 0.84f);
                ph.set_note(16, 0,  0, 0.98f);
                ph.set_note(19, 0, -5, 0.90f);
                ph.set_note(22, 0,  0, 0.94f);
                ph.set_note(26, 0,  3, 0.86f);
                ph.set_note(28, 0,  0, 0.96f);
                ph.set_note(30, 0, -2, 0.90f);
            }});

        v.push_back({"Acid 5/16 Polymetric Hypnotic", PhraseCat::Bass, "acid 303 5/16 polymeter modular techno hypnotic bass", "5·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Acid 5/16", 5, 4, 0.0f, 0.58f, 1);
                ph.set_note(0, 0,  0, 0.98f, 100, 1, false, 0.0f, 4600.0f);
                ph.set_note(1, 0,  0, 0.72f, 100, 1, false, 0.0f, 1400.0f);
                ph.set_note(2, 0, 12, 0.92f, 100, 1, false, 0.0f, 5800.0f);
                ph.set_note(3, 0,  3, 0.80f,  85, 1, false, 0.0f, 2200.0f);
                ph.set_note(4, 0, 10, 0.88f, 100, 1, false, 0.0f, 3400.0f);
            }});

        // --- DEEP CHORDS & STABS (3) ---
        v.push_back({"Rave 92 Piano / Hardcore Stabs", PhraseCat::Chords, "rave 92 hardcore jungle piano chord stab classic poly", "16·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Rave 92 Stabs", 16, 4, 0.0f, 0.48f, 4);
                chord(ph, 0,  {0, 3, 7, 12}, 0.96f);
                chord(ph, 3,  {0, 3, 7, 12}, 0.88f);
                chord(ph, 6,  {5, 8, 12, 15}, 0.92f);
                chord(ph, 10, {3, 7, 10, 15}, 0.90f);
                chord(ph, 14, {2, 5, 10, 14}, 0.86f);
            }});

        v.push_back({"Ambient Tape Loop (5-Bar 20st)", PhraseCat::Chords, "ambient tape loop eno basinski 5bar polymeter pad poly", "20·2LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Ambient 5-Bar", 20, 2, 0.0f, 0.98f, 4);
                chord(ph, 0,  {0, 7, 11, 14}, 0.72f, 1800.0f);
                chord(ph, 7,  {5, 9, 12, 16}, 0.68f, 1500.0f);
                chord(ph, 13, {3, 7, 10, 14}, 0.70f, 2100.0f);
            }});

        v.push_back({"Broken Beat Rhodes Voicings (2-Bar)", PhraseCat::Chords, "broken beat bruk rhodes jazz min9 13th syncopated poly", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Bruk Rhodes", 32, 4, 0.28f, 0.72f, 4);
                chord(ph, 0,  {0, 3, 7, 14}, 0.88f, 3400.0f);
                chord(ph, 6,  {0, 3, 10, 14}, 0.78f, 2800.0f);
                chord(ph, 14, {5, 8, 12, 15}, 0.86f, 3600.0f);
                chord(ph, 22, {3, 7, 10, 14}, 0.84f, 3200.0f);
                chord(ph, 28, {-2, 2, 5, 10}, 0.80f, 2600.0f);
            }});

        // --- DEEP MELODIES & ARPS (3) ---
        v.push_back({"Steve Reich / Phase Pulse (12st)", PhraseCat::Melody, "steve reich minimal phase clapping pulse 12/8 mallet", "12·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Reich Phase 12", 12, 4, 0.0f, 0.45f, 2);
                const char* pat = "XXX.XX.X.XX.";
                for (uint32_t i = 0; i < 12; ++i) {
                    if (pat[i] == 'X') {
                        ph.set_note(i, 0, (i == 0 || i == 4 || i == 9) ? 7 : 0, (i == 0) ? 0.94f : 0.78f);
                        if (i == 2 || i == 7) ph.set_note(i, 1, 12, 0.68f);
                    }
                }
            }});

        v.push_back({"Aphex / Braindance Bell Arp (32st)", PhraseCat::Melody, "aphex braindance idm bell fm melancholic melody 32st", "32·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Braindance Bell", 32, 4, 0.06f, 0.86f, 2);
                ph.set_note(0,  0, 12, 0.86f); ph.set_note(0,  1,  0, 0.62f);
                ph.set_note(3,  0, 15, 0.78f);
                ph.set_note(6,  0, 14, 0.82f);
                ph.set_note(10, 0, 10, 0.76f);
                ph.set_note(14, 0,  7, 0.84f);
                ph.set_note(16, 0, 12, 0.88f); ph.set_note(16, 1,  3, 0.60f);
                ph.set_note(19, 0, 19, 0.82f);
                ph.set_note(22, 0, 17, 0.78f);
                ph.set_note(26, 0, 15, 0.80f, 85, 2);
                ph.set_note(29, 0, 14, 0.74f);
            }});

        v.push_back({"Koto / Hirajoshi Pluck (7/8)", PhraseCat::Melody, "koto japan hirajoshi pentatonic 7/8 pluck modular", "7·4LPB", false, false, true,
            [](RtPhrase& ph, uint16_t) {
                init_mel(ph, "Hirajoshi 7/8", 7, 4, 0.0f, 0.68f, 1);
                const int8_t ns[7] = {0, 2, 3, 7, 8, 12, 7};
                for (uint32_t i = 0; i < 7; ++i) {
                    ph.set_note(i, 0, ns[i], (i == 0 || i == 5) ? 0.92f : 0.76f, (i == 6) ? 75 : 100);
                }
            }});

        return v;
    }();
    return kLib;
}

// ============================================================================
// Native Standard MIDI File (.mid SMF Type 0/1) -> RtPhrase Importer
// Zero external dependencies! Auto-quantizes up to 64 lines & 4 poly columns,
// preserving velocities & fractional sub-line micro-timing!
// ============================================================================
inline bool import_midi_file_to_phrase(const std::string& path,
                                       audio_core::sequencer::RtPhrase& out,
                                       bool force_drum_direct = false) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() < 14 || std::memcmp(data.data(), "MThd", 4) != 0) return false;

    auto rd16 = [&](size_t off) -> uint16_t {
        if (off + 2 > data.size()) return 0;
        return static_cast<uint16_t>((data[off] << 8) | data[off + 1]);
    };
    auto rd32 = [&](size_t off) -> uint32_t {
        if (off + 4 > data.size()) return 0;
        return (static_cast<uint32_t>(data[off]) << 24) | (static_cast<uint32_t>(data[off + 1]) << 16) |
               (static_cast<uint32_t>(data[off + 2]) << 8) | static_cast<uint32_t>(data[off + 3]);
    };

    const uint32_t hdr_len = rd32(4);
    const uint16_t n_tracks = rd16(10);
    const uint16_t div_raw = rd16(12);
    if ((div_raw & 0x8000u) != 0 || div_raw == 0) return false; // SMPTE unsupported
    const double tpq = static_cast<double>(div_raw);

    struct MidiNoteEv {
        uint64_t tick{0};
        uint8_t note{60};
        uint8_t vel{100};
        uint8_t ch{0};
    };
    std::vector<MidiNoteEv> notes;
    size_t pos = 8 + hdr_len;
    bool has_drum_ch = false;

    for (uint16_t t = 0; t < n_tracks && pos + 8 <= data.size(); ++t) {
        if (std::memcmp(data.data() + pos, "MTrk", 4) != 0) break;
        const uint32_t trk_len = rd32(pos + 4);
        pos += 8;
        const size_t trk_end = std::min(data.size(), pos + trk_len);
        uint64_t cur_tick = 0;
        uint8_t running_status = 0;

        while (pos < trk_end) {
            // Read VLQ delta-time
            uint32_t delta = 0;
            for (int b = 0; b < 4 && pos < trk_end; ++b) {
                const uint8_t byte = data[pos++];
                delta = (delta << 7) | (byte & 0x7Fu);
                if ((byte & 0x80u) == 0) break;
            }
            cur_tick += delta;
            if (pos >= trk_end) break;

            uint8_t status = data[pos];
            if (status & 0x80u) {
                ++pos;
                if (status < 0xF0u) running_status = status;
            } else {
                status = running_status;
            }

            if (status == 0xFFu) { // Meta event
                if (pos >= trk_end) break;
                ++pos; // meta type
                uint32_t mlen = 0;
                for (int b = 0; b < 4 && pos < trk_end; ++b) {
                    const uint8_t byte = data[pos++];
                    mlen = (mlen << 7) | (byte & 0x7Fu);
                    if ((byte & 0x80u) == 0) break;
                }
                pos = std::min(trk_end, pos + mlen);
            } else if (status == 0xF0u || status == 0xF7u) { // SysEx
                uint32_t slen = 0;
                for (int b = 0; b < 4 && pos < trk_end; ++b) {
                    const uint8_t byte = data[pos++];
                    slen = (slen << 7) | (byte & 0x7Fu);
                    if ((byte & 0x80u) == 0) break;
                }
                pos = std::min(trk_end, pos + slen);
            } else {
                const uint8_t hi = status & 0xF0u;
                const uint8_t ch = status & 0x0Fu;
                if (hi == 0xC0u || hi == 0xD0u) {
                    if (pos < trk_end) ++pos;
                } else if (hi >= 0x80u && hi <= 0xE0u) {
                    if (pos + 2 > trk_end) break;
                    const uint8_t d1 = data[pos++];
                    const uint8_t d2 = data[pos++];
                    if (hi == 0x90u && d2 > 0) {
                        if (ch == 9) has_drum_ch = true;
                        notes.push_back(MidiNoteEv{cur_tick, d1, d2, ch});
                    }
                }
            }
        }
        pos = trk_end;
    }

    if (notes.empty()) return false;
    std::sort(notes.begin(), notes.end(), [](const MidiNoteEv& a, const MidiNoteEv& b) {
        return a.tick < b.tick || (a.tick == b.tick && a.note < b.note);
    });

    const bool is_drums = force_drum_direct || has_drum_ch;
    const uint64_t max_tick = notes.back().tick;
    const double total_beats = std::max(1.0, std::ceil((static_cast<double>(max_tick) / tpq) + 0.05));
    const uint8_t lpb = (total_beats <= 8.0) ? 4u : ((total_beats <= 16.0) ? 4u : 2u);
    uint32_t n_lines = static_cast<uint32_t>(std::lround(total_beats * static_cast<double>(lpb)));
    // Round up cleanly to musical bar/beat boundaries up to 64 lines
    if (n_lines <= 16) n_lines = 16;
    else if (n_lines <= 32) n_lines = 32;
    else n_lines = std::min<uint32_t>(64u, n_lines);

    // For melodic clips, center root around the first note's octave (keeps offsets cleanly in [-36..+36]!)
    int base_midi = 48;
    if (!is_drums) {
        const int first_n = static_cast<int>(notes.front().note);
        base_midi = (first_n / 12) * 12; // C of that octave
    }

    out.clear();
    out.set_name(std::filesystem::path(path).stem().string().c_str());
    out.num_lines = n_lines;
    out.lpb = lpb;
    out.loop = true;
    out.swing = 0.0f;
    out.gate = is_drums ? 0.99f : 0.82f;
    out.mode = is_drums ? audio_core::sequencer::PhraseMode::Direct : audio_core::sequencer::PhraseMode::Transposed;

    uint8_t max_col_used = 1;
    const double ticks_per_line = tpq / static_cast<double>(lpb);
    for (const auto& ev : notes) {
        const double line_f = static_cast<double>(ev.tick) / std::max(1.0, ticks_per_line);
        uint32_t li = static_cast<uint32_t>(std::floor(line_f + 1e-4));
        if (li >= n_lines) continue;
        float frac = static_cast<float>(line_f - static_cast<double>(li));
        if (frac > 0.88f && li + 1u < n_lines) {
            ++li;
            frac = 0.0f;
        }
        const float dly = std::clamp(frac, 0.0f, 0.85f);
        const int8_t off = static_cast<int8_t>(std::clamp(static_cast<int>(ev.note) - base_midi, -36, 36));
        const float vel = std::clamp(static_cast<float>(ev.vel) / 127.0f, 0.08f, 1.0f);

        // Find first free column 0..3 on this line
        for (size_t c = 0; c < audio_core::sequencer::PhraseSlotLine::kMaxCols; ++c) {
            if (!out.lines[li].cols[c].active) {
                out.set_note(li, c, off, vel, 100, 1, false, dly);
                max_col_used = std::max<uint8_t>(max_col_used, static_cast<uint8_t>(c + 1u));
                break;
            }
        }
    }
    out.num_cols = max_col_used;
    return out.has_any_active();
}

// ============================================================================
// Native Renoise Phrase (.xrnp XML) -> RtPhrase Importer
// Parses standard Renoise <InstrumentPhrase> XML files directly (no conversion!).
// ============================================================================
inline bool import_xrnp_file_to_phrase(const std::string& path,
                                       audio_core::sequencer::RtPhrase& out) {
    std::ifstream in(path);
    if (!in.is_open()) return false;
    std::string xml((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (xml.find("<InstrumentPhrase") == std::string::npos && xml.find("<Lines>") == std::string::npos) {
        return false;
    }

    auto extract_tag = [&](const std::string& src, const char* tag, size_t from = 0) -> std::string {
        const std::string open = std::string("<") + tag + ">";
        const std::string close = std::string("</") + tag + ">";
        const size_t a = src.find(open, from);
        if (a == std::string::npos) return {};
        const size_t b = src.find(close, a + open.size());
        if (b == std::string::npos) return {};
        return src.substr(a + open.size(), b - (a + open.size()));
    };

    auto parse_renoise_note = [](const std::string& tok) -> int {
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
        // Renoise internal note scale: C-0 = 0, C-3 = 36 (GM Kick), C-4 = 48 (default BaseNote)
        return std::clamp(oct * 12 + pc, 0, 127);
    };

    out.clear();
    const std::string nm = extract_tag(xml, "Name");
    out.set_name(nm.empty() ? std::filesystem::path(path).stem().string().c_str() : nm.c_str());

    const std::string nl_s = extract_tag(xml, "NumberOfLines");
    const std::string lpb_s = extract_tag(xml, "LPB");
    const std::string loop_s = extract_tag(xml, "Looping");
    const std::string cols_s = extract_tag(xml, "VisibleNoteColumns");
    const std::string base_s = extract_tag(xml, "BaseNote");
    const std::string kt_s = extract_tag(xml, "KeyTracking");
    const std::string amode_s = extract_tag(xml, "AethelMode");
    const std::string aswg_s = extract_tag(xml, "AethelSwing");
    const std::string agate_s = extract_tag(xml, "AethelGate");
    const int base_note = base_s.empty() ? 48 : std::clamp(std::atoi(base_s.c_str()), 0, 127);
    const bool is_direct = (kt_s == "None");
    out.num_lines = std::clamp<uint32_t>(nl_s.empty() ? 16u : static_cast<uint32_t>(std::atoi(nl_s.c_str())), 1u, audio_core::sequencer::RtPhrase::kMaxLines);
    out.lpb = std::clamp<uint8_t>(lpb_s.empty() ? 4u : static_cast<uint8_t>(std::atoi(lpb_s.c_str())), 1u, 16u);
    out.loop = (loop_s != "false" && loop_s != "0");
    out.num_cols = std::clamp<uint8_t>(cols_s.empty() ? 1u : static_cast<uint8_t>(std::atoi(cols_s.c_str())), 1u, 4u);
    if (!amode_s.empty()) {
        out.mode = static_cast<audio_core::sequencer::PhraseMode>(std::clamp(std::atoi(amode_s.c_str()), 0, 6));
    } else {
        out.mode = is_direct ? audio_core::sequencer::PhraseMode::Direct : audio_core::sequencer::PhraseMode::Transposed;
    }
    out.swing = aswg_s.empty() ? 0.0f : std::clamp(static_cast<float>(std::atof(aswg_s.c_str())), 0.0f, 1.0f);
    out.gate = agate_s.empty() ? 0.90f : std::clamp(static_cast<float>(std::atof(agate_s.c_str())), 0.05f, 1.0f);

    size_t pos = 0;
    uint8_t max_col = out.num_cols;
    while (true) {
        const size_t lstart = xml.find("<Line index=\"", pos);
        if (lstart == std::string::npos) break;
        const size_t idx_start = lstart + 13;
        const size_t idx_end = xml.find('"', idx_start);
        if (idx_end == std::string::npos) break;
        const uint32_t line_idx = static_cast<uint32_t>(std::max(0, std::atoi(xml.substr(idx_start, idx_end - idx_start).c_str())));
        const size_t lend = xml.find("</Line>", idx_end);
        if (lend == std::string::npos) break;
        const std::string lbody = xml.substr(idx_end, lend - idx_end);
        pos = lend + 7;
        if (line_idx >= out.num_lines) continue;

        size_t cpos = 0;
        size_t col = 0;
        while (col < audio_core::sequencer::PhraseSlotLine::kMaxCols) {
            const size_t nc_a = lbody.find("<NoteColumn>", cpos);
            if (nc_a == std::string::npos) break;
            const size_t nc_b = lbody.find("</NoteColumn>", nc_a);
            if (nc_b == std::string::npos) break;
            const std::string cbody = lbody.substr(nc_a, nc_b - nc_a);
            cpos = nc_b + 13;

            const std::string n_tok = extract_tag(cbody, "Note");
            const std::string sl_tok = extract_tag(cbody, "AethelSlice");
            const std::string pr_tok = extract_tag(cbody, "AethelProb");
            const std::string rt_tok = extract_tag(cbody, "AethelRatchet");
            const std::string rv_tok = extract_tag(cbody, "AethelReverse");
            const std::string ct_tok = extract_tag(cbody, "AethelCutoff");
            const int parsed = parse_renoise_note(n_tok);
            if (parsed == -2) {
                out.set_off(line_idx, col);
            } else if (!sl_tok.empty() || parsed >= 0) {
                float vel = 0.90f;
                const std::string v_tok = extract_tag(cbody, "Volume");
                if (!v_tok.empty() && v_tok != ".." && v_tok != "--") {
                    const int hv = static_cast<int>(std::strtol(v_tok.c_str(), nullptr, 16));
                    vel = std::clamp(static_cast<float>(hv) / 128.0f, 0.08f, 1.0f);
                }
                float dly = 0.0f;
                const std::string d_tok = extract_tag(cbody, "Delay");
                if (!d_tok.empty() && d_tok != ".." && d_tok != "--") {
                    const int hd = static_cast<int>(std::strtol(d_tok.c_str(), nullptr, 16));
                    dly = std::clamp(static_cast<float>(hd) / 256.0f, 0.0f, 0.88f);
                }
                const uint8_t prob = pr_tok.empty() ? 100u : static_cast<uint8_t>(std::clamp(std::atoi(pr_tok.c_str()), 0, 100));
                const uint8_t rat = rt_tok.empty() ? 1u : static_cast<uint8_t>(std::clamp(std::atoi(rt_tok.c_str()), 1, 8));
                const bool rev = (rv_tok == "1" || rv_tok == "true");
                const float cut = ct_tok.empty() ? 20000.0f : std::clamp(static_cast<float>(std::atof(ct_tok.c_str())), 20.0f, 20000.0f);
                if (!sl_tok.empty()) {
                    const uint16_t sid = static_cast<uint16_t>(std::clamp(std::atoi(sl_tok.c_str()), 0, 63));
                    out.set_slice(line_idx, col, sid, vel, prob, rat, rev, dly, cut);
                } else {
                    const int ref_note = is_direct ? 48 : base_note;
                    const int8_t off = static_cast<int8_t>(std::clamp(parsed - ref_note, -36, 36));
                    out.set_note(line_idx, col, off, vel, prob, rat, rev, dly, cut);
                }
                max_col = std::max<uint8_t>(max_col, static_cast<uint8_t>(col + 1u));
            }
            ++col;
        }
    }
    out.num_cols = max_col;
    return out.has_any_active();
}

// ============================================================================
// Native Renoise-Compatible Phrase (.xrnp XML) Exporter
// Lossless in Aethel Groove (preserves Mode, Swing, Gate, Slices, Ratchets,
// Probability, Reverse & Cutoff) AND directly importable into Renoise!
// ============================================================================
inline bool export_phrase_to_xrnp(const audio_core::sequencer::RtPhrase& ph,
                                  const std::string& path) {
    std::error_code ec;
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream out(p, std::ios::trunc);
    if (!out.is_open()) return false;

    auto xml_esc = [](const char* s) -> std::string {
        std::string r;
        if (!s) return r;
        for (const char* q = s; *q; ++q) {
            if (*q == '&') r += "&amp;";
            else if (*q == '<') r += "&lt;";
            else if (*q == '>') r += "&gt;";
            else if (*q == '"') r += "&quot;";
            else r.push_back(*q);
        }
        return r;
    };

    auto fmt_renoise_note = [](int midi_note) -> std::string {
        static constexpr const char* kN[12] = {"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"};
        const int m = std::clamp(midi_note, 0, 119);
        return std::string(kN[m % 12]) + std::to_string(m / 12);
    };

    const bool is_direct = (ph.mode == audio_core::sequencer::PhraseMode::Direct);
    const uint32_t nl = std::clamp<uint32_t>(ph.num_lines, 1u, audio_core::sequencer::RtPhrase::kMaxLines);
    const uint8_t nc = std::clamp<uint8_t>(ph.num_cols, 1u, 4u);

    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out << "<InstrumentPhrase doc_version=\"1\">\n";
    out << "  <Name>" << xml_esc(ph.name[0] ? ph.name : "Phrase") << "</Name>\n";
    out << "  <NumberOfLines>" << nl << "</NumberOfLines>\n";
    out << "  <LPB>" << static_cast<int>(std::clamp<uint8_t>(ph.lpb, 1u, 16u)) << "</LPB>\n";
    out << "  <Looping>" << (ph.loop ? "true" : "false") << "</Looping>\n";
    out << "  <VisibleNoteColumns>" << static_cast<int>(nc) << "</VisibleNoteColumns>\n";
    out << "  <BaseNote>48</BaseNote>\n";
    out << "  <KeyTracking>" << (is_direct ? "None" : "Transpose") << "</KeyTracking>\n";
    out << "  <AethelMode>" << static_cast<int>(ph.mode) << "</AethelMode>\n";
    out << "  <AethelSwing>" << ph.swing << "</AethelSwing>\n";
    out << "  <AethelGate>" << ph.gate << "</AethelGate>\n";
    out << "  <Lines>\n";

    for (uint32_t li = 0; li < nl; ++li) {
        const auto& line = ph.lines[li];
        bool any = false;
        for (size_t c = 0; c < nc; ++c) {
            if (line.cols[c].active || line.cols[c].note_off) { any = true; break; }
        }
        if (!any) continue;
        out << "    <Line index=\"" << li << "\">\n";
        out << "      <NoteColumns>\n";
        for (size_t c = 0; c < nc; ++c) {
            const auto& n = line.cols[c];
            out << "        <NoteColumn>";
            if (n.note_off) {
                out << "<Note>OFF</Note>";
            } else if (n.active) {
                const int midi = std::clamp(48 + static_cast<int>(n.note_offset), 0, 119);
                out << "<Note>" << fmt_renoise_note(midi) << "</Note>";
                char vhex[8];
                std::snprintf(vhex, sizeof(vhex), "%02X", std::clamp(static_cast<int>(std::lround(n.velocity * 128.0f)), 1, 128));
                out << "<Volume>" << vhex << "</Volume>";
                if (n.delay > 0.004f) {
                    char dhex[8];
                    std::snprintf(dhex, sizeof(dhex), "%02X", std::clamp(static_cast<int>(std::lround(n.delay * 256.0f)), 0, 255));
                    out << "<Delay>" << dhex << "</Delay>";
                }
                if (n.is_slice) out << "<AethelSlice>" << n.slice_id << "</AethelSlice>";
                if (n.probability < 100) out << "<AethelProb>" << static_cast<int>(n.probability) << "</AethelProb>";
                if (n.ratchet > 1) out << "<AethelRatchet>" << static_cast<int>(n.ratchet) << "</AethelRatchet>";
                if (n.reverse) out << "<AethelReverse>1</AethelReverse>";
                if (n.cutoff < 19950.0f) out << "<AethelCutoff>" << n.cutoff << "</AethelCutoff>";
            } else {
                out << "<Note>---</Note>";
            }
            out << "</NoteColumn>\n";
        }
        out << "      </NoteColumns>\n";
        out << "    </Line>\n";
    }

    out << "  </Lines>\n";
    out << "</InstrumentPhrase>\n";
    out.flush();
    return out.good();
}

} // namespace aethel_groove

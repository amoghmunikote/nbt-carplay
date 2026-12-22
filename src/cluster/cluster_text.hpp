// cluster_text.hpp - the street name for the 6WB cluster's top line (nbt_cluster: HUDTerminal 210, field 0x1A), as the
// MOST string the cluster gets: its coding byte, the text, its end.
//
// Until 2026-12-11 every street went as ISO-8859-15 (coding 01, car-verified on the 6WB, umlauts ok) and every
// character outside it became '?': Chinese (JayJay3071/nbt-android-auto #11, #38), Korean (#71) and Romanian ă / ș / ț
// (#54) street names showed as "????". Now:
//   - a street whose characters all have a byte in ISO-8859-15 goes as before, [01][text][00], byte for byte;
//   - any other street goes as UTF-16BE, [00][text][00 00] (MOST string coding 00). The HMI sends the 6WB its own
//     list texts so (kombi_list.hpp, car traces 2026-12-03), and an NBT Evo project's 6WB street names in UTF-16 showed
//     Chinese on the car (st1ng/nbtevo-carplay-advanced #24, #26). Not car-tested here.
//   - the 6WB reads coding 01 as Latin-1 (ISO-8859-1), not ISO-8859-15 (car 2026-12-13, F10 6WB, Lithuanian streets:
//     "P. Lukšio g." showed as "P. Luk¨io g." and "S. Žukausko g." as "S. ´ukausko g.", Latin-1's ¨ and ´ at the bytes
//     A8 and B4 that ISO-8859-15 gives š and Ž). So only Latin-1 letters go as one byte; Š š Ž ž Œ œ Ÿ € (where
//     ISO-8859-15 differs) send the street in UTF-16, which showed š ė ų ę č right on the same car (2026-12-12).
// The field shows about 15 characters and cuts on the left: fitStreet works on characters; in the UTF-16 text a CJK or
// Hangul character counts as two (as wide as two Latin ones in the fonts that have them; the cluster's not measured).
#pragma once
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <string>
#include <vector>

namespace ctext {

// UTF-8 -> code points. As toIso did: a byte that starts no sequence is left out, and so is a sequence cut off at the
// end (the phone's session cuts the road at 120 bytes); a broken or overlong sequence, a surrogate, a NUL or a code
// point outside the BMP is '?'
inline std::vector<unsigned> codePoints(const std::string& s) {
    std::vector<unsigned> o;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        unsigned cp = c, len = 1, min = 0;
        if (c < 0x80) {}
        else if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; min = 0x10000; }
        else { ++i; continue; }
        if (i + len > s.size()) break;
        for (unsigned k = 1; k < len; ++k) {
            const unsigned char d = (unsigned char)s[i + k];
            if ((d & 0xC0) != 0x80) { len = k; cp = '?'; min = 0; break; }
            cp = (cp << 6) | (d & 0x3F);
        }
        if (cp < min || cp == 0 || cp > 0xFFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = '?';
        o.push_back(cp);
        i += len;
    }
    return o;
}

// the character's byte in Latin-1 (what the 6WB shows for coding 01, see above), 0 if it has none
inline unsigned char isoByte(unsigned cp) {
    return cp && (cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF)) ? (unsigned char)cp : 0;
}

// columns of the field a character takes: two for CJK and Hangul
inline int width(unsigned c) {
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF && c != 0x303F) || (c >= 0xAC00 && c <= 0xD7A3) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
           (c >= 0xFFE0 && c <= 0xFFE6) ? 2 : 1;
}
inline int width(const std::vector<unsigned>& s, size_t n) { int w = 0; for (size_t i = 0; i < n; ++i) w += width(s[i]); return w; }

inline size_t find(const std::vector<unsigned>& s, const char* latin1) {   // latin1: one byte per character
    const size_t n = std::string(latin1).size();
    for (size_t p = 0; p + n <= s.size(); ++p) {
        size_t k = 0;
        while (k < n && s[p + k] == (unsigned char)latin1[k]) ++k;
        if (k == n) return p;
    }
    return std::string::npos;
}

// a symbol the clusters show as '?' (owner 2026-12-19, 6WA: Waze's " • " between two streets, its arrows and » as
// "?"): « » ·, bullets and the like (not the ellipsis: BMW's own HMI sends it to the cluster, "Dialling number…"),
// arrows, shapes, dingbats and other signs (♥ came as '?', car 2026-12-19), private use, the replacement mark. Letters of every script stay (Romanian, Cyrillic for PR 133's Yandex streets, CJK and Hangul), and
// the rest of Latin-1 (´ ° ...) and currency signs, which the 6WB showed (2026-12-12/13)
inline bool symbol(unsigned c) {
    return c == 0xAB || c == 0xBB || c == 0xB7 || c == 0xA6 || (c >= 0x2020 && c <= 0x206F && c != 0x2026) ||
           (c >= 0x2190 && c <= 0x2BFF) || (c >= 0x2E00 && c <= 0x2E7F) || (c >= 0xE000 && c <= 0xF8FF) ||
           (c >= 0xFE00 && c <= 0xFE0F) || c >= 0xFFF0;
}
// dashes and curly quotes as their ASCII (Waze's "Calea X – Y")
inline unsigned plain(unsigned c) {
    return c >= 0x2010 && c <= 0x2015 ? '-' : c == 0x2018 || c == 0x2019 || c == 0x201A || c == 0x201B ? '\'' :
           c >= 0x201C && c <= 0x201F ? '"' : c;
}
// the field shows about 15 characters and cuts on the left (as nbt_cluster's fitStreet until 2026-12-11, on bytes); the
// colour HUD's street line 0x0C about 22 (Rainer's F11, discussion 56, 2026-12-14), the 6WA HUD's top line 21
// (fskop123-lab's F10, #53, 2026-12-13), a plain 6WA's 18. Symbols (above) are left out and the words after them kept
// (until 2026-12-19 the cluster showed only the first of Waze's streets joined with " • "). What does not fit: as many
// words as fit, then the next one cut with a point if 3 of its letters fit ("Str. Iuliu Hatieganu" in 18: "Str. Iuliu
// Hatieg.", owner 2026-12-19; until then whole words only, "Str. Iuliu")
inline std::vector<unsigned> fitStreet(std::vector<unsigned> s, int cols = 15) {
    {   // symbols out, spaces single, none at either end
        std::vector<unsigned> t;
        for (size_t i = 0; i < s.size(); ++i) {
            const unsigned c = symbol(s[i]) ? ' ' : plain(s[i]);
            if (c == ' ' && (t.empty() || t.back() == ' ')) continue;
            t.push_back(c);
        }
        while (!t.empty() && t.back() == ' ') t.pop_back();
        s.swap(t);
    }
    const char* longForms[] = { "stra\xDF" "e", "Stra\xDF" "e", "strasse", "Strasse" };
    for (int i = 0; i < 4; ++i) {                    // "...straße" -> "...str."
        const size_t p = find(s, longForms[i]);
        if (p == std::string::npos) continue;
        const char* shortForm = i % 2 ? "Str." : "str.";
        s.erase(s.begin() + p, s.begin() + p + std::string(longForms[i]).size());
        s.insert(s.begin() + p, shortForm, shortForm + 4);
    }
    if (width(s, s.size()) <= cols) return s;
    if (find(s, "Richtung ") == 0) s.erase(s.begin(), s.begin() + 9);   // "Richtung Rhönstr." -> "Rhönstr."
    if (width(s, s.size()) <= cols) return s;
    size_t cut = 0;                                  // whole words: the last space with at most cols columns before it
    for (size_t i = 0; i < s.size() && width(s, i) <= cols; ++i)
        if (s[i] == ' ') cut = i;
    // the next word, cut: as many of its characters as fit with the point, if that is 3 or more
    const size_t from = cut ? cut + 1 : 0;
    const int room = cols - width(s, from) - 1;      // columns for its characters, the point after them
    size_t end = from, letters = 0;
    while (end < s.size() && s[end] != ' ' && width(s, end + 1) - width(s, from) <= room) { ++end; ++letters; }
    std::vector<unsigned> o(s.begin(), s.begin() + (letters >= 3 ? end : cut));
    while (!o.empty() && (o.back() == ' ' || o.back() == '-' || o.back() == ',')) o.pop_back();
    if (letters >= 3 && !o.empty() && o.back() != '.' && width(o.back()) == 1) o.push_back('.');   // none after CJK
    return o;
}

// [coding][text][end]: [01][Latin-1][00] when every character has a byte there, else [00][UTF-16BE][00 00]
inline std::string coded(const std::vector<unsigned>& s) {
    bool iso = true;
    for (size_t i = 0; i < s.size() && iso; ++i) iso = isoByte(s[i]) != 0;
    std::string o(1, iso ? '\x01' : '\x00');
    for (size_t i = 0; i < s.size(); ++i) {
        if (iso) o += (char)isoByte(s[i]);
        else { o += (char)(s[i] >> 8); o += (char)(s[i] & 0xFF); }
    }
    o += '\0';
    if (!iso) o += '\0';
    return o;
}
inline bool wide(const std::string& codedText) { return !codedText.empty() && codedText[0] == '\0'; }

// a street from the phone (UTF-8) for the top line (cols: 15 on the 6WB, 21 on the 6WA HUD)
inline std::string street(const std::string& utf8, int cols = 15) { return coded(fitStreet(codePoints(utf8), cols)); }

// ---- Rainer Tok's street preference (nav-street-name, discussion 56, 2026-12-14) ----------------------------------
// Google Maps names many roads by their number only ("Road 45", "E263") and has the street in the step's cue, which
// the phone's session then appends ("Road 45 / Pärnu mnt"). The parts (between / ; ( ) or " - ") are tried in order
// and the first that is more than a road number is shown; a road of road numbers only stays as it was.
inline std::string trimRoad(const std::string& s) {   // spaces, tabs, brackets and dashes off both ends
    const size_t a = s.find_first_not_of(" \t()-");
    return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t()-") - a + 1);
}
// a road number alone: "45", "E263", "A 66", "DN1", "B-40", "45a", "Road 45", "Tee 15", "Route 2"
inline bool roadNumber(std::string s) {
    s = trimRoad(s);
    if (s.find_first_of("0123456789") == std::string::npos) return s.empty();
    static const char* const word[] = { "road ", "route ", "tee ", "maantee ", "mnt ", "highway ", "hwy ", "nr ", "strada ", "droga " };
    for (size_t w = 0; w < sizeof(word) / sizeof(word[0]); ++w)
        if (!strncasecmp(s.c_str(), word[w], strlen(word[w]))) { s = trimRoad(s.substr(strlen(word[w]))); break; }
    size_t i = 0;                                    // one or two letters before the number
    if (s.size() >= 2 && isalpha((unsigned char)s[0])) {
        if (isdigit((unsigned char)s[1]) || s[1] == ' ' || s[1] == '-') i = 1;
        else if (s.size() >= 3 && isalpha((unsigned char)s[1]) && (isdigit((unsigned char)s[2]) || s[2] == ' ' || s[2] == '-')) i = 2;
    }
    while (i < s.size() && (s[i] == ' ' || s[i] == '-')) ++i;
    if (i >= s.size() || !isdigit((unsigned char)s[i])) return false;
    while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == '-')) ++i;
    if (i + 1 == s.size() && isalpha((unsigned char)s[i])) ++i;   // "45a"
    return i == s.size();
}
inline std::string preferStreet(const std::string& road) {
    std::vector<std::string> parts;
    for (size_t i = 0, start = 0; i <= road.size(); ++i) {
        const char c = i < road.size() ? road[i] : '/';
        const size_t sep = c == '/' || c == ';' || c == '(' || c == ')' ? 1 : road.compare(i, 3, " - ") == 0 ? 3 : 0;
        if (!sep) continue;
        const std::string p = trimRoad(road.substr(start, i - start));
        if (!p.empty()) parts.push_back(p);
        start = i + sep; i += sep - 1;
    }
    for (size_t i = 0; i < parts.size(); ++i)
        if (!roadNumber(parts[i])) return parts[i];
    return parts.empty() ? road : parts[0];
}

// ---- the distance to the manoeuvre as BMW's own guidance shows it (docs/2026-12-17-bmw-guidance-behaviour.md, 1) ----
// NavigationGuidanceViewer_NV (car capture 2026-12-12, sha256 9961f619...) rounds with its profile 0, the one the
// guiding style picks (guiding.*.distanceToMode = 1): from decimetres to metres (dm + 5) / 10, feet trunc(dm / 3.048 +
// 0.5) or yards trunc(dm / 9.144 + 0.5) (0x84413de; 3.048 at 0x857e3c0, 9.144 at 0x857e3b8, 0.5 at 0x849cbac); the
// last row of its table whose threshold the value reaches, rounded half up to the row's step (0x84413c8), then into the
// row's unit, half up. NavNBTHighController writes it (0x850a0e4): tenths "%.1f" (0x89fd598), quarter miles "1/2" or
// "%d/4", else "%d"; unit texts from 0x84ff4fa: "km", "m", "mi", "yd", "ft" (miles are "mls" unless the coding
// HMI.SWITCH_MLS_MI says "mi"; that coding is not read here, so "mi" as before)
struct Distance { std::string number, unit; };
inline Distance bmwDistance(long long metres, int system) {   // system: 0 metric, 1 US (feet), 2 GB (yards)
    struct Row { unsigned from, step, per; int kind; const char* unit; };   // kind: 0 whole, 1 tenths, 2 quarters
    static const Row rows[3][4] = {
        { {0, 10, 1, 0, "m"}, {95, 50, 1, 0, "m"}, {975, 100, 100, 1, "km"}, {9950, 1000, 1000, 0, "km"} },   // 0x857e240
        { {0, 50, 1, 0, "ft"}, {175, 200, 1, 0, "ft"}, {900, 528, 528, 1, "mi"}, {10296, 5280, 5280, 0, "mi"} },   // 0x857e2a0
        { {0, 10, 1, 0, "yd"}, {95, 50, 1, 0, "yd"}, {425, 440, 440, 2, "mi"}, {1540, 1760, 1760, 0, "mi"} } };   // 0x857e270
    const double dm = metres * 10.0;
    const unsigned v = system == 1 ? (unsigned)(dm / 3.048 + 0.5) : system == 2 ? (unsigned)(dm / 9.144 + 0.5) : (unsigned)metres;
    int r = 3;
    while (r && v < rows[system][r].from) --r;
    const Row& w = rows[system][r];
    const unsigned q = ((v + w.step / 2) / w.step * w.step + w.per / 2) / w.per;
    char b[16];
    if (w.kind == 1) snprintf(b, sizeof(b), "%u.%u", q / 10, q % 10);
    else if (w.kind == 2 && q == 2) snprintf(b, sizeof(b), "1/2");
    else snprintf(b, sizeof(b), w.kind == 2 ? "%u/4" : "%u", q);
    Distance d; d.number = b; d.unit = w.unit;
    return d;
}

}  // namespace ctext

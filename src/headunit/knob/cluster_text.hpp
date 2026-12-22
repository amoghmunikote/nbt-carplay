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
#include <stddef.h>
#include <string>
#include <vector>

namespace ctext {

// UTF-8 -> code points. As toIso did: a byte that starts no sequence is left out, and so is a sequence cut off at the
// end (aa_video_capture.cpp cuts the road at 120 bytes); a broken or overlong sequence, a surrogate, a NUL or a code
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

// the field shows about 15 characters and cuts on the left (as nbt_cluster's fitStreet until 2026-12-11, on bytes)
inline std::vector<unsigned> fitStreet(std::vector<unsigned> s, int max = 15) {
    const char* longForms[] = { "stra\xDF" "e", "Stra\xDF" "e", "strasse", "Strasse" };
    for (int i = 0; i < 4; ++i) {                    // "...straße" -> "...str."
        const size_t p = find(s, longForms[i]);
        if (p == std::string::npos) continue;
        const char* shortForm = i % 2 ? "Str." : "str.";
        s.erase(s.begin() + p, s.begin() + p + std::string(longForms[i]).size());
        s.insert(s.begin() + p, shortForm, shortForm + 4);
    }
    if (width(s, s.size()) <= max) return s;
    if (find(s, "Richtung ") == 0) s.erase(s.begin(), s.begin() + 9);   // "Richtung Rhönstr." -> "Rhönstr."
    if (width(s, s.size()) <= max) return s;
    size_t cut = std::string::npos;                  // whole words only: the last space with at most max columns before it
    for (size_t i = 0; i < s.size() && width(s, i) <= max; ++i)
        if (s[i] == ' ') cut = i;
    if (cut == std::string::npos || width(s, cut) < 6)
        for (cut = 0; cut < s.size() && width(s, cut + 1) <= max - 1; ++cut) {}
    s.resize(cut);
    while (!s.empty() && (s[s.size() - 1] == ' ' || s[s.size() - 1] == '-')) s.erase(s.end() - 1);
    return s;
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

// a street from the phone (UTF-8) for the top line (15 columns), or for the HUD (more)
inline std::string street(const std::string& utf8, int max = 15) { return coded(fitStreet(codePoints(utf8), max)); }

}  // namespace ctext

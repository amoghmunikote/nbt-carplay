// Host test of cluster_text.hpp: the street for the 6WB cluster's top line.
//   - every street Latin-1 can hold goes out byte for byte as nbt_cluster sent it before (its toIso / fitStreet of
//     2026-12-10, copied below);
//   - the rest (Chinese #11 / #38, Korean #71, Romanian #54) in UTF-16BE instead of "????".
//   g++ -std=gnu++0x -Wall -Wextra -I. test_cluster_text_host.cpp -o /tmp/tc && /tmp/tc
#include "cluster_text.hpp"
#include <stdio.h>
#include <string.h>

static int g_fail = 0, g_n = 0;

static std::string hex(const std::string& v) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < v.size(); ++i) { snprintf(b, sizeof(b), "%02x", (unsigned char)v[i]); s += b; }
    return s;
}

static void check(const char* what, const std::string& got, const std::string& want) {
    ++g_n;
    if (got == want) return;
    ++g_fail;
    printf("FAIL %s\n  got  %s\n  want %s\n", what, hex(got).c_str(), hex(want).c_str());
}

// nbt_cluster.cpp before cluster_text.hpp: the street was fitStreet(toIso(road)), sent as [01][it][00]
namespace before {
std::string toIso(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { o += (char)c; ++i; continue; }
        unsigned cp = 0; size_t n = 0;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; } else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; } else { ++i; continue; }
        if (i + n > s.size()) break;
        for (size_t k = 1; k < n; ++k) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
        i += n;
        if (cp >= 0xA0 && cp <= 0xFF) o += (char)cp; else if (cp == 0x20AC) o += (char)0xA4; else o += '?';
    }
    return o;
}
std::string fitStreet(const std::string& isoIn) {
    std::string iso = isoIn;
    const char* longForms[] = { "stra\xDF" "e", "Stra\xDF" "e", "strasse", "Strasse" };
    for (int i = 0; i < 4; ++i) {
        size_t p = iso.find(longForms[i]);
        if (p != std::string::npos) iso.replace(p, strlen(longForms[i]), i % 2 ? "Str." : "str.");
    }
    if (iso.size() <= 15) return iso;
    if (iso.compare(0, 9, "Richtung ") == 0) iso.erase(0, 9);
    if (iso.size() <= 15) return iso;
    size_t cut = iso.rfind(' ', 15);
    if (cut == std::string::npos || cut < 6) cut = 14;
    std::string r = iso.substr(0, cut);
    while (!r.empty() && (r[r.size() - 1] == ' ' || r[r.size() - 1] == '-')) r.erase(r.size() - 1);
    return r;
}
std::string street(const std::string& utf8) { return std::string(1, '\x01') + fitStreet(toIso(utf8)) + std::string(1, '\0'); }
}  // namespace before

static std::string bytes(const char* h) {   // "00 4e 2d" -> bytes
    std::string o;
    unsigned v;
    int n;
    while (sscanf(h, " %2x%n", &v, &n) == 1) { o += (char)v; h += n; }
    return o;
}

int main() {
    // streets Latin-1 holds: exactly as before (German, French, Spanish, Nordic; the short forms, "Richtung", the
    // 15-character cut on words and hard, empty)
    const char* same[] = {
        "", "Hauptstra\xc3\x9f" "e", "Bahnhofstrasse 12", "Richtung Rh\xc3\xb6nstra\xc3\x9f" "e", "Richtung Frankfurt am Main",
        "Avenue des Champs-\xc3\x89lys\xc3\xa9" "es", "Calle de Alcal\xc3\xa1", "Kungsgatan", "S\xc3\xb8ndre gate",
        "Rue du Faubourg Saint-Honor\xc3\xa9", "Donaudampfschifffahrtsgesellschaftsweg", "A 66 Frankfurt", "B 40",
        "Am Gro\xc3\x9f" "en Wannsee - Nord", "Pr\xc3\xa4sident-Kennedy-Platz", "ab cdefghijklmnopqr",
        "abcde fghijklmnopqr", "Alte Leipziger Stra\xc3\x9f" "e", "  Leerzeichen  vorne und hinten   ",
        "Rua Jos\xc3\xa9 de Alencar n\xc2\xba 12",
    };
    for (size_t i = 0; i < sizeof(same) / sizeof(same[0]); ++i)
        check(same[i], ctext::street(same[i]), before::street(same[i]));
    check("Hauptstrasse spelled out", ctext::street("Hauptstra\xc3\x9f" "e"), bytes("01 48 61 75 70 74 73 74 72 2e 00"));

    // the 6WB reads coding 01 as Latin-1 (car 2026-12-13: š and Ž came out as Latin-1's ¨ and ´): Š š Ž ž Œ œ € send
    // the street in UTF-16; ´ (Latin-1 B4) stays one byte
    check("P. Luk\xc5\xa1io g. (car 2026-12-13)", ctext::street("P. Luk\xc5\xa1io g."),
          bytes("00 00 50 00 2e 00 20 00 4c 00 75 00 6b 01 61 00 69 00 6f 00 20 00 67 00 2e 00 00"));
    check("S. \xc5\xbd" "ukausko g. (car 2026-12-13)", ctext::street("S. \xc5\xbd" "ukausko g."),
          bytes("00 00 53 00 2e 00 20 01 7d 00 75 00 6b 00 61 00 75 00 73 00 6b 00 6f 00 20 00 67 00 2e 00 00"));
    check("\xc5\xa0" "ancov\xc3\xa1 (Bratislava)", ctext::street("\xc5\xa0" "ancov\xc3\xa1"),
          bytes("00 01 60 00 61 00 6e 00 63 00 6f 00 76 00 e1 00 00"));
    check("\xc5\xbd" "i\xc5\xbe" "kov", ctext::street("\xc5\xbd" "i\xc5\xbe" "kov"),
          bytes("00 01 7d 00 69 01 7e 00 6b 00 6f 00 76 00 00"));
    check("C\xc5\x93ur", ctext::street("C\xc5\x93ur"), bytes("00 00 43 01 53 00 75 00 72 00 00"));
    check("Preis 5 \xe2\x82\xac", ctext::street("Preis 5 \xe2\x82\xac"),
          bytes("00 00 50 00 72 00 65 00 69 00 73 00 20 00 35 00 20 20 ac 00 00"));
    check("O\xc2\xb4" "Connell", ctext::street("O\xc2\xb4" "Connell"), bytes("01 4f b4 43 6f 6e 6e 65 6c 6c 00"));

    // Chinese (#11, #38): UTF-16BE; a CJK character takes two columns: 7 of them when the name is longer than 15
    check("\xe4\xb8\xad\xe5\xb1\xb1\xe8\xb7\xaf (#38)", ctext::street("\xe4\xb8\xad\xe5\xb1\xb1\xe8\xb7\xaf"),
          bytes("00 4e 2d 5c 71 8d ef 00 00"));
    check("ten CJK characters: the first seven",
          ctext::street("\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89\xe5\x9b\x9b\xe4\xba\x94\xe5\x85\xad\xe4\xb8\x83\xe5\x85\xab"
                        "\xe4\xb9\x9d\xe5\x8d\x81"),
          bytes("00 4e 00 4e 8c 4e 09 56 db 4e 94 51 6d 4e 03 00 00"));
    // Korean (#71): words kept whole, as with Latin ("테헤란로 강남대로" = 8 + 1 + 8 columns: the first word)
    check("\xea\xb0\x95\xeb\x82\xa8\xeb\x8c\x80\xeb\xa1\x9c (#71)", ctext::street("\xea\xb0\x95\xeb\x82\xa8\xeb\x8c\x80\xeb\xa1\x9c"),
          bytes("00 ac 15 b0 a8 b3 00 b8 5c 00 00"));
    check("Korean, two words, 17 columns: the first",
          ctext::street("\xed\x85\x8c\xed\x97\xa4\xeb\x9e\x80\xeb\xa1\x9c \xea\xb0\x95\xeb\x82\xa8\xeb\x8c\x80\xeb\xa1\x9c"),
          bytes("00 d1 4c d5 e4 b7 80 b8 5c 00 00"));
    // Romanian (#54): ă ș ț are not in ISO-8859-15
    check("Str. M\xc4\x83r\xc4\x83\xc8\x99" "e\xc8\x99" "ti (#54)", ctext::street("Str. M\xc4\x83r\xc4\x83\xc8\x99" "e\xc8\x99" "ti"),
          bytes("00 00 53 00 74 00 72 00 2e 00 20 00 4d 01 03 00 72 01 03 02 19 00 65 02 19 00 74 00 69 00 00"));
    check("Romanian, 17 characters: cut on the word as before",
          ctext::street("Bulevardul Ro\xc8\x99u Nou"), bytes("00 00 42 00 75 00 6c 00 65 00 76 00 61 00 72 00 64 00 75 00 6c 00 20 00 52 00 6f 02 19 00 75 00 00"));

    // broken input: as toIso, a sequence cut off at the end is left out (the road is cut at 120 bytes) and so is a byte
    // that starts none; outside the BMP '?'
    check("cut-off CJK at the end", ctext::street("\xe4\xb8\xad\xe5\xb1"), bytes("00 4e 2d 00 00"));
    check("stray continuation byte", ctext::street("A\x80" "B"), bytes("01 41 42 00"));
    check("emoji", ctext::street("Caf\xc3\xa9 \xf0\x9f\x98\x80"), bytes("01 43 61 66 e9 20 3f 00"));
    check("wide()", std::string(ctext::wide(ctext::street("\xe4\xb8\xad")) ? "1" : "0") +
                    (ctext::wide(ctext::street("Hauptstr.")) ? "1" : "0"), "10");

    printf("%d of %d checks failed\n", g_fail, g_n);
    return g_fail != 0;
}

// Host test of cluster_detect.hpp: 6WA or 6WB from the cluster's FktIDs and C04 answers, as nbt_cluster waits for them.
//   - the four 6WA answers seen in cars (valinet/nbt-aacp discussion 38, JayJay3071/nbt-android-auto #104) list C01,
//     and their C04 ErrorAck came 3.3 s after the request: they must come out 6WA (they all came out 6WB before);
//   - a 6WB (C01 listed, C04 ResultAck) stays 6WB and is not held up;
//   - a 6WA without C01 (4355f6b's C03..C0A) is still 6WA; no answers at all is 6WB after a bounded wait;
//   - an ErrorAck (op 9, discussion 38's F10) counts like the Error (op F); ProcessingAck is no answer.
//   g++ -Wall -Wextra -Isrc/headunit/knob src/headunit/knob/test_cluster_detect_host.cpp -o /tmp/tcd && /tmp/tcd
#include "cluster_detect.hpp"
#include <stdio.h>
#include <string>
#include <vector>

static int g_fail = 0, g_n = 0;
static void check(const char* what, bool ok) { ++g_n; if (!ok) { ++g_fail; printf("FAIL %s\n", what); } }

static std::vector<uint8_t> bytes(const char* hex) {
    std::vector<uint8_t> v;
    unsigned b;
    for (const char* p = hex; *p;) {
        while (*p == ' ') ++p;
        if (!*p || sscanf(p, "%2x", &b) != 1) break;
        v.push_back((uint8_t)b);
        p += 2;
    }
    return v;
}
// packed 12-bit values, as the cluster sends them
static std::vector<uint8_t> pack(const std::vector<unsigned>& vals) {
    std::vector<uint8_t> o((vals.size() * 3 + 1) / 2, 0);
    for (size_t k = 0; k < vals.size(); ++k) {
        const size_t b = (3 * k) / 2;
        if (k & 1) { o[b] |= (uint8_t)((vals[k] >> 8) & 0x0F); o[b + 1] = (uint8_t)vals[k]; }
        else { o[b] = (uint8_t)(vals[k] >> 4); o[b + 1] |= (uint8_t)((vals[k] & 0x0F) << 4); }
    }
    return o;
}

// nbt_cluster's detectCluster on a timeline: the FktIDs answer at fktMs, the C04 answer (0 ErrorAck, 1 ResultAck) at
// c04Ms (-1: never); returns 6WA or not and how long it waited
struct Result { bool is6wa; long long waited; };
static Result run(const std::vector<uint8_t>& fkt, long long fktMs, int c04, long long c04Ms, long long limitMs = -1) {
    long long t = 0;
    bool fktDone = false, hasC01 = false;
    int seenC04 = -1;
    for (;;) {
        if (!fktDone && fktMs >= 0 && t >= fktMs) { fktDone = true; hasC01 = cdetect::listsC01(&fkt[0], fkt.size()); }
        if (seenC04 < 0 && c04Ms >= 0 && t >= c04Ms) seenC04 = c04;
        const bool more = limitMs < 0 ? cdetect::waiting(fktDone, seenC04, t) : ((!fktDone || seenC04 < 0) && t < limitMs);
        if (!more) break;
        t += cdetect::kStepMs;
    }
    Result r = { cdetect::is6wa(fktDone, hasC01, seenC04), t };
    return r;
}

int main() {
    // the four 6WA answers (fkt 000 of 0101 82/00), 41 bytes each
    const char* real6wa[] = {
        "00 32 00 20 22 03 20 62 0E 20 F2 10 21 22 15 21 62 18 21 A2 1B 22 12 26 22 82 29 22 A2 2B 22 C2 47 24 83 00 30 1C 01 C0 A0",  // F31, d38
        "00 32 00 20 22 03 20 62 0E 20 F2 10 21 22 15 21 62 18 21 A2 1B 22 12 26 22 82 29 22 A2 2B 22 C2 47 24 83 00 30 1C 00 C0 70",  // F10, d38
        "00 32 00 20 22 03 20 62 0E 20 F2 10 21 22 15 21 62 18 21 A2 1B 22 12 26 22 82 29 22 A2 2B 22 C2 47 24 83 00 30 1C 00 C0 70",  // F15, d38
        "00 32 00 20 22 03 20 62 0E 20 F2 10 21 22 15 21 62 18 21 A2 1B 22 12 26 22 82 29 22 A2 2B 22 C2 47 24 83 00 30 1C 00 C0 70",  // F10, #104
    };
    for (int i = 0; i < 4; ++i) {
        const std::vector<uint8_t> f = bytes(real6wa[i]);
        check("real 6WA answer is 41 bytes", f.size() == 41);
        check("real 6WA answer lists C01", cdetect::listsC01(&f[0], f.size()));
        // discussion 38: request at 198.97 s, ErrorAck "op=F 05" at 202.27 s
        const Result r = run(f, 100, 0, 3300);
        check("real 6WA with its 3.3 s ErrorAck -> 6WA", r.is6wa);
        // the same with nbt_cluster's old 2 s wait: 6WB, as every 6WA car was detected
        const Result old = run(f, 100, 0, 3300, 2000);
        check("old 2 s wait missed it (the bug this fixes)", !old.is6wa);
        check("a later ErrorAck (5 s) still counts", run(f, 100, 0, 5000).is6wa);
    }
    // the values the parser reads from the F31's answer
    {
        const std::vector<uint8_t> f = bytes(real6wa[0]);
        const unsigned want[] = { 0x003, 0x200, 0x202, 0x203, 0x206, 0x20E, 0x20F, 0x210, 0x212, 0x215, 0x216, 0x218, 0x21A,
                                  0x21B, 0x221, 0x226, 0x228, 0x229, 0x22A, 0x22B, 0x22C, 0x247, 0x248, 0x300, 0x301, 0xC01, 0xC0A };
        std::vector<unsigned> w(want, want + 27);
        check("packing the values read from the F31's answer gives its 41 bytes back", pack(w) == f);
        // without C01: 4355f6b's 6WA (C03..C0A) and a list that ends before C01
        std::vector<unsigned> c03 = w; c03[25] = 0xC03;
        const std::vector<uint8_t> p = pack(c03);
        check("C03..C0A does not list C01", !cdetect::listsC01(&p[0], p.size()));
        check("C03..C0A and no C04 answer -> 6WA", run(p, 100, -1, -1).is6wa);
        std::vector<unsigned> c00 = w; c00[25] = 0xC00; c00[26] = 0xC07;
        const std::vector<uint8_t> q = pack(c00);
        check("C00..C07 lists C01", cdetect::listsC01(&q[0], q.size()));
        std::vector<unsigned> c02 = w; c02[25] = 0xC02; c02[26] = 0xC0A;
        const std::vector<uint8_t> s = pack(c02);
        check("C02..C0A does not list C01", !cdetect::listsC01(&s[0], s.size()));
        std::vector<unsigned> end = w; end[26] = 0xC01; end[25] = 0xBF0;
        const std::vector<uint8_t> e = pack(end);
        check("a range ending at C01 lists it", cdetect::listsC01(&e[0], e.size()));
    }
    // a 6WB: lists C01, ResultAck soon; must stay 6WB and not wait the full limit
    {
        const std::vector<uint8_t> f = bytes(real6wa[0]);
        const Result r = run(f, 100, 1, 300);
        check("6WB with ResultAck -> 6WB", !r.is6wa);
        check("6WB is not held up (both answers in by 0.3 s)", r.waited <= 400);
        const Result late = run(f, 100, 1, 4000);
        check("6WB with a late ResultAck -> 6WB", !late.is6wa);
    }
    // nothing answers: 6WB (as before), after a bounded wait
    {
        const std::vector<uint8_t> f = bytes(real6wa[0]);
        const Result r = run(f, -1, -1, -1);
        check("no answers -> 6WB", !r.is6wa);
        check("no answers: waits kWaitMs, not forever", r.waited == cdetect::kWaitMs);
        const Result onlyFkt = run(f, 100, -1, -1);
        check("FktIDs with C01 and no C04 -> 6WB", !onlyFkt.is6wa);
        check("FktIDs with C01 and no C04: bounded", onlyFkt.waited == cdetect::kWaitMs);
    }
    // the C04 answer's op (discussion 38: an F10 6WA + HUD answered op 9, ErrorAck, and came out 6WB)
    {
        check("op D (ResultAck) -> 1", cdetect::c04Answer(0xD) == 1);
        check("op F (Error) -> 0", cdetect::c04Answer(0xF) == 0);
        check("op 9 (ErrorAck) -> 0", cdetect::c04Answer(0x9) == 0);
        check("op A (ProcessingAck) -> no answer yet", cdetect::c04Answer(0xA) == -1);
        check("op C (Result) / 6 (the request's own) -> no answer", cdetect::c04Answer(0xC) == -1 && cdetect::c04Answer(6) == -1);
        const std::vector<uint8_t> f = bytes(real6wa[1]);   // an F10 6WA's FktIDs (lists C01)
        const Result r = run(f, 100, cdetect::c04Answer(0x9), 300);
        check("F10 6WA answering op 9 -> 6WA", r.is6wa);
        check("F10 6WA answering op 9: not held up", r.waited <= 400);
        check("the same with op 9 not taken as an answer (before): 6WB", !run(f, 100, -1, -1).is6wa);
    }
    // short or empty answers do not read past the end
    {
        const uint8_t one[1] = { 0x00 }, two[2] = { 0x00, 0x32 };
        check("1 byte: no C01", !cdetect::listsC01(one, 1));
        check("2 bytes: no C01", !cdetect::listsC01(two, 2));
        check("0 bytes: no C01", !cdetect::listsC01(one, 0));
    }
    printf("%d/%d checks passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}

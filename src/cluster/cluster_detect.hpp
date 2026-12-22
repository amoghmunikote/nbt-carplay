// cluster_detect.hpp - 6WA or 6WB: what nbt_cluster asks the cluster at its start (MOST 0101 82/00) and how it decides.
//
// Two questions: FktIDs (fkt 000 Get) and ImageGetSize of the 6WB's navigation area (C04 [00 17][01]).
//   - FktIDs: packed 12-bit values; the first ends the range 000..x, then pairs [start, end]. 4355f6b took "no C01" as
//     6WA (a 6WA listing C03..C0A). The four 6WA answers seen since (valinet/nbt-aacp discussion 38: an F31, an F10, an
//     F15; JayJay3071/nbt-android-auto #104: an F10) all list C01, as C01-C0A or C00-C07, so on those only C04 tells.
//   - C04 on 0x17: ResultAck (op D) on a 6WB, ErrorAck (op F) on a 6WA. The 6WA's ErrorAck came 3.3 s after the
//     request (discussion 38: request at 198.97 s, "op=F 05" at 202.27 s), and every 6WA was detected as 6WB with
//     "C04(17)=-1" while nbt_cluster waited only 2 s. So it now waits up to kWaitMs for both answers; a 6WB answers
//     both sooner and is not held up.
//   - fskop123-lab's F10 2013 6WA + HUD (discussion 38, .38) answered C04 with op 9 (ErrorAck) instead, ignored until
//     then ("C04(17)=-1, its op 9"): 6WB. The request goes out as StartResultAck (opType 6), whose answers are ResultAck
//     (D) or ErrorAck (9); op F is Error. Both errors now count as "no area 0x17" = 6WA (c04Answer); ProcessingAck (A)
//     and anything else are no answer yet.
// No C04 answer at all still means 6WB (as before). $P/cluster-6wa or $P/cluster-6wb (nbt-cp-boot.sh) skip the
// question.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace cdetect {

enum { kStepMs = 100, kWaitMs = 6000 };   // 3.3 s seen on the 6WA, nearly twice that as the limit

// the FktIDs answer lists C01 (in one of its [start, end] pairs)
inline bool listsC01(const uint8_t* d, size_t len) {
    const size_t nvals = (len * 2) / 3;
    for (size_t k = 1; k + 1 < nvals; k += 2) {
        const size_t b0 = (3 * k) / 2, b1 = (3 * (k + 1)) / 2;
        const unsigned s = (k & 1) ? ((((unsigned)d[b0] & 0x0Fu) << 8) | d[b0 + 1]) : (((unsigned)d[b0] << 4) | (d[b0 + 1] >> 4));
        const unsigned e = ((k + 1) & 1) ? ((((unsigned)d[b1] & 0x0Fu) << 8) | d[b1 + 1])
                                         : (((unsigned)d[b1] << 4) | (d[b1 + 1] >> 4));
        if (0xC01u >= s && 0xC01u <= e) return true;
    }
    return false;
}

// a C04 answer's op as c04 below: 1 ResultAck (D), 0 an error (9 ErrorAck, F Error), -1 not an answer (A ProcessingAck, ...)
inline int c04Answer(int op) { return op == 0xD ? 1 : (op == 0x9 || op == 0xF) ? 0 : -1; }

// c04: -1 no answer, 0 an error (ErrorAck / Error), 1 ResultAck
inline bool is6wa(bool fktDone, bool hasC01, int c04) { return (fktDone && !hasC01) || c04 == 0; }

// keep waiting: an answer still missing and time left
inline bool waiting(bool fktDone, int c04, long long waitedMs) { return (!fktDone || c04 < 0) && waitedMs < kWaitMs; }

// A 6WA whose navigation draws into the other areas (nbt_cluster's kF15Hud: F11 / F15 with the colour windscreen HUD, an
// F10 2012) answers ImageGetSize (C04 [00 15][01]) of area 0x15 with 286 x 150: Rainer's F11 (discussion 56) and
// dontpannic88's (nbt_cluster --sizes, 2026-12-21) sent 00 15 01 1E 00 96, and 0 x 0 for 0x01..0x14; a plain 6WA refuses
// every area (Error 05). The answer to that question: 1 that layout, 0 a refusal or another size, -1 no answer to it (another area's, a
// ProcessingAck). A 7-byte answer has one byte more before the size.
inline int colourLayout(int op, const uint8_t* d, size_t len) {
    if (op == 0x9 || op == 0xF) return 0;
    if (op != 0xD || len < 6 || d[0] != 0x00 || d[1] != 0x15) return -1;
    const size_t at = len >= 7 ? 3 : 2;
    return ((d[at] << 8) | d[at + 1]) == 286 && ((d[at + 2] << 8) | d[at + 3]) == 150 ? 1 : 0;
}

}  // namespace cdetect

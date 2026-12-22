// Host test of call_after_ring.hpp: natp's call path is asked for only once the ring's connection 093 is out of the car's
// table (valinet/nbt-aacp discussion 45: asked inside the car's 666 ms teardown, natp stayed silent the whole call).
//   - the D45 timeline (knob.log, ms since the head unit started): ring released 502347, its focus down 502401, the
//     scenario wanted 502576, 093 out of the table 503013: not before 503313; the old rule (ring focus down) asked at
//     502586, inside the window;
//   - an outgoing call (no ring before it) is not held up; nor is a call long after an earlier ring;
//   - a car that never takes 093 out: asked 2 s after the release, not never;
//   - the ring's focus still up or releasing: never.
//   g++ -Wall -Wextra -Isrc/headunit/knob src/headunit/knob/test_call_after_ring_host.cpp -o /tmp/tcr && /tmp/tcr
#include "call_after_ring.hpp"
#include <stdio.h>

static int g_fail = 0, g_n = 0;
static void check(const char* what, bool ok) { ++g_n; if (!ok) { ++g_fail; printf("FAIL %s\n", what); } }

// the main loop on a timeline (a pass every 10 ms from `from`): the first time mayStart says yes; -1 none before `to`.
// The ring: released at releasedMs (0 none), its focus down at downMs, 093 in the table until goneMs (-1 never).
static long long firstStart(long long releasedMs, long long downMs, long long goneMs, long long from, long long to) {
    long long seenGone = 0;
    for (long long t = from; t < to; t += 10) {
        const int step = releasedMs && t < downMs ? 4 : 0;
        const bool inTable = releasedMs && (goneMs < 0 || t < goneMs);
        // telFocusStep: at step 0, `ours` goes false (and goneMs is taken) on the first pass with 093 out of the table
        bool ours = releasedMs != 0 && !seenGone;
        if (step == 0 && ours && !inTable) { ours = false; seenGone = t; }
        if (callring::mayStart(step, ours, releasedMs, seenGone, t)) return t;
    }
    return -1;
}

int main() {
    // discussion 45, the answered incoming call
    const long long rel = 502347, down = 502401, want = 502576, gone = 503013;
    const long long t = firstStart(rel, down, gone, want, 510000);
    printf("D45: asked at %lld (093 out at %lld, natp opened at 502613 and timed out at 502706 when asked at 502586)\n",
           t, gone);
    check("D45: not inside the car's teardown (093 still in the table)", t >= gone);
    check("D45: the settle after 093 left", t >= gone + callring::kSettleMs);
    check("D45: not later than the settle needs (one loop pass)", t <= gone + callring::kSettleMs + 10);
    check("D45: the old rule's moment (502586) is refused",
          !callring::mayStart(0, true, rel, 0, 502586));

    // outgoing call: no ring ever
    check("outgoing: at once", firstStart(0, 0, 0, 469961, 470100) == 469961);
    check("outgoing: mayStart with nothing released", callring::mayStart(0, false, 0, 0, 469961));
    // a call long after an earlier ring (its values left over)
    check("after an old ring: at once", callring::mayStart(0, false, 100000, 100650, 469961));
    check("after an old ring still counted ours: at once", callring::mayStart(0, true, 100000, 0, 469961));

    // the car never takes 093 out
    const long long never = firstStart(rel, down, -1, want, 510000);
    printf("093 never out: asked at %lld (released %lld)\n", never, rel);
    check("093 never out: asked at last", never > 0);
    check("093 never out: after kMaxMs", never >= rel + callring::kMaxMs);
    check("093 never out: not much later", never <= rel + callring::kMaxMs + 10);

    // 093 never in the table at all (the ring's focus failed early): only the settle, from the first pass that sees it
    const long long noTable = firstStart(rel, down, rel, want, 510000);
    check("093 never in the table: the settle only", noTable >= want + callring::kSettleMs &&
          noTable <= want + callring::kSettleMs + 10);

    // the ring's focus up or releasing: never, whatever the table says
    check("ring up: no", !callring::mayStart(3, false, 0, 0, 1000000));
    check("ring releasing: no", !callring::mayStart(4, false, rel, 0, rel + 5000));
    check("ring waiting for StartAudio: no", !callring::mayStart(1, false, 0, 0, 1000000));

    printf("%s: %d/%d\n", g_fail ? "FAIL" : "PASS", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}

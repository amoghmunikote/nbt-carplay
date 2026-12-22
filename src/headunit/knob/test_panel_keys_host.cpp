// Host test of panel_keys.hpp: the radio panel's skip buttons (15/0C C07) as nbt_knob reads them.
//   - Shadow-Ulli's two car logs (valinet/nbt-aacp discussion 48, 2026-12-13): next x3 then previous x3, and next x9
//     then previous: as many skips as presses, the right way;
//   - the release (00) and a byte repeated without the release skip nothing; unknown bytes and empty messages nothing;
//   - the skip goes to the phone only with its session running, our source playing and no call.
//   g++ -Wall -Wextra -Isrc/headunit/knob src/headunit/knob/test_panel_keys_host.cpp -o /tmp/tpk && /tmp/tpk
#include "panel_keys.hpp"
#include <stdio.h>
#include <vector>

static int g_fail = 0, g_n = 0;
static void check(const char* what, bool ok) { ++g_n; if (!ok) { ++g_fail; printf("FAIL %s\n", what); } }

struct Count { int next, prev; };
static Count run(const std::vector<int>& bytes) {
    Count c = { 0, 0 };
    int last = 0;
    for (size_t i = 0; i < bytes.size(); ++i) {
        const uint8_t b = (uint8_t)bytes[i];
        const int s = panel::skip(&b, 1, last);
        if (s > 0) ++c.next;
        if (s < 0) ++c.prev;
    }
    return c;
}

int main() {
    // nbt-aa-logs-20261213-204825.zip: 72.536 02, 72.772 00, ... 81.778 01, 82.031 00, ...
    const int clean[] = { 2, 0, 2, 0, 2, 0, 1, 0, 1, 0, 1, 0 };
    Count c = run(std::vector<int>(clean, clean + 12));
    check("next x3, previous x3: 3 next", c.next == 3);
    check("next x3, previous x3: 3 previous", c.prev == 3);
    // nbt-aa-logs-20261213-203509.zip (the logger's first 20 messages): next x9, then previous
    const int first[] = { 2, 0, 2, 0, 2, 0, 2, 0, 2, 0, 2, 0, 2, 0, 2, 0, 2, 0, 1, 0 };
    c = run(std::vector<int>(first, first + 20));
    check("next x9 then previous: 9 next", c.next == 9);
    check("next x9 then previous: 1 previous", c.prev == 1);
    // a press held or repeated without its release: once
    const int held[] = { 2, 2, 2, 0, 1, 1, 0 };
    c = run(std::vector<int>(held, held + 7));
    check("02 repeated without 00: one next", c.next == 1);
    check("01 repeated without 00: one previous", c.prev == 1);
    // straight from next to previous (no release seen): both count
    const int swap[] = { 2, 1, 0 };
    c = run(std::vector<int>(swap, swap + 3));
    check("02 then 01 without 00: one each", c.next == 1 && c.prev == 1);
    // releases, unknown bytes, empty
    const int other[] = { 0, 0, 3, 0, 0xFF, 0 };
    c = run(std::vector<int>(other, other + 6));
    check("00 / unknown bytes: nothing", c.next == 0 && c.prev == 0);
    int last = 0;
    check("empty message: nothing", panel::skip(0, 0, last) == 0);
    const uint8_t two[2] = { 2, 0 };
    check("a longer message reads its first byte", panel::skip(two, 2, last) == 1);

    // where it goes
    check("session, our source F3, no call: to the phone", panel::toPhone(true, 0xF3, 0xF3, false));
    check("session, our source F6: to the phone", panel::toPhone(true, 0xF6, 0xF6, false));
    check("radio playing (01): not", !panel::toPhone(true, 0x01, 0xF3, false));
    check("source not known yet: not", !panel::toPhone(true, -1, 0xF3, false));
    check("no source in the table: not", !panel::toPhone(true, -2, 0xF3, false));
    check("no session: not", !panel::toPhone(false, 0xF3, 0xF3, false));
    check("during a call: not", !panel::toPhone(true, 0xF3, 0xF3, true));

    printf("%s: %d/%d\n", g_fail ? "FAIL" : "PASS", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}

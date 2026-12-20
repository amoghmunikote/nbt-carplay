// Host test of src/idrive/pdc_state.hpp (from valinet/nbt-aacp 8e26d43) with the event order of valinet's car log of 2026-12-13 (F10, two reverses in one drive):
//   g++ -Wall -Wextra -Isrc/idrive tests/test_pdc_state_host.cpp && ./a.out
// The model below is the plugin's use of it: the picture hidden by the park display's opening, PDCStatus 1 / 2, the
// decoder's own rule (gear R hides at once), and our page getting the focus.
#include <stdio.h>
#include "pdc_state.hpp"

static int g_fail = 0, g_checks = 0;
static void check(bool ok, const char* what)
{
    ++g_checks;
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        ++g_fail;
}

struct Car {
    bool early;            // the park display's opening counts (the fix); false = the code before 2026-12-13
    bool focusEnds;        // our focus can end it (the fix)
    bool on;               // the plugin's g_pdcActive
    long long onMs;
    int gear;
    bool hidden;           // picture hidden / keys not forwarded
    long long hiddenAt;
    explicit Car(bool fixed) : early(fixed), focusEnds(fixed), on(false), onMs(0), gear(-1), hidden(false), hiddenAt(-1) {}
    void hide(long long t) { if (!hidden) { hidden = true; hiddenAt = t; } }
    void pdcOn(long long t) { if (!on) onMs = t; on = true; hide(t); }
    void gearIs(long long t, int g) { if (g >= 0) gear = g; if (g == kGearReverse) hide(t); }   // nbt_decoder: R hides at once
    void display(long long t, int app, bool open) { if (early && parkDisplayOpening(app, open)) pdcOn(t); }
    void pdc(long long t, int st) { if (st == 1) pdcOn(t); else if (st == 2) on = false; }
    void focus(long long t)
    {
        if (focusEnds && pdcOverOnOurFocus(on, gear, t - onMs))
            on = false;
        if (!on)
            hidden = false;   // holdView: the hidden flag goes unless the parking assistant is on
    }
};

int main()
{
    check(carNumber("{\"gear\":2}") == 2 && carNumber("{\"PDCStatus\":1}") == 1 && carNumber("{\"gear\":15}") == 15,
          "carNumber reads the CDS values");
    check(carNumber("") == -1 && carNumber("{\"error\":}") == -1 && carNumber(0) == -1, "carNumber: no number = -1");
    check(parkDisplayOpening(10, true) && !parkDisplayOpening(10, false), "the park display (app 10) opening counts, closing not");
    check(!parkDisplayOpening(11, true) && !parkDisplayOpening(12, true) && !parkDisplayOpening(1, true),
          "other macro applications (side view 11, night vision 12, multimedia 1) change nothing");

    // first reverse, plugin log 3041.631 ff.: N, the park display opens, then R, then PDCStatus 1 after 1.1 s
    for (int fixed = 0; fixed <= 1; ++fixed) {
        Car c(fixed != 0);
        c.gearIs(3041631, 1);
        c.display(3041765, 10, true);
        c.gearIs(3042132, kGearReverse);
        c.pdc(3042857, 1);
        if (fixed)
            check(c.hiddenAt == 3041765, "first reverse: the picture goes when the park display opens (3041.765), 0.37 s before the car says R");
        else
            check(c.hiddenAt == 3042132, "first reverse, code before: the picture went only with R (3042.132), after the display had opened");
    }

    // second reverse, 3395.315 ff.: R, display, PDCStatus 1; N, P; no PDCStatus 2, no close; our page's focus at 3667.007
    for (int fixed = 0; fixed <= 1; ++fixed) {
        Car c(fixed != 0);
        c.gearIs(3395315, kGearReverse);
        c.display(3395351, 10, true);
        c.pdc(3395449, 1);
        c.gearIs(3419709, 1);
        c.gearIs(3420509, 3);
        c.focus(3667007);
        if (fixed)
            check(!c.on && !c.hidden, "R, N, P without an off: our page's focus in P ends it, picture and keys back");
        else
            check(c.on && c.hidden, "R, N, P without an off, code before: still on after 4 minutes, picture and keys blocked (the freeze)");
    }

    {   // still in reverse: our page getting the focus does not end it
        Car c(true);
        c.gearIs(1000, kGearReverse);
        c.display(1030, 10, true);
        c.pdc(1100, 1);
        c.focus(60000);
        check(c.on && c.hidden, "focus while the gear is R: stays on, picture stays hidden");
    }
    {   // a focus right after the display opened (the display still coming up) does not end it
        Car c(true);
        c.gearIs(1000, 1);
        c.display(1100, 10, true);
        c.focus(1100 + kPdcFocusMinMs - 1);
        check(c.on && c.hidden, "focus within 2 s of on, gear N: stays on");
        c.focus(1100 + kPdcFocusMinMs);
        check(!c.on && !c.hidden, "focus 2 s after on, gear N: over");
    }
    {   // gear never reported: a focus after 2 s ends it (iDrive is showing our page)
        Car c(true);
        c.pdc(500, 1);
        c.focus(10000);
        check(!c.on && !c.hidden, "gear not known: our focus after 2 s ends it");
    }
    {   // the normal end: PDCStatus 2, then our focus (3117.741 ff.)
        Car c(true);
        c.gearIs(3071831, kGearReverse);
        c.display(3071900, 10, true);
        c.pdc(3072000, 1);
        c.gearIs(3087276, 5);
        c.pdc(3117793, 2);
        c.focus(3117800);
        check(!c.on && !c.hidden, "PDCStatus 2 then our focus: picture back as before");
    }
    {   // no parking assistant at all: the focus shows the picture, nothing else changes
        Car c(true);
        c.gearIs(100, 5);
        c.focus(200);
        check(!c.on && !c.hidden, "no parking assistant: focus shows the picture");
    }

    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}

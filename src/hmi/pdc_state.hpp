// The parking assistant over CarPlay: when its display is coming and when it is over
// (cp_entry_plugin.cpp).
//
// Car 2026-12-13 (F10, 6WB, two reverses in one drive, plugin log):
// - first reverse: iDrive opened the park display (activateMacroApplication(app=10, open=1)) 0.37 s BEFORE CDS
//   driving.gear said R (it said N first), and the CarPlay picture went only with the gear ("hidden at once
//   (reverse)"), so it was still drawn while the camera's picture started; that once the car showed "park systems
//   unavailable" (the cause is not proven: the system log no longer covered it). The other two reverses came with the
//   gear first and the display 30 ms later, without a warning. Now the display's opening hides the picture at once.
// - second reverse: R, N, P; neither PDCStatus 2 nor the display's close (open=0) came, so "on" never ended. The
//   hidden flag stayed: CarPlay sent no pictures, nbt_knob dropped every key as "page not on screen", and the
//   full-screen hold page kept MENU from iDrive until the engine went off. Now our page getting the focus ends it when
//   the gear is not R and it has been on for a while: iDrive is showing our page, so its park display is not.
#ifndef PDC_STATE_HPP
#define PDC_STATE_HPP

enum {
    kGearReverse = 2,        // CDS driving.gear '{"gear":2}' (car: 1 N, 2 R, 3 P, 5 and up D)
    kParkDisplayApp = 10,    // iDrive's macro application of the parking assistant (PDC / camera)
    kPdcFocusMinMs = 2000    // our focus this soon after "on" does not end it (the display may still be coming up)
};

// the first number in a CDS value ('{"gear":2}', '{"PDCStatus":1}'), -1 if there is none
inline int carNumber(const char* text)
{
    if (!text)
        return -1;
    while (*text && (*text < '0' || *text > '9'))
        ++text;
    if (!*text)
        return -1;
    int n = 0;
    while (*text >= '0' && *text <= '9' && n < 100000)
        n = n * 10 + (*text++ - '0');
    return n;
}

// iDrive opening the parking assistant's display: the picture has to go now, before the camera's picture starts
inline bool parkDisplayOpening(int macroApp, bool open)
{
    return open && macroApp == kParkDisplayApp;
}

// What to remember at the display's opening: 1 = our page was on screen, its close goes back there. Car 2026-12-24:
// iDrive opens the display a second time in the same parking (1.6 s after the first), when it already covers our
// page; taking that one's focus lost the return (two of three times). So while parking is on, only "yes" is taken.
inline int parkSavedHold(int saved, bool holdFocused, bool parkingOn)
{
    if (holdFocused)
        return 1;
    return parkingOn ? saved : 0;
}

// our page got the focus while the parking assistant counts as on: over when the gear is not R (gear -1 = not known
// yet) and it has been on for kPdcFocusMinMs
inline bool pdcOverOnOurFocus(bool pdcOn, int gear, long long msSinceOn)
{
    return pdcOn && gear != kGearReverse && msSinceOn >= kPdcFocusMinMs;
}

#endif

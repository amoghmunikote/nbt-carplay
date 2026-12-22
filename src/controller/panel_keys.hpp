// panel_keys.hpp - the radio panel's skip buttons (|<< >>|) for the phone's music.
//
// valinet/nbt-aacp discussions 40 / 48: with CarPlay playing, the radio panel's next / previous buttons
// did nothing. Shadow-Ulli's logs (2026-12-13, NBT_3D1407, .38) show what they send: FBlock 15 instance 0C, fkt C07,
// op Status, 1 byte: 02 on a press of next, 01 on a press of previous, 00 on the release (next x3 at 72.5-74.6 s, then
// previous x3 at 81.8-84.1 s; every press 02/01 then 00). The volume knob next to them (C01) uses the same 02 / 01
// for right / left. A press is taken on its edge, so a byte repeated without the release in between skips once.
// They skip only while the phone's music plays on our source (iDrive's own sources keep these buttons) and not during
// the iPhone's call.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace panel {

enum { kFkt = 0xC07 };

// +1 next, -1 previous, 0 nothing. `last` is the byte of the message before (start it at 0).
inline int skip(const uint8_t* d, size_t len, int& last) {
    if (!d || len < 1) return 0;
    const int b = d[0], before = last;
    last = b;
    if (b == before) return 0;            // the same state again: no new press
    return b == 0x02 ? 1 : b == 0x01 ? -1 : 0;
}

// whether a skip goes to the phone: its session runs, our source is the one playing (source as the 100E table gives it,
// -1 not known yet: no), no call
inline bool toPhone(bool session, int source, unsigned ourSource, bool call) {
    return session && source >= 0 && (unsigned)source == ourSource && !call;
}

}  // namespace panel

// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Valentin Radu
//
// vehicle_feed.hpp - the plugin's /fs/ram3/nbt-cp-vehicle for CarPlay (Advanced "Use the car's GPS in CarPlay"
// only): what the car data (CDS) last said, with the time of each, so nbt_carplay (cp_location.c, loc_records)
// gets every speed change although it looks only a few times a second. Text, one record a line, times CLOCK_MONOTONIC ms:
//   p <ms>            the line in /fs/ram3/nbt-cp-gps was written then (the position itself is never in this file)
//   g <ms> <letter>   the gear: P R N D, "?" not known (driving.gear: 1 N, 2 R, 3 P, 5 and up D; car
//                     2026-12-13; 15 in every gear and in neutral on a manual gearbox, car 2026-12-15: not available)
//   s <ms> <mm/s>     driving.speedActual, the last kSpeeds changes, the oldest first
// Pure. From valinet/nbt-aacp, branch next.
#ifndef NBT_VEHICLE_FEED_HPP
#define NBT_VEHICLE_FEED_HPP

#include <stdio.h>

namespace vfeed {

enum { kSpeeds = 16 };

struct Feed {
    long long gpsMs, gearMs, ms[kSpeeds];
    long mm[kSpeeds];
    char gear;
    unsigned n;   // speeds so far
};

inline char gearLetter(int g) { return g == 1 ? 'N' : g == 2 ? 'R' : g == 3 ? 'P' : g >= 5 && g < 15 ? 'D' : '?'; }
inline void gps(Feed& f, long long now) { f.gpsMs = now; }
inline void gear(Feed& f, int g, long long now) { f.gear = gearLetter(g); f.gearMs = now; }
// km/h as the car gives it; false = not a speed
inline bool speed(Feed& f, double kmh, long long now) {
    if (!(kmh >= 0 && kmh <= 400)) return false;
    if (f.n && f.ms[(f.n - 1) % kSpeeds] >= now) now = f.ms[(f.n - 1) % kSpeeds] + 1;   // two in one ms
    f.ms[f.n % kSpeeds] = now;
    f.mm[f.n++ % kSpeeds] = (long)(kmh / 0.0036 + 0.5);
    return true;
}
inline size_t text(const Feed& f, char* out, size_t size) {
    size_t n = 0;
    out[0] = 0;
    if (f.gpsMs) n += (size_t)snprintf(out + n, size - n, "p %lld\n", f.gpsMs);
    if (f.gearMs && n < size) n += (size_t)snprintf(out + n, size - n, "g %lld %c\n", f.gearMs, f.gear);
    for (unsigned i = f.n > (unsigned)kSpeeds ? f.n - kSpeeds : 0; i != f.n && n < size; ++i)
        n += (size_t)snprintf(out + n, size - n, "s %lld %ld\n", f.ms[i % kSpeeds], f.mm[i % kSpeeds]);
    return n < size ? n : size - 1;
}

}   // namespace vfeed

#endif

// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Valentin Radu
//
// motion_feed.hpp - the car's wheel counters and yaw rate, listened to on the MOST bus (nothing is sent), for CarPlay's
// location (Advanced "Use the car's GPS in CarPlay" only; nbt_carplay's cp_location.c, loc_records).
// FBlock 05 instance 00, op Status, from 3002 to 200C and other receivers. Car 2026-12-15 (manual gearbox): both axles
// and the yaw rate 10 times a second, the direction only when it changes, no 22C; another car's is what the log line
// answers. Values big endian:
//   CA1 front axle (10 bytes), CA2 rear axle (6): left u16, right u16 (counters modulo 65535, FFFF invalid), a 12 bit
//       time in 10 ms steps; 626 direction (1 byte: 1 forward, 2 reverse, 7 invalid)
//   624 yaw rate (2): (raw - 32768) x 5 millidegrees a second, FFFF invalid; 22C reverse gear (1), only noted
// The text (/fs/ram3/nbt-cp-motion), one record a line, times CLOCK_MONOTONIC ms, the last 1.5 s (and the
// last direction however old), the oldest first:
//   f / r <ms> <left> <right>   d <ms> <direction>   y <ms> <millidegrees a second>
// Every message comes once per receiver, some far more often than needed: at most one of a kind every kEveryMs.
// Pure. From valinet/nbt-aacp, branch next.
#ifndef NBT_MOTION_FEED_HPP
#define NBT_MOTION_FEED_HPP

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace motion {

enum { kKinds = 5, kRing = 256, kEveryMs = 40, kKeepMs = 1500 };
enum { kFront, kRear, kDirection, kReverseGear, kYaw };

struct Record { long long ms; char k; long a, b; };
struct Kind { unsigned seen, odd, win; long long last; uint16_t src, dst; };   // odd: another length, or invalid
struct Feed {
    Record r[kRing];
    unsigned n;
    Record dir;                     // the last direction: it comes only when it changes, so it stays in the text
    Kind kind[kKinds];
    unsigned other;                 // messages of other functions of the block
};

inline const char* name(int k) {
    static const char* const t[kKinds] = {"front wheels CA1", "rear wheels CA2", "direction 626", "reverse gear 22C",
                                          "yaw rate 624"};
    return t[k];
}
inline int kindOf(uint16_t fkt) {
    return fkt == 0xCA1 ? kFront : fkt == 0xCA2 ? kRear : fkt == 0x626 ? kDirection : fkt == 0x22C ? kReverseGear :
           fkt == 0x624 ? kYaw : -1;
}
// one Status of 05/00; true when its kind is heard for the first time (the caller logs it)
inline bool take(Feed& f, uint16_t fkt, uint16_t src, uint16_t dst, const uint8_t* d, size_t len, long long now) {
    static const size_t want[kKinds] = {10, 6, 1, 1, 2};
    const int k = kindOf(fkt);
    if (k < 0) { ++f.other; return false; }
    Kind& q = f.kind[k];
    const bool first = !q.seen++;
    q.src = src;
    q.dst = dst;
    if (len != want[k]) { ++q.odd; return first; }
    if (!first && now - q.last < kEveryMs) return false;
    Record e = {now, 0, 0, 0};
    if (k == kFront || k == kRear) {
        e.k = k == kFront ? 'f' : 'r';
        e.a = d[0] << 8 | d[1];
        e.b = d[2] << 8 | d[3];
        if (e.a == 0xFFFF || e.b == 0xFFFF) { ++q.odd; return first; }
    } else if (k == kYaw) {
        const long raw = d[0] << 8 | d[1];
        if (raw == 0xFFFF) { ++q.odd; return first; }
        e.k = 'y';
        e.a = (raw - 32768) * 5;
    } else if (k == kDirection) {
        if (d[0] != 1 && d[0] != 2) { ++q.odd; return first; }
        e.k = 'd';
        e.a = d[0];
        f.dir = e;
    }
    q.last = now;
    ++q.win;
    if (e.k) f.r[f.n++ % kRing] = e;
    return first;
}
inline size_t text(const Feed& f, char* out, size_t size, long long now) {
    size_t n = 0;
    out[0] = 0;
    if (f.dir.k && now - f.dir.ms > kKeepMs) n = (size_t)snprintf(out, size, "d %lld %ld\n", f.dir.ms, f.dir.a);
    for (unsigned i = f.n > (unsigned)kRing ? f.n - kRing : 0; i != f.n && n + 48 < size; ++i) {
        const Record& e = f.r[i % kRing];
        if (now - e.ms > kKeepMs) continue;
        n += e.k == 'f' || e.k == 'r' ? (size_t)snprintf(out + n, size - n, "%c %lld %ld %ld\n", e.k, e.ms, e.a, e.b)
                                      : (size_t)snprintf(out + n, size - n, "%c %lld %ld\n", e.k, e.ms, e.a);
    }
    return n;
}
// what answers on this car, for the log: "front wheels CA1 10.2/s (3002 -> 200C), ... not seen"
inline void report(Feed& f, char* out, size_t size, long long windowMs) {
    size_t n = 0;
    out[0] = 0;
    for (int k = 0; k < kKinds && n < size; ++k) {
        Kind& q = f.kind[k];
        if (!q.seen) n += (size_t)snprintf(out + n, size - n, "%s%s not seen", k ? ", " : "", name(k));
        else n += (size_t)snprintf(out + n, size - n, "%s%s %.1f/s (%04X -> %04X%s)", k ? ", " : "", name(k),
                                   windowMs > 0 ? q.win * 1000.0 / windowMs : 0.0, q.src, q.dst,
                                   q.odd ? ", some not valid" : "");
        q.win = 0;
    }
    if (n < size) snprintf(out + n, size - n, "; %u other messages of 05/00", f.other);
}

}   // namespace motion

#endif

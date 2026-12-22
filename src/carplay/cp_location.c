/* nbt_carplay: the car's position for the iPhone (cp_location.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * The sentences' form follows ChairPlay's Iap2LocationClient.kt / VehicleSpeedNmea.kt (GPL-3.0, the protocol only).
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cp_location.h"

enum {
    FRESH_MS = 5000,          /* the plugin writes a line at each change, about once a second while driving */
    HELD_MS = 300000,         /* standing still: the last fix stays valid this long, without limit if the wheels say so too */
    HELD_M = 15,              /* driven at most this far since the last fix: as good as a GPS position is (parking, car
                               * 2026-12-15: the GPS said nothing for over 5 s while the car still crept) */
    STOP_LAG_MS = 1500,       /* the wheels may turn this long after the speed says 0 */
    SPEED_FRESH_MS = 10000,   /* the speed comes when it changes: moving, the same speed is believed this long */
    YAW_FRESH_MS = 1000,
    LEG_M = 25,               /* a straight piece of the way to check the heading against, driven within LEG_MS */
    LEG_MS = 10000,
    H_CHECKS = 3,             /* pieces before another way of counting is taken */
    DR_WAIT_MS = 600          /* a fix waits this long for the wheels' records */
};

int loc_parse_fix(const char* line, struct loc_fix* f)
{
    int v[7];
    if (sscanf(line, "%d %d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) != 7)
        return -1;
    if (v[0] < -900000000 || v[0] > 900000000 || v[1] < -1800000000 || v[1] > 1800000000)
        return -1;
    f->lat_e7 = v[0];
    f->lon_e7 = v[1];
    f->speed = v[2] < 0 ? -1 : v[2] / 1000.0;
    f->course = v[4] == 1 && v[3] >= 0 && v[3] <= 360000000 ? v[3] / 1e6 : -1;
    f->has_alt = v[6] == 1;
    f->alt = f->has_alt ? v[5] / 100.0 : 0;
    return 0;
}

/* ---- sentences ---- */

static int put(char* out, unsigned size, unsigned* at, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
static int put(char* out, unsigned size, unsigned* at, const char* fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(out + *at, size - *at, fmt, ap);
    va_end(ap);
    if (n < 0 || (unsigned)n >= size - *at)
        return -1;
    *at += (unsigned)n;
    return 0;
}

/* "*XX\r\n" after "$...": its length, -1 = no room */
static int finish(char* out, unsigned size, unsigned at)
{
    unsigned char x = 0;
    unsigned i;
    for (i = 1; i < at; ++i)
        x ^= (unsigned char)out[i];
    return put(out, size, &at, "*%02X\r\n", x) ? -1 : (int)at;
}

/* degrees x 1e7 -> ddmm.mmmm / dddmm.mmmm, rounded in whole numbers (59.99996 minutes are the next degree) */
static void coordinate(char* out, unsigned size, int e7, int lat)
{
    const unsigned a = e7 < 0 ? 0u - (unsigned)e7 : (unsigned)e7;
    unsigned deg = a / 10000000u;
    unsigned min = (unsigned)(((unsigned long long)(a % 10000000u) * 60 + 500) / 1000);   /* x 1e4 */
    if (min >= 600000) {
        min -= 600000;
        ++deg;
    }
    snprintf(out, size, "%0*u%02u.%04u,%c", lat ? 2 : 3, deg, min / 10000, min % 10000,
             lat ? (e7 < 0 ? 'S' : 'N') : (e7 < 0 ? 'W' : 'E'));
}

static void clock_text(long long utc_ms, char* t, unsigned tsize, char* d, unsigned dsize)
{
    const time_t s = (time_t)(utc_ms / 1000);
    struct tm u;
    memset(&u, 0, sizeof(u));
    gmtime_r(&s, &u);
    snprintf(t, tsize, "%02d%02d%02d.%02d", u.tm_hour, u.tm_min, u.tm_sec, (int)(utc_ms % 1000 / 10));
    snprintf(d, dsize, "%02d%02d%02d", u.tm_mday, u.tm_mon + 1, u.tm_year % 100);
}

int loc_gga(char* out, unsigned size, const struct loc_fix* f, int quality, long long utc_ms)
{
    char t[40], d[40], la[24], lo[24];
    unsigned at = 0;
    clock_text(utc_ms, t, sizeof(t), d, sizeof(d));
    coordinate(la, sizeof(la), f->lat_e7, 1);
    coordinate(lo, sizeof(lo), f->lon_e7, 0);
    /* satellites and HDOP are not in the car's data: 08 and 1.0 as ChairPlay sends them, none without a fix */
    if (put(out, size, &at, "$GPGGA,%s,%s,%s,%d,%s,%s,%.1f,M,,M,,", t, la, lo, quality, quality ? "08" : "00",
            quality ? "1.0" : "99.9", f->has_alt ? f->alt : 0.0))
        return -1;
    return finish(out, size, at);
}

int loc_rmc(char* out, unsigned size, const struct loc_fix* f, int valid, long long utc_ms)
{
    char t[40], d[40], la[24], lo[24], speed[16] = "", course[16] = "";   /* not known: empty (0.00 would be north) */
    unsigned at = 0;
    clock_text(utc_ms, t, sizeof(t), d, sizeof(d));
    coordinate(la, sizeof(la), f->lat_e7, 1);
    coordinate(lo, sizeof(lo), f->lon_e7, 0);
    if (f->speed >= 0)
        snprintf(speed, sizeof(speed), "%.2f", f->speed * 1.94384449);
    if (f->course >= 0) {   /* rounded in whole hundredths: 359.996 is 0.00, not 360.00 */
        const unsigned c = (unsigned)(f->course * 100.0 + 0.5) % 36000u;
        snprintf(course, sizeof(course), "%u.%02u", c / 100, c % 100);
    }
    /* Note: NMEA 2.3 formally pairs mode E with status V, though many DR receivers (e.g. u-blox ADR) send A + E so
     * hosts do not discard the sentence as void; keep A + E until a real tunnel test verifies iOS's handling. */
    if (put(out, size, &at, "$GPRMC,%s,%c,%s,%s,%s,%s,%s,,,%s", t, valid ? 'A' : 'V', la, lo, speed, course, d,
            valid == LOC_ESTIMATED ? "E" : ""))
        return -1;
    return finish(out, size, at);
}

int loc_pascd(char* out, unsigned size, char gear, const struct loc_sample* s, unsigned n)
{
    unsigned at = 0, i;
    if (!n || put(out, size, &at, "$PASCD,%.3f,C,%c,0,%u", (double)s[0].at / 1000.0, gear, n))
        return -1;
    for (i = 0; i < n; ++i)
        if (put(out, size, &at, ",%.2f,%.3f", (double)(s[i].at - s[0].at) / 1000.0, s[i].v > 0 ? s[i].v : 0.0))
            return -1;
    return finish(out, size, at);
}

int loc_pagcd(char* out, unsigned size, const struct loc_sample* s, unsigned n, int unit, int sign)
{
    const double k = (unit == LOC_GYRO_RAD ? 0.017453292519943295 : unit == LOC_GYRO_MDEG ? 1000.0 : 1.0) * sign;
    unsigned at = 0, i;
    if (!n || put(out, size, &at, "$PAGCD,%.3f,%u", (double)s[0].at / 1000.0, n))
        return -1;
    for (i = 0; i < n; ++i) {
        const double z = s[i].v * k;
        if (put(out, size, &at, ",%.2f,,,%.5f", (double)(s[i].at - s[0].at) / 1000.0, z == 0 ? 0.0 : z))
            return -1;
    }
    return finish(out, size, at);
}

/* ---- what is known ---- */

void loc_init(struct loc* l, const struct dr_config* cfg)
{
    memset(l, 0, sizeof(*l));
    l->course = l->way = -1;
    l->heading = LOC_H_256;
    l->gyro_unit = LOC_GYRO_DEG;
    l->gyro_sign = 1;   /* counter-clockwise positive, as the car's */
    dr_init(&l->dr, cfg);
}

static void ring_add(struct loc_ring* r, long long at, double v)
{
    const double last = r->n ? r->s[(r->n - 1) % LOC_RING].v : v, step = fabs(v - last);
    if (!r->win++) {
        r->lo = r->hi = v;
        r->step = 0;
    }
    if (v < r->lo)
        r->lo = v;
    if (v > r->hi)
        r->hi = v;
    if (step > 0 && (r->step == 0 || step < r->step))
        r->step = step;
    r->s[r->n % LOC_RING].at = at;
    r->s[r->n++ % LOC_RING].v = v;
}

static const struct loc_sample* ring_last(const struct loc_ring* r)
{
    return r->n ? &r->s[(r->n - 1) % LOC_RING] : 0;
}

/* samples from *from on, not before "after", at most the last LOC_SAMPLES */
static unsigned ring_take(const struct loc_ring* r, unsigned* from, long long after, struct loc_sample out[LOC_SAMPLES])
{
    unsigned i = *from, n = 0;
    if (r->n - i > LOC_SAMPLES)
        i = r->n - LOC_SAMPLES;
    for (; i != r->n; ++i)
        if (r->s[i % LOC_RING].at > after)
            out[n++] = r->s[i % LOC_RING];
    *from = r->n;
    return n;
}

static void feed_dr(struct loc* l, long long now)
{
    if (!l->dr_fix.at || (l->dr.wheel_at < l->dr_fix.at && now - l->dr_fix.at < DR_WAIT_MS))
        return;
    dr_fix(&l->dr, l->dr_fix.at, l->dr_fix.f.lat_e7 / 1e7, l->dr_fix.f.lon_e7 / 1e7, l->dr_fix.f.speed, l->dr_fix.f.course);
    l->dr_fix.at = 0;
}

/* ---- the heading ---- */

static double apart(double a, double b)   /* 0..180 */
{
    const double d = fabs(fmod(a - b, 360.0));
    return d > 180 ? 360 - d : d;
}

/* the car's number as a course, clockwise from north */
static double heading_as(double raw, int how)
{
    const double turn = how == LOC_H_256 || how == LOC_H_256_CW ? raw * 1.40625 : raw;
    return fmod(how == LOC_H_256 || how == LOC_H_DEG ? 720.0 - turn : turn, 360.0);
}

static void heading_use(struct loc* l, int how)
{
    const int was = l->heading, cw = how == LOC_H_256_CW || how == LOC_H_DEG_CW;
    if (was == how)
        return;
    l->heading = how;
    l->course = -1;
    l->dr.bend.on = l->dr.heading_ok = 0;
    if (how != LOC_H_WAY && cw != (was == LOC_H_256_CW || was == LOC_H_DEG_CW))
        l->dr.sign = l->dr.agree[0] = l->dr.agree[1] = 0;   /* the yaw's sign was learned from a mirrored heading */
}

/* a straight piece driven forwards: where the positions went against each way of counting the heading */
static void heading_check(struct loc* l, long long at, const struct loc_fix* f, double raw)
{
    const double y = (f->lat_e7 - l->leg.lat_e7) * 1e-7 * 111194.93,
                 x = (f->lon_e7 - l->leg.lon_e7) * 1e-7 * 111194.93 * cos(f->lat_e7 * 1e-7 * 0.017453292519943295);
    int i, best = -1;
    if (l->dr.reverse || (f->speed >= 0 && f->speed < 2)) {
        l->leg.on = 0;
        return;
    }
    if (l->leg.on && at - l->leg.at <= LEG_MS && (raw < 0 || apart(raw * 1.40625, l->leg.raw * 1.40625) <= 8)) {
        if (x * x + y * y < (double)LEG_M * LEG_M)
            return;
        l->way = fmod(atan2(x, y) * 57.29577951308232 + 360.0, 360.0);
        if (raw >= 0) {
            l->h_weight = l->h_weight * 0.9 + 1;
            ++l->h_checks;
            for (i = 0; i < 4; ++i) {
                l->h_off[i] = l->h_off[i] * 0.9 + apart(heading_as((raw + l->leg.raw) / 2, i), l->way);
                if (!(l->degrees && (i == LOC_H_256 || i == LOC_H_256_CW)) && (best < 0 || l->h_off[i] < l->h_off[best]))
                    best = i;
            }
            if (l->h_checks >= H_CHECKS) {
                if (l->h_off[best] > 30 * l->h_weight)
                    heading_use(l, LOC_H_WAY);
                else if (l->heading == LOC_H_WAY || l->h_off[best] + 10 * l->h_weight < l->h_off[l->heading])
                    heading_use(l, best);   /* clearly better: near north and south several fit */
            }
        }
    }
    l->leg.on = 1;
    l->leg.at = at;
    l->leg.lat_e7 = f->lat_e7;
    l->leg.lon_e7 = f->lon_e7;
    l->leg.raw = raw;
}

void loc_gps(struct loc* l, long long at, const struct loc_fix* line)
{
    struct loc_fix g = *line;
    const struct loc_fix* f = &g;
    const double raw = line->course < 0 ? -1 : line->course > 0 ? 360.0 - line->course : 0;   /* the car's own number */
    if (l->dr_fix.at)
        feed_dr(l, l->dr_fix.at + DR_WAIT_MS);   /* the one before still waits */
    if (raw > 255.5 && !l->degrees) {
        l->degrees = 1;
        if (l->heading == LOC_H_256)
            heading_use(l, LOC_H_DEG);
    }
    heading_check(l, at, line, raw);
    if (l->heading == LOC_H_WAY)
        g.course = l->way;
    else if (raw >= 0)
        g.course = heading_as(raw, l->heading);
    l->fix = *f;
    l->fix_at = at;
    l->fix_known = 1;
    ++l->win_fix;
    if (f->course >= 0)
        l->course = f->course;
    l->dr_fix.at = at;
    l->dr_fix.f = *f;
}

static void direction(struct loc* l, long long at, int reverse)
{
    if (at < l->dir_at)
        return;
    l->dir_at = at;
    dr_direction(&l->dr, reverse);
}

long long loc_records(struct loc* l, const char* text)
{
    long long gps = 0;
    while (*text) {
        const char* end = strchr(text, '\n');
        char line[64], k = 0, g[4] = "";
        long long at = 0;
        int a = 0, b = 0, n;
        const size_t len = end ? (size_t)(end - text) : strlen(text);
        if (len < sizeof(line)) {
            memcpy(line, text, len);
            line[len] = 0;
            n = sscanf(line, "%c %lld %d %d", &k, &at, &a, &b);
            if (n >= 2 && k > 0 && at > l->seen[(unsigned char)k & 127]) {
                l->seen[(unsigned char)k & 127] = at;
                if (k == 's' && n >= 3 && a >= 0) {
                    ring_add(&l->speed, at, a / 1000.0);
                    if (a)
                        l->stopped_at = 0;
                    else if (!l->stopped_at)
                        l->stopped_at = at;
                } else if (k == 'g' && sscanf(line, "%c %lld %1s", &k, &at, g) == 3) {
                    const int was = l->gear;
                    l->gear = strchr("PRND", g[0]) ? g[0] : 0;
                    if (l->gear || (was == 'R' && !l->seen['d']))   /* R gone, and nothing else tells the direction */
                        direction(l, at, l->gear == 'R');
                }
                else if (k == 'p')
                    gps = at;
                else if ((k == 'f' || k == 'r') && n >= 4 && a >= 0 && b >= 0) {
                    ++l->wheels[k == 'r'];
                    ++l->win_wheels;
                    dr_wheels(&l->dr, at, k == 'r' ? DR_REAR : DR_FRONT, (unsigned)a, (unsigned)b);
                } else if (k == 'd' && n >= 3 && (a == 1 || a == 2))
                    direction(l, at, a == 2);
                else if (k == 'y' && n >= 3) {
                    ring_add(&l->yaw, at, a / 1000.0);
                    dr_yaw(&l->dr, at, a / 1000.0);
                }
            }
        }
        if (!end)
            break;
        text = end + 1;
    }
    return gps;
}

int loc_has_speed(const struct loc* l, long long now)
{
    const struct loc_sample* s = ring_last(&l->speed);
    return s && (s->v <= 0 || now - s->at <= SPEED_FRESH_MS);
}

int loc_has_yaw(const struct loc* l, long long now)
{
    const struct loc_sample* s = ring_last(&l->yaw);
    return s && now - s->at <= YAW_FRESH_MS;
}

int loc_shifted(const struct loc* l)
{
    const struct loc_sample* s = ring_last(&l->speed);
    return l->test_north_m && l->fix_known && (s ? s->v <= 0 : l->fix.speed >= 0 && l->fix.speed < 0.5);
}

/* metres driven since the last fix, by the car's speed; a lot when that is not known */
static double driven(const struct loc* l, long long now)
{
    const struct loc_ring* r = &l->speed;
    double m = 0;
    unsigned i;
    for (i = 1; i <= r->n && i <= LOC_RING; ++i) {
        const struct loc_sample* s = &r->s[(r->n - i) % LOC_RING];
        const int before = s->at <= l->fix_at;
        m += s->v * (double)(now - (before ? l->fix_at : s->at)) / 1000.0;
        if (before)
            return m;
        now = s->at;
    }
    return r->n && r->n <= LOC_RING ? m : 1e9;   /* the first speed came after the fix */
}

/* the car is where its last fix was: the speed says it drove hardly any way since; for longer than HELD_MS the wheels
 * have to say too that it stands */
static int held(const struct loc* l, long long now)
{
    if (!loc_has_speed(l, now) || driven(l, now) > HELD_M)
        return 0;
    return now - l->fix_at <= HELD_MS ||
           (l->stopped_at && l->dr.wheel_at && now - l->dr.wheel_at <= 1000 &&
            (!l->dr.ticked_at || l->dr.ticked_at <= l->stopped_at + STOP_LAG_MS));
}

enum loc_state loc_update(struct loc* l, long long now)
{
    feed_dr(l, now);
    if (!l->fix_known)
        l->state = LOC_NONE;
    else if (now - l->fix_at <= FRESH_MS)
        l->state = LOC_FIX;
    else if (held(l, now))
        l->state = LOC_HELD;
    else
        l->state = dr_ready(&l->dr, now, 0) ? LOC_DR : LOC_LOST;
    return l->state;
}

/* ---- one link ---- */

void loc_start(struct loc* l, struct loc_link* k, unsigned kinds, long long now)
{
    const unsigned s = l->speed.n, y = l->yaw.n;
    memset(k, 0, sizeof(*k));
    k->on = 1;
    k->kinds = kinds;
    k->next = k->next_dr = now;
    k->speed_n = s;   /* samples from now on; the first second sends the speed as it is */
    k->yaw_n = y;
}

int loc_wait(const struct loc* l, const struct loc_link* k, long long now)
{
    long long t = k->next;
    if (!k->on)
        return -1;
    if (l->state == LOC_DR && k->next_dr < t)
        t = k->next_dr;
    return t <= now ? 0 : (int)(t - now);
}

static unsigned add(struct loc* l, struct loc_link* k, unsigned n, unsigned kind[LOC_MAX], int len, unsigned what)
{
    const unsigned i = what == LOC_GGA ? 0 : what == LOC_RMC ? 1 : what == LOC_PASCD ? 2 : 3;
    if (len <= 0)
        return n;
    kind[n] = what;
    ++k->sent[i];
    ++l->win_sent[i];
    return n + 1;
}

unsigned loc_due(struct loc* l, struct loc_link* k, long long now, long long utc_ms, char out[LOC_MAX][LOC_SENTENCE],
                 unsigned kind[LOC_MAX])
{
    const enum loc_state st = loc_update(l, now);
    const struct dr_config* c = &l->dr.cfg;
    const int whole = k->on && now >= k->next;                              /* once a second */
    const int between = k->on && !whole && st == LOC_DR && now >= k->next_dr;   /* dead reckoning's own rate */
    struct loc_sample s[LOC_SAMPLES];
    struct loc_fix f = l->fix;
    unsigned n = 0, m;
    if (!whole && !between)
        return 0;
    if (whole)
        k->next = now - k->next >= 1000 ? now + 1000 : k->next + 1000;
    k->next_dr = now + 1000 / (c->rate_hz > 0 ? c->rate_hz : 1);
    if (l->replay) {   /* a drive played back: its position once a second, valid, nothing of the car's own */
        if (!whole)
            return 0;
        f = l->replay_fix;
        utc_ms -= utc_ms % 1000;
        n = add(l, k, n, kind, loc_gga(out[n], LOC_SENTENCE, &f, 1, utc_ms), LOC_GGA);
        n = add(l, k, n, kind, loc_rmc(out[n], LOC_SENTENCE, &f, LOC_VALID, utc_ms), LOC_RMC);
        k->speed_n = l->speed.n;
        k->yaw_n = l->yaw.n;
        return n;
    }
    if (f.course < 0)
        f.course = l->course;   /* standing: the way it stood, 0.00 would be north */
    if (st == LOC_DR) {
        struct dr_out p;
        dr_position(&l->dr, now, &p);
        f.lat_e7 = (int)floor(p.lat * 1e7 + 0.5);
        f.lon_e7 = (int)floor(p.lon * 1e7 + 0.5);
        f.speed = p.speed;
        f.course = p.course;
        ++l->win_dr;
    } else
        utc_ms -= utc_ms % 1000;   /* hhmmss.00 */
    if (st == LOC_LOST)
        f.speed = -1;
    else if (st == LOC_HELD)
        f.speed = ring_last(&l->speed)->v;
    else if (f.speed < 0 && loc_has_speed(l, now))
        f.speed = ring_last(&l->speed)->v;
    if (loc_shifted(l) && f.lat_e7 < 890000000)
        f.lat_e7 += (int)(l->test_north_m * (1e7 / 111194.93));
    if (st != LOC_NONE) {   /* GGA and RMC for any request */
        if (whole || c->sentences != DR_RMC)
            n = add(l, k, n, kind, loc_gga(out[n], LOC_SENTENCE, &f, st == LOC_LOST ? 0 : st == LOC_DR ? c->quality : 1,
                                           utc_ms), LOC_GGA);
        n = add(l, k, n, kind, loc_rmc(out[n], LOC_SENTENCE, &f, st == LOC_LOST ? LOC_VOID :
                                       st == LOC_DR && c->quality == 6 ? LOC_ESTIMATED : LOC_VALID, utc_ms), LOC_RMC);
    }
    if (!whole && c->sentences != DR_ALL)
        return n;
    if ((k->kinds & LOC_PASCD) && loc_has_speed(l, now)) {
        m = ring_take(&l->speed, &k->speed_n, k->speed_at, s);
        if (!m && now > k->speed_at) {   /* no change since: the same speed, now */
            s[0].at = now;
            s[0].v = ring_last(&l->speed)->v;
            m = 1;
        }
        if (m)
            k->speed_at = s[m - 1].at;
        n = add(l, k, n, kind, loc_pascd(out[n], LOC_SENTENCE, l->gear ? (char)l->gear : l->dr.reverse ? 'R' : 'D', s, m), LOC_PASCD);
    } else
        k->speed_n = l->speed.n;
    if ((k->kinds & LOC_PAGCD) && l->gyro_sign && loc_has_yaw(l, now) && loc_has_speed(l, now)) {
        m = ring_take(&l->yaw, &k->yaw_n, 0, s);
        n = add(l, k, n, kind, loc_pagcd(out[n], LOC_SENTENCE, s, m, l->gyro_unit, l->gyro_sign), LOC_PAGCD);
    } else
        k->yaw_n = l->yaw.n;
    return n;
}

/* ---- diagnostics: never a position ---- */

int loc_report(struct loc* l, char* out, unsigned size, long long now)
{
    static const char* const names[] = {"none yet", "valid", "valid (hardly moved since)", "dead reckoning", "lost"};
    const double t = l->win_at && now > l->win_at ? (double)(now - l->win_at) / 1000.0 : 1.0;
    const char* why = "";
    unsigned at = 0;
    loc_update(l, now);
    if (l->fix_known)
        put(out, size, &at, "gps: %s, line age %.1f s, %.1f updates/s\n", names[l->state],
            (double)(now - l->fix_at) / 1000.0, l->win_fix / t);
    else
        put(out, size, &at, "gps: absent (no line from the plugin yet)\n");
    if (l->course >= 0) {
        static const char* const how[] = {"0..255 counter-clockwise", "degrees counter-clockwise", "0..255 clockwise",
                                          "degrees clockwise", "not used, the way driven instead"};
        put(out, size, &at, "heading: %.0f (the car's number: %s)", l->course, how[l->heading]);
        if (l->way >= 0)
            put(out, size, &at, ", last straight driven %.0f", l->way);
        if (l->h_checks && l->heading != LOC_H_WAY)
            put(out, size, &at, ", %.0f off on average in %u checks", l->h_off[l->heading] / l->h_weight, l->h_checks);
        put(out, size, &at, "\n");
    } else
        put(out, size, &at, "heading: not known\n");
    if (l->test_north_m)
        put(out, size, &at, "TEST: positions sent %d m north of the car: %s\n", l->test_north_m,
            loc_shifted(l) ? "yes" : "no, the car is not known to stand");
    if (l->speed.n)
        put(out, size, &at, "speed: %s, %.1f Hz, min %.2f max %.2f step %.3f m/s\n",
            loc_has_speed(l, now) ? "present" : "stale", l->speed.win / t, l->speed.win ? l->speed.lo : 0.0,
            l->speed.win ? l->speed.hi : 0.0, l->speed.win ? l->speed.step : 0.0);
    else
        put(out, size, &at, "speed: absent\n");
    if (l->gear)
        put(out, size, &at, "gear: %c", l->gear);
    else
        put(out, size, &at, "gear: not known (%c is sent)", l->dr.reverse ? 'R' : 'D');
    put(out, size, &at, ", direction %s\n", !l->dir_at ? "not known" : l->dr.reverse ? "reverse" : "forward");
    if (l->yaw.n)
        put(out, size, &at, "yaw: %s, %.1f Hz, last %.3f deg/s, zero %.3f\n", loc_has_yaw(l, now) ? "present" : "stale",
            l->yaw.win / t, ring_last(&l->yaw)->v, l->dr.bias);
    else
        put(out, size, &at, "yaw: absent\n");
    if (l->wheels[0] || l->wheels[1])
        put(out, size, &at, "ticks: %s, %.1f Hz (front %s, rear %s)\n",
            now - l->dr.wheel_at <= 1000 ? "present" : "stale", l->win_wheels / t, l->wheels[0] ? "yes" : "no",
            l->wheels[1] ? "yes" : "no");
    else
        put(out, size, &at, "ticks: absent\n");
    put(out, size, &at, "sentences/s: GGA %.1f RMC %.1f PASCD %.1f PAGCD %.1f\n", l->win_sent[0] / t, l->win_sent[1] / t,
        l->win_sent[2] / t, l->win_sent[3] / t);
    if (l->state == LOC_DR)
        put(out, size, &at, "dr: active (%d Hz, %u positions sent, %.0f m since the last fix)\n", l->dr.cfg.rate_hz,
            l->win_dr, l->dr.since_m);
    else if (dr_ready(&l->dr, now, &why))
        put(out, size, &at, "dr: off (ready: %.7f m per tick; the GPS is used)\n", l->dr.scale);
    else if (!strcmp(why, "calibrating"))
        put(out, size, &at, "dr: calibrating %d%%\n", dr_percent(&l->dr));
    else
        put(out, size, &at, "dr: off (%s)\n", why);
    if (l->dr.off_n)
        put(out, size, &at, "dr accuracy: %.1f m off after %.0f m, the median of the last %u (of %u checks with the GPS)\n",
            dr_off(&l->dr), l->dr.cfg.check_m, l->dr.off_n < DR_CHECKS ? l->dr.off_n : (unsigned)DR_CHECKS, l->dr.off_n);
    if (l->dr.gone_n)
        put(out, size, &at, "dr without GPS: %.0f m off after %.0f m, the last time\n", l->dr.gone_off, l->dr.gone_m);
    l->win_at = now;
    l->win_fix = l->win_dr = l->win_wheels = l->speed.win = l->yaw.win = 0;
    memset(l->win_sent, 0, sizeof(l->win_sent));
    return (int)at;
}

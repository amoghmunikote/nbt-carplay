/* nbt_carplay: dead reckoning from the car's wheel counters and yaw rate (cp_dr.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "cp_dr.h"

#define RAD 0.017453292519943295
#define M_PER_DEG 111194.93   /* of latitude, on a sphere of 6371 km */

enum {
    MODULUS = 65535,          /* the counters' */
    MAX_STEP = 1400,          /* ticks between two telegrams: more is not driving */
    WHEEL_GAP_MS = 5000,      /* counters further apart than this: the distance between is not trusted */
    YAW_GAP_MS = 1000,
    INPUT_FRESH_MS = 1000,
    STILL_MS = 2000,          /* standing this long: the yaw rate is its zero */
    FIX_GAP_MS = 3000,        /* calibration: fixes further apart start again */
    GONE_MS = 5000,           /* no fix for longer: the GPS was gone (cp_location.c, FRESH_MS) */
    GONE_M = 50,
    BEND_MS = 20000,
    SAVE_PATHS = 20,
    TURNS = DR_TURNS
};

const struct dr_config DR_DEFAULTS = {2, 0, 6, DR_RMC, DR_SPEED_WHEELS, 5.0, 10, 5.0, 0.3, 100.0, 500.0, 10000.0, 600000};

void dr_init(struct dr* d, const struct dr_config* cfg)
{
    memset(d, 0, sizeof(*d));
    d->cfg = cfg ? *cfg : DR_DEFAULTS;
}

void dr_restore(struct dr* d, double scale, int sign)
{
    if (!(scale > 0.0001 && scale < 1.0) || (sign != 1 && sign != -1))
        return;
    d->scale = d->saved_scale = scale;
    d->sign = d->saved_sign = sign;
}

int dr_save_due(const struct dr* d)
{
    if (!(d->scale > 0) || !d->sign)
        return 0;
    if (!(d->saved_scale > 0) || d->sign != d->saved_sign)
        return 1;
    if (!d->measured)
        return 0;
    if (d->ratio_n >= SAVE_PATHS)
        return fabs(d->scale - d->saved_scale) > 0.01 * d->saved_scale;
    /* quick save (>2 % off after 10 paths) only before the first refinement, so slow traffic cannot bounce a good scale */
    return d->saved_updates == 0 && fabs(d->scale - d->saved_scale) > 0.02 * d->saved_scale;
}

void dr_saved(struct dr* d)
{
    if (d->saved_scale > 0)
        ++d->saved_updates;
    d->saved_scale = d->scale;
    d->saved_sign = d->sign;
}

void dr_forget(struct dr* d)
{
    const struct dr_config cfg = d->cfg;
    const int reverse = d->reverse;
    dr_init(d, &cfg);
    d->reverse = reverse;
}

int dr_paths(const struct dr* d)
{
    return d->scale > 0 || (int)d->ratio_n > d->cfg.min_ratios ? d->cfg.min_ratios : (int)d->ratio_n;
}

int dr_turns(const struct dr* d)
{
    const int best = d->agree[0] > d->agree[1] ? d->agree[0] : d->agree[1];
    return d->sign || best > TURNS ? TURNS : best;
}

static double wrap360(double a)
{
    a = fmod(a, 360.0);
    return a < 0 ? a + 360.0 : a;
}

static double turn_between(double from, double to)   /* -180..180, clockwise positive */
{
    const double a = wrap360(to - from);
    return a > 180.0 ? a - 360.0 : a;
}

static double distance(double la, double lo, double lb, double lp)
{
    const double y = (lb - la) * M_PER_DEG, x = turn_between(lo, lp) * M_PER_DEG * cos(la * RAD);
    return sqrt(x * x + y * y);
}

static int step(unsigned from, unsigned to)
{
    unsigned s;
    if (from >= MODULUS || to >= MODULUS)
        return -1;
    s = (to + MODULUS - from) % MODULUS;
    return s <= MAX_STEP ? (int)s : -1;
}

static void move(double* lat, double* lon, double heading, double m)
{
    *lat += m * cos(heading * RAD) / M_PER_DEG;
    *lon += m * sin(heading * RAD) / (M_PER_DEG * cos(*lat * RAD));
    if (*lon > 180.0)
        *lon -= 360.0;
    else if (*lon < -180.0)
        *lon += 360.0;
}

/* the position along the heading */
static void drive(struct dr* d, double m)
{
    move(&d->lat, &d->lon, d->heading, m);
    d->since_m += fabs(m);
}

void dr_direction(struct dr* d, int reverse)
{
    d->reverse = reverse;
}

void dr_wheels(struct dr* d, long long at, int axle, unsigned left, unsigned right)
{
    struct dr_axle* a = &d->axle[axle == DR_REAR];
    const struct dr_axle was = *a;
    int l, r;
    double n;
    if (was.known && at <= was.at)
        return;
    a->known = left < MODULUS && right < MODULUS;
    a->left = left;
    a->right = right;
    a->at = at;
    if (axle == DR_FRONT && d->axle[DR_REAR].known && at - d->axle[DR_REAR].at < INPUT_FRESH_MS)
        return;   /* the rear axle's counters are there: steering does not change their path's length */
    if (!a->known)
        return;
    d->wheel_at = at;
    if (!d->hist_n)
        d->moved_at = at;
    l = was.known ? step(was.left, left) : -1;
    r = was.known ? step(was.right, right) : -1;
    if (l < 0 || r < 0 || at - was.at > WHEEL_GAP_MS) {
        d->pos_ok = d->seg.on = d->shadow.on = 0;   /* the distance since the last telegram is not known */
        if (was.at)
            d->ticked_at = at;       /* it may have moved */
        l = r = 0;
    }
    n = (l + r) / 2.0;
    if (n > 0)
        d->moved_at = d->ticked_at = at;
    d->ticks += n;
    d->hist[d->hist_n % DR_HISTORY].at = at;
    d->hist[d->hist_n % DR_HISTORY].turn = d->turn;
    d->hist[d->hist_n++ % DR_HISTORY].ticks = d->ticks;
    if (d->pos_ok && d->scale > 0 && n > 0)
        drive(d, n * d->scale * (d->reverse ? -1 : 1));
    if (d->shadow.on && d->scale > 0 && n > 0) {
        move(&d->shadow.lat, &d->shadow.lon, d->shadow.heading, n * d->scale * (d->reverse ? -1 : 1));
        d->shadow.m += n * d->scale;
    }
}

/* the ticks and the turn at a time, between the telegrams around it; ticks -1 = before or after what is known */
static double ticks_at(const struct dr* d, long long at, double* turn)
{
    const unsigned n = d->hist_n < DR_HISTORY ? d->hist_n : DR_HISTORY;
    unsigned i;
    *turn = d->turn;
    for (i = 1; i < n; ++i) {
        const unsigned b = (d->hist_n - i) % DR_HISTORY, a = (d->hist_n - i - 1) % DR_HISTORY;
        if (i == 1 && at >= d->hist[b].at)
            return at - d->hist[b].at <= 100 ? d->hist[b].ticks : -1;
        if (at >= d->hist[a].at) {
            const double k = (double)(at - d->hist[a].at) / (double)(d->hist[b].at - d->hist[a].at);
            *turn = d->hist[a].turn + (d->hist[b].turn - d->hist[a].turn) * k;
            return d->hist[a].ticks + (d->hist[b].ticks - d->hist[a].ticks) * k;
        }
    }
    return -1;
}

void dr_yaw(struct dr* d, long long at, double deg_per_s)
{
    const long long dt = at - d->yaw_at;
    if (d->yaw_known && dt <= 0)
        return;
    if (d->yaw_known && dt <= YAW_GAP_MS) {
        const double t = ((d->yaw + deg_per_s) / 2 - d->bias) * (double)dt / 1000.0;
        d->turn += t;
        if (d->sign)
            d->heading = wrap360(d->heading - t * d->sign);
        d->shadow.heading -= t * d->sign;
    } else {
        d->heading_ok = d->shadow.on = 0;
        d->bend.on = 0;
    }
    if (d->wheel_at && at - d->wheel_at < INPUT_FRESH_MS && at - d->moved_at > STILL_MS) {
        d->bias = d->bias_known ? d->bias + (deg_per_s - d->bias) * 0.02 : deg_per_s;
        d->bias_known = 1;
    }
    d->yaw = deg_per_s;
    d->yaw_at = at;
    d->yaw_known = 1;
}

static int by_value(const void* a, const void* b)
{
    const double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

static void add_ratio(struct dr* d, double v)
{
    double s[DR_RATIOS], median;
    unsigned n;
    d->ratio[d->ratio_n++ % DR_RATIOS] = v;
    n = d->ratio_n < DR_RATIOS ? d->ratio_n : DR_RATIOS;
    if ((int)n < d->cfg.min_ratios)
        return;
    memcpy(s, d->ratio, n * sizeof(s[0]));
    qsort(s, n, sizeof(s[0]), by_value);
    median = s[n / 2];
    if ((s[(n - 1) * 9 / 10] - s[(n - 1) / 10]) * 100.0 > d->cfg.spread_pct * median)
        return;
    d->scale = median;
    ++d->measured;
    if (d->off_n && fabs(d->scale - d->off_scale) > 0.01 * d->off_scale)
        d->off_n = d->shadow.on = 0;   /* the checks so far say how good another scale was */
}

/* the path from fix to fix against the ticks: the same speed at both ends, so a late fix is late at both */
static void calibrate_wheels(struct dr* d, long long at, double t, double lat, double lon, double speed)
{
    if (t < 0 || speed < d->cfg.min_mps || d->reverse || !d->fix_known || at - d->fix_at > FIX_GAP_MS) {
        d->seg.on = 0;
        if (t < 0 || speed < d->cfg.min_mps || d->reverse)
            return;
    }
    if (d->seg.on) {
        d->seg.path += distance(d->fix_lat, d->fix_lon, lat, lon);
        if (d->seg.path < d->cfg.cal_path_m)
            return;
        if (fabs(speed - d->seg.speed) <= d->cfg.steady_mps && t > d->seg.ticks)
            add_ratio(d, d->seg.path / (t - d->seg.ticks));
        else if (d->seg.path < 4 * d->cfg.cal_path_m)
            return;
    }
    d->seg.on = 1;
    d->seg.path = 0;
    d->seg.ticks = t;
    d->seg.speed = speed;
}

/* a turn in the GPS course against the integrated yaw: which way it counts, and that its unit is right */
static void check_yaw(struct dr* d, long long at, double turn, double speed, double course)
{
    const int usable = speed >= d->cfg.min_mps && course >= 0 && !d->reverse && d->yaw_known &&
                       at - d->yaw_at < INPUT_FRESH_MS;
    double c, y;
    int k;
    if (!usable) {
        d->bend.on = 0;
        return;
    }
    if (d->bend.on) {
        c = turn_between(d->bend.course, course);
        y = turn - d->bend.turn;
        if (fabs(c) < 15.0 && at - d->bend.at < BEND_MS)
            return;
        if (fabs(c) >= 15.0 && fabs(y) >= 0.6 * fabs(c) && fabs(y) <= 1.5 * fabs(c)) {
            k = (c < 0) == (y > 0) ? 0 : 1;   /* left (the course falls) and the yaw positive: counter-clockwise */
            if (d->agree[k] < 10)
                ++d->agree[k];
            if (d->agree[!k] > 0)
                --d->agree[!k];
            if (d->agree[k] >= TURNS && !d->agree[!k])
                d->sign = k ? -1 : 1;
        } else if (fabs(c) >= 15.0 && d->agree[0] + d->agree[1] < TURNS)
            d->agree[0] = d->agree[1] = 0;   /* the yaw does not follow the car */
    }
    d->bend.on = 1;
    d->bend.at = at;
    d->bend.course = course;
    d->bend.turn = turn;
}

double dr_off(const struct dr* d)
{
    const unsigned n = d->off_n < DR_CHECKS ? d->off_n : DR_CHECKS;
    double s[DR_CHECKS];
    if (!n)
        return -1;
    memcpy(s, d->off, n * sizeof(s[0]));
    qsort(s, n, sizeof(s[0]), by_value);
    return s[n / 2];
}

/* a fix against what the wheels and the yaw say, ahead metres driven since it */
static void compare(struct dr* d, long long at, double lat, double lon, double ahead)
{
    double a, o;
    if (d->fix_known && at - d->fix_at > GONE_MS && d->since_m > GONE_M && d->pos_ok && d->heading_ok && d->scale > 0 &&
        d->sign) {
        a = d->lat;
        o = d->lon;
        move(&a, &o, d->heading, -ahead);
        d->gone_off = distance(a, o, lat, lon);
        d->gone_m = d->since_m;
        ++d->gone_n;
    }
    if (!d->shadow.on)
        return;
    if (at - d->fix_at > FIX_GAP_MS || d->reverse)
        d->shadow.on = 0;
    else if (d->shadow.m >= d->cfg.check_m) {
        a = d->shadow.lat;
        o = d->shadow.lon;
        move(&a, &o, d->shadow.heading, -ahead);
        if (!d->off_n)
            d->off_scale = d->scale;
        d->off[d->off_n++ % DR_CHECKS] = distance(a, o, lat, lon) * d->cfg.check_m / d->shadow.m;
        d->shadow.on = 0;
    }
}

void dr_fix(struct dr* d, long long at, double lat, double lon, double speed, double course)
{
    double turn, ticks = ticks_at(d, at, &turn);
    if (ticks >= 0)
        compare(d, at, lat, lon, (d->ticks - ticks) * d->scale * (d->reverse ? -1 : 1));
    else
        d->shadow.on = 0;
    calibrate_wheels(d, at, ticks, lat, lon, speed);
    check_yaw(d, at, turn, speed, course);
    d->fix_known = 1;
    d->fix_at = at;
    d->fix_lat = d->lat = lat;
    d->fix_lon = d->lon = lon;
    d->fix_speed = speed;
    d->since_m = 0;
    d->pos_ok = d->wheel_at && at - d->wheel_at < INPUT_FRESH_MS;
    if (speed >= d->cfg.min_mps && course >= 0 && !d->reverse) {   /* slower: the yaw's heading stays (heading guard) */
        d->heading = wrap360(course - (d->turn - turn) * d->sign);
        d->heading_ok = d->yaw_known && at - d->yaw_at < INPUT_FRESH_MS;
    }
    if (!d->pos_ok || !d->heading_ok)
        return;
    if (d->cfg.fix_lag_ms > 0 && speed > 0)
        drive(d, speed * d->cfg.fix_lag_ms / 1000.0);
    if (ticks >= 0 && d->scale > 0)   /* driven between the fix and now */
        drive(d, (d->ticks - ticks) * d->scale * (d->reverse ? -1 : 1));
    if (!d->shadow.on && d->scale > 0 && d->sign && ticks >= 0 && speed >= d->cfg.min_mps && course >= 0 && !d->reverse) {
        d->shadow.on = 1;
        d->shadow.lat = d->lat;
        d->shadow.lon = d->lon;
        d->shadow.heading = d->heading;
        d->shadow.m = 0;
    }
}

int dr_percent(const struct dr* d)
{
    int w = 50 * dr_paths(d) / d->cfg.min_ratios, y = 50 * dr_turns(d) / TURNS;
    if (!(d->scale > 0) && w > 45)
        w = 45;   /* enough of them, but they spread too far */
    if (!d->sign && y > 45)
        y = 45;
    return w + y;
}

int dr_ready(const struct dr* d, long long now, const char** why)
{
    const char* w = 0;
    if (!d->wheel_at || now - d->wheel_at > INPUT_FRESH_MS)
        w = "no wheel ticks";
    else if (!d->yaw_known || now - d->yaw_at > INPUT_FRESH_MS)
        w = "no yaw rate";
    else if (!(d->scale > 0) || !d->sign)
        w = "calibrating";
    else if (!d->fix_known)
        w = "no GPS fix yet";
    else if (!d->pos_ok)
        w = "the wheel ticks had a gap since the last fix";
    else if (!d->heading_ok)
        w = "no heading";
    else if (d->since_m > d->cfg.max_m || now - d->fix_at > d->cfg.max_ms)
        w = "too far from the last fix";
    if (why)
        *why = w ? w : "";
    return !w;
}

void dr_position(const struct dr* d, long long now, struct dr_out* out)
{
    out->lat = d->lat;
    out->lon = d->lon;
    out->course = wrap360(d->heading + (d->reverse ? 180.0 : 0.0));   /* the way it moves, as a GPS gives it */
    out->speed = 0;
    if (d->cfg.rmc_speed == DR_SPEED_GPS)
        out->speed = d->fix_speed > 0 ? d->fix_speed : 0;
    else if (d->hist_n > 1 && now - d->wheel_at <= INPUT_FRESH_MS) {   /* over the last half second */
        const unsigned n = d->hist_n < DR_HISTORY ? d->hist_n : DR_HISTORY, b = (d->hist_n - 1) % DR_HISTORY;
        unsigned i, a = b;
        for (i = 2; i <= n; ++i) {
            a = (d->hist_n - i) % DR_HISTORY;
            if (d->hist[b].at - d->hist[a].at >= 500)
                break;
        }
        if (d->hist[b].at > d->hist[a].at)
            out->speed = (d->hist[b].ticks - d->hist[a].ticks) * d->scale * 1000.0 / (double)(d->hist[b].at - d->hist[a].at);
    }
}

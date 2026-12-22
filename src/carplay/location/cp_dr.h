/* nbt_carplay: dead reckoning from the car's wheel counters and yaw rate (cp_location.c uses it while the GPS is stale).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Pure: no files, no clock, no log; every time is CLOCK_MONOTONIC in ms. What it learns while driving with GPS:
 *   the wheel scale   metres per counter tick: the GPS path over at least cal_path_m, at a steady speed, divided by the
 *                     ticks; converged with min_ratios of them within spread_pct of their median (10th..90th percentile)
 *   the yaw           its sign and unit: turns of 15 degrees and more in the GPS course against the integrated yaw rate,
 *                     three that agree; its zero, whenever the wheels stand still
 * From the last fix on it then follows the wheels (distance) and the yaw (heading). dr_ready() says whether a position
 * may be used, and why not. The counters' layout: docs/CARPLAY.md.
 */
#ifndef NBT_CARPLAY_CP_DR_H
#define NBT_CARPLAY_CP_DR_H

enum { DR_RMC, DR_GGA_RMC, DR_ALL };            /* sentences between the whole seconds: RMC, GGA + RMC, all kinds */
enum { DR_SPEED_WHEELS, DR_SPEED_GPS };         /* the speed in the RMC */
enum { DR_FRONT, DR_REAR };                     /* axles; the rear one is used when both report */
enum { DR_RATIOS = 32, DR_HISTORY = 128, DR_TURNS = 3, DR_CHECKS = 16 };

struct dr_config {
    int rate_hz;             /* positions a second while active: 2, 4 or 5 */
    int fix_lag_ms;          /* how old the GPS position is when it arrives */
    int quality;             /* GGA quality: 6 = estimated (the RMC says so too), 1 = as a GPS fix */
    int sentences, rmc_speed;
    double spread_pct;
    int min_ratios;
    double min_mps;          /* calibration and the GPS course only from this speed on */
    double steady_mps;       /* the speed at both ends of a measured path within this */
    double cal_path_m;
    double check_m;          /* the accuracy check: followed this far by wheels and yaw alone, then compared */
    double max_m;            /* no further than this from the last fix ... */
    int max_ms;              /* ... and no longer than this */
};
extern const struct dr_config DR_DEFAULTS;

struct dr_axle {
    int known;
    unsigned left, right;
    long long at;
};

struct dr {
    struct dr_config cfg;
    struct dr_axle axle[2];
    int reverse;
    double ticks;                                             /* driven so far (mean of left and right) */
    struct { long long at; double ticks, turn; } hist[DR_HISTORY];   /* at each telegram of the wheels */
    unsigned hist_n;
    long long wheel_at, moved_at, yaw_at;
    long long ticked_at;                                      /* the wheels were last seen to turn, 0 = never */
    double yaw, bias, turn;                                   /* deg/s as the car gives it; its zero; integrated */
    int yaw_known, bias_known;
    /* calibration */
    double ratio[DR_RATIOS];
    unsigned ratio_n;
    double scale;                                             /* m per tick, 0 = not known */
    int sign;                                                 /* +1 the yaw counts counter-clockwise, 0 = not known */
    int agree[2];                                             /* turns: [0] counter-clockwise, [1] clockwise */
    double saved_scale;                                       /* what is kept for the next drive, 0 = nothing (dr_saved) */
    int saved_sign;
    unsigned saved_updates;                                   /* times refined after initial learn (0 = quick-save allowed) */
    unsigned measured;                                        /* converged measurements in this run */
    struct { int on; double path, ticks, speed; } seg;
    struct { int on; long long at; double course, turn; } bend;
    /* the last fix, and the position since */
    int fix_known, pos_ok, heading_ok;
    long long fix_at;
    double fix_lat, fix_lon, fix_speed;
    double lat, lon, heading, since_m;
    /* how good it is: while the GPS works, the same from one fix on without looking at the next ones; after check_m
     * the metres between it and the GPS (the GPS's own error is in them) */
    struct { int on; double lat, lon, heading, m; } shadow;
    double off[DR_CHECKS];                                    /* the last ones */
    unsigned off_n;                                           /* so far, with about this scale: */
    double off_scale;
    double gone_off, gone_m;                                  /* the last time the GPS was really gone: m off, after m */
    unsigned gone_n;
};

struct dr_out {
    double lat, lon, speed, course;   /* degrees, m/s */
};

void dr_init(struct dr* d, const struct dr_config* cfg);
void dr_restore(struct dr* d, double scale, int sign);        /* learned on an earlier drive */
/* worth keeping: learned for the first time, more than 2 % from what is kept while not yet refined (saved_updates == 0),
 * after 20 paths more than 1 %, or the sign changed (car 2026-12-15: learned in slow traffic 2.8 % too long, the next
 * drive had only 10 to 19 paths; once refined, slow traffic must reach 20 paths so it cannot bounce back and forth). */
int dr_save_due(const struct dr* d);
void dr_saved(struct dr* d);                                  /* kept now */
void dr_forget(struct dr* d);                                 /* everything learned: from the start again */
int dr_paths(const struct dr* d);                             /* measured so far, at most min_ratios: the steps of learning */
int dr_turns(const struct dr* d);                             /* that agree, at most DR_TURNS */
/* one telegram: the axle's counters (0..65534, 65535 invalid, counting modulo 65535) */
void dr_wheels(struct dr* d, long long at, int axle, unsigned left, unsigned right);
void dr_direction(struct dr* d, int reverse);
void dr_yaw(struct dr* d, long long at, double deg_per_s);
/* a new GPS fix: speed in m/s, course in degrees; both < 0 when not known. Best given once the wheels' telegrams up to
 * its time are in (they come through another file); the way driven since is added */
void dr_fix(struct dr* d, long long at, double lat, double lon, double speed, double course);
double dr_off(const struct dr* d);                            /* the median of the last checks, m; < 0 = none yet */
int dr_percent(const struct dr* d);                           /* of the calibration; 100 = converged */
int dr_ready(const struct dr* d, long long now, const char** why);
void dr_position(const struct dr* d, long long now, struct dr_out* out);

#endif

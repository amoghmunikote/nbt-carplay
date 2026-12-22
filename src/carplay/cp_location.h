/* nbt_carplay: the car's position for the iPhone (iAP2 LocationInformation): what is known and the sentences.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Pure: no files, no clock, no log (cp_loc_feed.c has those); times are CLOCK_MONOTONIC in ms, the sentences' time is
 * UTC in ms since 1970. docs/CARPLAY.md, "The car's GPS", has the files and the rules.
 * Sentences (iAP2 0xFFFB, one each), kinds by the component ids of the iPhone's 0xFFFA (1 << id):
 *   GGA 0x02, RMC 0x04    the position: from the GPS while its fix is fresh, then dead reckoning if that is calibrated,
 *                         else the last valid one with quality 0 / status V
 *   PASCD 0x10            the speed: $PASCD,<s>,C,<gear>,0,<count>{,<s since the first>,<m/s>}
 *   PAGCD 0x20            the yaw rate: $PAGCD,<s>,<count>{,<s since the first>,,,<z per second>}
 */
#ifndef NBT_CARPLAY_CP_LOCATION_H
#define NBT_CARPLAY_CP_LOCATION_H

#include "cp_dr.h"

enum { LOC_GGA = 0x02, LOC_RMC = 0x04, LOC_PASCD = 0x10, LOC_PAGCD = 0x20 };
enum { LOC_SENTENCE = 1200, LOC_MAX = 4, LOC_RING = 128, LOC_SAMPLES = 50 };
enum { LOC_GYRO_DEG, LOC_GYRO_RAD, LOC_GYRO_MDEG };

/* LOC_NONE: never had a fix; LOC_FIX: from the GPS; LOC_HELD: the GPS sends nothing new, but the car has hardly moved since
 * its last fix (a car's GPS may send changes only: 4 minutes without a line while parked, car 2026-12-15); LOC_DR: dead reckoning; LOC_LOST: the last valid position, marked not valid */
enum loc_state { LOC_NONE, LOC_FIX, LOC_HELD, LOC_DR, LOC_LOST };

/* How the car counts its heading. iDrive 4: 0..255 for a turn, counter-clockwise (BimmerGestalt's CarLocationProvider.kt:
 * "ID4's heading ranges from 0-255", x -1.40625); the plugin takes it as degrees counter-clockwise (its line is Android
 * Auto's too and stays so), so the car's own number is taken back out of the line. Which one is right is checked against the
 * way driven; LOC_H_WAY: none of them is, the way driven itself is sent */
enum { LOC_H_256, LOC_H_DEG, LOC_H_256_CW, LOC_H_DEG_CW, LOC_H_WAY };

struct loc_fix {
    int lat_e7, lon_e7;
    double speed, course;   /* m/s, degrees clockwise; < 0 not known */
    double alt;
    int has_alt;
};

/* the plugin's line (/fs/ram3/nbt-cp-gps): latE7 lonE7 mm/s bearingE6 hasBearing cm hasAltitude; 0, -1 */
int loc_parse_fix(const char* line, struct loc_fix* f);

int loc_gga(char* out, unsigned size, const struct loc_fix* f, int quality, long long utc_ms);
enum { LOC_VOID, LOC_VALID, LOC_ESTIMATED };   /* RMC: V, A, A with the mode E (estimated, as GGA quality 6) */
int loc_rmc(char* out, unsigned size, const struct loc_fix* f, int valid, long long utc_ms);

struct loc_sample {
    long long at;
    double v;
};
int loc_pascd(char* out, unsigned size, char gear, const struct loc_sample* s, unsigned n);
int loc_pagcd(char* out, unsigned size, const struct loc_sample* s, unsigned n, int unit, int sign);

struct loc_ring {
    struct loc_sample s[LOC_RING];
    unsigned n;                    /* so far; the last LOC_RING are kept */
    unsigned win;                  /* since the last report */
    double lo, hi, step;
};

struct loc {
    struct loc_fix fix;
    int fix_known;
    long long fix_at;
    double course;                 /* the last one known, < 0 none */
    int heading;                   /* LOC_H_* in use */
    int degrees;                   /* a heading above 255 came: not 0..255 */
    double way;                    /* the direction driven, from the positions; < 0 not known */
    double h_off[4], h_weight;     /* each way of counting: how far off the way driven, recent ones more */
    unsigned h_checks;
    struct { int on; long long at; int lat_e7, lon_e7; double raw; } leg;
    enum loc_state state;
    struct loc_ring speed, yaw;
    long long stopped_at;          /* the speed has been 0 since then, 0 = it is not */
    long long dir_at;              /* the latest word on forward / reverse, from the gear or the MOST bus */
    int gear;                      /* 'P' 'R' 'N' 'D', 0 = not known */
    long long seen[128];           /* records taken: the last time of each kind */
    struct { long long at; struct loc_fix f; } dr_fix;   /* waits for the wheels' records up to its time */
    unsigned wheels[2], win_fix, win_sent[4], win_dr, win_wheels;
    long long win_at;
    struct dr dr;
    int gyro_unit, gyro_sign;      /* sign 0: no PAGCD at all (a test, cp_loc_feed.c) */
    int test_north_m;              /* a test: positions sent this far north, only while the car stands (loc_shifted) */
    int replay;                    /* a test: a drive played back (cp_loc_feed.c), replay_fix sent instead, GGA and RMC
                                    * only (no PASCD / PAGCD: the car's own speed and yaw say it stands) */
    struct loc_fix replay_fix;
};

/* one link's request; never shared between links */
struct loc_link {
    int on;
    unsigned kinds;
    long long next, next_dr;
    unsigned speed_n, yaw_n;       /* samples sent so far */
    long long speed_at;
    unsigned sent[4];              /* GGA, RMC, PASCD, PAGCD */
};

void loc_init(struct loc* l, const struct dr_config* cfg);
void loc_gps(struct loc* l, long long at, const struct loc_fix* f);   /* a new line of the plugin's */
/* the records of nbt-cp-vehicle and nbt-cp-motion, one a line, those seen before are skipped:
 *   s <ms> <mm/s>   g <ms> <letter>   p <ms> (the GPS line was written then; returned, 0 = none new)
 *   f / r <ms> <left> <right> (front / rear counters)   d <ms> <direction: 1 forward, 2 reverse>   y <ms> <mdeg/s> */
long long loc_records(struct loc* l, const char* text);
enum loc_state loc_update(struct loc* l, long long now);
int loc_has_speed(const struct loc* l, long long now);
int loc_has_yaw(const struct loc* l, long long now);
int loc_shifted(const struct loc* l);   /* the test offset applies now: set, and the car is known to stand */

void loc_start(struct loc* l, struct loc_link* k, unsigned kinds, long long now);
int loc_wait(const struct loc* l, const struct loc_link* k, long long now);   /* ms to the next sentence, -1 = none */
/* the sentences due now, 0..LOC_MAX; kind[] = LOC_* of each */
unsigned loc_due(struct loc* l, struct loc_link* k, long long now, long long utc_ms, char out[LOC_MAX][LOC_SENTENCE],
                 unsigned kind[LOC_MAX]);

int loc_report(struct loc* l, char* out, unsigned size, long long now);   /* the diagnostics; starts a new window */

#endif

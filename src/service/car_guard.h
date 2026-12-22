/* car_guard.h: when CarPlay may run (native_service): the key is in the car, or the car is on. "On" also covers a key with
 * an empty battery, which the car does not find by radio, and a car left running with the key outside.
 * Pure (texts and times in, decisions out), tested on a PC: tests/test_car_guard.c.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 *   ignition  driving.keyPosition of BMW's HMI, written to RAM by our plugin:
 *             {"keyPosition":{"running":%d,"starting":%d,"accessory":%d}}. The engine has a property of its own
 *             (engine.status), so "running" is taken as the ignition: auto start-stop does not end CarPlay.
 *   key       KeySearchState from the vehicle, 7 bytes in hex, by nbt_knob (key_search.cpp). Which values mean "inside" is
 *             not known from BMW's software; they come from the file key.inside: a pattern a line, ".." for any byte
 *             ("02 .. .. .. .. .. .."). Without the file, or without a value, the key counts as not found.
 */
#ifndef NBT_CAR_GUARD_H
#define NBT_CAR_GUARD_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GUARD_OFF_MS 3000LL   /* not allowed for this long before CarPlay ends: the starter makes the ignition blink */

struct car_guard {
    long long bad_since;   /* neither on nor the key inside since then; 0: allowed */
};

/* the number after "key": in a value of the HMI; -1: not there */
static inline int guard_number(const char* text, const char* key)
{
    char k[32];
    const char* p;
    snprintf(k, sizeof(k), "\"%s\":", key);
    p = text ? strstr(text, k) : 0;
    if (!p)
        return -1;
    p += strlen(k);
    while (*p == ' ')
        ++p;
    return *p >= '0' && *p <= '9' ? atoi(p) : -1;
}

/* 1 = the car is on. A value that is missing or not understood counts as on: without our plugin CarPlay still works */
static inline int guard_car_on(const char* key_position)
{
    return guard_number(key_position, "running") != 0 || guard_number(key_position, "starting") == 1;
}

/* the next byte or ".." of a line: 0..255, -2 = any, -1 = the line's end or something else */
static inline int guard_byte(const char** p)
{
    char b[3] = "";
    char* end;
    long v;
    while (**p == ' ' || **p == '\t')
        ++*p;
    if (!strchr(".0123456789abcdefABCDEF", (*p)[0]) || !(*p)[0] || !(*p)[1])
        return -1;
    memcpy(b, *p, 2);
    if (!strcmp(b, "..")) {
        *p += 2;
        return -2;
    }
    v = strtol(b, &end, 16);
    if (*end)
        return -1;
    *p += 2;
    return (int)v;
}

/* 1 = the key search value matches a line of patterns completely */
static inline int guard_key_inside(const char* value, const char* patterns)
{
    const char* line = patterns;
    while (line && *line) {
        const char *v = value, *p = line;
        int n = 0, a, b;
        for (;;) {
            a = guard_byte(&v);
            b = guard_byte(&p);
            if (a < 0 || b == -1 || (b >= 0 && a != b))
                break;
            ++n;
        }
        if (n && a == -1 && b == -1 && (!*p || strchr("\r\n#", *p)))
            return 1;
        line = strchr(line, '\n');
        if (line)
            ++line;
    }
    return 0;
}

/* 1 = CarPlay may run. At the start (now, no CarPlay yet) and at every look */
static inline int guard_allows(struct car_guard* g, long long now, const char* key_position, const char* key,
                               const char* patterns)
{
    if (guard_car_on(key_position) || guard_key_inside(key, patterns)) {
        g->bad_since = 0;
        return 1;
    }
    if (!g->bad_since)
        g->bad_since = now;
    return now - g->bad_since < GUARD_OFF_MS;
}

#endif

/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu. GNU GPL version 3 with the additional permission in NOTICE.md (GPLv3 parts). */
/* Host test for nbt_picture_stale.h: time with our page off the screen does not count as "no picture".
 *   gcc -Wall -Wextra -o test_picture_stale_host test_picture_stale_host.c && ./test_picture_stale_host
 *
 * The two timelines are from a car's nbt_decoder log (JayJay3071/nbt-android-auto#152, 2026-12-13, times in ms since
 * boot). The window policy runs about every 20 ms; "away" is the time the page was not on the screen.
 */
#include <stdio.h>
#include "nbt_picture_stale.h"

static int g_bad, g_n;
static void check(int ok, const char* what)
{
    ++g_n;
    if (!ok) {
        ++g_bad;
        printf("FAIL %s\n", what);
    }
}

/* walks the policy's clock from `from` to `to`: away_at follows the clock while the page is away, as the policy does.
 * Returns how many ms the picture counted as stale while the page was on the screen. */
static long stale_time(long long last_picture, long long away_from, long long away_to, long long from, long long to)
{
    long long now, away_at = 0;
    long stale = 0;
    for (now = from; now <= to; now += 20) {
        const int page = !(now >= away_from && now < away_to);
        if (!page)
            away_at = now;
        else if (picture_stale(now, last_picture, away_at, 5000))
            stale += 20;
    }
    return stale;
}

int main(void)
{
    /* back after 3.5 s: the last picture is 4.6 s old, the iPhone's key frame comes 0.95 s later. Before, the picture
     * was shown, taken away 0.44 s later as stale and shown again with the key frame: a flash of the page underneath */
    check(stale_time(332123, 333136, 336685, 332123, 337637) == 0, "back after 3.5 s: not stale until the key frame");
    /* back after 14 s: before, the window stayed hidden for the 0.28 s until the key frame */
    check(stale_time(194869, 194640, 208883, 194869, 209178) == 0, "back after 14 s: not stale until the key frame");
    /* the rule's purpose stays: on the screen and the phone silent */
    check(!picture_stale(104999, 100000, 0, 5000), "on screen, 4999 ms without a picture: shown");
    check(picture_stale(105000, 100000, 0, 5000), "on screen, 5000 ms without a picture: hidden");
    /* back, and then the phone stays silent: hidden 5 s after the return, not never */
    check(!picture_stale(213000, 194869, 208883, 5000), "back and silent for 4.1 s: shown");
    check(picture_stale(213883, 194869, 208883, 5000), "back and silent for 5 s: hidden");
    /* a picture after the return counts from the picture */
    check(!picture_stale(214000, 209178, 208883, 5000) && picture_stale(214178, 209178, 208883, 5000),
          "a picture after the return: 5 s from that picture");
    /* decoder.stale 0 = the rule is off */
    check(!picture_stale(999999, 1, 0, 0), "stale time 0: never stale");
    printf("%d of %d checks failed\n", g_bad, g_n);
    return g_bad != 0;
}

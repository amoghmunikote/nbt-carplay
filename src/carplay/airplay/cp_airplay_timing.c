/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: the timing exchange
#include "airplay_internal.h"

/* ---- timing: 32-byte packets, 210 request / 211 answer, timestamps at 8 (origin), 16 (receive), 24 (transmit) ---- */

static pthread_mutex_t g_clock = PTHREAD_MUTEX_INITIALIZER;

static long long g_offset_ns;   /* the iPhone's clock minus ours */

static int g_synced;

static long long g_wall_ns;     /* the wall clock minus CLOCK_MONOTONIC, taken once */

static int g_wall_taken;

/* Our NTP time (timing answers, /feedback): CLOCK_MONOTONIC (before, CLOCK_REALTIME: the car sets its wall
 * clock while running, and a jump shifted every timestamp until the offset caught up), started at the wall clock's
 * value the first time it is read, so it still reads as an NTP date and runs on without a jump. As the GPL fork of
 * this code ("Modified by OrpheeGT") did. Not car-tested. */
unsigned long long ntp_now(void)
{
    struct timespec t;
    long long ns;
    clock_gettime(CLOCK_MONOTONIC, &t);
    pthread_mutex_lock(&g_clock);
    if (!g_wall_taken) {
        struct timespec w;
        clock_gettime(CLOCK_REALTIME, &w);
        g_wall_ns = ((long long)w.tv_sec - t.tv_sec) * 1000000000LL + (w.tv_nsec - t.tv_nsec);
        g_wall_taken = 1;
    }
    ns = (long long)t.tv_sec * 1000000000LL + t.tv_nsec + g_wall_ns + g_offset_ns;
    pthread_mutex_unlock(&g_clock);
    {
        const unsigned long long sec = (unsigned long long)(ns / 1000000000LL) + 2208988800ULL;
        const unsigned long long frac = ((unsigned long long)(ns % 1000000000LL) << 32) / 1000000000ULL;
        return sec << 32 | frac;
    }
}

static void put_ntp(unsigned char* p, unsigned long long v)
{
    put32(p, (unsigned)(v >> 32));
    put32(p + 4, (unsigned)v);
}

static unsigned long long get_ntp(const unsigned char* p)
{
    return (unsigned long long)get32(p) << 32 | get32(p + 4);
}

static double ntp_seconds(long long d)
{
    return (double)d / 4294967296.0;
}

static unsigned long long g_pending_t1;

static double g_best_rtt = 1e9, g_best_offset;

static int g_picks;

static void timing_answer(const unsigned char* m)
{
    const unsigned long long t4 = ntp_now(), t1 = get_ntp(m + 8), t2 = get_ntp(m + 16), t3 = get_ntp(m + 24);
    double offset, rtt;
    if (t1 != g_pending_t1)
        return;
    g_pending_t1 = 0;
    offset = (ntp_seconds((long long)(t2 - t1)) + ntp_seconds((long long)(t3 - t4))) / 2;
    rtt = ntp_seconds((long long)(t4 - t1)) - ntp_seconds((long long)(t3 - t2));
    if (rtt < 0)
        return;
    if (rtt < g_best_rtt) {
        g_best_rtt = rtt;
        g_best_offset = offset;
    }
    if (++g_picks < 2)
        return;
    g_picks = 0;
    pthread_mutex_lock(&g_clock);
    if (!g_synced || g_best_offset > 0.128 || g_best_offset < -0.128) {
        g_offset_ns += (long long)(g_best_offset * 1e9);
        if (!g_synced)
            say("airplay: clock synchronised (offset %.3f s, round trip %.1f ms)", g_best_offset, g_best_rtt * 1000);
        g_synced = 1;
    } else
        g_offset_ns += (long long)(g_best_offset * 1e9 / 8);
    pthread_mutex_unlock(&g_clock);
    g_best_rtt = 1e9;
}

void* timing_rx(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char m[128], a[32];
    struct net_addr from;
    while (!s->closing && !g_stop) {
        const int n = net_recvfrom(s->ntp_s, m, sizeof(m), 1000, &from);
        if (n == -2)
            continue;
        if (n < 0)
            break;
        if (n < 32)
            continue;
        if (m[1] == 210) {   /* a request: answered */
            memset(a, 0, sizeof(a));
            a[0] = 0x80;
            a[1] = 211;
            put16(a + 2, 7);
            memcpy(a + 8, m + 24, 8);
            put_ntp(a + 16, ntp_now());
            put_ntp(a + 24, ntp_now());
            net_sendto(s->ntp_s, a, 32, &from);
        } else if (m[1] == 211)
            timing_answer(m);
    }
    return 0;
}

void* timing_tx(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char m[32];
    struct net_addr to = s->peer;
    to.port = s->ntp_peer_port;
    while (!s->closing && !g_stop) {
        memset(m, 0, sizeof(m));
        m[0] = 0x80;
        m[1] = 210;
        put16(m + 2, 7);
        g_pending_t1 = ntp_now();
        put_ntp(m + 24, g_pending_t1);
        net_sendto(s->ntp_s, m, 32, &to);
        sleep_ms(1000);
    }
    return 0;
}

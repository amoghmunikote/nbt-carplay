// The time in front of every line a program prints to its log (knob.log).
// SPDX-License-Identifier: GPL-3.0-only
//
// The time is the one since the head unit started (CLOCK_MONOTONIC), written like the CarPlay session log writes it
// (seconds, five digits, and milliseconds), so that a key press can be put next to a line of the session log. One line
// may be built by several calls, so the time is written only where a line begins. Only the text in front of a line
// changes: what is printed, and when, stays as it was. g_stamp = false prints exactly what printf would.
//
// Host test: test_log_stamp_host.cpp
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool g_stamp = false;
static pthread_mutex_t g_stampMx = PTHREAD_MUTEX_INITIALIZER;
static int stamped(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static int stamped(const char* fmt, ...) {
    static bool mid = false;   // the last call ended inside a line
    char small[512];
    char* b = small;
    va_list ap;
    if (!g_stamp) {            // no time asked for (--trace): printf itself, nothing in between
        va_start(ap, fmt);
        const int r = vprintf(fmt, ap);
        va_end(ap);
        return r;
    }
    va_start(ap, fmt);
    int n = vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n < 0) return n;
    if (n >= (int)sizeof(small)) {
        b = (char*)malloc((size_t)n + 1);
        if (!b) { b = small; n = (int)sizeof(small) - 1; }   // no memory: the first 511 characters
        else { va_start(ap, fmt); vsnprintf(b, (size_t)n + 1, fmt, ap); va_end(ap); }
    }
    pthread_mutex_lock(&g_stampMx);
    for (int i = 0; i < n;) {
        if (!mid) {
            struct timespec t;
            clock_gettime(CLOCK_MONOTONIC, &t);
            fprintf(stdout, "%5ld.%03ld ", (long)t.tv_sec % 100000, (long)(t.tv_nsec / 1000000));
        }
        const char* e = (const char*)memchr(b + i, '\n', (size_t)(n - i));
        const int len = e ? (int)(e - (b + i)) + 1 : n - i;
        fwrite(b + i, 1, (size_t)len, stdout);
        mid = !e;
        i += len;
    }
    pthread_mutex_unlock(&g_stampMx);
    if (b != small) free(b);
    return n;
}

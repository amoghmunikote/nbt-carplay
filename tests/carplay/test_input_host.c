/* nbt_carplay host test: the key lines of input.fifo as knob HID reports (cp_input.c's line()).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Kammelleon
 *
 *   gcc -std=gnu99 -Wall -Wextra -Isrc/carplay tests/carplay/test_input_host.c -lpthread -o test_input
 *   ./test_input        (exit 0 = every check passed)
 *
 * Checks what a tilt sends (the end of the axis in its direction, the rest report TILT_MS later, nothing on the
 * release), and that turns, the push and BACK send what they did.
 */
#include "cp_input.c"

struct cp_options g_opt;
volatile int g_stop;
volatile int g_call_status;
volatile long long audio_key_ms;
volatile int audio_playing;

static struct { unsigned uid, n; unsigned char r[4]; long long at; } g_sent[32];
static unsigned g_count;
static int g_bad;

long long ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void airplay_hid(unsigned uid, const unsigned char* report, unsigned n)
{
    if (g_count < 32 && n <= 4) {
        g_sent[g_count].uid = uid;
        g_sent[g_count].n = n;
        memcpy(g_sent[g_count].r, report, n);
        g_sent[g_count].at = ms_now();
        g_count++;
    }
}

void say(const char* f, ...) { (void)f; }
void airplay_siri(void) {}
void airplay_request_ui(const char* url) { (void)url; }
int airplay_connected(void) { return 1; }
int file_read(const char* path, void* buf, unsigned max) { (void)path; (void)buf; (void)max; return -1; }

static void check(const char* what, int ok)
{
    printf("%-58s %s\n", what, ok ? "ok" : "WRONG");
    g_bad += !ok;
}

static int knob_is(unsigned i, int buttons, int x, int y, int wheel)
{
    return i < g_count && g_sent[i].uid == HID_KNOB && g_sent[i].n == 4 && g_sent[i].r[0] == buttons &&
           (signed char)g_sent[i].r[1] == x && (signed char)g_sent[i].r[2] == y && (signed char)g_sent[i].r[3] == wheel;
}

int main(void)
{
    static const struct { const char *down, *up, *name; int x, y; } tilt[] = {
        {"K 19 1", "K 19 0", "tilt up: y -127, then rest", 0, -127},
        {"K 20 1", "K 20 0", "tilt down: y 127, then rest", 0, 127},
        {"K 21 1", "K 21 0", "tilt left: x -127, then rest", -127, 0},
        {"K 22 1", "K 22 0", "tilt right: x 127, then rest", 127, 0}};
    unsigned i;
    for (i = 0; i < 4; i++) {
        long long held;
        g_count = 0;
        line(tilt[i].down);
        check(tilt[i].name, g_count == 2 && knob_is(0, 0, tilt[i].x, tilt[i].y, 0) && knob_is(1, 0, 0, 0, 0));
        held = g_count == 2 ? g_sent[1].at - g_sent[0].at : -1;
        printf("    held %lld ms\n", held);
        check("    the rest report comes 80 ms later (70..200 on this PC)", held >= 70 && held <= 200);
        g_count = 0;
        line(tilt[i].up);
        check("    nothing on the release", g_count == 0);
    }
    g_count = 0;
    line("R 65536 2");
    check("turn 2: one report with wheel 2, then rest",
          g_count == 2 && knob_is(0, 0, 0, 0, 2) && knob_is(1, 0, 0, 0, 0));
    g_count = 0;
    line("R 65536 -1");
    check("turn -1: wheel -1, then rest", g_count == 2 && knob_is(0, 0, 0, 0, -1) && knob_is(1, 0, 0, 0, 0));
    g_count = 0;
    line("K 23 1");
    line("K 21 1");
    line("K 23 0");
    check("push held over a tilt: select stays in the tilt's reports",
          g_count == 4 && knob_is(0, 1, 0, 0, 0) && knob_is(1, 1, -127, 0, 0) && knob_is(2, 1, 0, 0, 0) &&
              knob_is(3, 0, 0, 0, 0));
    g_count = 0;
    line("K 4 1");
    line("K 4 0");
    check("BACK: back held, then released", g_count == 2 && knob_is(0, 4, 0, 0, 0) && knob_is(1, 0, 0, 0, 0));
    printf(g_bad ? "FAILED: %d\n" : "all as intended\n", g_bad);
    return g_bad != 0;
}

/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * notice_emu.c - emulator only: the stability notice (user 2026-12-11) for the emulator's overlay. In the car
 * nbt_decoder draws it into its video window (nbt_decoder.c, "the stability notice"); the emulator has no video
 * window, and nbt_decoder (FFmpeg included) made its boot image too large to boot. So this draws the same picture with
 * the same code (src/headunit/decoder/nbt_notice.h) into /fs/ram3/nbt-overlay.bin, which overlay_guest.c lays over
 * iDrive's frame. Built and started by scripts/emulator.py (QNX toolchain).
 *
 *   nbt_notice [--look idrive|picture] [--to FILE] [--font FILE]
 *     --look  as the car shows it alone over iDrive (default) or over the phone's picture
 *     --to    default /fs/ram3/nbt-overlay.bin
 *     --font  the notice's font (src/headunit/decoder/nbt_notice.font), default nbt_notice.font
 */
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* fmt, ...)
{
    char line[300];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof(line), fmt, a);
    va_end(a);
    const long long ms = now_ms();
    printf("NBT_NOTICE %lld.%03lld %s\n", ms / 1000, ms % 1000, line);
    fflush(stdout);
}

/* the car's palette entries (nbt_decoder.c: the volume popup's VOL_DARK and VOL_LIGHT); here only names for colours */
#define NOTICE_BG 10
#define NOTICE_EDGE 11
#define NOTICE_CORNER 13
#define NOTICE_TO_FILE
#include "nbt_notice.h"

static volatile int g_quit;
static void on_signal(int sig)
{
    (void)sig;
    g_quit = 1;
}

int main(int argc, char** argv)
{
    const char* to = "/fs/ram3/nbt-overlay.bin";
    const char* font = NOTICE_FONT_FILE;
    int look = 1;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--look") && i + 1 < argc && (!strcmp(argv[i + 1], "idrive") || !strcmp(argv[i + 1], "picture")))
            look = !strcmp(argv[++i], "idrive");
        else if (!strcmp(argv[i], "--to") && i + 1 < argc)
            to = argv[++i];
        else if (!strcmp(argv[i], "--font") && i + 1 < argc)
            font = argv[++i];
        else {
            fprintf(stderr, "usage: nbt_notice [--look idrive|picture] [--to FILE] [--font FILE]\n");
            return 2;
        }
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    if (notice_font_load(font) != 0)
        return 1;
    return notice_to_file(to, look, 1280, 480, &g_quit);
}

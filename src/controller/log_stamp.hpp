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
#include <stdio.h>

extern bool g_stamp;
int stamped(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

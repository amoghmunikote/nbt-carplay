/* nbt_carplay: condition variables that wait on CLOCK_MONOTONIC.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * The car sets its wall clock while running: a timed wait against CLOCK_REALTIME (the default of a condition
 * variable) then ends far too early or far too late. A condition variable made with cond_init_mono() waits against
 * CLOCK_MONOTONIC, and its deadlines come from deadline_mono(); the two always go together. A header of its own, as in
 * the GPL fork of this code ("Modified by OrpheeGT", which made the same move): cp.h is also included after lwIP's
 * socket headers, and lwIP's port (lwip_port/sys_arch.c) uses these too.
 */
#ifndef NBT_CARPLAY_CP_CLOCK_H
#define NBT_CARPLAY_CP_CLOCK_H

#include <pthread.h>
#include <time.h>

void cond_init_mono(pthread_cond_t* c);                /* in place of pthread_cond_init(c, 0) (cp_util.c) */
void deadline_mono(struct timespec* t, unsigned ms);   /* now + ms on CLOCK_MONOTONIC, for pthread_cond_timedwait */

#endif

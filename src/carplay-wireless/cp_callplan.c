/* nbt_carplay: the call plan of the CarPlay-only call mode (cp_callplan.h). Pure logic.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#include <string.h>
#include "cp_callplan.h"

void callplan_init(struct callplan* p)
{
    memset(p, 0, sizeof(*p));
    p->phase = CP_IDLE;
}

static int up(const struct callplan* p)
{
    return p->phase == CP_UP_PREP || p->phase == CP_ACTIVE;
}

static int to_idle(struct callplan* p, int actions)
{
    p->phase = CP_IDLE;
    p->disc_at = 0;
    p->owner = 0;
    return actions | CPA_MIC_FREE;
}

static void enter(struct callplan* p, int phase, uint32_t now)
{
    p->phase = phase;
    p->since = now;
}

int callplan_state(struct callplan* p, int status, int direction, uint32_t call, uint32_t now)
{
    int i = 0;
    if (status < CS_DISCONNECTED || status > CS_DISCONNECTING)
        return 0;
    while (i < p->ncalls && p->calls[i] != call)
        ++i;
    if (status != CS_DISCONNECTED && status != CS_DISCONNECTING) {
        if (i == p->ncalls && i < (int)(sizeof(p->calls) / sizeof(p->calls[0])))
            p->calls[p->ncalls++] = call;
        p->over = 0;
    } else if (i < p->ncalls) {
        p->calls[i] = p->calls[--p->ncalls];
        p->over = call && !p->ncalls;   /* without a CallUUID two calls look like one: never the last */
    }
    if (p->phase != CP_IDLE && call && p->owner && call != p->owner) {
        /* another call than ours: a second call's ringing and end leave ours alone; when that one is the call now
         * (connecting, active, held: answered, swapped), the paths stay and are its */
        if (up(p) && (status == CS_CONNECTING || status == CS_ACTIVE || status == CS_HELD)) {
            p->owner = call;
            p->disc_at = 0;
        }
        return 0;
    }
    if (p->phase != CP_IDLE && call && !p->owner)
        p->owner = call;
    if (status == CS_DISCONNECTED || status == CS_DISCONNECTING) {
        if (!p->disc_at)
            p->disc_at = now ? now : 1;
    } else
        p->disc_at = 0;
    switch (status) {
    case CS_RINGING:
        if (direction == 2 || p->phase != CP_IDLE || p->blocked || p->failed || p->ring_failed)
            return 0;
        enter(p, CP_RING_PREP, now);
        p->owner = call;
        return CPA_MIC_HOLD | CPA_SHOW;
    case CS_CONNECTING:
    case CS_ACTIVE:
        if (p->phase == CP_RING_PREP || p->phase == CP_RINGING) {
            const int a = p->phase == CP_RINGING ? CPA_RING_DOWN : 0;
            enter(p, p->tel ? CP_UP_PREP : CP_ANSWERED, now);
            return a;
        }
        return 0;
    case CS_DISCONNECTED:
    case CS_DISCONNECTING:
        if (p->phase == CP_RING_PREP || p->phase == CP_RINGING || p->phase == CP_ANSWERED) {
            const int a = p->phase == CP_RINGING ? CPA_RING_DOWN : 0;
            p->ring_failed = 0;
            return to_idle(p, a);
        }
        if (p->phase == CP_IDLE)
            p->ring_failed = 0;   /* that call is over: the next one may ring again */
        return 0;                 /* UP_PREP / ACTIVE: the telephony stream's end (or the stuck time) ends it */
    default:
        return 0;
    }
}

int callplan_telephony(struct callplan* p, int open, uint32_t now)
{
    int a = 0;
    p->tel = open;
    if (!open) {
        if (p->phase == CP_ACTIVE)
            return to_idle(p, CPA_CALL_DOWN);
        if (p->phase == CP_UP_PREP)
            return to_idle(p, 0);
        if (p->phase == CP_IDLE) {   /* a failed call is over: the next one tries again */
            p->failed = 0;
            p->ring_failed = 0;
        }
        return 0;
    }
    p->over = 0;
    if (p->blocked || p->failed || up(p))
        return 0;
    if (p->phase == CP_IDLE)
        a |= CPA_MIC_HOLD;   /* dialled out: nothing held yet */
    if (p->phase == CP_RINGING)
        a |= CPA_RING_DOWN;  /* answered, its state not here yet */
    enter(p, CP_UP_PREP, now);
    return a;
}

int callplan_tick(struct callplan* p, int mic_down, uint32_t now)
{
    const uint32_t age = now - p->since;
    if (p->phase == CP_RING_PREP && (mic_down || age >= CP_MIC_RELEASE_CAP_MS)) {
        enter(p, CP_RINGING, now);
        return CPA_RING_UP;
    }
    if (p->phase == CP_UP_PREP && (mic_down || age >= CP_MIC_RELEASE_CAP_MS)) {
        enter(p, CP_ACTIVE, now);
        return CPA_CALL_UP;
    }
    if (p->phase == CP_ANSWERED && age >= CP_ANSWERED_NO_AUDIO_MS)
        return to_idle(p, 0);
    if (p->phase == CP_ACTIVE && p->disc_at && now - p->disc_at >= CP_DISCONNECTED_STUCK_MS)
        return to_idle(p, CPA_CALL_DOWN);
    return 0;
}

int callplan_foreign(struct callplan* p, int foreign)
{
    p->blocked = foreign != 0;
    if (!foreign || p->phase == CP_IDLE)
        return 0;
    if (p->phase == CP_RINGING)
        return to_idle(p, CPA_RING_DOWN);
    if (p->phase == CP_ACTIVE)
        return to_idle(p, CPA_CALL_DOWN);
    return to_idle(p, 0);
}

int callplan_failed(struct callplan* p, int path)
{
    if (path == CP_PATH_RING && p->phase == CP_RINGING) {
        p->ring_failed = 1;
        return to_idle(p, CPA_RING_DOWN);
    }
    if (path == CP_PATH_CALL && p->phase == CP_ACTIVE) {
        p->failed = 1;
        return to_idle(p, CPA_CALL_DOWN);
    }
    return 0;
}

int callplan_reset(struct callplan* p)
{
    const int a = p->phase == CP_RINGING ? CPA_RING_DOWN : p->phase == CP_ACTIVE ? CPA_CALL_DOWN : 0;
    const int was = p->phase != CP_IDLE;
    p->tel = p->failed = p->ring_failed = 0;
    p->ncalls = p->over = 0;
    return was ? to_idle(p, a) : 0;
}

int callplan_alert_route(const struct callplan* p)
{
    return p->phase == CP_RINGING ? CP_ROUTE_RING : p->phase == CP_IDLE ? CP_ROUTE_MIX : CP_ROUTE_DROP;
}

int callplan_telephony_route(const struct callplan* p)
{
    return up(p) ? (p->over ? CP_ROUTE_DROP : CP_ROUTE_CALL) : CP_ROUTE_MIX;
}

int callplan_mic_held(const struct callplan* p)
{
    return p->phase != CP_IDLE;
}

const char* callplan_phase_name(int phase)
{
    static const char* const names[] = {"idle", "ring prep", "ringing", "answered", "up prep", "active"};
    return phase >= CP_IDLE && phase <= CP_ACTIVE ? names[phase] : "?";
}

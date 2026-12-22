/* nbt_carplay host test: the call plan of the CarPlay-only call mode (cp_callplan.c).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 *   gcc -std=gnu99 -Wall -Wextra -Isrc/carplay tests/carplay/test_callplan_host.c src/carplay/phone/cp_callplan.c -o test_callplan
 *   ./test_callplan        (exit 0 = every check passed)
 *
 * The iPhone's sequences as the knowledge base shared with us describes them (bench and car): incoming answered and
 * not, outgoing, the end in either order, a second call, the timeouts, a foreign connection, failed paths.
 */
#include <stdio.h>
#include "cp_callplan.h"

static int g_failed, g_checks;

static void expect(const char* what, int got, int want)
{
    ++g_checks;
    if (got != want) {
        printf("FAIL %s: got %d, expected %d\n", what, got, want);
        g_failed = 1;
    }
}

enum { IN = 1, OUT = 2, A = 0x1111, B = 0x2222 };

static void incoming_answered(void)
{
    struct callplan p;
    callplan_init(&p);
    expect("ringing: hold the mic, show CarPlay", callplan_state(&p, CS_RINGING, IN, A, 1000), CPA_MIC_HOLD | CPA_SHOW);
    expect("ring prep", p.phase, CP_RING_PREP);
    expect("alert dropped while the ring comes up", callplan_alert_route(&p), CP_ROUTE_DROP);
    expect("mic still up: wait", callplan_tick(&p, 0, 1100), 0);
    expect("mic down: ring up", callplan_tick(&p, 1, 1200), CPA_RING_UP);
    expect("ringing", p.phase, CP_RINGING);
    expect("alert to the ring path", callplan_alert_route(&p), CP_ROUTE_RING);
    expect("ringing again: nothing", callplan_state(&p, CS_RINGING, IN, A, 1500), 0);
    expect("connecting: ring down", callplan_state(&p, CS_CONNECTING, IN, A, 3000), CPA_RING_DOWN);
    expect("answered", p.phase, CP_ANSWERED);
    expect("active: nothing more", callplan_state(&p, CS_ACTIVE, IN, A, 3010), 0);
    expect("telephony: up prep (mic held already)", callplan_telephony(&p, 1, 3600), 0);
    expect("up prep", p.phase, CP_UP_PREP);
    expect("telephony to the call path", callplan_telephony_route(&p), CP_ROUTE_CALL);
    expect("mic down: call up", callplan_tick(&p, 1, 3620), CPA_CALL_UP);
    expect("active", p.phase, CP_ACTIVE);
    expect("disconnected alone: nothing", callplan_state(&p, CS_DISCONNECTED, IN, A, 60000), 0);
    expect("teardown: call down, mic free", callplan_telephony(&p, 0, 60400), CPA_CALL_DOWN | CPA_MIC_FREE);
    expect("idle", p.phase, CP_IDLE);
    expect("telephony to the mix again", callplan_telephony_route(&p), CP_ROUTE_MIX);
}

static void incoming_not_answered(void)
{
    struct callplan p;
    callplan_init(&p);
    callplan_state(&p, CS_RINGING, IN, A, 0);
    expect("mic release cap not yet", callplan_tick(&p, 0, 1499), 0);
    expect("mic release cap: ring up", callplan_tick(&p, 0, 1500), CPA_RING_UP);
    expect("disconnected while ringing: ring down, mic free", callplan_state(&p, CS_DISCONNECTED, IN, A, 9000),
           CPA_RING_DOWN | CPA_MIC_FREE);
    expect("idle", p.phase, CP_IDLE);
    callplan_state(&p, CS_RINGING, IN, B, 20000);
    expect("disconnected before the ring was up: no ring down", callplan_state(&p, CS_DISCONNECTED, IN, B, 20100),
           CPA_MIC_FREE);
}

static void outgoing(void)
{
    struct callplan p;
    callplan_init(&p);
    expect("sending: nothing yet", callplan_state(&p, CS_SENDING, OUT, A, 0), 0);
    expect("telephony: hold the mic", callplan_telephony(&p, 1, 200), CPA_MIC_HOLD);
    expect("up prep", p.phase, CP_UP_PREP);
    expect("call up", callplan_tick(&p, 1, 300), CPA_CALL_UP);
    expect("active: nothing", callplan_state(&p, CS_ACTIVE, OUT, A, 9000), 0);
    expect("teardown first: call down", callplan_telephony(&p, 0, 30000), CPA_CALL_DOWN | CPA_MIC_FREE);
    expect("disconnected after: nothing", callplan_state(&p, CS_DISCONNECTED, OUT, A, 30400), 0);
    expect("ringing outgoing is no ring", callplan_state(&p, CS_RINGING, OUT, A, 40000), 0);
}

static void timeouts(void)
{
    struct callplan p;
    callplan_init(&p);
    callplan_state(&p, CS_RINGING, IN, A, 0);
    callplan_tick(&p, 1, 10);
    callplan_state(&p, CS_ACTIVE, IN, A, 1000);
    expect("answered, no audio yet", callplan_tick(&p, 0, 5999), 0);
    expect("answered without audio 5 s: idle", callplan_tick(&p, 0, 6000), CPA_MIC_FREE);
    callplan_init(&p);
    callplan_telephony(&p, 1, 0);
    callplan_tick(&p, 1, 10);
    callplan_state(&p, CS_DISCONNECTED, OUT, A, 1000);
    expect("disconnected, stream open 14.9 s", callplan_tick(&p, 0, 15999), 0);
    expect("disconnected, stream open 15 s: down", callplan_tick(&p, 0, 16000), CPA_CALL_DOWN | CPA_MIC_FREE);
}

static void second_call(void)
{
    struct callplan p;
    callplan_init(&p);
    callplan_state(&p, CS_SENDING, OUT, A, 0);
    callplan_telephony(&p, 1, 100);
    callplan_tick(&p, 1, 200);
    callplan_state(&p, CS_ACTIVE, OUT, A, 5000);
    expect("a second call rings: ignored", callplan_state(&p, CS_RINGING, IN, B, 10000), 0);
    expect("still active", p.phase, CP_ACTIVE);
    expect("the second call rejected: ignored", callplan_state(&p, CS_DISCONNECTED, IN, B, 12000), 0);
    expect("no stuck timer for it", callplan_tick(&p, 0, 40000), 0);
    expect("the second call answered: the paths stay", callplan_state(&p, CS_ACTIVE, IN, B, 41000), 0);
    expect("the first one ends: ignored", callplan_state(&p, CS_DISCONNECTED, OUT, A, 41100), 0);
    expect("still active", p.phase, CP_ACTIVE);
    expect("the second one ends", callplan_state(&p, CS_DISCONNECTED, IN, B, 50000), 0);
    expect("teardown: down", callplan_telephony(&p, 0, 50300), CPA_CALL_DOWN | CPA_MIC_FREE);
}

static void answered_quickly(void)
{
    struct callplan p;
    callplan_init(&p);
    callplan_state(&p, CS_RINGING, IN, A, 0);
    expect("answered before the ring came up: no ring down", callplan_state(&p, CS_ACTIVE, IN, A, 100), 0);
    expect("answered", p.phase, CP_ANSWERED);
    callplan_init(&p);
    callplan_state(&p, CS_RINGING, IN, A, 0);
    callplan_tick(&p, 1, 10);
    expect("telephony while ringing: ring down", callplan_telephony(&p, 1, 2000), CPA_RING_DOWN);
    expect("up prep", p.phase, CP_UP_PREP);
    expect("the state after: nothing", callplan_state(&p, CS_ACTIVE, IN, A, 2010), 0);
    expect("call up", callplan_tick(&p, 1, 2020), CPA_CALL_UP);
}

static void foreign(void)
{
    struct callplan p;
    callplan_init(&p);
    callplan_state(&p, CS_RINGING, IN, A, 0);
    callplan_tick(&p, 1, 10);
    expect("foreign while ringing: ring down", callplan_foreign(&p, 1), CPA_RING_DOWN | CPA_MIC_FREE);
    expect("alert to the mix", callplan_alert_route(&p), CP_ROUTE_MIX);
    expect("blocked: no telephony path", callplan_telephony(&p, 1, 3000), 0);
    expect("telephony to the mix", callplan_telephony_route(&p), CP_ROUTE_MIX);
    expect("foreign gone: nothing comes up by itself", callplan_foreign(&p, 0), 0);
    callplan_telephony(&p, 0, 9000);
    callplan_telephony(&p, 1, 10000);
    callplan_tick(&p, 1, 10010);
    expect("foreign while active: call down", callplan_foreign(&p, 1), CPA_CALL_DOWN | CPA_MIC_FREE);
    expect("ringing while blocked: nothing", callplan_state(&p, CS_RINGING, IN, B, 20000), 0);
}

static void failures(void)
{
    struct callplan p;
    callplan_init(&p);
    callplan_telephony(&p, 1, 0);
    callplan_tick(&p, 1, 10);
    expect("call path failed: down", callplan_failed(&p, CP_PATH_CALL), CPA_CALL_DOWN | CPA_MIC_FREE);
    expect("telephony to the mix (never silent)", callplan_telephony_route(&p), CP_ROUTE_MIX);
    expect("the stream set up again: no new try", callplan_telephony(&p, 1, 5000), 0);
    expect("the call over", callplan_telephony(&p, 0, 9000), 0);
    expect("the next call tries again", callplan_telephony(&p, 1, 20000), CPA_MIC_HOLD);
    callplan_init(&p);
    callplan_state(&p, CS_RINGING, IN, A, 0);
    callplan_tick(&p, 1, 10);
    expect("ring path failed: down", callplan_failed(&p, CP_PATH_RING), CPA_RING_DOWN | CPA_MIC_FREE);
    expect("the ringtone to the mix", callplan_alert_route(&p), CP_ROUTE_MIX);
    expect("ringing again for the same call: no new ring", callplan_state(&p, CS_RINGING, IN, A, 500), 0);
    expect("answered: the call path is still tried", callplan_telephony(&p, 1, 3000), CPA_MIC_HOLD);
    expect("a late ring failure changes nothing", callplan_failed(&p, CP_PATH_RING), 0);
    expect("call up", callplan_tick(&p, 1, 3010), CPA_CALL_UP);
    expect("reset: call down", callplan_reset(&p), CPA_CALL_DOWN | CPA_MIC_FREE);
    expect("reset when idle: nothing", callplan_reset(&p), 0);
}

int main(void)
{
    incoming_answered();
    incoming_not_answered();
    outgoing();
    timeouts();
    second_call();
    answered_quickly();
    foreign();
    failures();
    printf("%d checks, %s\n", g_checks, g_failed ? "FAILED" : "all passed");
    return g_failed;
}

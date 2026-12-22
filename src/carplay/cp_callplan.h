/* nbt_carplay: the call plan of the CarPlay-only call mode: what to do with an iPhone call, and when.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Pure logic, no I/O (host test: test_callplan_host.c); cp_tel.c feeds it and carries out what it returns. Written for
 * this repository after the description in the knowledge base shared with us (its section 5, car-proven there):
 *
 *   IDLE -> RING_PREP -> RINGING -> ANSWERED -> UP_PREP -> ACTIVE -> IDLE
 *
 * - ringing (incoming), idle: RING_PREP, MIC_HOLD (our microphone and its scenario released first) and SHOW (CarPlay
 *   on screen); once the microphone is down, or after CP_MIC_RELEASE_CAP_MS: RINGING, RING_UP
 * - connecting / active while ringing: RING_DOWN (the ring stops at once, the BMW order); UP_PREP if the telephony
 *   stream is open already, else ANSWERED
 * - the telephony stream opens: UP_PREP (MIC_HOLD for a call dialled out, RING_DOWN if it still rang); microphone down
 *   or the cap: ACTIVE, CALL_UP
 * - disconnected while ringing / answered: down, MIC_FREE. Once UP_PREP / ACTIVE, "disconnected" alone does not end
 *   it (a second call keeps the stream): the telephony stream's end does (CALL_DOWN, MIC_FREE); still open
 *   CP_DISCONNECTED_STUCK_MS after "disconnected": down anyway. ANSWERED without a telephony stream for
 *   CP_ANSWERED_NO_AUDIO_MS: back to idle
 * - the last call over (a call seen before goes disconnected and no other is left): until the stream's end its sound
 *   is no call and goes nowhere, the paths as they are (owner 2026-12-17: after the far end hung up the iPhone kept the
 *   stream 3 s and played music into it, heard through 090 at 8 kHz). A new call, or a new telephony stream, is heard
 *   again
 * - a second call: its ringing and its end are ignored while a call is up (the iPhone's waiting tone is in the
 *   telephony stream); when it becomes the active one, the paths stay and belong to it
 * - a path that fails to come up: its DOWN (undoing what came up) and MIC_FREE; no new try until the call is over. The
 *   sound then goes where it went before this mode: the media mix (never silent)
 * - a telephone connection of someone else (foreign, from nbt_knob): everything down at once, nothing up while it lasts
 */
#ifndef NBT_CARPLAY_CP_CALLPLAN_H
#define NBT_CARPLAY_CP_CALLPLAN_H

#include <stdint.h>

enum cp_call_phase { CP_IDLE, CP_RING_PREP, CP_RINGING, CP_ANSWERED, CP_UP_PREP, CP_ACTIVE };

/* what the runtime is to do (bits) */
enum {
    CPA_MIC_HOLD = 1,    /* our microphone capture and its scenario down, and kept down */
    CPA_MIC_FREE = 2,    /* they may come back (at the iPhone's next microphone open) */
    CPA_RING_UP = 4,     /* /input_stereo_4 open first, then the focus (0x80, 1): connection 093 */
    CPA_RING_DOWN = 8,   /* the stream closed, the focus released */
    CPA_CALL_UP = 16,    /* AmxHandsfree_NAD, the NAD links, the focus (0x15, 1): connection 090 */
    CPA_CALL_DOWN = 32,  /* /output_mono_3 first, /input_mono_3, the focus, the scenario */
    CPA_SHOW = 64        /* CarPlay on screen if it is hidden */
};

/* the iAP2 CallStateUpdate Status values (cp_iap2.c) */
enum { CS_DISCONNECTED, CS_SENDING, CS_RINGING, CS_CONNECTING, CS_ACTIVE, CS_HELD, CS_DISCONNECTING };

/* where a frame of the main audio stream goes */
enum { CP_ROUTE_MIX, CP_ROUTE_DROP, CP_ROUTE_RING, CP_ROUTE_CALL };
enum { CP_PATH_RING, CP_PATH_CALL };

#define CP_MIC_RELEASE_CAP_MS 1500u     /* the microphone not down by then: go on */
#define CP_ANSWERED_NO_AUDIO_MS 5000u   /* answered, no telephony stream within: back to idle */
#define CP_DISCONNECTED_STUCK_MS 15000u /* disconnected, the telephony stream still open: down */

struct callplan {
    int phase;
    uint32_t since;      /* when the phase began (ms) */
    int tel;             /* the telephony stream is open */
    uint32_t disc_at;    /* when the call became disconnected (0: it is not) */
    uint32_t owner;      /* the call the paths belong to (a hash of its CallUUID; 0 not known) */
    int blocked;         /* a foreign telephone connection is up */
    int failed;          /* the call path failed during this telephony stream */
    int ring_failed;     /* the ring path failed for this call */
    uint32_t calls[8];   /* the iPhone's calls not over (their hashes) */
    int ncalls;
    int over;            /* the last of them went disconnected: the telephony stream is no call */
};

void callplan_init(struct callplan* p);
/* each returns the actions (CPA_*) */
int callplan_state(struct callplan* p, int status, int direction, uint32_t call, uint32_t now);   /* direction: 1 in,
                                                                                                    2 out, 0 not known */
int callplan_telephony(struct callplan* p, int open, uint32_t now);
int callplan_tick(struct callplan* p, int mic_down, uint32_t now);
int callplan_foreign(struct callplan* p, int foreign);
int callplan_failed(struct callplan* p, int path);   /* CP_PATH_*: that path could not come up (or went dead) */
int callplan_reset(struct callplan* p);              /* CarPlay is gone: whatever is up goes down */

int callplan_alert_route(const struct callplan* p);      /* CP_ROUTE_*: the "alert" stream (the ringtone) */
int callplan_telephony_route(const struct callplan* p);  /* CP_ROUTE_*: the "telephony" stream */
int callplan_mic_held(const struct callplan* p);         /* our microphone must stay down */
const char* callplan_phase_name(int phase);

#endif

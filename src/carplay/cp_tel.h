/* nbt_carplay: the CarPlay-only call mode ("Maintain Bluetooth" unticked, docs/CARPLAY.md).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#ifndef NBT_CARPLAY_CP_TEL_H
#define NBT_CARPLAY_CP_TEL_H

void tel_init(void);         /* once at the start: the mode of this boot, the NAD rate */
int tel_mode(void);          /* 1: the CarPlay-only call mode (/fs/ram3/nbt-cp-bt-mode "off") */
unsigned tel_nad_rate(void); /* the rate of the car's NAD links and of the telephony offered: 8000 (16000: nad-16k) */

/* the call runtime (cp_tel.c): only in that mode, wired; otherwise all of these do nothing (tel_route: the mix) */
void tel_start(void);        /* after audio_start */
void tel_stop(void);         /* at the end: whatever is up goes down */
void tel_call_state(int status, int direction, const unsigned char* uuid, unsigned uuid_n);   /* cp_iap2.c */
void tel_stream(const char* audio_type, int open);   /* cp_audio.c: a main stream of that type opened / closed */
int tel_route(const char* audio_type);               /* cp_audio.c: CP_ROUTE_* (cp_callplan.h) for its frames */
void tel_ring_pcm(const short* pcm, unsigned frames, unsigned channels, unsigned rate);   /* the ringtone */
void tel_call_pcm(const short* pcm, unsigned frames, unsigned channels, unsigned rate);   /* the voice */
/* natp's uplink while the call path runs, for the iPhone's microphone: samples since *pos (at most max), the rate in
 * *rate; 0 nothing new, -1 no uplink */
int tel_uplink_read(unsigned* pos, short* out, unsigned max, unsigned* rate);
int tel_mic_held(void);      /* the call plan holds the microphone: no capture of ours (cp_mic.c) */

#endif

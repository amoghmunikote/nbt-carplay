/* nbt_carplay -> libnbt_a2i_shim.so: the CarPlay call's sound, for the car's own call audio.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * During a call the car's hands-free engine (natp, /opt/speech/bin/natp) writes the call's sound to the io-amp input
 * input_stereo_4, which the call connection (090) plays (car 2026-12-01: natp holds input_stereo_4 and the microphone
 * output_multich_0 during the call). With the iPhone's call on CarPlay that sound is silence. nbt_carplay puts the
 * CarPlay telephony stream here (48 kHz mono, a ring in shared memory); the shim, loaded into natp in place of
 * liba2i_client.so (by boot.sh, src/service/nbt-cp-boot.sh), writes it into channel 2 (the downlink to the amplifier) of
 * natp's input_stereo_4 buffers while it is fresh; channel 1, the Bluetooth uplink, is natp's.
 */
#ifndef NBT_CARPLAY_CALLSHM_H
#define NBT_CARPLAY_CALLSHM_H

#include "../../common/nbt_paths.h"
#include <stdint.h>

#define CALLSHM_NAME "/nbt-cp-call"   /* /dev/shmem/nbt-cp-call */
#define CALLSHM_MAGIC 0x4e425443u     /* "NBTC" */
#define CALLSHM_RATE 48000u
#define CALLSHM_FRAMES 16384u         /* ~340 ms, a power of two */

struct callshm {
    uint32_t magic, version, rate, frames;
    volatile uint32_t active;   /* a telephony stream is open */
    volatile uint32_t wpos;     /* frames written so far (wraps around) */
    uint32_t reserved[10];
    int16_t ring[CALLSHM_FRAMES];
};

/* The other way: the car's microphone as natp captures it (car 2026-12-01: /output_multich_0 gives its buffers to one
 * reader; when natp opened it first for the call, nbt_carplay's capture got nothing and the iPhone no microphone). The
 * shim copies natp's capture buffers here; cp_mic.c takes them while its own capture gets nothing. */
#define MICSHM_NAME "/nbt-cp-mic"      /* /dev/shmem/nbt-cp-mic */
#define MICSHM_MAGIC 0x4e42544du       /* "NBTM" */
#define MICSHM_FRAMES 8192u            /* ~370 ms at 22050 Hz, a power of two */
#define MICSHM_CHANNELS 4u             /* at most this many channels kept per frame */
#define UPSHM_FRAMES 16384u            /* natp's uplink: ~370 ms at 44100 Hz, a power of two */
#define MIC_RAW_FLAG NBT_RAM_MIC_RAW   /* exists: the raw microphone, no downlink into natp's capture */

struct micshm {
    uint32_t magic, version;
    volatile uint32_t rate, channels;   /* natp's capture */
    volatile uint32_t wpos;             /* frames written so far (wraps around) */
    volatile uint32_t stamp_ms;         /* CLOCK_MONOTONIC ms (low 32 bits) of the last write */
    uint32_t reserved[10];
    int16_t ring[MICSHM_FRAMES * MICSHM_CHANNELS];
    /* version 2: natp's own uplink during a CarPlay call (user 2026-12-01: the raw microphone sounded worse than over
     * Bluetooth). natp.cfg: output_multich_0 carries microphone 2, microphone 1, a reference (unused on the NBT) and
     * the Bluetooth downlink; natp writes the Bluetooth uplink (both microphones, echo cancelled against that
     * downlink, noise reduced) to input_stereo_4 channel 1, and the downlink for the amplifier to channel 2. The shim
     * puts the CarPlay call's sound into the downlink channel of natp's capture and copies channel 1 of what natp
     * writes here; cp_mic.c sends it to the iPhone while it comes. */
    volatile uint32_t up_rate, up_wpos, up_stamp_ms, up_reserved;
    int16_t up_ring[UPSHM_FRAMES];
};

#endif

/* mic_tap.h - the web page's microphone for CarPlay / Android Auto (docs/REMOTE.md): shared memory that nbt_remote writes while a
 * page sends its microphone, and that the programs taking the car's microphone (nbt_carplay, cp_mic.c; oneplus_native, aa_mic.cpp)
 * read. While it is fresh (written within NBT_MIC_FRESH_MS) its sound goes to the phone instead of the car's microphone; the car's
 * capture keeps running as before, so the moment the page stops, the car's microphone is there again. Without the memory, or when it is
 * stale, nothing changes.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
#ifndef NBT_MIC_TAP_H
#define NBT_MIC_TAP_H

#include <fcntl.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NBT_MIC_NAME "/nbt-remote-mic"   /* /dev/shmem/nbt-remote-mic */
#define NBT_MIC_MAGIC 0x314d424eu
#define NBT_MIC_RATE 16000u              /* 16 kHz mono, 16 bit */
#define NBT_MIC_FRAMES 16384u            /* 1 s, a power of two */
#define NBT_MIC_FRESH_MS 300u

struct nbt_mic {
    volatile uint32_t magic, rate;
    volatile uint32_t wpos;              /* samples written so far (wraps around) */
    volatile uint32_t stamp_ms;          /* nbt_mic_now() of the last write */
    uint32_t reserved[4];
    int16_t ring[NBT_MIC_FRAMES];
};

static inline uint32_t nbt_mic_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000);
}

/* the readers: the memory, looked for at most once a second until it is there; 0 if there is none */
static inline const struct nbt_mic* nbt_mic_look(void)
{
    static const struct nbt_mic* m;
    static uint32_t last;
    const uint32_t now = nbt_mic_now();
    struct stat st;
    void* p;
    int fd;
    if (m && m->magic == NBT_MIC_MAGIC)
        return m;
    if (m || (last && now - last < 1000))
        return 0;
    last = now | 1u;
    fd = shm_open(NBT_MIC_NAME, O_RDONLY, 0);
    if (fd < 0)
        return 0;
    p = fstat(fd, &st) == 0 && st.st_size >= (off_t)sizeof(struct nbt_mic) ? mmap(0, sizeof(struct nbt_mic), PROT_READ, MAP_SHARED, fd, 0)
                                                                          : MAP_FAILED;
    close(fd);
    if (p == MAP_FAILED)
        return 0;
    m = (const struct nbt_mic*)p;
    return m->magic == NBT_MIC_MAGIC ? m : 0;
}

static inline int nbt_mic_fresh(const struct nbt_mic* m)
{
    return m && m->magic == NBT_MIC_MAGIC && m->rate == NBT_MIC_RATE && nbt_mic_now() - m->stamp_ms < NBT_MIC_FRESH_MS;
}

#endif

/* sound_tap.h - what CarPlay / Android Auto play, for the web page (docs/REMOTE.md): shared memory between the two programs that
 * play it (nbt_carplay, cp_audio.c; oneplus_native, aa_media_out.cpp) and nbt_remote, which sends it to the browser.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * The car's sound must never notice (user 2026-12-16):
 * - nbt_remote makes the memory when somebody listens for the first time, and writes the time into it while somebody does. Without
 *   that mark, or with one older than NBT_SOUND_FRESH_MS (nobody listens any more, nbt_remote has crashed), nothing is copied.
 * - The thread that writes the sound only looks at a pointer and the mark, and copies one buffer: no lock, no waiting, no system call
 *   but the clock. Looking for the memory is the work of another thread (the one that follows the "Audio gain" setting), once a second.
 * - Once mapped it stays mapped, so nothing can be taken away under the writer; nbt_remote never removes or shrinks it.
 * - Who reads too slowly loses sound; the writer does not know about readers. */
#ifndef NBT_SOUND_TAP_H
#define NBT_SOUND_TAP_H

#include <fcntl.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NBT_SOUND_NAME "/nbt-remote-sound"   /* /dev/shmem/nbt-remote-sound */
#define NBT_SOUND_MAGIC 0x31534e42u          /* another layout: another number */
#define NBT_SOUND_FRAMES 32768u              /* 0.7 s, a power of two */
#define NBT_SOUND_FRESH_MS 2000u
enum { NBT_SOUND_MAIN, NBT_SOUND_PROMPT, NBT_SOUND_RINGS };   /* the music's output; prompts while another source plays */

struct nbt_sound_ring {
    volatile uint32_t rate;      /* frames a second */
    volatile uint32_t wpos;      /* frames written so far (wraps around) */
    uint32_t reserved[6];
    int16_t pcm[NBT_SOUND_FRAMES * 2];   /* left, right */
};
struct nbt_sound {
    volatile uint32_t magic;
    volatile uint32_t listen;    /* nbt_sound_now() while somebody listens; 0: nobody */
    uint32_t reserved[6];
    struct nbt_sound_ring ring[NBT_SOUND_RINGS];
};

static inline uint32_t nbt_sound_now(void)   /* ms, never 0 */
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ((uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000)) | 1u;
}

#ifndef NBT_SOUND_READER   /* the programs that play */
static struct nbt_sound* volatile g_sound_tap;

static inline void nbt_sound_look(void)      /* any thread but the writer's, as often as it likes */
{
    static uint32_t last;
    const uint32_t now = nbt_sound_now();
    struct stat st;
    struct nbt_sound* s;
    volatile unsigned char seen = 0;
    size_t i;
    int fd;
    if (g_sound_tap || (last && now - last < 1000))
        return;
    last = now;
    fd = shm_open(NBT_SOUND_NAME, O_RDWR, 0);
    if (fd < 0)
        return;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(*s)) {
        close(fd);
        return;
    }
    s = (struct nbt_sound*)mmap(0, sizeof(*s), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s == (struct nbt_sound*)MAP_FAILED)
        return;
    if (s->magic != NBT_SOUND_MAGIC) {       /* not ready yet, or not ours */
        munmap(s, sizeof(*s));
        return;
    }
    for (i = 0; i < sizeof(*s); i += 4096)   /* the pages are there before the writer needs them */
        seen = (unsigned char)(seen + ((volatile unsigned char*)s)[i]);
    __sync_synchronize();
    g_sound_tap = s;
}

/* the writer's thread: one buffer of 16-bit frames, of which the first two channels are left and right */
static inline void nbt_sound_put(int ring, const int16_t* b, unsigned frames, unsigned channels, unsigned rate)
{
    struct nbt_sound* const s = g_sound_tap;
    struct nbt_sound_ring* r;
    uint32_t listen, w;
    unsigned i;
    if (!s || !(listen = s->listen) || nbt_sound_now() - listen >= NBT_SOUND_FRESH_MS || frames > NBT_SOUND_FRAMES / 4)
        return;
    r = &s->ring[ring];
    w = r->wpos;
    for (i = 0; i < frames; ++i, b += channels) {
        int16_t* const to = &r->pcm[((w + i) & (NBT_SOUND_FRAMES - 1)) * 2];
        to[0] = b[0];
        to[1] = b[1];
    }
    r->rate = rate;
    __sync_synchronize();                    /* the sound first, then that it is there */
    r->wpos = w + frames;
}
#endif

#endif

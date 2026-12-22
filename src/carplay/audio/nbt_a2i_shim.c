/* libnbt_a2i_shim.so: the CarPlay call's sound into the car's own call audio.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Loaded into the car's hands-free engine natp in place of liba2i_client.so (boot.sh links it as
 * /opt/speech/lib/liba2i_client.so, first in natp's LD_LIBRARY_PATH, before the starter launches natp). Every
 * A2I_Client_* function goes on to the car's library (/opt/sys/lib/liba2i_client.so, loaded from a copy whose SONAME
 * is changed so the run-time linker does not take it for this one). One change: while nbt_carplay has a CarPlay
 * telephony stream (cp_callshm.h, fresh within 300 ms), channel 2 of the buffers natp writes to input_stereo_4 (the
 * downlink to the amplifier, the call connection's sound) carries that stream instead of natp's own (silent: the
 * iPhone's call audio goes over CarPlay, not Bluetooth); channel 1 (natp's Bluetooth uplink) is left as natp wrote it.
 * When natp writes nothing there, a feeder thread plays it with natp's handle. Everything else, the car's
 * own calls and voice dialogs, passes untouched. natp's microphone capture (/output_multich_0) is also copied to shared
 * memory for nbt_carplay (cp_callshm.h); during the CarPlay call its sound also goes into the capture's Bluetooth
 * downlink channel (natp's echo canceller), and natp's Bluetooth uplink is copied for nbt_carplay (cp_callshm.h).
 * Log: /fs/ram3/nbt-a2i-shim.log.
 * NBT_A2I_SHIM_TARGET: another endpoint than input_stereo_4.
 */
#include "../../common/nbt_paths.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "cp_a2i.h"
#include "cp_callshm.h"

#ifndef REAL_LIB
#define REAL_LIB "/opt/sys/lib/liba2i_client.so"
#define REAL_COPY NBT_RAM_A2I_REAL_SO
#define LOG_FILE NBT_RAM_A2I_SHIM_LOG
#endif
#define OLD_SONAME "liba2i_client.so"
#define NEW_SONAME "liba2i_nbtrea.so"   /* same length */
#define LEAD_FRAMES 1920                /* 40 ms at 48 kHz behind the newest sample */
#define MAX_LAG 9600                    /* 200 ms: further behind, catch up */

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void lg(const char* fmt, ...)
{
    char b[400];
    int n, fd;
    va_list a;
    n = snprintf(b, sizeof(b), "%lld [%d] ", now_ms(), (int)getpid());
    va_start(a, fmt);
    n += vsnprintf(b + n, sizeof(b) - (size_t)n - 1, fmt, a);
    va_end(a);
    if (n > (int)sizeof(b) - 2)
        n = (int)sizeof(b) - 2;
    b[n++] = '\n';
    fd = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        if (write(fd, b, (size_t)n) < 0) {
        }
        close(fd);
    }
}

/* ---- the car's library ---- */

typedef int (*open_fn)(void**, const struct a2i_config*);
typedef int (*close_fn)(void**);
typedef int (*write_fn)(void*, const void*, size_t, uint32_t);
typedef int (*buffer_fn)(void*, void**, size_t*);
typedef int (*handle_fn)(void*);
static open_fn r_open;
static close_fn r_close;
static write_fn r_write;
static buffer_fn r_buffer;
static handle_fn r_notification, r_start, r_stop;

/* The other functions go on unchanged, whatever their arguments: a jump through the pointer (i386, PIC). */
#define TRAMP(n)                                                                                                     \
    void* r_##n __attribute__((visibility("hidden"), used));                                                         \
    __asm__(".text\n\t.globl " #n "\n\t.type " #n ", @function\n" #n ":\n\t"                                         \
            "call 1f\n1:\tpopl %eax\n\t"                                                                             \
            "addl $_GLOBAL_OFFSET_TABLE_+(.-1b), %eax\n\t"                                                           \
            "jmp *r_" #n "@GOTOFF(%eax)\n\t.size " #n ", .-" #n "\n");

TRAMP(A2I_Client_GetDeviceInformation)
TRAMP(A2I_Client_GetErrorDescription)
TRAMP(A2I_Client_GetNotification_AllBuffer)
TRAMP(A2I_Client_GetSampleRateTransferFlag)
TRAMP(A2I_Client_Out_Drain)
TRAMP(A2I_Client_Out_Flush)
TRAMP(A2I_Client_Out_GetEvent)
TRAMP(A2I_Client_Out_GetPosition)
TRAMP(A2I_Client_Out_Pause)
TRAMP(A2I_Client_Out_Resume)
TRAMP(A2I_Client_SetVerbose)

/* The car's library, from a copy with another SONAME (else the run-time linker may hand back this library). */
static void* load_real(void)
{
    void* h = 0;
    int fd = open(REAL_LIB, O_RDONLY);
    if (fd >= 0) {
        struct stat st;
        char* d = 0;
        if (!fstat(fd, &st) && st.st_size > 0 && (d = (char*)malloc((size_t)st.st_size)) &&
            read(fd, d, (size_t)st.st_size) == st.st_size) {
            const size_t n = (size_t)st.st_size, k = sizeof(OLD_SONAME);   /* with the terminating 0 */
            size_t i;
            int changed = 0, out;
            for (i = 0; i + k <= n; ++i)
                if (!memcmp(d + i, OLD_SONAME, k) && (i == 0 || d[i - 1] == 0)) {
                    memcpy(d + i, NEW_SONAME, k);
                    ++changed;
                }
            out = open(REAL_COPY, O_WRONLY | O_CREAT | O_TRUNC, 0755);
            if (out >= 0) {
                const int ok = write(out, d, n) == (ssize_t)n;
                close(out);
                if (ok) {
                    h = dlopen(REAL_COPY, RTLD_NOW | RTLD_LOCAL);
                    lg("the car's library as %s (%d name(s) changed): %s", REAL_COPY, changed, h ? "loaded" : dlerror());
                }
            }
        }
        free(d);
        close(fd);
    }
    if (!h) {
        h = dlopen(REAL_LIB, RTLD_NOW | RTLD_LOCAL);
        lg("the car's library %s: %s", REAL_LIB, h ? "loaded" : dlerror());
    }
    return h;
}

static void* sym(void* h, const char* name)
{
    void* p = dlsym(h, name);
    if (!p)
        lg("%s: not in the car's library", name);
    return p;
}

int A2I_Client_Open(void** h, const struct a2i_config* c);

static void init(void)
{
    void* h = load_real();
    if (!h) {
        lg("FAILED: no car library, natp has no audio");
        return;
    }
    r_open = (open_fn)sym(h, "A2I_Client_Open");
    if ((void*)r_open == (void*)A2I_Client_Open) {
        lg("FAILED: the run-time linker returned this library for the car's");
        r_open = 0;
        return;
    }
    r_close = (close_fn)sym(h, "A2I_Client_Close");
    r_write = (write_fn)sym(h, "A2I_Client_Out_Write");
    r_buffer = (buffer_fn)sym(h, "A2I_Client_GetBuffer");
    r_notification = (handle_fn)sym(h, "A2I_Client_GetNotification");
    r_start = (handle_fn)sym(h, "A2I_Client_Start");
    r_stop = (handle_fn)sym(h, "A2I_Client_Stop");
#define S(n) r_##n = sym(h, #n)
    S(A2I_Client_GetDeviceInformation);
    S(A2I_Client_GetErrorDescription);
    S(A2I_Client_GetNotification_AllBuffer);
    S(A2I_Client_GetSampleRateTransferFlag);
    S(A2I_Client_Out_Drain);
    S(A2I_Client_Out_Flush);
    S(A2I_Client_Out_GetEvent);
    S(A2I_Client_Out_GetPosition);
    S(A2I_Client_Out_Pause);
    S(A2I_Client_Out_Resume);
    S(A2I_Client_SetVerbose);
#undef S
}

static const char* g_target = "input_stereo_4";

__attribute__((constructor)) static void shim_start(void)
{
    const char* t = getenv("NBT_A2I_SHIM_TARGET");
    if (t && *t)
        g_target = t;
    lg("loaded (target %s)", g_target);
    init();
}

/* ---- natp's outputs to the target ---- */

struct out {
    void* h;
    unsigned rate, channels, bps;
    uint32_t rpos, last_w;
    unsigned acc;
    long long changed_ms, next_log;
    int injecting;
    unsigned long long writes, injected, underruns, resyncs;
    /* natp's calls on it (car 2026-12-01: no Out_Write at all; the buffer from GetBuffer goes to the car without it):
     * the buffer natp got last is filled at its next call, after natp wrote it and before the library takes it */
    void* pending;
    size_t pending_size;
    unsigned long long buffers, notifications, starts, stops;
    long long natp_ms;   /* natp's last call on it */
    /* natp opens it for the call but writes nothing when the call's sound does not come over Bluetooth (car
     * 2026-12-01: no GetBuffer / Out_Write / Start at all): then the feeder thread plays it with natp's handle */
    int busy, closing, feeding, primed, we_started;
    long long last_feed;
    unsigned long long fed;
};
static pthread_cond_t g_c = PTHREAD_COND_INITIALIZER;
static int g_feeder;
static struct out g_out[8];
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static struct callshm* g_cs;
static long long g_cs_try;

static struct callshm* callshm(void)
{
    if (!g_cs && now_ms() - g_cs_try >= 1000) {
        int fd;
        g_cs_try = now_ms();
        fd = shm_open(CALLSHM_NAME, O_RDONLY, 0);
        if (fd >= 0) {
            void* m = mmap(0, sizeof(struct callshm), PROT_READ, MAP_SHARED, fd, 0);
            close(fd);
            if (m != MAP_FAILED) {
                g_cs = (struct callshm*)m;
                lg("CarPlay call memory %s mapped", CALLSHM_NAME);
            }
        }
    }
    return g_cs && g_cs->magic == CALLSHM_MAGIC && g_cs->frames == CALLSHM_FRAMES ? g_cs : 0;
}

/* with g_m held: a CarPlay telephony stream is open and its sound came within 300 ms (per reader: its last look) */
static int fresh_at(uint32_t* last_w, long long* changed_ms, long long now)
{
    struct callshm* cs = callshm();
    uint32_t w;
    if (!cs)
        return 0;
    w = cs->wpos;
    if (w != *last_w) {
        *last_w = w;
        *changed_ms = now;
    }
    return cs->active && now - *changed_ms <= 300;
}

static int fresh(struct out* o, long long now)
{
    return fresh_at(&o->last_w, &o->changed_ms, now);
}

/* the next sample of the call's ring at another rate: between two samples, linear (car 2026-12-01: taking the nearest
 * one hissed); LEAD_FRAMES behind the newest, caught up when further than MAX_LAG */
static short ring_next(const struct callshm* cs, uint32_t w, uint32_t* rpos, unsigned* acc, unsigned rate,
                       unsigned long long* underruns, unsigned long long* resyncs)
{
    int lag = (int)(w - *rpos);
    short v = 0;
    if (lag > MAX_LAG || lag < 0) {
        *rpos = w - LEAD_FRAMES;
        lag = LEAD_FRAMES;
        ++*resyncs;
    }
    if (lag > 1) {
        const int a0 = cs->ring[*rpos & (CALLSHM_FRAMES - 1)];
        const int a1 = cs->ring[(*rpos + 1) & (CALLSHM_FRAMES - 1)];
        v = (short)(a0 + (int)((long long)(a1 - a0) * *acc / rate));
    } else if (lag > 0)
        v = cs->ring[*rpos & (CALLSHM_FRAMES - 1)];
    else
        ++*underruns;
    *acc += CALLSHM_RATE;
    while (*acc >= rate) {
        *acc -= rate;
        if ((int)(w - *rpos) > 0)
            ++*rpos;
    }
    return v;
}

/* MIC_RAW_FLAG (cp_callshm.h), looked at once a second */
static int mic_raw(long long now)
{
    static long long next;
    static int raw;
    if (now >= next) {
        next = now + 1000;
        raw = access(MIC_RAW_FLAG, F_OK) == 0;
    }
    return raw;
}

static void up_copy(const short* s, unsigned frames, unsigned channels, unsigned rate, long long now);

/* natp: the buffer is natp's (written by it), not the feeder's */
static void inject(struct out* o, void* buf, size_t size, int natp)
{
    struct callshm* cs = callshm();
    const long long now = now_ms();
    short* s = (short*)buf;
    unsigned frames, i, c;
    uint32_t w;
    ++o->writes;
    if (now >= o->next_log) {
        o->next_log = now + 10000;
        lg("%s: %llu buffers handed over (%llu GetBuffer, %llu GetNotification, %llu Start, %llu Stop), %llu frames "
           "injected, %llu underruns, %llu catch-ups", g_target, o->writes, o->buffers, o->notifications, o->starts,
           o->stops, o->injected, o->underruns, o->resyncs);
    }
    if (!cs || o->bps != 2 || !o->channels || !o->rate)
        return;
    w = cs->wpos;
    if (w != o->last_w) {
        o->last_w = w;
        o->changed_ms = now;
    }
    if (!fresh(o, now)) {
        if (o->injecting) {
            o->injecting = 0;
            lg("%s: CarPlay call sound off (%llu frames injected)", g_target, o->injected);
        }
        return;
    }
    if (!o->injecting) {
        o->injecting = 1;
        o->rpos = w - LEAD_FRAMES;
        o->acc = 0;
        lg("%s: CarPlay call sound on (%u Hz, %u channel(s), %u bytes per write)", g_target, o->rate, o->channels,
           (unsigned)size);
    }
    frames = (unsigned)(size / (2u * o->channels));
    if (natp && o->channels >= 2 && !mic_raw(now))   /* natp's uplink (channel 1), copied before anything is written */
        up_copy(s, frames, o->channels, o->rate, now);
    /* The call's sound goes into channel 2 only, the downlink to the amplifier (natp.cfg). Channel 1 is the Bluetooth
     * uplink, to the phone's Bluetooth link: in natp's own buffers it stays as natp wrote it; in the feeder's buffers
     * (natp writes nothing) it is silence. Until 2026-12-03 both channels carried the call's sound. A target with one
     * channel (NBT_A2I_SHIM_TARGET) gets it in that channel. */
    for (i = 0; i < frames; ++i) {
        const short v = ring_next(cs, w, &o->rpos, &o->acc, o->rate, &o->underruns, &o->resyncs);
        if (o->channels < 2) {
            s[i] = v;
            continue;
        }
        if (!natp)
            for (c = 0; c < o->channels; ++c)
                s[i * o->channels + c] = 0;
        s[i * o->channels + 1] = v;
    }
    o->injected += frames;
}

/* ---- natp's microphone capture, copied for nbt_carplay ---- */

static void* g_mic_h;
static unsigned g_mic_ch, g_mic_rate, g_mic_bps;
static unsigned long long g_mic_buffers;
static struct micshm* g_ms;

static struct micshm* micshm(void)
{
    if (!g_ms) {
        int fd = shm_open(MICSHM_NAME, O_RDWR | O_CREAT, 0666);
        if (fd >= 0) {
            if (ftruncate(fd, sizeof(struct micshm)) == 0) {
                void* m = mmap(0, sizeof(struct micshm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                if (m != MAP_FAILED) {
                    g_ms = (struct micshm*)m;
                    g_ms->version = 2;
                    g_ms->magic = MICSHM_MAGIC;
                    lg("microphone memory %s mapped", MICSHM_NAME);
                }
            }
            close(fd);
        }
    }
    return g_ms;
}

/* with g_m held: a buffer natp's capture returned */
static void mic_copy(const void* buf, size_t size)
{
    struct micshm* ms = micshm();
    const short* sm = (const short*)buf;
    const unsigned keep = g_mic_ch < MICSHM_CHANNELS ? g_mic_ch : MICSHM_CHANNELS;
    size_t frames, f;
    uint32_t w;
    unsigned c;
    if (!ms || g_mic_bps != 2 || !g_mic_ch)
        return;
    if (!g_mic_buffers++)
        lg("microphone: natp's first buffer (%u bytes), copied for nbt_carplay", (unsigned)size);
    ms->rate = g_mic_rate;
    ms->channels = keep;
    frames = size / (2u * g_mic_ch);
    w = ms->wpos;
    for (f = 0; f < frames; ++f, sm += g_mic_ch, ++w) {
        int16_t* d = ms->ring + (w & (MICSHM_FRAMES - 1)) * MICSHM_CHANNELS;
        for (c = 0; c < keep; ++c)
            d[c] = sm[c];
    }
    __asm__ __volatile__("" ::: "memory");
    ms->wpos = w;
    ms->stamp_ms = (uint32_t)now_ms();
}

/* with g_m held: natp's uplink (channel 1 of what it writes to input_stereo_4) for nbt_carplay */
static void up_copy(const short* s, unsigned frames, unsigned channels, unsigned rate, long long now)
{
    static long long next_log, sound_ms;
    static int peak, zero_logged;
    static unsigned long long copied;
    struct micshm* ms = micshm();
    uint32_t w;
    unsigned f;
    if (!ms)
        return;
    if (!copied)
        lg("uplink: natp's Bluetooth uplink copied for nbt_carplay (%u Hz)", rate);
    ms->up_rate = rate;
    w = ms->up_wpos;
    for (f = 0; f < frames; ++f, s += channels, ++w) {
        const int v = s[0];
        ms->up_ring[w & (UPSHM_FRAMES - 1)] = (int16_t)v;
        if (v)
            sound_ms = now;
        if (v > peak)
            peak = v;
        else if (-v > peak)
            peak = -v;
    }
    __asm__ __volatile__("" ::: "memory");
    ms->up_wpos = w;
    /* only while it carries something: an uplink of exact zeros (natp muting it without Bluetooth audio, not seen yet)
     * is not taken; nbt_carplay keeps the raw microphones then */
    if (now - sound_ms < 1000) {
        ms->up_stamp_ms = (uint32_t)now;
        zero_logged = 0;
    } else if (!zero_logged) {
        zero_logged = 1;
        lg("uplink: zeros for 1 s, not taken (nbt_carplay keeps the raw microphones)");
    }
    copied += frames;
    if (now >= next_log) {
        next_log = now + 10000;
        lg("uplink: %llu frames copied, peak %d in the last 10 s", copied, peak);
        peak = 0;
    }
}

/* The CarPlay call's sound into the Bluetooth downlink channel of natp's capture (natp.cfg: device channel 4, Rec_1),
 * as the Bluetooth call's would be there: natp's echo canceller takes the far end from it. Only into a buffer that
 * can be written (checked once per open: a pipe's byte read back into it fails with EFAULT, not a fault, if not). */
static struct {
    uint32_t rpos, last_w;
    unsigned acc;
    long long changed_ms;
    int on, writable;   /* writable: -1 not known yet, 0 no, 1 yes */
    unsigned long long frames, underruns, resyncs;
} g_ref = {0, 0, 0, 0, 0, -1, 0, 0, 0};

static int writable(void* p)
{
    int fd[2], ok = 0;
    if (pipe(fd))
        return 0;
    if (write(fd[1], p, 1) == 1 && read(fd[0], p, 1) == 1)
        ok = 1;
    close(fd[0]);
    close(fd[1]);
    return ok;
}

/* with g_m held: a buffer natp's capture returned */
static void ref_put(void* buf, size_t size)
{
    struct callshm* cs = callshm();
    const long long now = now_ms();
    short* sm = (short*)buf;
    size_t frames, f;
    uint32_t w;
    if (!cs || g_mic_bps != 2 || g_mic_ch < 4 || !g_mic_rate || mic_raw(now))
        return;
    if (!fresh_at(&g_ref.last_w, &g_ref.changed_ms, now)) {
        if (g_ref.on) {
            g_ref.on = 0;
            lg("downlink into natp's capture: off (%llu frames, %llu underruns, %llu catch-ups)", g_ref.frames,
               g_ref.underruns, g_ref.resyncs);
        }
        return;
    }
    if (g_ref.writable < 0) {
        g_ref.writable = writable(buf);
        lg("downlink into natp's capture: its buffers %s", g_ref.writable ? "can be written" : "are READ-ONLY: not done");
    }
    if (!g_ref.writable)
        return;
    w = cs->wpos;
    if (!g_ref.on) {
        g_ref.on = 1;
        g_ref.rpos = w - LEAD_FRAMES;
        g_ref.acc = 0;
        g_ref.frames = g_ref.underruns = g_ref.resyncs = 0;
        lg("downlink into natp's capture: on (channel 4, %u Hz)", g_mic_rate);
    }
    frames = size / (2u * g_mic_ch);
    for (f = 0; f < frames; ++f)
        sm[f * g_mic_ch + 3] = ring_next(cs, w, &g_ref.rpos, &g_ref.acc, g_mic_rate, &g_ref.underruns, &g_ref.resyncs);
    g_ref.frames += frames;
}

static struct out* find(void* h)
{
    int i;
    for (i = 0; i < 8; ++i)
        if (h && g_out[i].h == h)
            return &g_out[i];
    return 0;
}

/* with g_m held: the buffer natp got last, now written by it, gets the CarPlay call's sound */
static void flush_pending(struct out* o)
{
    if (o->pending) {
        inject(o, o->pending, o->pending_size, 1);
        o->pending = 0;
    }
}

static void note(const char* what, unsigned long long n)
{
    if (n <= 3)
        lg("%s: %s #%llu", g_target, what, n);
}

int A2I_Client_GetBuffer(void* h, void** b, size_t* n)
{
    struct out* o;
    int r;
    pthread_mutex_lock(&g_m);
    if ((o = find(h))) {
        flush_pending(o);
        note("GetBuffer", ++o->buffers);
        o->natp_ms = now_ms();
    }
    pthread_mutex_unlock(&g_m);
    r = r_buffer ? r_buffer(h, b, n) : -1;
    if (h && h == g_mic_h && !r && b && *b && n && *n) {
        pthread_mutex_lock(&g_m);
        mic_copy(*b, *n);   /* as captured */
        ref_put(*b, *n);
        pthread_mutex_unlock(&g_m);
    }
    if (o && !r && b && *b && n && *n) {
        pthread_mutex_lock(&g_m);
        if (o->h == h) {
            o->pending = *b;
            o->pending_size = *n;
        }
        pthread_mutex_unlock(&g_m);
    }
    return r;
}

int A2I_Client_GetNotification(void* h)
{
    struct out* o;
    pthread_mutex_lock(&g_m);
    if ((o = find(h))) {
        flush_pending(o);
        note("GetNotification", ++o->notifications);
        o->natp_ms = now_ms();
    }
    pthread_mutex_unlock(&g_m);
    return r_notification ? r_notification(h) : -1;
}

int A2I_Client_Start(void* h)
{
    struct out* o;
    pthread_mutex_lock(&g_m);
    if ((o = find(h))) {
        flush_pending(o);
        note("Start", ++o->starts);
        o->natp_ms = now_ms();
    }
    pthread_mutex_unlock(&g_m);
    return r_start ? r_start(h) : -1;
}

int A2I_Client_Stop(void* h)
{
    struct out* o;
    pthread_mutex_lock(&g_m);
    if ((o = find(h))) {
        o->pending = 0;
        note("Stop", ++o->stops);
        o->natp_ms = now_ms();
    }
    pthread_mutex_unlock(&g_m);
    return r_stop ? r_stop(h) : -1;
}

/* One step of the feeder for o (called with g_m held, returns with it held): while the CarPlay call's sound is fresh
 * and natp has not touched the handle for 500 ms, buffers of that sound go to the input with natp's handle, as
 * nbt_a2i_beep does it (GetBuffer, fill, Out_Write; Start after the second for this cookie). Returns 1 if it wrote. */
static int feed(struct out* o)
{
    const long long now = now_ms();
    void* h = o->h;
    void* b = 0;
    size_t n = 0;
    int r, wrote = 0;
    const int want = !o->closing && fresh(o, now) && now - o->natp_ms > 500;
    if (!want) {
        if (o->feeding) {
            o->feeding = 0;
            lg("%s: feeding off (%llu buffers fed)", g_target, o->fed);
            if (o->we_started && r_stop && !o->closing) {
                o->busy = 1;
                pthread_mutex_unlock(&g_m);
                r = r_stop(h);
                pthread_mutex_lock(&g_m);
                o->busy = 0;
                pthread_cond_broadcast(&g_c);
                lg("%s: Stop -> %d", g_target, r);
            }
            o->we_started = 0;
        }
        return 0;
    }
    if (!o->feeding) {
        o->feeding = 1;
        o->primed = 0;
        lg("%s: natp writes nothing: feeding the CarPlay call's sound with its handle", g_target);
    }
    o->busy = 1;
    pthread_mutex_unlock(&g_m);
    if (o->primed >= 2 && r_notification(h) != 0) {
        pthread_mutex_lock(&g_m);
    } else {
        r = r_buffer(h, &b, &n);
        pthread_mutex_lock(&g_m);
        if (!r && b && n) {
            inject(o, b, n, 0);
            pthread_mutex_unlock(&g_m);
            r = r_write(h, b, n, 0);
            pthread_mutex_lock(&g_m);
            if (r) {
                lg("%s: Out_Write -> %d", g_target, r);
            } else {
                wrote = 1;
                ++o->fed;
                if (++o->primed == 2 && !o->we_started) {
                    pthread_mutex_unlock(&g_m);
                    r = r_start(h);
                    pthread_mutex_lock(&g_m);
                    o->we_started = 1;
                    lg("%s: Start -> %d", g_target, r);
                }
            }
        } else if (r && r != 0x14 && o->fed < 3) {
            lg("%s: GetBuffer -> %d", g_target, r);
        }
    }
    o->busy = 0;
    pthread_cond_broadcast(&g_c);
    return wrote;
}

static void* feeder(void* arg)
{
    (void)arg;
    for (;;) {
        int i, wrote = 0;
        pthread_mutex_lock(&g_m);
        for (i = 0; i < 8; ++i)
            if (g_out[i].h && r_buffer && r_write && r_notification && r_start)
                wrote |= feed(&g_out[i]);
        pthread_mutex_unlock(&g_m);
        if (!wrote)
            usleep(1000);
    }
    return 0;
}

int A2I_Client_Open(void** h, const struct a2i_config* c)
{
    int r;
    if (!r_open)
        return -1;
    r = r_open(h, c);
    if (!c)
        return r;
    lg("open %s: direction %u, %u Hz, %u channel(s), %u bytes per sample, %u x %u bytes, cookie 0x%08x -> %d (%p)",
       c->endpoint ? c->endpoint : "(none)", c->direction, c->rate, c->channels, c->bytes_per_sample, c->buffers,
       c->buffer_bytes, c->cookie, r, h ? *h : 0);
    if (!r && h && *h && c->endpoint && c->direction == 1 && strstr(c->endpoint, "output_multich_0")) {
        pthread_mutex_lock(&g_m);
        g_mic_h = *h;
        g_mic_ch = c->channels;
        g_mic_rate = c->rate;
        g_mic_bps = c->bytes_per_sample;
        g_mic_buffers = 0;
        g_ref.writable = -1;
        g_ref.on = 0;
        pthread_mutex_unlock(&g_m);
    }
    if (!r && h && *h && c->endpoint && strstr(c->endpoint, g_target)) {
        int i;
        pthread_mutex_lock(&g_m);
        for (i = 0; i < 8; ++i)
            if (!g_out[i].h) {
                memset(&g_out[i], 0, sizeof(g_out[i]));
                g_out[i].h = *h;
                g_out[i].rate = c->rate;
                g_out[i].channels = c->channels;
                g_out[i].bps = c->bytes_per_sample;
                g_out[i].natp_ms = now_ms();
                break;
            }
        if (!g_feeder) {
            pthread_t t;
            g_feeder = !pthread_create(&t, 0, feeder, 0);
            if (g_feeder)
                pthread_detach(t);
            lg("feeder thread %s", g_feeder ? "started" : "NOT started");
        }
        pthread_mutex_unlock(&g_m);
    }
    return r;
}

int A2I_Client_Close(void** h)
{
    if (h && *h) {
        int i;
        pthread_mutex_lock(&g_m);
        if (*h == g_mic_h) {
            lg("microphone: natp closed it after %llu buffers", g_mic_buffers);
            g_mic_h = 0;
        }
        for (i = 0; i < 8; ++i)
            if (g_out[i].h == *h) {
                g_out[i].closing = 1;
                while (g_out[i].busy)   /* the feeder is inside a call with this handle */
                    pthread_cond_wait(&g_c, &g_m);
                lg("close %s: %llu buffers handed over, %llu frames injected, %llu fed by us", g_target,
                   g_out[i].writes, g_out[i].injected, g_out[i].fed);
                g_out[i].pending = 0;
                g_out[i].h = 0;
                g_out[i].closing = 0;
            }
        pthread_mutex_unlock(&g_m);
    }
    return r_close ? r_close(h) : -1;
}

int A2I_Client_Out_Write(void* h, const void* b, size_t n, uint32_t flags)
{
    struct out* o;
    if (h && b && n) {
        pthread_mutex_lock(&g_m);
        if ((o = find(h))) {
            o->natp_ms = now_ms();
            if (o->pending == b)
                o->pending = 0;
            inject(o, (void*)b, n, 1);
        }
        pthread_mutex_unlock(&g_m);
    }
    return r_write ? r_write(h, b, n, flags) : -1;
}

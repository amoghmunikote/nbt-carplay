/* hq_resample.h: sample-rate conversion for music and prompts (2026-12-13), shared by nbt_carplay (cp_audio.c) and
 * oneplus_native (aa_media_out.cpp). SPDX-License-Identifier: GPL-3.0-only
 *
 * Until now both converted with a straight line between two samples. That costs the highs (-2.9 dB at 15 kHz, -5.3 dB
 * at 20 kHz from 48 kHz) and folds mirror images back into the music: a 10 kHz tone from 48 kHz to 44.1 kHz came out
 * with a second tone at 6.1 kHz only 24 dB below it (test_hq_resample_host.c measures both).
 *
 * This is an exact rational polyphase converter: for in -> out, g = gcd(in, out), the signal is taken up by L = out / g
 * and down by M = in / g through one windowed-sinc low-pass (Kaiser window), L phases of `taps` coefficients,
 * each phase normalised to a DC gain of exactly 1. The low-pass is centred on half the lower rate, flat to 20 kHz at
 * 44.1 kHz (45.35 % of the lower rate) and down 100 dB from (lower rate - 20 kHz) on: what it lets through between
 * those folds only above 20 kHz. Linear phase, delay taps / 2 input frames (under 1 ms). The taps: Kaiser's estimate
 * for 100 dB, rounded up to a multiple of 4 (4 at a time for SSE); the window is then set for what that many taps
 * give (HQRS_ATTEN_DB or more: the taps paid for make the filter better, the ripple in the pass band smaller).
 *   48000 -> 44100: L 147, M 160, 76 taps, 101 dB; 44100 -> 48000: L 160, M 147, 72 taps, 104 dB;
 *   16000 -> 48000: L 3, M 1, 72 taps, 104 dB.
 * Cost: 2 x taps multiply-adds per output frame (about 6.7 million a second for 48 -> 44.1 kHz stereo). Where the CPU
 * and QNX have SSE (the NBT's Atom: the syspage says so, and BMW's HmiMain3D itself uses SSE registers) the sums run 4
 * at a time in SSE (hqrs_dot_sse, the only SSE code in the program); otherwise on the x87 unit as everything else.
 *
 * The coefficient tables are made once per rate pair and kept for the life of the program (at most HQRS_TABLES pairs;
 * 44 KB for 48 -> 44.1 kHz). A converter holds only its history. Equal rates are not this file's business: the callers
 * hand those frames on unchanged. hqrs_init returns -1 (no table: memory, a ratio needing more than HQRS_MAX_TAPS
 * taps, or the package file audio-linear, HQRS_OFF_FILE, read by the callers at start); the callers then keep their old
 * straight-line step. Digital silence costs nothing (no sums while the window is all zeros). */
#ifndef HQ_RESAMPLE_H
#define HQ_RESAMPLE_H

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#if defined(__QNXNTO__)
#include <sys/syspage.h>
#endif

#if !defined(HQRS_NO_SIMD) && defined(__GNUC__) && (defined(__i386__) || defined(__x86_64__))
#define HQRS_SSE 1
#endif

#define HQRS_MAX_TAPS 96   /* a multiple of 4 */
#define HQRS_TABLES 16
#define HQRS_ATTEN_DB 100.0
#define HQRS_PASS (20000.0 / 44100.0)   /* the pass band's end, of the lower rate */
#define HQRS_PI 3.14159265358979323846
#define HQRS_OFF_FILE "/var/opt/hmi/data/rw/NbtAppleCarplayRT/audio-linear"   /* the straight line as before */
#if defined(__GNUC__)
#define HQRS_FN static __attribute__((unused))   /* a program may use only some of these */
#else
#define HQRS_FN static
#endif

static int g_hqrs_off;   /* set by the program at start: no tables, so every converter falls back */
static int g_hqrs_simd = -1;   /* the sums in SSE: 1 yes, 0 no (x87), -1 not asked yet (hqrs_simd) */

struct hqrs_table {
    unsigned in_rate, out_rate, L, M, taps;
    float* coef;   /* L phases x taps, each in the order of the history (oldest first); 16-byte aligned */
};

/* The history: frames as left / right pairs, in a ring of taps frames written twice (at w and w + taps), so the last
 * taps frames are always in one row. A second ring holds the same one frame later, so that row starts on 16 bytes in
 * one of the two whatever w is (SSE loads 4 floats, 2 frames, from 16-byte addresses only). */
#define HQRS_RING (4 * HQRS_MAX_TAPS)              /* floats in one ring: 2 x taps frames x 2 channels */
#define HQRS_HIST (2 * HQRS_RING + 4 + 4)          /* the second ring needs one frame more; 4 to align */
struct hqrs {
    const struct hqrs_table* t;   /* 0: not set up */
    unsigned w;                   /* the history's next write position, 0 .. taps-1 */
    unsigned pos;                 /* the next output's place after the newest input, in 1/L of an input frame */
    unsigned fed;                 /* 1 once an input is in: output k is then always at input time k M / L */
    unsigned zeros;               /* the newest inputs that were silent (both channels 0), up to taps */
    float hb[HQRS_HIST];          /* the two rings, from the first 16-byte address in it (hqrs_hist) */
};

HQRS_FN float* hqrs_hist(struct hqrs* r)
{
    return (float*)(((size_t)r->hb + 15) & ~(size_t)15);
}

/* whether the sums may use SSE: the CPU has it and the OS saves its registers (QNX enables that with FXSR) */
HQRS_FN int hqrs_simd(void)
{
    if (g_hqrs_simd < 0) {
#if !defined(HQRS_SSE)
        g_hqrs_simd = 0;
#elif defined(__QNXNTO__)
        const unsigned f = SYSPAGE_ENTRY(cpuinfo)->flags;
        g_hqrs_simd = (f & X86_CPU_SIMD) && (f & X86_CPU_FXSR) ? 1 : 0;
#elif defined(__x86_64__)
        g_hqrs_simd = 1;   /* always there on x86-64 */
#else
        g_hqrs_simd = 0;
#endif
    }
    return g_hqrs_simd;
}

HQRS_FN unsigned hqrs_gcd(unsigned a, unsigned b)
{
    while (b) {
        const unsigned t = a % b;
        a = b;
        b = t;
    }
    return a;
}

HQRS_FN double hqrs_i0(double x)   /* modified Bessel function of the first kind, order 0 */
{
    double sum = 1.0, term = 1.0, k;
    for (k = 1.0; k < 60.0; k += 1.0) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < sum * 1e-17)
            break;
    }
    return sum;
}

/* the number of taps per phase for in -> out at HQRS_ATTEN_DB (Kaiser's estimate), 0 if more than HQRS_MAX_TAPS */
HQRS_FN unsigned hqrs_taps(unsigned in_rate, unsigned out_rate)
{
    const double lower = in_rate < out_rate ? in_rate : out_rate;
    const double width = lower * (1.0 - 2.0 * HQRS_PASS);   /* the transition band, Hz */
    const double n = (HQRS_ATTEN_DB - 7.95) / (2.285 * 2.0 * HQRS_PI) * in_rate / width;
    unsigned taps = (unsigned)ceil(n);
    taps = (taps + 3u) & ~3u;
    return taps <= HQRS_MAX_TAPS ? taps : 0;
}

/* the attenuation `taps` give over the transition band (Kaiser's estimate the other way round): HQRS_ATTEN_DB or more */
HQRS_FN double hqrs_atten(unsigned in_rate, unsigned out_rate, unsigned taps)
{
    const double lower = in_rate < out_rate ? in_rate : out_rate;
    const double width = lower * (1.0 - 2.0 * HQRS_PASS);
    const double a = 7.95 + 2.285 * 2.0 * HQRS_PI * width / in_rate * taps;
    return a > HQRS_ATTEN_DB ? a : HQRS_ATTEN_DB;
}

HQRS_FN int hqrs_make(struct hqrs_table* t, unsigned in_rate, unsigned out_rate)
{
    const unsigned g = hqrs_gcd(in_rate, out_rate);
    const unsigned L = out_rate / g, M = in_rate / g, taps = hqrs_taps(in_rate, out_rate);
    const double lower = in_rate < out_rate ? in_rate : out_rate;
    const double fc = lower / 2.0 / ((double)L * in_rate);   /* cut-off, of the up-sampled rate */
    const double beta = 0.1102 * (hqrs_atten(in_rate, out_rate, taps) - 8.7);
    const double n = (double)L * taps, centre = (n - 1.0) / 2.0, i0b = hqrs_i0(beta);
    unsigned p, k;
    float* c;
    if (!taps || !L || !M || L > 4096)
        return -1;
    c = (float*)malloc(sizeof(float) * (L * taps + 4));   /* kept for the program's life: never freed */
    if (!c)
        return -1;
    c = (float*)(((size_t)c + 15) & ~(size_t)15);
    for (p = 0; p < L; ++p) {
        double row[HQRS_MAX_TAPS], sum = 0.0;
        for (k = 0; k < taps; ++k) {   /* h[p + k L] multiplies the input k frames before the newest */
            const double j = p + (double)k * L, x = j - centre, r = x / (n / 2.0);
            const double sinc = x == 0.0 ? 1.0 : sin(2.0 * HQRS_PI * fc * x) / (2.0 * HQRS_PI * fc * x);
            const double win = r * r < 1.0 ? hqrs_i0(beta * sqrt(1.0 - r * r)) / i0b : 0.0;
            row[k] = sinc * win;
            sum += row[k];
        }
        for (k = 0; k < taps; ++k)   /* oldest first; every phase passes DC exactly */
            c[p * taps + (taps - 1 - k)] = (float)(row[k] / sum);
    }
    t->in_rate = in_rate;
    t->out_rate = out_rate;
    t->L = L;
    t->M = M;
    t->taps = taps;
    t->coef = c;
    return 0;
}

/* the table for in -> out, made on first use; 0 if it cannot be made */
HQRS_FN const struct hqrs_table* hqrs_table(unsigned in_rate, unsigned out_rate)
{
    static struct hqrs_table tables[HQRS_TABLES];
    static unsigned count;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    const struct hqrs_table* found = 0;
    unsigned i;
    if (!in_rate || !out_rate || in_rate == out_rate || g_hqrs_off)
        return 0;
    pthread_mutex_lock(&lock);
    (void)hqrs_simd();   /* asked before the first table, so before any sums */
    for (i = 0; i < count && !found; ++i)
        if (tables[i].in_rate == in_rate && tables[i].out_rate == out_rate)
            found = &tables[i];
    if (!found && count < HQRS_TABLES && !hqrs_make(&tables[count], in_rate, out_rate))
        found = &tables[count++];
    pthread_mutex_unlock(&lock);
    return found;
}

HQRS_FN void hqrs_reset(struct hqrs* r)
{
    memset(r->hb, 0, sizeof(r->hb));
    r->w = 0;
    r->pos = 0;
    r->fed = 0;
    r->zeros = HQRS_MAX_TAPS;   /* the history is silence */
}

/* 0 when ready for in -> out (also when it already was: the history stays); -1: no table, use another way */
HQRS_FN int hqrs_init(struct hqrs* r, unsigned in_rate, unsigned out_rate)
{
    if (r->t && r->t->in_rate == in_rate && r->t->out_rate == out_rate)
        return 0;
    r->t = hqrs_table(in_rate, out_rate);
    hqrs_reset(r);
    return r->t ? 0 : -1;
}

HQRS_FN void hqrs_in(struct hqrs* r, float l, float rr)
{
    const unsigned taps = r->t->taps;
    float* const a = hqrs_hist(r) + 2 * r->w;   /* the frame at w and w + taps, and one later in the second ring */
    float* const b = a + HQRS_RING + 2;
    a[0] = a[2 * taps] = b[0] = b[2 * taps] = l;
    a[1] = a[2 * taps + 1] = b[1] = b[2 * taps + 1] = rr;
    if (++r->w == taps)
        r->w = 0;
    r->fed = 1;
    if (l != 0.0f || rr != 0.0f)
        r->zeros = 0;
    else if (r->zeros < taps)
        ++r->zeros;
}

HQRS_FN int hqrs_round(float v)   /* to 16 bits, half away from zero, clamped */
{
    if (v >= 32766.5f)
        return 32767;
    if (v <= -32767.5f)
        return -32768;
    return (int)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

#if defined(HQRS_SSE)
#if defined(__i386__)
#define HQRS_ALIGN_STACK force_align_arg_pointer,
#else
#define HQRS_ALIGN_STACK
#endif
typedef float hqrs_v4 __attribute__((vector_size(16)));

/* x: taps frames (left / right pairs) from a 16-byte address, c: taps coefficients from one; taps a multiple of 4.
 * 4 frames a turn: the coefficients c0 c1 c2 c3 as c0 c0 c1 c1 and c2 c2 c3 c3 against frames 0-1 and 2-3, in two
 * sums. f: the two outputs; o (if not 0): the same rounded to 16 bits exactly as hqrs_round, here in SSE too, because
 * gcc's float to int on the x87 unit switches its control word twice per value (fldcw), slow on the Atom. Its own
 * function: only this has SSE code (gcc's target attribute, SSE math in it as well; it aligns its stack, as QNX's
 * 4-byte stack might not be). */
__attribute__((target("sse,fpmath=sse"), HQRS_ALIGN_STACK noinline, unused))
static void hqrs_dot_sse(const float* x, const float* c, unsigned taps, float* f, int* o)
{
    hqrs_v4 s0 = {0.0f, 0.0f, 0.0f, 0.0f}, s1 = s0;
    union {
        hqrs_v4 v;
        float f[4];
    } u;
    unsigned k;
    for (k = 0; k < taps; k += 4) {
        const hqrs_v4 cv = *(const hqrs_v4*)(c + k);
        s0 += *(const hqrs_v4*)(x + 2 * k) * __builtin_ia32_unpcklps(cv, cv);
        s1 += *(const hqrs_v4*)(x + 2 * k + 4) * __builtin_ia32_unpckhps(cv, cv);
    }
    u.v = s0 + s1;
    f[0] = u.f[0] + u.f[2];
    f[1] = u.f[1] + u.f[3];
    if (o)
        for (k = 0; k < 2; ++k) {
            const float v = f[k];
            int i;
            if (v >= 32766.5f)
                i = 32767;
            else if (v <= -32767.5f)
                i = -32768;
            else {   /* half away from zero, exactly: the part after the point is exact below 2^23 */
                float d;
                i = (int)v;
                d = v - (float)i;
                i += (d >= 0.5f) - (d <= -0.5f);
            }
            o[k] = i;
        }
}
#endif

/* the output at `phase` (0 .. L-1) between the newest input and the next one, unrounded. Silence in the whole window:
 * 0 without the sums (exactly what they give). On the x87 unit two sums per channel, so the NBT's Atom (in order) does
 * not wait for each addition before the next. */
HQRS_FN void hqrs_calc(struct hqrs* r, unsigned phase, float* l, float* rr)
{
    const unsigned taps = r->t->taps;
    const float* c = r->t->coef + (size_t)phase * taps;
    const float* x = hqrs_hist(r) + (r->w & 1u ? HQRS_RING + 2 * (r->w + 1) : 2 * r->w);   /* on 16 bytes */
    float l0 = 0.0f, l1 = 0.0f, r0 = 0.0f, r1 = 0.0f;
    unsigned k;
    if (r->zeros >= taps) {
        *l = *rr = 0.0f;
        return;
    }
#if defined(HQRS_SSE)
    if (g_hqrs_simd > 0) {
        float f[2];
        hqrs_dot_sse(x, c, taps, f, 0);
        *l = f[0];
        *rr = f[1];
        return;
    }
#endif
    for (k = 0; k < taps; k += 2) {
        l0 += x[2 * k] * c[k];
        r0 += x[2 * k + 1] * c[k];
        l1 += x[2 * k + 2] * c[k + 1];
        r1 += x[2 * k + 3] * c[k + 1];
    }
    *l = l0 + l1;
    *rr = r0 + r1;
}

/* the output at `phase`, rounded to 16 bits (hqrs_calc, then hqrs_round; with SSE both in hqrs_dot_sse) */
HQRS_FN void hqrs_out(struct hqrs* r, unsigned phase, int* l, int* rr)
{
    float a, b;
#if defined(HQRS_SSE)
    if (g_hqrs_simd > 0 && r->zeros < r->t->taps) {
        const unsigned taps = r->t->taps;
        const float* x = hqrs_hist(r) + (r->w & 1u ? HQRS_RING + 2 * (r->w + 1) : 2 * r->w);
        float f[2];
        int o[2];
        hqrs_dot_sse(x, r->t->coef + (size_t)phase * taps, taps, f, o);
        *l = o[0];
        *rr = o[1];
        return;
    }
#endif
    hqrs_calc(r, phase, &a, &b);
    *l = hqrs_round(a);
    *rr = hqrs_round(b);
}

/* push: one input frame in, every output frame it completes to emit() (rounded to 16 bits) */
HQRS_FN void hqrs_push(struct hqrs* r, int l, int rr, void (*emit)(void*, int, int), void* user)
{
    const unsigned L = r->t->L, M = r->t->M;
    hqrs_in(r, (float)l, (float)rr);
    while (r->pos < L) {
        int ol, orr;
        hqrs_out(r, r->pos, &ol, &orr);
        emit(user, ol, orr);
        r->pos += M;
    }
    r->pos -= L;
}

/* pull: one output frame, taking from next() every input frame it needs; the same frames as push gives for the
 * same input */
HQRS_FN void hqrs_pull(struct hqrs* r, void (*next)(void*, int*, int*), void* user, int* l, int* rr)
{
    const unsigned L = r->t->L, M = r->t->M;
    while (r->pos >= L || !r->fed) {
        int a, b;
        next(user, &a, &b);
        if (r->fed)
            r->pos -= L;
        hqrs_in(r, (float)a, (float)b);
    }
    hqrs_out(r, r->pos, l, rr);
    r->pos += M;
}

#endif

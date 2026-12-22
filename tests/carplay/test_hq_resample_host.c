/* Host test: hq_resample.h, the sample-rate converter of nbt_carplay, measured the way an audio
 * analyser measures a converter. SPDX-License-Identifier: GPL-3.0-only
 *
 *   gcc -std=gnu99 -O2 -Wall -Wextra -Isrc/carplay tests/carplay/test_hq_resample_host.c -lpthread -lm -o test_hq
 *   ./test_hq        (exit 0 = every check passed; the figures are printed)
 *
 * For every rate pair the two programs use:
 *   the filter: frequency response from its coefficients (FFT): pass band flatness to 20 kHz (at 44.1 kHz; the same
 *     share of a lower rate), stop band, symmetry (linear phase), delay;
 *   tones through the converter, without rounding (float in, float out): level, and the rest (everything that is
 *     not the tone: THD + N, images, aliases) against the ideal sine at the ideal time, so a wrong delay or phase
 *     counts as rest; twin tones (CCIF 19 + 20 kHz, SMPTE 60 Hz + 7 kHz 4:1) for intermodulation;
 *   the 16-bit path (push / pull): digital silence stays digital silence, DC exact, channels independent and equal,
 *     push and pull the same frames in any chunks, frame counts exact over a minute (no drift), full scale clamped
 *     (never wrapped), a full-scale tone and noise against the float result;
 *   the straight line used until now, for comparison (the figures in hq_resample.h's comment);
 *   the cost (host CPU time per second of sound).
 * All of it twice where the host has SSE: with the SSE sums (the NBT's Atom) and with the x87 / scalar sums (a unit
 * without SSE); then the two against each other, and the converter at every alignment in memory (SSE loads fault on
 * a wrong one).
 */
#include "hq_resample.h"

#include <stdio.h>
#include <time.h>

static int g_failed, g_checks;

static void check(int ok, const char* what)
{
    ++g_checks;
    if (!ok)
        ++g_failed;
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
}

struct pair {
    unsigned in, out;
    const char* use;
};
static const struct pair k_pairs[] = {
    {48000, 44100, "CarPlay music / CarPlay 48 kHz into the 44.1 kHz mix"},
    {44100, 48000, "CarPlay mix to the prompt output; 44.1 kHz into a 48 kHz mix"},
    {32000, 44100, "CarPlay Siri 32 kHz"},
    {24000, 44100, "CarPlay Siri / Opus 24 kHz"},
    {16000, 44100, "CarPlay Opus 16 kHz"},
    {8000, 44100, "CarPlay 8 kHz"},
    {32000, 48000, "the same into a 48 kHz mix"},
    {24000, 48000, "the same into a 48 kHz mix"},
    {16000, 48000, "CarPlay guidance / system 16 kHz"},
    {8000, 48000, "the same into a 48 kHz mix"},
};
#define NPAIRS (sizeof(k_pairs) / sizeof(k_pairs[0]))

static double lower_of(const struct pair* p)
{
    return p->in < p->out ? p->in : p->out;
}

/* ---- the filter's own response ---- */

static void fft(double* re, double* im, unsigned n)   /* in place, n a power of 2 */
{
    unsigned i, j, len;
    for (i = 1, j = 0; i < n; ++i) {
        unsigned bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (len = 2; len <= n; len <<= 1) {
        const double a = -2.0 * HQRS_PI / len, wr = cos(a), wi = sin(a);
        for (i = 0; i < n; i += len) {
            double cr = 1.0, ci = 0.0;
            for (j = 0; j < len / 2; ++j) {
                const unsigned u = i + j, v = i + j + len / 2;
                const double xr = re[v] * cr - im[v] * ci, xi = re[v] * ci + im[v] * cr, t = cr * wr - ci * wi;
                re[v] = re[u] - xr;
                im[v] = im[u] - xi;
                re[u] += xr;
                im[u] += xi;
                ci = cr * wi + ci * wr;
                cr = t;
            }
        }
    }
}

/* the prototype low-pass (L x taps, in the up-sampled time) back from the table's phases */
static double* prototype(const struct hqrs_table* t, unsigned* n)
{
    const unsigned L = t->L, taps = t->taps;
    double* h = (double*)malloc(sizeof(double) * L * taps);
    unsigned p, k;
    for (p = 0; p < L; ++p)
        for (k = 0; k < taps; ++k)
            h[p + k * L] = t->coef[p * taps + (taps - 1 - k)];
    *n = L * taps;
    return h;
}

static void filter_checks(const struct pair* pr, const struct hqrs_table* t)
{
    const double lower = lower_of(pr), fs = (double)t->L * pr->in;   /* up-sampled rate */
    const double fpass = lower * HQRS_PASS, fstop = lower - fpass;
    unsigned n, size = 1, i;
    double* h = prototype(t, &n);
    double *re, *im, ripple = 0.0, stop = -400.0, f3 = 0.0, sym = 0.0, peak = 0.0;
    char what[200];
    while (size < 16 * n)
        size <<= 1;
    re = (double*)calloc(size, sizeof(double));
    im = (double*)calloc(size, sizeof(double));
    for (i = 0; i < n; ++i) {
        re[i] = h[i];
        if (fabs(h[i]) > peak)
            peak = fabs(h[i]);
    }
    for (i = 0; i < n / 2; ++i)
        if (fabs(h[i] - h[n - 1 - i]) > sym)
            sym = fabs(h[i] - h[n - 1 - i]);
    fft(re, im, size);
    for (i = 0; i <= size / 2; ++i) {
        const double f = fs * i / size;
        const double db = 20.0 * log10(sqrt(re[i] * re[i] + im[i] * im[i]) / t->L + 1e-300);
        if (f <= fpass && fabs(db) > ripple)
            ripple = fabs(db);
        if (f >= fstop && db > stop)
            stop = db;
        if (!f3 && db < -3.0)
            f3 = f;
    }
    printf("      filter: %u taps x %u phases (L %u, M %u), delay %.3f ms; pass band to %.0f Hz +-%.5f dB; "
           "stop band from %.0f Hz %.1f dB; -3 dB at %.0f Hz; symmetry %.1e\n", t->taps, t->L, t->L, t->M,
           (n - 1.0) / 2.0 / fs * 1000.0, fpass, ripple, fstop, stop, f3, sym / peak);
    snprintf(what, sizeof(what), "%u -> %u: pass band 0 .. %.0f Hz flat within +-0.001 dB (%.5f)", pr->in, pr->out,
             fpass, ripple);
    check(ripple < 0.001, what);
    snprintf(what, sizeof(what), "%u -> %u: stop band from %.0f Hz at least 98 dB down (%.1f dB)", pr->in, pr->out,
             fstop, stop);
    check(stop < -98.0, what);
    snprintf(what, sizeof(what), "%u -> %u: symmetric impulse response, so linear phase (%.1e)", pr->in, pr->out,
             sym / peak);
    check(sym / peak < 1e-6, what);
    /* half the filter: 35 to 38 frames of the input rate, under 1 ms for music, a few ms for 8 / 16 kHz speech */
    snprintf(what, sizeof(what), "%u -> %u: delay half the filter, %.1f input frames (%.3f ms%s)", pr->in, pr->out,
             (n - 1.0) / 2.0 / t->L, (n - 1.0) / 2.0 / fs * 1e3, lower >= 44100 ? ", under 1 ms" : "");
    check((n - 1.0) / 2.0 / t->L < 38.5 && (lower < 44100 || (n - 1.0) / 2.0 / fs < 0.001), what);
    free(re);
    free(im);
    free(h);
}

/* ---- sines through the converter, without rounding ---- */

/* x (float) through r; returns the outputs made, up to max kept */
static unsigned run_float(struct hqrs* r, const float* xl, const float* xr, unsigned n, float* yl, float* yr,
                          unsigned max)
{
    unsigned i, k = 0;
    for (i = 0; i < n; ++i) {
        hqrs_in(r, xl[i], xr[i]);
        while (r->pos < r->t->L) {
            float a, b;
            hqrs_calc(r, r->pos, &a, &b);
            if (k < max) {
                yl[k] = a;
                yr[k] = b;
            }
            ++k;
            r->pos += r->t->M;
        }
        r->pos -= r->t->L;
    }
    return k;
}

/* least squares: y (n values, from `from`) against the sines and cosines of `nt` tones (rad per output frame, phase
 * origin at output frame 0 shifted by `t0` output frames) plus DC. Gives each tone's amplitude and phase and the rest's
 * power. Small normal equations, solved by Gauss. */
#define MAXT 2
static double fit(const float* y, unsigned from, unsigned n, const double* w, unsigned nt, double t0, double* amp,
                  double* phase)
{
    double a[2 * MAXT + 1][2 * MAXT + 2], c[2 * MAXT + 1], e = 0.0;
    const unsigned m = 2 * nt + 1;
    unsigned i, j, k, q;
    memset(a, 0, sizeof(a));
    for (k = from; k < from + n; ++k) {
        double b[2 * MAXT + 1];
        for (q = 0; q < nt; ++q) {
            b[2 * q] = sin(w[q] * (k - t0));
            b[2 * q + 1] = cos(w[q] * (k - t0));
        }
        b[2 * nt] = 1.0;
        for (i = 0; i < m; ++i) {
            for (j = 0; j < m; ++j)
                a[i][j] += b[i] * b[j];
            a[i][m] += b[i] * y[k];
        }
    }
    for (i = 0; i < m; ++i) {   /* Gauss-Jordan, the matrix is positive definite */
        for (j = 0; j < m; ++j)
            if (j != i) {
                const double f = a[j][i] / a[i][i];
                for (q = i; q <= m; ++q)
                    a[j][q] -= f * a[i][q];
            }
    }
    for (i = 0; i < m; ++i)
        c[i] = a[i][m] / a[i][i];
    for (k = from; k < from + n; ++k) {
        double v = y[k] - c[2 * nt];
        for (q = 0; q < nt; ++q)
            v -= c[2 * q] * sin(w[q] * (k - t0)) + c[2 * q + 1] * cos(w[q] * (k - t0));
        e += v * v;
    }
    for (q = 0; q < nt; ++q) {
        amp[q] = sqrt(c[2 * q] * c[2 * q] + c[2 * q + 1] * c[2 * q + 1]);
        phase[q] = atan2(c[2 * q + 1], c[2 * q]);
    }
    return e / n;
}

#define SECONDS 2u
#define NX (48000 * 3 + 4096)
static float g_xl[NX], g_xr[NX], g_yl[NX + 16384], g_yr[NX + 16384];
#define NY (sizeof(g_yl) / sizeof(g_yl[0]))

/* tones (Hz, amplitude) at `in` through in -> out; the output against the ideal one: level (dB) of the first tone,
 * its phase error (degrees), the rest against all of the tones' power (dB), the delay taken as the filter's */
static void tones(const struct pair* pr, const double* hz, const double* amp, unsigned nt, double* level, double* phase,
                  double* rest)
{
    struct hqrs r;
    const unsigned n = pr->in * SECONDS + 2048;
    unsigned i, made, skip, q;
    double w[MAXT], a[MAXT], ph[MAXT], power = 0.0, e, delay;
    memset(&r, 0, sizeof(r));
    if (hqrs_init(&r, pr->in, pr->out))
        return;
    for (i = 0; i < n; ++i) {
        double v = 0.0;
        for (q = 0; q < nt; ++q)
            v += amp[q] * sin(2.0 * HQRS_PI * hz[q] * i / pr->in);
        g_xl[i] = g_xr[i] = (float)v;
    }
    made = run_float(&r, g_xl, g_xr, n, g_yl, g_yr, NY);
    if (made > NY)
        made = NY;
    /* output k is the input at k M / L - delay (input frames): the ideal tone's phase origin in output frames */
    delay = ((double)r.t->L * r.t->taps - 1.0) / 2.0 / r.t->L;
    skip = 2 * r.t->taps * pr->out / pr->in + 16;
    for (q = 0; q < nt; ++q) {
        w[q] = 2.0 * HQRS_PI * hz[q] / pr->out;
        power += amp[q] * amp[q] / 2.0;
    }
    e = fit(g_yl, skip, made - skip - 8, w, nt, delay * pr->out / pr->in, a, ph);
    *level = 20.0 * log10(a[0] / amp[0]);
    *phase = ph[0] * 180.0 / HQRS_PI;
    *rest = 10.0 * log10(e / power + 1e-30);
    if (nt == 1) {   /* the same against the ideal sine itself (level 1, phase 0 at the filter's delay) */
        double d = 0.0;
        for (i = skip; i < made - 8; ++i) {
            const double v = g_yl[i] - amp[0] * sin(w[0] * (i - delay * pr->out / pr->in));
            d += v * v;
        }
        d /= made - 8 - skip;
        if (10.0 * log10(d / power + 1e-30) > *rest)
            *rest = 10.0 * log10(d / power + 1e-30);
    }
}

static void tone_checks(const struct pair* pr)
{
    static const double share[] = {20.0, 100.0, 1000.0, 5000.0, 10000.0, 15000.0, 18000.0, 19000.0, 20000.0};
    const double lower = lower_of(pr);
    double worst_level = 0.0, worst_phase = 0.0, worst_rest = -400.0;
    char what[200];
    unsigned i;
    printf("      tones (-6 dBFS, float): Hz level dB / phase deg / rest dB:");
    for (i = 0; i < sizeof(share) / sizeof(share[0]); ++i) {
        const double hz = share[i] * lower / 44100.0, a = 16384.0;
        double level, phase, rest;
        tones(pr, &hz, &a, 1, &level, &phase, &rest);
        printf("%s %.0f %+.5f/%+.4f/%.1f", i % 3 ? "," : "\n       ", hz, level, phase, rest);
        if (fabs(level) > fabs(worst_level))
            worst_level = level;
        if (fabs(phase) > fabs(worst_phase))
            worst_phase = phase;
        if (rest > worst_rest)
            worst_rest = rest;
    }
    printf("\n");
    snprintf(what, sizeof(what), "%u -> %u: every tone to %.0f Hz at its level within 0.001 dB (worst %+.5f)", pr->in,
             pr->out, 20000.0 * lower / 44100.0, worst_level);
    check(fabs(worst_level) < 0.001, what);
    snprintf(what, sizeof(what), "%u -> %u: and at its time: phase within 0.01 degrees of the filter's delay (worst "
             "%+.4f)", pr->in, pr->out, worst_phase);
    check(fabs(worst_phase) < 0.01, what);
    snprintf(what, sizeof(what), "%u -> %u: everything else (distortion, images, aliases, noise) 98 dB below the tone "
             "or more (worst %.1f dB)", pr->in, pr->out, worst_rest);
    check(worst_rest < -98.0, what);
}

static void imd_checks(const struct pair* pr)
{
    const double k = lower_of(pr) / 44100.0;
    const double ccif[2] = {19000.0 * k, 20000.0 * k}, ccif_a[2] = {14600.0, 14600.0};   /* each -7 dBFS */
    const double smpte[2] = {60.0, 7000.0 * k}, smpte_a[2] = {23170.0, 5792.0};          /* 4:1, -1.5 dBFS peak */
    double level, phase, rest_c, rest_s;
    char what[200];
    tones(pr, ccif, ccif_a, 2, &level, &phase, &rest_c);
    tones(pr, smpte, smpte_a, 2, &level, &phase, &rest_s);
    printf("      twin tones: CCIF %.0f + %.0f Hz rest %.1f dB, SMPTE 60 + %.0f Hz rest %.1f dB\n", ccif[0], ccif[1],
           rest_c, smpte[1], rest_s);
    snprintf(what, sizeof(what), "%u -> %u: intermodulation (CCIF, SMPTE) 98 dB down or more (%.1f, %.1f)", pr->in,
             pr->out, rest_c, rest_s);
    check(rest_c < -98.0 && rest_s < -98.0, what);
}

/* ---- the 16-bit path ---- */

struct sink {
    short* l;
    short* r;
    unsigned n, max;
};
static void to_sink(void* u, int l, int r)
{
    struct sink* s = (struct sink*)u;
    if (s->n < s->max) {
        s->l[s->n] = (short)l;
        s->r[s->n] = (short)r;
    }
    ++s->n;
}

struct source {
    const short* l;
    const short* r;
    unsigned n, at;
};
static void from_source(void* u, int* l, int* r)
{
    struct source* s = (struct source*)u;
    *l = s->at < s->n ? s->l[s->at] : 0;
    *r = s->at < s->n ? s->r[s->at] : 0;
    ++s->at;
}

static unsigned g_seed = 12345;
static int noise16(void)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (int)((g_seed >> 8) & 0xffff) - 32768;
}

#define NI (48000u * 3u)
static short g_il[NI], g_ir[NI], g_ol[NI * 6 + 64], g_or[NI * 6 + 64];

static unsigned push_all(const struct pair* pr, const short* l, const short* r, unsigned n, short* ol, short* orr,
                         unsigned max)
{
    struct hqrs h;
    struct sink s;
    unsigned i;
    memset(&h, 0, sizeof(h));
    if (hqrs_init(&h, pr->in, pr->out))
        return 0;
    s.l = ol;
    s.r = orr;
    s.n = 0;
    s.max = max;
    for (i = 0; i < n; ++i)
        hqrs_push(&h, l[i], r[i], to_sink, &s);
    return s.n;
}

static void sixteen_bit_checks(const struct pair* pr)
{
    const unsigned n = pr->in * 3;   /* 3 s */
    const unsigned expect = (unsigned)(((unsigned long long)n * pr->out + pr->in - 1) / pr->in);
    const unsigned full = hqrs_table(pr->in, pr->out)->taps * pr->out / pr->in + 8;   /* the filter is full */
    unsigned i, made, ok, k;
    char what[200];
    struct hqrs h;
    struct source src;

    /* digital silence */
    memset(g_il, 0, sizeof(g_il));
    memset(g_ir, 0, sizeof(g_ir));
    made = push_all(pr, g_il, g_ir, n, g_ol, g_or, NI * 6);
    for (i = 0, ok = made == expect; i < made && ok; ++i)
        ok = !g_ol[i] && !g_or[i];
    snprintf(what, sizeof(what), "%u -> %u: digital silence in, digital silence out (%u frames for %u: ceil(n out / in))",
             pr->in, pr->out, made, n);
    check(ok, what);

    /* DC, every level that matters: exact once the filter is full */
    {
        static const int dc[] = {1, -1, 2, 1000, -12345, 32767, -32768};
        int all = 1;
        for (k = 0; k < sizeof(dc) / sizeof(dc[0]); ++k) {
            for (i = 0; i < n; ++i)
                g_il[i] = g_ir[i] = (short)dc[k];
            made = push_all(pr, g_il, g_ir, n, g_ol, g_or, NI * 6);
            for (i = full; i < made; ++i)
                if (g_ol[i] != dc[k] || g_or[i] != dc[k]) {
                    all = 0;
                    printf("      DC %d: frame %u is %d / %d\n", dc[k], i, g_ol[i], g_or[i]);
                    break;
                }
        }
        snprintf(what, sizeof(what), "%u -> %u: DC exact (+-1 LSB, 2, 1000, -12345, full scale +32767 / -32768)", pr->in,
                 pr->out);
        check(all, what);
    }

    /* channels: noise on the left only -> the right exactly silent; the same noise on both -> both the same */
    g_seed = 99;
    for (i = 0; i < n; ++i) {
        g_il[i] = (short)noise16();
        g_ir[i] = 0;
    }
    made = push_all(pr, g_il, g_ir, n, g_ol, g_or, NI * 6);
    for (i = 0, ok = 1; i < made && ok; ++i)
        ok = !g_or[i];
    memcpy(g_ir, g_il, sizeof(g_il));
    made = push_all(pr, g_il, g_ir, n, g_ol, g_or, NI * 6);
    for (i = 0; i < made && ok; ++i)
        ok = g_ol[i] == g_or[i];
    snprintf(what, sizeof(what), "%u -> %u: channels independent (no crosstalk at all) and identical (balance 0 dB)",
             pr->in, pr->out);
    check(ok, what);

    /* push and pull: the same frames, pull in uneven pieces */
    memset(&h, 0, sizeof(h));
    hqrs_init(&h, pr->in, pr->out);
    src.l = g_il;
    src.r = g_ir;
    src.n = n;
    src.at = 0;
    for (k = 0, ok = 1; k < made && ok; ++k) {
        int l, r;
        hqrs_pull(&h, from_source, &src, &l, &r);
        ok = l == g_ol[k] && r == g_or[k];
    }
    snprintf(what, sizeof(what), "%u -> %u: pull gives the frames push gives (%u frames, noise)", pr->in, pr->out, k);
    check(ok && src.at <= n, what);

    /* the 16-bit result is the float result rounded: noise at full scale */
    {
        struct hqrs f;
        unsigned fm, diff = 0;
        memset(&f, 0, sizeof(f));
        hqrs_init(&f, pr->in, pr->out);
        for (i = 0; i < n; ++i) {
            g_xl[i] = g_il[i];
            g_xr[i] = g_ir[i];
        }
        fm = run_float(&f, g_xl, g_xr, n, g_yl, g_yr, NY);
        if (fm > NY)
            fm = NY;
        for (k = 0; k < fm && k < made; ++k)
            if (g_ol[k] != hqrs_round(g_yl[k]))
                ++diff;
        snprintf(what, sizeof(what), "%u -> %u: 16-bit output = the exact result rounded and clamped (%u of %u differ)",
                 pr->in, pr->out, diff, fm < made ? fm : made);
        check(!diff, what);
    }
}

static void full_scale_checks(void)
{
    const struct pair* pr = &k_pairs[0];   /* 48 -> 44.1 kHz */
    const struct hqrs_table* tb = hqrs_table(48000, 44100);
    const double delay = ((double)tb->L * tb->taps - 1.0) / 2.0 / tb->L;   /* input frames */
    const unsigned n = 48000 * 3;
    unsigned i, made, wrong = 0, clamped = 0;
    double level, phase, rest, peak = 0.0;
    char what[200];
    /* a full-scale square wave at 1 kHz: the filter rings over full scale at each edge (Gibbs, +9 %); those samples
     * clamp to 32767 / -32768 and never wrap round to the other sign */
    for (i = 0; i < n; ++i)
        g_il[i] = g_ir[i] = (i / 24) % 2 ? -32768 : 32767;
    made = push_all(pr, g_il, g_ir, n, g_ol, g_or, NI * 6);
    for (i = 400; i < made; ++i) {
        const double t = (double)i * 48000.0 / 44100.0 - delay;   /* input time, the filter's delay taken off */
        const double into = fmod(t, 24.0);
        const int high = ((long)floor(t / 24.0)) % 2 == 0;
        if (into > 4.0 && into < 20.0 && (high ? g_ol[i] < 16000 : g_ol[i] > -16000))
            ++wrong;
        if (g_ol[i] == 32767 || g_ol[i] == -32768)
            ++clamped;
    }
    snprintf(what, sizeof(what), "full-scale square wave: overshoot clamped (%u samples), never wrapped (%u wrong)",
             clamped, wrong);
    check(!wrong && clamped > 0, what);
    check(hqrs_round(40000.0f) == 32767 && hqrs_round(-40000.0f) == -32768 && hqrs_round(1e9f) == 32767 &&
              hqrs_round(-1e9f) == -32768 && hqrs_round(32766.49f) == 32766 && hqrs_round(-0.5f) == -1 &&
              hqrs_round(0.49f) == 0,
          "rounding: half away from zero, clamped to 16 bits, never wraps");
    /* a full-scale 997 Hz sine (int16), as the tone of a 0 dBFS test track: no clipping, rest at the 16-bit floor */
    for (i = 0; i < n; ++i)
        g_il[i] = g_ir[i] = (short)lrint(32767.0 * sin(2.0 * HQRS_PI * 997.0 * i / 48000.0));
    made = push_all(pr, g_il, g_ir, n, g_ol, g_or, NI * 6);
    for (i = 0; i < made && i < NY; ++i) {
        g_yl[i] = g_ol[i];
        if (fabs(g_yl[i]) > peak)
            peak = fabs(g_yl[i]);
    }
    {
        const double w = 2.0 * HQRS_PI * 997.0 / 44100.0, a = 32767.0, d = delay * 44100.0 / 48000.0;
        double amp, ph, e = fit(g_yl, 400, i - 400, &w, 1, d, &amp, &ph);
        level = 20.0 * log10(amp / a);
        phase = ph;
        rest = 10.0 * log10(e / (a * a / 2.0));
    }
    printf("      997 Hz at 0 dBFS, 16 bits in and out: level %+.4f dB, peak %.0f, rest (THD+N) %.1f dB\n", level,
           peak, rest);
    snprintf(what, sizeof(what), "997 Hz at 0 dBFS through 48 -> 44.1 kHz, 16 bits: THD+N at the 16-bit floor, %.1f dB "
             "(two roundings: -95.1)", rest);
    check(rest < -93.0 && fabs(level) < 0.001, what);
    (void)phase;
}

static void drift_checks(void)
{
    /* one minute of 48 kHz to 44.1 kHz: exactly 2 646 000 frames, the converter's position stays in its range */
    struct hqrs h;
    struct sink s;
    unsigned i, bad = 0;
    short dl, dr;
    memset(&h, 0, sizeof(h));
    hqrs_init(&h, 48000, 44100);
    s.l = &dl;
    s.r = &dr;
    s.n = 0;
    s.max = 0;
    for (i = 0; i < 48000u * 60u; ++i) {
        hqrs_push(&h, (int)(i & 1023) - 512, 0, to_sink, &s);
        if (h.pos >= h.t->L + h.t->M)
            ++bad;
    }
    check(s.n == 2646000 && !bad, "one minute 48 -> 44.1 kHz: exactly 2646000 frames, no drift");
    memset(&h, 0, sizeof(h));
    hqrs_init(&h, 16000, 48000);
    s.n = 0;
    for (i = 0; i < 16000u * 60u; ++i)
        hqrs_push(&h, 0, 0, to_sink, &s);
    check(s.n == 2880000, "one minute 16 -> 48 kHz: exactly 2880000 frames");
}

static void table_checks(void)
{
    struct hqrs h;
    const struct hqrs_table* t;
    memset(&h, 0, sizeof(h));
    check(hqrs_init(&h, 44100, 44100) == -1 && hqrs_init(&h, 48000, 48000) == -1 && !h.t,
          "equal rates: no converter (the callers hand the frames on unchanged)");
    check(hqrs_init(&h, 0, 44100) == -1 && hqrs_init(&h, 48000, 8000) == -1,
          "a rate of 0, or a ratio needing more than 96 taps (48 -> 8 kHz): refused, the caller keeps its straight line");
    check(!hqrs_init(&h, 48000, 44100) && h.t && h.t == hqrs_table(48000, 44100),
          "the table is made once and shared");
    hqrs_in(&h, 1000.0f, 1000.0f);
    t = h.t;
    check(!hqrs_init(&h, 48000, 44100) && h.t == t && h.fed && hqrs_hist(&h)[0] == 1000.0f,
          "init again at the same rates: the converter keeps its sound (no gap)");
    check(!hqrs_init(&h, 44100, 48000) && h.t != t && !h.fed && hqrs_hist(&h)[0] == 0.0f,
          "init at other rates: new table, history silent");
    g_hqrs_off = 1;   /* the package file audio-linear */
    memset(&h, 0, sizeof(h));
    check(hqrs_init(&h, 48000, 44100) == -1 && !hqrs_table(48000, 44100),
          "audio-linear: no converter at all, the callers keep their straight line");
    g_hqrs_off = 0;
}

struct race {
    unsigned in, out;
    const struct hqrs_table* got;
};
static void* race_thread(void* a)
{
    struct race* r = (struct race*)a;
    r->got = hqrs_table(r->in, r->out);
    return 0;
}

static void thread_checks(void)
{
    pthread_t th[8];
    struct race r[8];
    unsigned i, same = 1;
    for (i = 0; i < 8; ++i) {
        r[i].in = 22050;   /* a pair nothing else has made yet */
        r[i].out = 48000;
        pthread_create(&th[i], 0, race_thread, &r[i]);
    }
    for (i = 0; i < 8; ++i)
        pthread_join(th[i], 0);
    for (i = 1; i < 8; ++i)
        same = same && r[i].got == r[0].got;
    check(same && r[0].got, "8 threads asking for a new table at once: one table, the same for all");
}

/* ---- the straight line used until 2026-12-13 (cp_audio.c rs_fill) ---- */

static unsigned old_line(const float* x, unsigned n, unsigned in, unsigned out, float* y, unsigned max)
{
    const double step = (double)in / out;
    double pos = 0.0;
    int pl = (int)x[0], cl = (int)x[1];
    unsigned at = 2, k = 0;
    while (k < max && at < n) {
        while (pos >= 1.0 && at < n) {
            pl = cl;
            cl = (int)x[at++];
            pos -= 1.0;
        }
        y[k++] = (float)(pl + (int)((cl - pl) * pos));
        pos += step;
    }
    return k;
}

static void old_line_figures(void)
{
    static const double hz[] = {1000.0, 10000.0, 15000.0, 20000.0};
    double lv[4], rs[4];
    char what[200];
    unsigned q, i;
    for (q = 0; q < 4; ++q) {
        const unsigned n = 48000;
        unsigned made;
        double amp, ph, e;
        const double w = 2.0 * HQRS_PI * hz[q] / 44100.0;
        for (i = 0; i < n; ++i)
            g_xl[i] = (float)lrint(16384.0 * sin(2.0 * HQRS_PI * hz[q] * i / 48000.0));
        made = old_line(g_xl, n, 48000, 44100, g_yl, 44000);
        e = fit(g_yl, 100, made - 200, &w, 1, 0.0, &amp, &ph);
        lv[q] = 20.0 * log10(amp / 16384.0);
        rs[q] = 10.0 * log10(e / (amp * amp / 2.0));
    }
    printf("      the straight line, 48 -> 44.1 kHz: 1 kHz %+.2f dB rest %.1f; 10 kHz %+.2f / %.1f; 15 kHz %+.2f / "
           "%.1f; 20 kHz %+.2f / %.1f\n", lv[0], rs[0], lv[1], rs[1], lv[2], rs[2], lv[3], rs[3]);
    snprintf(what, sizeof(what), "the old straight line as hq_resample.h says: -2.9 dB at 15 kHz (%+.2f), -5.3 at 20 "
             "(%+.2f), at 10 kHz the rest 24 dB down (%.1f)", lv[2], lv[3], rs[1]);
    check(fabs(lv[2] + 2.9) < 0.3 && fabs(lv[3] + 5.3) < 0.3 && fabs(rs[1] + 24.0) < 2.0, what);
}

/* ---- SSE against x87, and every alignment ---- */

/* the sums in double precision over the same history and coefficients: the reference for both */
static void ref_calc(struct hqrs* r, unsigned phase, float* l, float* rr)
{
    const unsigned taps = r->t->taps;
    const float* c = r->t->coef + (size_t)phase * taps;
    const float* x = hqrs_hist(r) + 2 * r->w;
    double a = 0.0, b = 0.0;
    unsigned k;
    for (k = 0; k < taps; ++k) {
        a += (double)x[2 * k] * c[k];
        b += (double)x[2 * k + 1] * c[k];
    }
    *l = (float)a;   /* (as float: the difference to the others is then their own error, to float's last bit) */
    *rr = (float)b;
}

/* the same noise through a converter placed `off` bytes into a buffer, with the SSE (1), x87 (0) or double (2) sums:
 * float outputs */
static unsigned run_at(unsigned off, int simd, unsigned in, unsigned out, float* yl, float* yr, unsigned max)
{
    static unsigned char mem[sizeof(struct hqrs) + 64];
    struct hqrs* r = (struct hqrs*)(mem + off);
    const int was = g_hqrs_simd;
    unsigned i, k = 0;
    memset(mem, 0, sizeof(mem));
    g_hqrs_simd = simd == 1;
    hqrs_init(r, in, out);
    g_seed = 77;
    for (i = 0; i < 20000; ++i) {
        hqrs_in(r, (float)noise16(), (float)noise16());
        while (r->pos < r->t->L) {
            float a, b;
            if (simd == 2)
                ref_calc(r, r->pos, &a, &b);
            else
                hqrs_calc(r, r->pos, &a, &b);
            if (k < max) {
                yl[k] = a;
                yr[k] = b;
            }
            ++k;
            r->pos += r->t->M;
        }
        r->pos -= r->t->L;
    }
    g_hqrs_simd = was;
    return k < max ? k : max;
}

static double worst_of(const float* al, const float* ar, const float* bl, const float* br, unsigned n, unsigned* lsb)
{
    double worst = 0.0;
    unsigned k;
    for (k = 0; k < n; ++k) {
        const double dl = fabs((double)al[k] - bl[k]), dr = fabs((double)ar[k] - br[k]);
        if (dl > worst)
            worst = dl;
        if (dr > worst)
            worst = dr;
        *lsb += hqrs_round(al[k]) != hqrs_round(bl[k]) || hqrs_round(ar[k]) != hqrs_round(br[k]);
    }
    return worst;
}

static void simd_checks(void)
{
    static float al[24000], ar[24000], bl[24000], br[24000], rl[24000], rr[24000];
    double ws = 0.0, wx = 0.0, w;
    unsigned i, off, same = 1, n0 = 0, ls = 0, lx = 0, n;
    char what[240];
    for (i = 0; i < NPAIRS; ++i) {
        const unsigned na = run_at(0, 1, k_pairs[i].in, k_pairs[i].out, al, ar, 24000);
        const unsigned nb = run_at(0, 0, k_pairs[i].in, k_pairs[i].out, bl, br, 24000);
        const unsigned nr = run_at(0, 2, k_pairs[i].in, k_pairs[i].out, rl, rr, 24000);
        same = same && na == nb && na == nr;
        w = worst_of(al, ar, rl, rr, na, &ls);
        if (w > ws)
            ws = w;
        w = worst_of(bl, br, rl, rr, na, &lx);
        if (w > wx)
            wx = w;
        n0 += na;
    }
    /* float's own rounding: 76 products of up to 32768 summed in float, a few 1/1000 of an LSB each way; at the 16-bit
     * rounding that moves a frame by 1 now and then, the same way as from the exact sums. */
    snprintf(what, sizeof(what), "SSE and x87 sums against double precision, every rate pair, full-scale noise: largest "
             "error SSE %.4f / x87 %.4f LSB; 16-bit output 1 off in %u / %u of %u frames", ws, wx, ls, lx, n0);
    check(same && ws < 0.03 && wx < 0.03 && ls * 100u < n0 && lx * 100u < n0, what);
    n = run_at(0, 1, 48000, 44100, al, ar, 24000);
    for (off = __alignof__(struct hqrs); off < 64 && same; off += __alignof__(struct hqrs)) {
        unsigned k;
        const unsigned m = run_at(off, 1, 48000, 44100, bl, br, 24000);
        same = m == n;
        for (k = 0; k < n && same; ++k)
            same = al[k] == bl[k] && ar[k] == br[k];
    }
    check(same, "the SSE converter anywhere in memory (every alignment of struct hqrs to 64 bytes): the same frames, bit for bit, no fault");
}

/* CPU time per second of sound for 48 -> 44.1 kHz stereo with the SSE or x87 sums */
static double cost_of(int simd, unsigned seconds)
{
    struct hqrs h;
    struct sink s;
    short dl, dr;
    const int was = g_hqrs_simd;
    unsigned i;
    clock_t c0;
    memset(&h, 0, sizeof(h));
    g_hqrs_simd = simd;
    hqrs_init(&h, 48000, 44100);
    s.l = &dl;
    s.r = &dr;
    s.n = 0;
    s.max = 0;
    g_seed = 5;
    c0 = clock();
    for (i = 0; i < 48000u * seconds; ++i)
        hqrs_push(&h, noise16(), noise16(), to_sink, &s);
    g_hqrs_simd = was;
    return (double)(clock() - c0) / CLOCKS_PER_SEC / seconds;
}

static void cost(void)
{
    const unsigned seconds = 20;
    const double x87 = cost_of(0, seconds), sse = g_hqrs_simd > 0 ? cost_of(1, seconds) : 0.0;
    printf("      cost 48 -> 44.1 kHz stereo, CPU per second of sound on this host: x87 / scalar %.2f ms, SSE %.2f ms; "
           "%u multiply-adds a frame\n", x87 * 1000.0, sse * 1000.0, 2 * hqrs_table(48000, 44100)->taps);
#if defined(__QNXNTO__)
    printf("      (on QNX only printed: in the emulator QEMU's software CPU, not the NBT's Atom)\n");
#else
    /* the path this host uses (SSE here, as on the NBT); the x87 fallback only against it: under the suite's sanitizers
     * it costs 15-36 ms on the same PC depending on the load, so a fixed bound for it is noise */
    check((g_hqrs_simd > 0 ? sse : x87) < 0.02, "48 -> 44.1 kHz stereo under 2 % of one host CPU (the path in use)");
    if (g_hqrs_simd > 0)
        check(sse < x87, "the SSE sums cost less than the x87 ones");
#endif
}

static void all_checks(void)
{
    unsigned i;
    for (i = 0; i < NPAIRS; ++i) {
        const struct pair* pr = &k_pairs[i];
        const struct hqrs_table* t = hqrs_table(pr->in, pr->out);
        char what[160];
        printf("---- %u -> %u Hz (%s)\n", pr->in, pr->out, pr->use);
        snprintf(what, sizeof(what), "%u -> %u: table made", pr->in, pr->out);
        check(t != 0, what);
        if (!t)
            continue;
        filter_checks(pr, t);
        tone_checks(pr);
        imd_checks(pr);
        sixteen_bit_checks(pr);
    }
    printf("---- the 16-bit edges, drift, tables, threads\n");
    full_scale_checks();
    drift_checks();
    table_checks();
    thread_checks();
}

int main(void)
{
    const int simd = hqrs_simd();
    printf("==== the sums in %s\n", simd ? "SSE" : "x87 / scalar (no SSE on this machine)");
    all_checks();
    if (simd) {
        g_hqrs_simd = 0;
        printf("==== again with the x87 / scalar sums (a unit without SSE)\n");
        all_checks();
        g_hqrs_simd = 1;
        printf("---- SSE against x87, alignment\n");
        simd_checks();
    }
    printf("---- against the straight line, and the cost\n");
    old_line_figures();
    cost();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

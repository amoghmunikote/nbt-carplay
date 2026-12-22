/* nbt_carplay host test: the mix rate of cp_audio.c (g_rate) and what it does to the sound on the way to the output.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Kammelleon
 *
 *   gcc -std=gnu99 -O1 -Wall -Wextra -Isrc/carplay tests/carplay/test_audio_rate_host.c -lpthread -lrt -ldl -lm -o test_rate
 *   ./test_rate        (exit 0 = every check passed)
 *
 * With the mix at the main output's 44.1 kHz: resample() hands a 44.1 kHz stream's frames on unchanged, the output
 * step hands the mix on unchanged, and a tone through the whole way (stream -> queue -> mix -> gain at 0 dB -> output)
 * keeps its level with nothing else added. The same tone with the mix at 48 kHz, as it was, is printed next to it.
 * The call ring gets the same samples at either mix rate, and the prompt output still gets 48 kHz.
 * 2026-12-13 (hq_resample.h, the exact path): noise, the hardest signal, through the whole way at 0 dB comes out bit for
 * bit, also after a prompt (the duck back at exactly 1) and after the level setting went above 0 dB and back; below
 * 0 dB each sample is the input times the gain, rounded; going above 0 dB makes no click; the channels stay apart; a
 * 48 kHz stream into the 44.1 kHz mix is the converter's output and nothing else; a stream that changes its rate and
 * back is exact again; the prompt output's conversion is clean.
 */
#include "cp_audio.c"
#include "hq_resample.h"   /* (cp_audio.c has it since 2026-12-13; here for the converter checks) */

struct cp_options g_opt;
volatile int g_stop;
static long long g_clock = 1000000;
static int g_failed, g_checks;

void say(const char* fmt, ...) { (void)fmt; }
long long ms_now(void) { return g_clock; }
void sleep_ms(unsigned ms) { g_clock += ms; }
int file_read(const char* path, void* buf, unsigned size) { (void)path; (void)buf; (void)size; return -1; }
void flag_clear(const char* path) { (void)path; }
void flag_set(const char* path, const char* text) { (void)path; (void)text; }
unsigned get16(const unsigned char* p) { return (unsigned)(p[0] << 8 | p[1]); }
unsigned get32(const unsigned char* p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }
void put16le(unsigned char* p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
void put32le(unsigned char* p, unsigned v) { put16le(p, v); put16le(p + 2, v >> 16); }
void input_media_key(unsigned code) { (void)code; }
void net_close(int s) { (void)s; }
int net_recvfrom(int s, void* b, int n, int t, struct net_addr* from) { (void)s; (void)b; (void)n; (void)t; (void)from; return -1; }
int net_udp(unsigned short port, unsigned short* bound) { (void)port; (void)bound; return -1; }
int aead_open(const unsigned char key[32], const unsigned char nonce[12], const unsigned char* aad, unsigned aadn,
              const unsigned char* in, unsigned n, unsigned char* out)
{
    (void)key; (void)nonce; (void)aad; (void)aadn; (void)in; (void)n; (void)out;
    return -1;
}
int audio_format(unsigned long long format, int* codec, int* rate, int* channels) { (void)format; (void)codec; (void)rate; (void)channels; return -1; }
struct bp* bp_add(struct bp* array, struct bp* v) { (void)array; return v; }
struct bp* bp_dict(void) { return 0; }
struct bp* bp_int(long long v) { (void)v; return 0; }
struct bp* bp_set(struct bp* dict, const char* key, struct bp* v) { (void)dict; (void)key; return v; }
struct bp* bp_uint(unsigned long long v) { (void)v; return 0; }
const char* codec_name(int codec) { (void)codec; return "?"; }
void tel_call_pcm(const short* pcm, unsigned frames, unsigned channels, unsigned rate) { (void)pcm; (void)frames; (void)channels; (void)rate; }
void tel_ring_pcm(const short* pcm, unsigned frames, unsigned channels, unsigned rate) { (void)pcm; (void)frames; (void)channels; (void)rate; }
int tel_route(const char* audio_type) { (void)audio_type; return 0; }
void tel_stream(const char* audio_type, int open) { (void)audio_type; (void)open; }

static void check(int ok, const char* what)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        printf("FAIL  %s\n", what);
    } else
        printf("ok    %s\n", what);
}

/* everything cp_audio.c keeps between frames, as at the start of a session with the mix at `rate` */
static void fresh(int rate)
{
    int i;
    g_rate = rate;
    for (i = 0; i < Q_N; ++i) {
        free(g_q[i].buf);
        memset(&g_q[i], 0, sizeof(g_q[i]));
        q_init(&g_q[i], i == Q_MEDIA ? "media" : "prompts", (unsigned)RATE * 4, 0);
    }
    memset(&g_rs, 0, sizeof(g_rs));
    memset(&g_prompt_rs, 0, sizeof(g_prompt_rs));
    lim_reset(&g_main_lim, 1.0);
    lim_reset(&g_prompt_lim, 1.0);
    g_m_fade = g_m_last_l = g_m_last_r = g_m_tail_l = g_m_tail_r = 0.0;
    g_media_cut = 0;
    g_duck = 1.0;
    g_elsewhere = g_ready = 0;
    g_gain_q12 = 4096;
}

static unsigned g_seed = 12345;
static int noise(void)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (int)((g_seed >> 8) & 0xffff) - 32768;
}

/* the tone of `hz` in x (n frames at `rate`, one channel of stride `stride`): its level against `amp` in dB, and
 * everything that is not that tone against it in dB (least-squares fit of a sine and a cosine) */
static void tone(const short* x, unsigned n, unsigned stride, int rate, double hz, double amp, double* level, double* rest)
{
    const double w = 2.0 * M_PI * hz / rate;
    double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0, a, b, det, e = 0;
    unsigned i;
    for (i = 0; i < n; ++i) {
        const double s = sin(w * i), c = cos(w * i), v = x[i * stride];
        ss += s * s; cc += c * c; sc += s * c; xs += v * s; xc += v * c;
    }
    det = ss * cc - sc * sc;
    a = (xs * cc - xc * sc) / det;
    b = (xc * ss - xs * sc) / det;
    for (i = 0; i < n; ++i) {
        const double d = x[i * stride] - a * sin(w * i) - b * cos(w * i);
        e += d * d;
    }
    *level = 20.0 * log10(sqrt(a * a + b * b) / amp);
    *rest = 10.0 * log10((e / n) / ((a * a + b * b) / 2.0) + 1e-30);
}

#define N 44100u   /* one second of a 44.1 kHz stream */
static short g_out[MULTI_CHANNELS * N];

/* a 44.1 kHz stereo tone through the media stream, the queue, the mix and the main output's step, as f3 gets it */
static void whole_way(int mix_rate, double hz, double* level, double* rest)
{
    struct stream s;
    unsigned i;
    fresh(mix_rate);
    memset(&s, 0, sizeof(s));
    s.rate = 44100;
    s.channels = 2;
    for (i = 0; i < N; ++i) {
        const int v = (int)lrint(10000.0 * sin(2.0 * M_PI * hz * i / 44100.0));
        resample(&s, &g_q[Q_MEDIA], v, v);
    }
    fill_multi(g_out, N - 256);   /* less than was queued: the queue never runs dry */
    tone(g_out + MULTI_CHANNELS * 8192, N - 256 - 8192, MULTI_CHANNELS, 44100, hz, 10000.0, level, rest);
}


/* ---- the whole way, sample by sample (2026-12-13) ---- */

#define N3 (3u * N)   /* 3 s at 44.1 kHz */
static short g_in3[2 * N3 + 2 * 48000], g_big[MULTI_CHANNELS * N3];
static short g_want[2 * N3 + 1024];
static void hq_emit_test(void* made, int l, int r)
{
    unsigned* m = (unsigned*)made;
    if (*m < N3 + 512) {
        g_want[2 * *m] = (short)l;
        g_want[2 * *m + 1] = (short)r;
    }
    ++*m;
}

/* `n` stereo frames at `rate` through the media stream into the queue, then `out` frames of f3's output into g_big,
 * `hook` called before every 256 of them with the output frame's number */
static void run_media(const short* in, unsigned n, int rate, void (*hook)(unsigned), unsigned out)
{
    struct stream s;
    unsigned i, k;
    memset(&s, 0, sizeof(s));
    s.rate = rate;
    s.channels = 2;
    for (i = 0; i < n; ++i)
        resample(&s, &g_q[Q_MEDIA], in[2 * i], in[2 * i + 1]);
    for (k = 0; k < out; k += 256) {
        if (hook)
            hook(k);
        fill_multi(g_big + MULTI_CHANNELS * k, out - k < 256 ? out - k : 256);
    }
}

/* the first output frame from `from` on (up to `to`) that is not `want` of the input frame before it; `to` if none */
static unsigned first_off(const short* in, unsigned from, unsigned to, double gain)
{
    unsigned k;
    for (k = from; k < to; ++k) {
        const double a = in[2 * (k - 1)] * gain, b = in[2 * (k - 1) + 1] * gain;
        const int wl = (int)(a >= 0.0 ? a + 0.5 : a - 0.5), wr = (int)(b >= 0.0 ? b + 0.5 : b - 0.5);
        if (g_big[MULTI_CHANNELS * k] != wl || g_big[MULTI_CHANNELS * k + 1] != wr) {
            printf("      frame %u: %d / %d, wanted %d / %d\n", k, g_big[MULTI_CHANNELS * k],
                   g_big[MULTI_CHANNELS * k + 1], wl, wr);
            return k;
        }
    }
    return to;
}

static void prompt_at_half_second(unsigned k)   /* a 1 kHz prompt of 0.25 s at 0.5 s */
{
    unsigned i;
    if (k != 22016)
        return;
    for (i = 0; i < N / 4; ++i) {
        const int v = (int)lrint(8000.0 * sin(2.0 * M_PI * 1000.0 * i / 44100.0));
        q_push(&g_q[Q_PROMPT], v, v);
    }
}

static void gain_up_and_back(unsigned k)   /* +3 dB from 0.5 s to 1 s */
{
    if (k == 22016)
        g_gain_q12 = 5786;
    if (k == 44032)
        g_gain_q12 = 4096;
}

static void exact_checks(void)
{
    const unsigned out = N3 - 512;
    unsigned i, k, bad;
    char what[200];

    /* 6. noise at 0 dB: every sample as it came (until 2026-12-13 the gain stage's crossover all-pass changed them) */
    g_seed = 4242;
    for (i = 0; i < 2 * N3; ++i)
        g_in3[i] = (short)noise();
    fresh(MULTI_RATE);
    run_media(g_in3, N3, 44100, 0, out);
    k = first_off(g_in3, 256, out, 1.0);
    snprintf(what, sizeof(what), "whole way at 0 dB: full-range noise bit for bit, 3 s, both channels (%u of %u frames)",
             k - 256, out - 256);
    check(k == out, what);

    /* 7. a prompt over the music: ducked, then back to bit for bit once the duck is back up (0.4 s) */
    fresh(MULTI_RATE);
    run_media(g_in3, N3, 44100, prompt_at_half_second, out);
    k = first_off(g_in3, 2 * N, out, 1.0);
    snprintf(what, sizeof(what), "after a prompt: the music bit for bit again from 2 s on, the duck exactly 1 (%.17g)",
             g_duck);
    check(k == out && g_duck == 1.0, what);
    bad = first_off(g_in3, N / 2 + 2000, N / 2 + 4000, 1.0) == N / 2 + 4000;
    check(!bad, "during the prompt the music is ducked (not bit for bit)");
    {   /* the prompt ends at 0.75 s; the duck takes 0.41 s back up from x0.25: 0.82-0.91 s is the music alone, lower */
        double e_out = 0.0, e_in = 0.0;
        for (k = 36000; k < 40000; ++k) {
            const double ol = g_big[MULTI_CHANNELS * k], orr = g_big[MULTI_CHANNELS * k + 1];
            const double il = g_in3[2 * (k - 1)], ir = g_in3[2 * (k - 1) + 1];
            e_out += ol * ol + orr * orr;
            e_in += il * il + ir * ir;
        }
        snprintf(what, sizeof(what), "the duck coming back up after the prompt (0.82-0.91 s): the music %.1f dB down",
                 10.0 * log10(e_out / e_in));
        check(e_out < 0.5 * e_in && e_out > 0.01 * e_in, what);
    }

    /* 8. the level setting to +3 dB and back to 0: bit for bit again (the gain's glide ends on 1.0 exactly) */
    fresh(MULTI_RATE);
    run_media(g_in3, N3, 44100, gain_up_and_back, out);
    k = first_off(g_in3, 2 * N, out, 1.0);
    snprintf(what, sizeof(what), "level +3 dB and back to 0 dB: bit for bit again from 2 s on (gain %.17g)",
             g_main_lim.gain_smooth);
    check(k == out && g_main_lim.gain_smooth == 1.0, what);

    /* 9. below 0 dB: each sample the input times the gain, rounded (-6 dB: x 2053 / 4096) */
    fresh(MULTI_RATE);
    g_gain_q12 = 2053;
    run_media(g_in3, N3, 44100, 0, out);
    k = first_off(g_in3, N, out, 2053.0 / 4096.0);
    check(k == out, "level -6 dB: every sample = input x 0.50122, rounded (after the 20 ms glide)");

    /* 10. the channels: noise on the left only, the right silent all the way (no crosstalk) */
    for (i = 0; i < N3; ++i)
        g_in3[2 * i + 1] = 0;
    fresh(MULTI_RATE);
    run_media(g_in3, N3, 44100, prompt_at_half_second, out);
    for (k = 0, bad = 0; k < out; ++k)
        if (k < N / 2 || k > N)   /* (the prompt itself is on both channels) */
            bad += g_big[MULTI_CHANNELS * k + 1] != 0;
    check(!bad, "left-only noise: the right channel stays digital silence (outside the prompt)");
}

static void no_click_check(void)
{
    /* 11. going above 0 dB (0 -> +3 dB) with a 1 kHz tone at -12 dBFS: the dry sound crosses to the limiter's in the
     * gain's glide, so no sample jumps further than the tone itself can move (11585 x 2 pi 1000 / 44100 = 1651) */
    const unsigned out = N3 - 512;
    unsigned i, k;
    int jump = 0;
    char what[160];
    for (i = 0; i < N3; ++i)
        g_in3[2 * i] = g_in3[2 * i + 1] = (short)lrint(8192.0 * sin(2.0 * M_PI * 1000.0 * i / 44100.0));
    fresh(MULTI_RATE);
    run_media(g_in3, N3, 44100, gain_up_and_back, out);
    for (k = 1000; k < out; ++k) {
        const int d = abs(g_big[MULTI_CHANNELS * k] - g_big[MULTI_CHANNELS * (k - 1)]);
        if (d > jump)
            jump = d;
    }
    snprintf(what, sizeof(what), "level 0 -> +3 dB -> 0 with a tone: no click (largest step %d, the tone's own 1651)",
             jump);
    check(jump <= 1700, what);
}

/* 11b. the limiter's crossover only where it is used (2026-12-13; it ran all the time): at 0 dB it rests; going to
 * +3 dB the gain holds at 1 for LIM_WARM frames while it starts from rest, and after them its state is that of one that
 * ran all along (so the limiter sounds as before) */
static void crossover_checks(void)
{
    struct gain_lim lim;
    double ll1 = 0, ll2 = 0, lh1 = 0, lh2 = 0, err = 0;
    const unsigned up = 22050;
    unsigned i, held = 1, rest = 1;
    char what[200];
    g_seed = 31;
    lim_reset(&lim, 1.0);
    for (i = 0; i < up + LIM_WARM + 4800; ++i) {
        const int x = noise() / 4;
        int l = x, r = x;
        /* the reference: the crossover's left channel run on every frame (as until 2026-12-13) */
        const double lp = LR2_B0L * x + ll1, hp = -(LR2_B0H * x + lh1);
        ll1 = LR2_B1L * x - LR2_A1 * lp + ll2;
        ll2 = LR2_B2L * x - LR2_A2 * lp;
        lh1 = LR2_B1H * x + LR2_A1 * hp + lh2;
        lh2 = LR2_B2H * x + LR2_A2 * hp;
        lim_process(&lim, &l, &r, i < up ? 4096 : 5786);
        if (i < up)
            rest = rest && lim.ll1 == 0.0 && lim.lh1 == 0.0 && lim.warm == 0 && l == x;
        else if (i < up + LIM_WARM)
            held = held && lim.gain_smooth == 1.0;
        else if (i == up + LIM_WARM + 1)
            held = held && lim.gain_smooth > 1.0;
        if (i == up + LIM_WARM)
            err = fabs(lim.ll1 - ll1) + fabs(lim.ll2 - ll2) + fabs(lim.lh1 - lh1) + fabs(lim.lh2 - lh2);
    }
    check(rest, "at 0 dB the limiter's crossover rests (no work, state 0) and every sample passes as it came");
    snprintf(what, sizeof(what), "to +3 dB: the gain held at 1 for the crossover's %u frames from rest, then rising; its "
             "state then that of one run all along (off by %.1e)", LIM_WARM, err);
    check(held && err < 1e-3, what);
}

static void converted_checks(void)
{
    unsigned i, k;
    char what[200];
    /* 12. a 48 kHz media stream into the 44.1 kHz mix: what f3 gets is the converter's output, nothing else; and a tone
     * keeps its level with the rest at the 16-bit floor (the straight line: -22 dB at 10 kHz) */
    {
        struct hqrs h;
        short* want = (short*)malloc(sizeof(short) * 2 * N3);
        unsigned made = 0, out, same = 1;
        g_seed = 777;
        for (i = 0; i < 2 * 3 * 48000; ++i)
            g_in3[i] = (short)noise();
        memset(&h, 0, sizeof(h));
        hqrs_init(&h, 48000, 44100);
        for (i = 0; i < 3 * 48000; ++i)
            hqrs_push(&h, g_in3[2 * i], g_in3[2 * i + 1], hq_emit_test, &made);
        memcpy(want, g_want, sizeof(short) * 2 * (made < N3 ? made : N3));
        out = made - 512;
        fresh(MULTI_RATE);
        run_media(g_in3, 3 * 48000, 48000, 0, out);
        for (k = 256; k < out && same; ++k)
            same = g_big[MULTI_CHANNELS * k] == want[2 * k] && g_big[MULTI_CHANNELS * k + 1] == want[2 * k + 1];
        snprintf(what, sizeof(what), "48 kHz media into the 44.1 kHz mix: f3 gets the converter's frames bit for bit, "
                 "none later (%u frames)", out - 256);
        check(same, what);
        free(want);
    }
    {
        static const double hz[] = {1000.0, 10000.0, 18000.0, 20000.0};
        unsigned q;
        for (q = 0; q < 4; ++q) {
            double level, rest;
            for (i = 0; i < 3 * 48000; ++i)
                g_in3[2 * i] = g_in3[2 * i + 1] = (short)lrint(20000.0 * sin(2.0 * M_PI * hz[q] * i / 48000.0));
            fresh(MULTI_RATE);
            run_media(g_in3, 3 * 48000, 48000, 0, N3 - 512);
            tone(g_big + MULTI_CHANNELS * 8192, N3 - 512 - 8192, MULTI_CHANNELS, 44100, hz[q], 20000.0, &level, &rest);
            snprintf(what, sizeof(what), "48 kHz %.0f Hz into the 44.1 kHz mix: %+.4f dB, rest %.1f dB (16-bit floor "
                     "-91; the straight line at 10 kHz: -22)", hz[q], level, rest);
            check(fabs(level) < 0.01 && rest < -88.0, what);
        }
    }

    /* 12b. the package file audio-linear: the 48 kHz stream by the straight line, as before (it still plays) */
    {
        double level, rest;
        for (i = 0; i < 3 * 48000; ++i)
            g_in3[2 * i] = g_in3[2 * i + 1] = (short)lrint(20000.0 * sin(2.0 * M_PI * 1000.0 * i / 48000.0));
        g_hqrs_off = 1;
        fresh(MULTI_RATE);
        run_media(g_in3, 3 * 48000, 48000, 0, N3 - 512);
        g_hqrs_off = 0;
        tone(g_big + MULTI_CHANNELS * 8192, N3 - 512 - 8192, MULTI_CHANNELS, 44100, 1000.0, 20000.0, &level, &rest);
        snprintf(what, sizeof(what), "audio-linear: 48 kHz 1000 Hz still plays, by the straight line (%+.3f dB, rest "
                 "%.1f dB)", level, rest);
        check(fabs(level) < 0.1 && rest > -80.0 && rest < -50.0, what);
    }

    /* 13. a stream at the mix rate, then 0.5 s at 48 kHz, then at the mix rate again: exact again (until 2026-12-13
     * the straight line's position stayed between two frames: every frame interpolated from then on) */
    {
        struct stream s;
        unsigned before;
        int l, r, same;
        fresh(MULTI_RATE);
        memset(&s, 0, sizeof(s));
        s.channels = 2;
        g_seed = 31;
        for (i = 0; i < 2 * N3; ++i)
            g_in3[i] = (short)noise();
        s.rate = 44100;
        for (i = 0; i < N; ++i)
            resample(&s, &g_q[Q_MEDIA], g_in3[2 * i], g_in3[2 * i + 1]);
        s.rate = 48000;
        for (; i < N + 24001; ++i)   /* (24000 would end on a frame of both rates) */
            resample(&s, &g_q[Q_MEDIA], g_in3[2 * i], g_in3[2 * i + 1]);
        s.rate = 44100;
        before = g_q[Q_MEDIA].count;
        for (k = i; i < k + N; ++i)
            resample(&s, &g_q[Q_MEDIA], g_in3[2 * i], g_in3[2 * i + 1]);
        for (i = 0; i < before + 1; ++i)
            q_take(&g_q[Q_MEDIA], &l, &r);
        for (i = k, same = 1; i + 1 < k + N && same; ++i)
            same = q_take(&g_q[Q_MEDIA], &l, &r) && l == g_in3[2 * i] && r == g_in3[2 * i + 1];
        check(same, "44.1 -> 48 -> 44.1 kHz in one stream: back at the mix rate every frame exact again");
    }

    /* 14. the prompt output (mix 44.1 kHz -> 48 kHz): tones clean */
    {
        static const double hz[] = {1000.0, 10000.0, 18000.0};
        static short pout[2 * 130000];
        struct stream s;
        unsigned q;
        for (q = 0; q < 3; ++q) {
            double level, rest;
            fresh(MULTI_RATE);
            memset(&s, 0, sizeof(s));
            s.rate = 44100;
            s.channels = 2;
            g_elsewhere = g_ready = 1;
            for (i = 0; i < 2 * N + 20000; ++i) {
                const int v = (int)lrint(20000.0 * sin(2.0 * M_PI * hz[q] * i / 44100.0));
                resample(&s, &g_q[Q_PROMPT], v, v);
            }
            fill_prompt(pout, 96000);
            tone(pout + 2 * 8192, 96000 - 8192, 2, 48000, hz[q], 20000.0, &level, &rest);
            snprintf(what, sizeof(what), "prompt output 44.1 -> 48 kHz, %.0f Hz: %+.4f dB, rest %.1f dB", hz[q], level,
                     rest);
            check(fabs(level) < 0.01 && rest < -88.0, what);
        }
    }
}

static short g_fake[2 * 4096];
static unsigned g_fake_at;
static void fake_mix(short* o, unsigned frames)
{
    unsigned i;
    for (i = 0; i < 2 * frames; ++i)
        o[i] = g_fake[(g_fake_at++) % (2 * 4096)];
}

int main(void)
{
    static const double tones[] = {1000, 5000, 10000, 15000, 18000};
    static short in[2 * N];
    struct stream s;
    unsigned i, same;
    int l, r;

    /* 1. a 44.1 kHz stream into a 44.1 kHz mix: every frame as it came, one frame later */
    fresh(MULTI_RATE);
    memset(&s, 0, sizeof(s));
    s.rate = 44100;
    s.channels = 2;
    for (i = 0; i < 2 * N; ++i)
        in[i] = (short)noise();
    for (i = 0; i < N; ++i)
        resample(&s, &g_q[Q_MEDIA], in[2 * i], in[2 * i + 1]);
    check(g_q[Q_MEDIA].count == N, "44.1 kHz stream, 44.1 kHz mix: one frame queued for each frame");
    same = q_take(&g_q[Q_MEDIA], &l, &r) && l == 0 && r == 0;
    for (i = 0; i + 1 < N && same; ++i)
        same = q_take(&g_q[Q_MEDIA], &l, &r) && l == in[2 * i] && r == in[2 * i + 1];
    check(same, "44.1 kHz stream, 44.1 kHz mix: every frame unchanged (noise, both channels)");

    /* 2. the output's step at the mix's own rate: the mix as it is, on channels 0 and 1 of 8 */
    fresh(MULTI_RATE);
    for (i = 0; i < 2 * 4096; ++i)
        g_fake[i] = (short)noise();
    g_fake_at = 0;
    rs_fill(&g_rs, fake_mix, MULTI_RATE, MULTI_CHANNELS, g_out, 4000);
    same = 1;
    for (i = 0; i < 4000 && same; ++i) {
        unsigned ch;
        same = g_out[MULTI_CHANNELS * i] == g_fake[2 * i] && g_out[MULTI_CHANNELS * i + 1] == g_fake[2 * i + 1];
        for (ch = 2; ch < MULTI_CHANNELS; ++ch)
            same = same && g_out[MULTI_CHANNELS * i + ch] == 0;
    }
    check(same, "output step at the mix's rate: every frame unchanged, channels 2..7 silent");

    /* 3. a tone the whole way, at both mix rates */
    printf("      tone      mix 44.1 kHz: level, rest      mix 48 kHz (as it was): level, rest\n");
    for (i = 0; i < sizeof(tones) / sizeof(tones[0]); ++i) {
        double l441, r441, l48, r48;
        char what[96];
        whole_way(MULTI_RATE, tones[i], &l441, &r441);
        whole_way(STEREO_RATE, tones[i], &l48, &r48);
        printf("      %5.0f Hz   %+6.2f dB, %6.1f dB           %+6.2f dB, %6.1f dB\n", tones[i], l441, r441, l48, r48);
        snprintf(what, sizeof(what), "%.0f Hz, mix 44.1 kHz: level within 0.01 dB, the rest below -75 dB", tones[i]);
        check(fabs(l441) < 0.01 && r441 < -75.0, what);
        /* the mix at 48 kHz: 44.1 -> 48 at the stream, 48 -> 44.1 at the output, both through hq_resample.h (with the
         * straight line until 2026-12-13: -1.3 dB and the rest at -22 dB at 10 kHz, -5 dB at 18 kHz) */
        snprintf(what, sizeof(what), "%.0f Hz, mix 48 kHz (two conversions): level within 0.01 dB, the rest below -80 dB",
                 tones[i]);
        check(fabs(l48) < 0.01 && r48 < -80.0, what);
    }

    /* 4. the call ring: the same samples whatever the mix rate (the shim reads it at CALLSHM_RATE) */
    {
        static struct callshm ring[2];
        int mode;
        for (mode = 0; mode < 2; ++mode) {
            fresh(mode ? MULTI_RATE : STEREO_RATE);
            memset(&s, 0, sizeof(s));
            s.rate = 16000;
            s.channels = 1;
            s.call = 1;
            g_cs = &ring[mode];
            g_seed = 777;
            for (i = 0; i < 4000; ++i) {
                const int v = noise();
                resample(&s, &g_q[Q_PROMPT], v, v);
            }
        }
        g_cs = 0;
        check(ring[0].wpos == 12000 && ring[1].wpos == 12000, "call ring: 3 frames for each 16 kHz frame at both mix rates");
        check(!memcmp(ring[0].ring, ring[1].ring, sizeof(ring[0].ring)), "call ring: the same samples at both mix rates");
    }

    /* 5. the prompt output with the mix at 44.1 kHz: 48 kHz frames, the tone at its level */
    {
        static short out[2 * 47000];
        double level, rest;
        fresh(MULTI_RATE);
        memset(&s, 0, sizeof(s));
        s.rate = 44100;
        s.channels = 2;
        g_elsewhere = g_ready = 1;
        for (i = 0; i < N; ++i) {
            const int v = (int)lrint(10000.0 * sin(2.0 * M_PI * 1000.0 * i / 44100.0));
            resample(&s, &g_q[Q_PROMPT], v, v);
        }
        fill_prompt(out, 47000);
        check(g_q[Q_PROMPT].dry == 0 && g_q[Q_PROMPT].out > 43000 && g_q[Q_PROMPT].out < 43400,
              "prompt output: 47000 frames at 48 kHz take 43181 +- 64 of the mix's 44.1 kHz frames");
        tone(out + 2 * 8192, 47000 - 8192, 2, 48000, 1000.0, 10000.0, &level, &rest);
        printf("      prompt output, 1000 Hz: %+.2f dB, rest %.1f dB\n", level, rest);
        check(fabs(level) < 0.05, "prompt output: a 1 kHz tone at its level at 48 kHz");
    }

    exact_checks();
    no_click_check();
    crossover_checks();
    converted_checks();

    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

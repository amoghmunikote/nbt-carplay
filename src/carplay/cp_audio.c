/* nbt_carplay: CarPlay sound into the car (the NBT's audio manager, A2I).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Streams (SETUP): 100 main (audioType media, default, alert, telephony, speechRecognition), 101 alternate (navigation
 * prompts), 102 main buffered (media, wireless). Each is RTP over UDP: a 12-byte header, the payload sealed with
 * ChaCha20-Poly1305 (AAD = header bytes 4..11, nonce = 4 zero bytes + the packet's last 8 bytes): big-endian LPCM
 * (wired), or over Wi-Fi one AAC-LC access unit (102) / one Opus packet (100, 101), decoded with cp_codec.c. Here:
 * decrypted, decoded, converted to the mix rate (g_rate, below) in stereo and queued as "media" (100 / 102 media) or
 * "prompt" (the rest).
 * Outputs, as Android Auto's (aa_media_out): media and, while the car's source is ours (f6), the prompts on the main
 * output (input_stereo_1, music ducked under them); while another source plays, the prompts go to the prompt output
 * (input_stereo_3) over connection b8, which nbt_knob builds while /fs/ram3/nbt-cp-prompt exists and reports with
 * /fs/ram3/nbt-cp-prompt-ready. --audio-dump DIR: each stream also as a WAV file as it came (before conversion).
 * The telephony stream also goes, 48 kHz mono, to shared memory for the car's own call audio (cp_callshm.h).
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "cp.h"
#include "cp_a2i.h"
#include "cp_bplist.h"
#include "cp_callplan.h"
#include "cp_callshm.h"
#include "cp_crypto.h"
#include "cp_tel.h"
#include "hq_resample.h"
#include "sound_tap.h"

/* The mix rate (2026-12-09). The main output on input_multich_0 (f3) only takes 44.1 kHz, and the iPhone sends music
 * and prompts at 44.1 kHz when both rates are offered (car 2026-12-08, iPhone 15, iOS 27.2: audioFormat 2048 on
 * streams 100 media and 101). With the mix at 48 kHz that sound went through two linear interpolations, 44.1 -> 48
 * here and 48 -> 44.1 at the output, which costs the high notes (issue: "the high frequencies are distorted", since
 * the output moved to f3 on 2026-12-06; one interpolation until then). So with that output the mix always runs at
 * the output's 44.1 kHz: resample() and fill_multi() then hand every sample on as it came (host test
 * test_audio_rate_host.c), and a 48 kHz stream is converted once. Not at this rate: the call ring in shared memory
 * (CALLSHM_RATE) and the stereo outputs (STEREO_RATE); the times below given in samples (duck, fades, the gain's
 * release) are 9 % longer at 44.1 kHz and the gain's crossover is at 230 Hz.
 * Sound quality (2026-12-13): music from the iPhone at 44.1 kHz (wired, which /info now asks for: cp_airplay.c) leaves
 * here as it came, bit for bit, at the level setting's 0 dB and below 0 dB only scaled (lim_process). Every conversion
 * that is left (a 48 kHz or speech stream into the mix, the mix to the 48 kHz prompt output) goes through the polyphase
 * filter of hq_resample.h (flat to 20 kHz, images and aliases 100 dB down) instead of a straight line between two
 * samples; the call ring keeps its own step (speech, and the ring's samples must not change). */
static int g_rate = 48000;
#define RATE g_rate
#define STEREO_RATE 48000   /* input_stereo_1 / input_stereo_3 */
#define SOURCE_FILE "/fs/ram3/nbt-cp-source"
#define PROMPT_REQUEST "/fs/ram3/nbt-cp-prompt"
#define MEDIA_MUTED_FILE "/fs/ram3/nbt-cp-media-muted"   /* nbt_knob: the radio's mute key muted the media */
#define PROMPT_READY "/fs/ram3/nbt-cp-prompt-ready"
#define PROMPT_MUTE_FILE "/var/opt/hmi/data/rw/NbtAppleCarplayRT/prompts-mute"

int a2i_load(struct a2i* a)
{
    void* lib = dlopen("/opt/sys/lib/liba2i_client.so", RTLD_NOW);
    if (!lib)
        lib = dlopen("liba2i_client.so", RTLD_NOW);
    if (!lib)
        return -1;
    a->open = (int (*)(void**, const struct a2i_config*))dlsym(lib, "A2I_Client_Open");
    a->close = (int (*)(void**))dlsym(lib, "A2I_Client_Close");
    a->start = (int (*)(void*))dlsym(lib, "A2I_Client_Start");
    a->stop = (int (*)(void*))dlsym(lib, "A2I_Client_Stop");
    a->notification = (int (*)(void*))dlsym(lib, "A2I_Client_GetNotification");
    a->buffer = (int (*)(void*, void**, size_t*))dlsym(lib, "A2I_Client_GetBuffer");
    a->write = (int (*)(void*, const void*, size_t, uint32_t))dlsym(lib, "A2I_Client_Out_Write");
    a->error = (const char* (*)(int))dlsym(lib, "A2I_Client_GetErrorDescription");
    return a->open && a->close && a->notification && a->buffer && a->write && a->start && a->stop ? 0 : -1;
}

/* ---- queues: stereo frames at the mix rate ---- */

struct queue {
    const char* name;
    short* buf;
    unsigned cap, rd, count, reserve, start_reserve, max_q, cut_to;
    int waiting;
    unsigned long long in, out, dry, dropped;
    long long last_in;
};

enum { Q_MEDIA, Q_PROMPT, Q_N };
static struct queue g_q[Q_N];
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static int g_media_cut;
static double g_m_fade, g_m_last_l, g_m_last_r, g_m_tail_l, g_m_tail_r;

static void q_init(struct queue* q, const char* name, unsigned cap, unsigned reserve)
{
    q->name = name;
    q->buf = (short*)calloc(cap * 2, sizeof(short));
    q->cap = q->buf ? cap : 0;
    q->reserve = reserve;
    q->start_reserve = 0;
    q->max_q = 0;
    q->cut_to = 0;
    q->waiting = 1;
}

static void q_push(struct queue* q, int l, int r)
{
    if (!q->cap)
        return;
    if (q->count == q->cap) {   /* full: the oldest goes */
        q->rd = (q->rd + 1) % q->cap;
        --q->count;
        ++q->dropped;
    }
    {
        const unsigned w = (q->rd + q->count) % q->cap;
        q->buf[2 * w] = (short)l;
        q->buf[2 * w + 1] = (short)r;
    }
    ++q->count;
    ++q->in;
}

static void q_trim(struct queue* q)
{
    if (q->max_q && q->count > q->max_q) {
        const unsigned drop = q->count - q->cut_to;
        q->rd = (q->rd + drop) % q->cap;
        q->count -= drop;
        q->dropped += drop;
        g_media_cut = 1;
    }
}

static int q_take(struct queue* q, int* l, int* r)
{
    if (q->waiting) {
        const unsigned need = q->start_reserve ? q->start_reserve : q->reserve;
        if (q->count < need)
            return 0;
        q->waiting = 0;
        q->start_reserve = 0;
    }
    if (!q->count) {
        q->waiting = 1;
        ++q->dry;
        return 0;
    }
    *l = q->buf[2 * q->rd];
    *r = q->buf[2 * q->rd + 1];
    q->rd = (q->rd + 1) % q->cap;
    --q->count;
    ++q->out;
    return 1;
}

/* ---- streams ---- */

#define CONCEAL_N 1024   /* frames of one AAC packet */
#define BLEND_N 256

struct stream {
    int on, type, queue, rate, channels, codec, call;
    struct decoder* dec;
    char audio_type[32];
    unsigned long long format, connection;
    unsigned char key[32];
    int data, control;
    unsigned short data_port, control_port;
    pthread_t thread;
    volatile int closing;
    /* resampling */
    int prev_l, prev_r;
    unsigned pos, call_pos, quiet_gen;
    struct hqrs hq;   /* at another rate than the mix (not a call): the converter, see hq_resample.h */
    /* timestamps: the jumps mark a new track (and are logged) */
    unsigned last_ts, last_seq;
    int last_delta, have_last, jumps_logged;
    /* lost packets (wireless media): asked for at the iPhone's control port, else covered (conceal) */
    volatile unsigned short peer_control;
    unsigned asked, came, missing;
    short hist[2 * CONCEAL_N];   /* the last packet's sound, stereo */
    int hist_have, blend;        /* blend: frames still to go over from the covering sound into the next packet */
    int cover_l, cover_r;
    /* feedback */
    int started;
    unsigned first_sample;
    long long origin_ms;
    unsigned long long packets, bad;
    FILE* wav;
    unsigned wav_bytes;
};

static struct stream g_s[3];   /* types 100, 101, 102 */
/* A call over CarPlay (a telephony stream open; car 2026-12-01: music started from CarPlay sometimes went on at low
 * volume under a call made from CarPlay: the iPhone kept sending it, and prompts, the call among them, only duck music to
 * a quarter). The iPhone pauses and resumes its music for its own calls itself (user 2026-12-01: left to it); while the
 * call stream is open any music that still comes is not heard (taken from its queue, so none piles up). */
static volatile int g_calls;
volatile int audio_playing;
static int g_call_on;                     /* the iPhone has a call (iAP2 call state, cp_iap2.c) */
static int g_call_played;                 /* ... and its music played when it began */
static volatile unsigned g_call_gen;      /* +1 at each call's start */

/* After a pause key the queued music would play on (0.2-0.4 s, plus the car's output), and the iPhone still sends a
 * little after it paused (car 2026-11-24: a short burst after the pause). So: the queue is dropped and arriving media
 * ignored until the iPhone plays again (NowPlaying after it reported the pause, or a play key); if it does not report
 * the pause within 1.5 s (the key did not pause), media is taken again (the iPhone also sends FLUSH on a pause).
 * After next / previous: no request comes and nothing in the stream marks the new track (car 2026-11-24: timestamps
 * and sequence numbers run on, no marker bit, nothing on the control port); NowPlaying reports it after 0.6 s while the
 * old one still arrives, and 2.5 s cut the new one's start. Stream 102 is buffered audio sent ahead by its
 * audioLatencyMs (1000): the quiet lasts that long, or the milliseconds in /fs/ram3/nbt-cp-skip-ms (100-3000, read at
 * each key: for tuning). A timestamp jump, if one comes, ends it earlier. Ignored packets are counted in the log;
 * timestamp jumps, marker bits and control port packets are logged too. All of this only wireless (--wireless):
 * over the cable the media is LPCM sent as it plays, and pause / next / previous behave as before. */
#define SKIP_FILE "/fs/ram3/nbt-cp-skip-ms"
enum { QUIET_PAUSE = 1, QUIET_SKIP };
static struct {
    int on, saw_paused;
    long long since;
    unsigned ignored, skip_ms, gen;
} g_quiet;

static void quiet_end(const char* why)   /* with g_m held */
{
    say("audio: %s, media taken (%u packets ignored in %lld ms)", why, g_quiet.ignored, ms_now() - g_quiet.since);
    g_quiet.on = 0;
}

static void quiet_start(int kind, const char* why)
{
    unsigned n;
    pthread_mutex_lock(&g_m);
    n = g_q[Q_MEDIA].count;
    g_q[Q_MEDIA].rd = g_q[Q_MEDIA].count = 0;
    g_q[Q_MEDIA].waiting = 1;
    g_quiet.on = kind;
    g_quiet.saw_paused = !audio_playing;
    g_quiet.since = ms_now();
    g_quiet.ignored = 0;
    ++g_quiet.gen;
    pthread_mutex_unlock(&g_m);
    say("audio: %s key: %u queued media frames dropped", why, n);
}

/* wireless only: over the cable the media is LPCM on stream 100, sent as it plays, and the keys were fine as they were */
void audio_media_pause(void)
{
    if (!g_opt.wireless)
        return;
    quiet_start(QUIET_PAUSE, "pause");
}

void audio_media_skip(void)
{
    char b[16];
    if (!g_opt.wireless)
        return;
    const int n = file_read(SKIP_FILE, b, sizeof(b) - 1);
    int ms = 0;
    if (n > 0) {
        b[n] = 0;
        ms = atoi(b);
    }
    /* Match iOS's audioLatencyMs (1000 ms) so no tail of the previous track leaks through, and arm the same 500 ms
     * one-shot startup preroll as fresh SETUP so the post-skip streaming gap never causes underrun stutters. */
    g_quiet.skip_ms = ms >= 100 && ms <= 3000 ? (unsigned)ms : 1000;
    quiet_start(QUIET_SKIP, "next / previous");
    pthread_mutex_lock(&g_m);
    g_q[Q_MEDIA].start_reserve = RATE / 2;
    pthread_mutex_unlock(&g_m);
}

void audio_media_resume(void)
{
    pthread_mutex_lock(&g_m);
    if (g_quiet.on)
        quiet_end("play key");
    pthread_mutex_unlock(&g_m);
}

void audio_main_audio_active(void)
{
    pthread_mutex_lock(&g_m);
    if (g_quiet.on == QUIET_PAUSE && g_quiet.saw_paused)
        quiet_end("MainAudio active");
    pthread_mutex_unlock(&g_m);
}

void audio_track_changed(void)
{
    if (g_quiet.on == QUIET_SKIP)
        say("audio: new track reported (%lld ms after the key)", ms_now() - g_quiet.since);
}

void audio_set_playing(int playing)
{
    pthread_mutex_lock(&g_m);
    {
        const int was = audio_playing;
        audio_playing = playing;
        if (g_quiet.on == QUIET_PAUSE && !playing)
            g_quiet.saw_paused = 1;
        else if (g_quiet.on == QUIET_PAUSE && playing && g_quiet.saw_paused)
            quiet_end("playing again");
        else if (g_opt.wireless && !g_quiet.on && was && !playing) {
            /* Paused via CarPlay screen / iPhone: flush buffered audio at once and ignore the ~7 s of trailing
             * packets the iPhone sends before TEARDOWN so pause is responsive and the queue does not balloon. */
            const unsigned n = g_q[Q_MEDIA].count;
            g_q[Q_MEDIA].rd = g_q[Q_MEDIA].count = 0;
            g_q[Q_MEDIA].waiting = 1;
            g_quiet.on = QUIET_PAUSE;
            g_quiet.saw_paused = 1;
            g_quiet.since = ms_now();
            g_quiet.ignored = 0;
            ++g_quiet.gen;
            say("audio: paused on iPhone / screen: %u queued media frames dropped", n);
        }
    }
    pthread_mutex_unlock(&g_m);
}

/* with g_m held: whether arriving media is ignored now */
static int media_quiet(void)
{
    if (g_quiet.on == QUIET_PAUSE && !g_quiet.saw_paused && ms_now() - g_quiet.since > 1500)
        quiet_end("no pause reported");
    else if (g_quiet.on == QUIET_SKIP && ms_now() - g_quiet.since >= (long long)g_quiet.skip_ms)
        quiet_end("the iPhone's audio lead passed");
    if (g_quiet.on)
        ++g_quiet.ignored;
    return g_quiet.on;
}

static void wav_header(FILE* f, int rate, int channels, unsigned bytes)
{
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    put32le(h + 4, 36 + bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32le(h + 16, 16);
    put16le(h + 20, 1);
    put16le(h + 22, (unsigned)channels);
    put32le(h + 24, (unsigned)rate);
    put32le(h + 28, (unsigned)(rate * channels * 2));
    put16le(h + 32, (unsigned)channels * 2);
    put16le(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put32le(h + 40, bytes);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, 44, f);
    fseek(f, 0, SEEK_END);
}

/* The call's sound for natp (cp_callshm.h): opened at the start, kept while nbt_carplay runs. */
static struct callshm* g_cs;

static void callshm_open(void)
{
    int fd;
    if (g_cs)
        return;
    fd = shm_open(CALLSHM_NAME, O_RDWR | O_CREAT, 0666);
    if (fd < 0) {
        say("audio: shared memory %s not opened", CALLSHM_NAME);
        return;
    }
    if (ftruncate(fd, sizeof(struct callshm)) == 0) {
        void* m = mmap(0, sizeof(struct callshm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m != MAP_FAILED) {
            g_cs = (struct callshm*)m;
            g_cs->active = 0;
            g_cs->rate = CALLSHM_RATE;
            g_cs->frames = CALLSHM_FRAMES;
            g_cs->version = 1;
            g_cs->magic = CALLSHM_MAGIC;
        }
    }
    close(fd);
    if (!g_cs)
        say("audio: shared memory %s not mapped", CALLSHM_NAME);
}

static void callshm_put(int v)
{
    const uint32_t w = g_cs->wpos;
    g_cs->ring[w & (CALLSHM_FRAMES - 1)] = (int16_t)v;
    __asm__ __volatile__("" ::: "memory");   /* the sample before the position (x86 keeps the store order) */
    g_cs->wpos = w + 1;
}

static void hq_emit(void* q, int l, int r)
{
    q_push((struct queue*)q, l, r);
}

/* one frame at the stream's rate in: frames at the mix rate out. At the mix rate: the frame before this one,
 * unchanged. At another rate: through the polyphase converter (hq_resample.h); a call's stream, or if its table could
 * not be made, by linear interpolation as before. The call ring is always fed at CALLSHM_RATE, the shim's rate. */
static void resample(struct stream* s, struct queue* q, int l, int r)
{
    const int ring = s->call && g_cs;
    if (!s->call && s->rate != RATE && !hqrs_init(&s->hq, (unsigned)s->rate, (unsigned)RATE)) {
        hqrs_push(&s->hq, l, r, hq_emit, q);
        s->prev_l = l;
        s->prev_r = r;
        return;
    }
    if (s->rate == RATE)
        s->pos = 0;   /* the frame before, unchanged, also after a stretch at another rate (it left pos between two) */
    while (s->pos < (unsigned)RATE) {
        const int ol = s->prev_l + (int)((long long)(l - s->prev_l) * s->pos / RATE);
        const int orr = s->prev_r + (int)((long long)(r - s->prev_r) * s->pos / RATE);
        q_push(q, ol, orr);
        if (ring && RATE == (int)CALLSHM_RATE)
            callshm_put((ol + orr) / 2);
        s->pos += (unsigned)s->rate;
    }
    s->pos -= RATE;
    if (ring && RATE != (int)CALLSHM_RATE) {   /* the same sums as above, at the ring's rate */
        while (s->call_pos < CALLSHM_RATE) {
            const int ol = s->prev_l + (int)((long long)(l - s->prev_l) * s->call_pos / (int)CALLSHM_RATE);
            const int orr = s->prev_r + (int)((long long)(r - s->prev_r) * s->call_pos / (int)CALLSHM_RATE);
            callshm_put((ol + orr) / 2);
            s->call_pos += (unsigned)s->rate;
        }
        s->call_pos -= CALLSHM_RATE;
    }
    s->prev_l = l;
    s->prev_r = r;
}

/* Lost packets (wireless media, under g_m): their time is filled, so the sound after them does not come early (a skip) and
 * the queue does not run down packet by packet to a pause. With the sound just heard, backwards (no step at its start) and
 * fading, for one packet; silence for more */
static void conceal(struct stream* s, unsigned lost)
{
    unsigned k, i;
    if (!s->hist_have || lost > 8)
        return;
    for (k = 0; k < lost; ++k)
        for (i = 0; i < CONCEAL_N; ++i) {
            const int g = k ? 0 : (int)(CONCEAL_N - i);
            const short* f = s->hist + 2 * (CONCEAL_N - 1 - i);
            s->cover_l = f[0] * g / CONCEAL_N;
            s->cover_r = f[1] * g / CONCEAL_N;
            resample(s, &g_q[s->queue], s->cover_l, s->cover_r);
        }
    s->blend = BLEND_N;
}

/* AirPlay's request for lost packets: type 85 to the iPhone's control port, the first one's sequence number and how many;
 * each comes back to our control port as type 86, 4 bytes before the packet as it was */
static void ask_again(struct stream* s, const struct net_addr* iphone, unsigned first, unsigned count)
{
    unsigned char b[8] = {0x80, 0xd5, 0, 1, 0, 0, 0, 0};
    struct net_addr to = *iphone;
    if (!s->peer_control || !iphone->port)
        return;
    to.port = s->peer_control;
    b[4] = (unsigned char)(first >> 8);
    b[5] = (unsigned char)first;
    b[6] = (unsigned char)(count >> 8);
    b[7] = (unsigned char)count;
    net_sendto(s->control, b, sizeof(b), &to);
    if (!s->asked)
        say("audio %d: a packet is missing: asked for again (port %u)", s->type, to.port);
    s->asked += count;
}

static void raise_priority_to(int prio)
{
    struct sched_param p;
    int policy;
    pthread_getschedparam(pthread_self(), &policy, &p);
    p.sched_priority = prio;
    pthread_setschedparam(pthread_self(), SCHED_RR, &p);
}

/* Wireless stream 102 (buffered AAC-LC over Wi-Fi) frequently delivers UDP RTP packets out of order by 1..12 packets
 * (car 2026-12-08, carplay-2.log: seq 59952 -> 59941 arriving 6..76 ms late). Without a sequence reorder buffer,
 * late packets were fed backwards into FAAD2 and played scrambled. Hold missing gaps up to 200 ms before advancing
 * (or flush early if the decoded queue runs low) so packets are decoded in exact sequence order. */
#define REORDER_N 64
#define REORDER_MAX_PKT 2048
#define REORDER_WAIT_MS 200

struct reorder_slot {
    int have;
    unsigned short seq;
    unsigned ts;
    int marker;
    unsigned len;
    long long rx_ms;
    unsigned char data[REORDER_MAX_PKT];
};

static int seq_diff(unsigned a, unsigned b)
{
    return (int)(int16_t)((a - b) & 0xffffu);
}

static void process_audio_packet(struct stream* s, short* dec, unsigned char* pcm, unsigned m, unsigned ts,
                                 unsigned seq, int marker, unsigned payload_type)
{
    unsigned i, frames, lost = 0;
    if (g_opt.wireless) {
        if (s->have_last) {
            const unsigned step = (seq - s->last_seq) & 0xffffu;
            const int d = (int)(ts - s->last_ts);
            if (step > 1 && step < 100 && s->last_delta && d == s->last_delta * (int)step) {
                lost = step - 1;
                s->missing += lost;
                if (s->jumps_logged++ < 200)
                    say("audio %d: %u packet(s) lost", s->type, step - 1);
            } else if ((s->last_delta && d != s->last_delta * (int)step) || marker) {
                if (s->jumps_logged++ < 200)
                    say("audio %d: timestamp %u -> %u (%+d, usual %+d), sequence %u -> %u%s", s->type, s->last_ts, ts,
                        d, s->last_delta, s->last_seq, seq, marker ? ", marker" : "");
                if (s->queue == Q_MEDIA && s->last_delta && d != s->last_delta * (int)step && step < 32768u) {
                    pthread_mutex_lock(&g_m);
                    if (g_quiet.on == QUIET_SKIP)
                        quiet_end("timestamp jump (the new track)");
                    pthread_mutex_unlock(&g_m);
                }
            } else if (!s->last_delta && step == 1 && d > 0)
                s->last_delta = d;
        }
        s->last_ts = ts;
        s->last_seq = seq;
        s->have_last = 1;
    }
    if (!s->started) {
        s->started = 1;
        s->first_sample = ts;
        s->origin_ms = ms_now();
        say("audio %d (%s): first packet, %s %u Hz %u channel(s), %u bytes, RTP payload type %u", s->type,
            s->audio_type, codec_name(s->codec), s->rate, s->channels, m, payload_type);
    }
    if (s->dec) {   /* AAC-LC / Opus: s->rate and s->channels become the decoder's output */
        const int k = decoder_run(s->dec, pcm, m, dec, 5760);
        if (k <= 0) {
            if (k < 0 && !s->bad++)
                say("audio %d: %s packet not decoded", s->type, codec_name(s->codec));
            return;
        }
        s->rate = decoder_rate(s->dec);
        s->channels = decoder_channels(s->dec);
        frames = (unsigned)k;
        m = frames * 2u * (unsigned)s->channels;
    } else {
        for (i = 0; i + 1 < m; i += 2) {   /* big-endian samples */
            const unsigned char t = pcm[i];
            pcm[i] = pcm[i + 1];
            pcm[i + 1] = t;
        }
        frames = m / (2u * (unsigned)s->channels);
    }
    if (s->wav) {
        fwrite(s->dec ? (const void*)dec : (const void*)pcm, 1, m & ~1u, s->wav);
        s->wav_bytes += m & ~1u;
    }
    if (s->type == 100) {   /* the CarPlay-only call mode: the ringtone / the voice to their paths (cp_tel.c) */
        const int route = tel_route(s->audio_type);
        const short* in = s->dec ? dec : (const short*)pcm;
        if (s->audio_type && !strcmp(s->audio_type, "telephony")) {   /* where the far end's voice goes, each change
                                                                        * (car 2026-12-12: not heard at times) */
            static int last = -1;
            static const char* const where[] = {"the media mix", "nowhere (no call is left)", "the ring path",
                                                "the call path"};
            if (route != last && route >= 0 && route <= CP_ROUTE_CALL)
                say("audio: telephony voice to %s", where[route]);
            last = route;
        }
        if (route == CP_ROUTE_RING)
            tel_ring_pcm(in, frames, (unsigned)s->channels, (unsigned)s->rate);
        else if (route == CP_ROUTE_CALL)
            tel_call_pcm(in, frames, (unsigned)s->channels, (unsigned)s->rate);
        if (route != CP_ROUTE_MIX)
            frames = 0;   /* on its path, or dropped while the path comes up: never in the media mix */
    }
    if (!s->call && s->rate != RATE)
        (void)hqrs_table((unsigned)s->rate, (unsigned)RATE);   /* made here if new, not under g_m */
    pthread_mutex_lock(&g_m);
    if (s->queue == Q_MEDIA) {
        if (s->quiet_gen != g_quiet.gen) {
            s->quiet_gen = g_quiet.gen;
            s->pos = 0;
            s->call_pos = 0;
            s->prev_l = 0;
            s->prev_r = 0;
            if (s->hq.t)
                hqrs_reset(&s->hq);
        }
        if (media_quiet())
            frames = 0;   /* sent around and after the pause */
        if (lost && frames && s->last_delta == CONCEAL_N)
            conceal(s, lost);
        if (!frames)
            s->hist_have = s->blend = 0;
    }
    for (i = 0; i < frames; ++i) {
        const short* f = s->dec ? dec + i * s->channels : (const short*)(pcm + i * 2 * s->channels);
        int l = f[0], r = s->channels > 1 ? f[1] : f[0];
        if (s->blend) {
            l += (s->cover_l - l) * s->blend / BLEND_N;
            r += (s->cover_r - r) * s->blend / BLEND_N;
            --s->blend;
        }
        if (g_opt.wireless && frames == CONCEAL_N) {
            s->hist[2 * i] = (short)l;
            s->hist[2 * i + 1] = (short)r;
        }
        resample(s, &g_q[s->queue], l, r);
    }
    if (frames)
        s->hist_have = g_opt.wireless && frames == CONCEAL_N;
    if (s->queue == Q_MEDIA)
        q_trim(&g_q[Q_MEDIA]);
    g_q[s->queue].last_in = ms_now();
    pthread_mutex_unlock(&g_m);
}

static long long ro_earliest(const struct reorder_slot* ro)
{
    int i;
    long long best = 0;
    for (i = 0; i < REORDER_N; ++i)
        if (ro[i].have && (!best || ro[i].rx_ms < best))
            best = ro[i].rx_ms;
    return best;
}

static void* stream_thread(void* arg)
{
    struct stream* s = (struct stream*)arg;
    unsigned char p[4096], pcm[4096], nonce[12];
    static short decoded[3][5760 * 2];   /* per stream type: up to 120 ms at 48 kHz, stereo */
    short* dec = decoded[s->type - 100];
    struct net_addr from, iphone;
    long long last_log = ms_now(), asked_at = 0;
    unsigned asked_seq = 0, asked_n = 0, asked_times = 0;   /* the latest request: the first packet, how many */
    struct reorder_slot* ro = 0;
    int ro_have = 0;
    unsigned ro_next = 0, ro_count = 0, ro_reordered = 0, ro_late = 0, last_pt = 0;
    long long ro_gap_since = 0;
    if (g_opt.wireless && s->queue == Q_MEDIA)
        ro = (struct reorder_slot*)calloc(REORDER_N, sizeof(*ro));
    memset(&iphone, 0, sizeof(iphone));
    raise_priority_to(18);   /* above normal apps / video bursts, below the 21 SCHED_RR A2I writers */
    while (!s->closing && !g_stop) {
        /* a TEARDOWN waits for this receive (audio_stream_close), its answer and the iPhone's next SETUP too: at 500 ms
         * the music after a call came that much later (car 2026-12-17) */
        int n = net_recvfrom(s->data, p, sizeof(p), ro && ro_count ? 5 : 50, &from), again = 0;
        const long long now = ms_now();
        if (n > 0)
            iphone = from;
        else if (n == -2 && ro && ro_count && asked_times) {   /* a packet asked for, at the control port */
            /* only one that is still waited for: the answer for a packet that came by itself stays unread until the next
             * request, and was then taken for a new start of the stream (car 2026-12-17: a jerk, sound from 17 s before) */
            int k, got;
            for (k = 0; k < 32 && !again && (got = net_recvfrom(s->control, p, sizeof(p), 2, &from)) >= 0; ++k)
                if (got > 4 + 12 && (p[1] & 0x7f) == 86) {
                    const int d = seq_diff(get16(p + 4 + 2), ro_next);
                    if (d >= 0 && d < REORDER_N) {
                        n = got - 4;
                        memmove(p, p + 4, (size_t)n);
                        again = 1;
                    }
                }
        }
        if (n >= 12 + 16 + 8) {
            unsigned m = (unsigned)n - 12 - 8;
            memset(nonce, 0, 4);
            memcpy(nonce + 4, p + n - 8, 8);
            if (aead_open(s->key, nonce, p + 4, 8, p + 12, m, pcm)) {
                if (!s->bad++)
                    say("audio %d: packet not authentic", s->type);
            } else {
                const unsigned ts = get32(p + 4), seq = get16(p + 2);
                const int marker = p[1] & 0x80;
                const unsigned pt = p[1] & 0x7fu;
                m -= 16;
                ++s->packets;
                last_pt = pt;
                if (!ro || m > REORDER_MAX_PKT) {
                    process_audio_packet(s, dec, pcm, m, ts, seq, marker, pt);
                } else {
                    int diff;
                    if (!ro_have) {
                        ro_next = seq;
                        ro_have = 1;
                    }
                    diff = seq_diff(seq, ro_next);
                    if (diff < -500 || diff > 500) {   /* stream sequence reset: drain buffered slots then re-sync */
                        unsigned k;
                        for (k = 0; k < REORDER_N && ro_count; ++k) {
                            struct reorder_slot* sl = &ro[(ro_next + k) & (REORDER_N - 1)];
                            if (sl->have) {
                                process_audio_packet(s, dec, sl->data, sl->len, sl->ts, sl->seq, sl->marker, last_pt);
                                sl->have = 0;
                                --ro_count;
                            }
                        }
                        ro_next = seq;
                        ro_gap_since = 0;
                        diff = 0;
                    }
                    if (diff < 0) {
                        ++ro_late;   /* late duplicate / already played: never feed backwards into FAAD2 */
                    } else {
                        struct reorder_slot* sl;
                        if (diff >= REORDER_N) {
                            const unsigned target = (seq - (REORDER_N - 1)) & 0xffffu;
                            while (seq_diff(ro_next, target) < 0) {
                                struct reorder_slot* old = &ro[ro_next & (REORDER_N - 1)];
                                if (old->have) {
                                    process_audio_packet(s, dec, old->data, old->len, old->ts, old->seq, old->marker,
                                                         last_pt);
                                    old->have = 0;
                                    --ro_count;
                                }
                                ro_next = (ro_next + 1) & 0xffffu;
                            }
                            ro_gap_since = ro_count ? ro_earliest(ro) : 0;
                        }
                        sl = &ro[seq & (REORDER_N - 1)];
                        if (!sl->have) {
                            s->came += (unsigned)again;
                            sl->have = 1;
                            sl->seq = (unsigned short)seq;
                            sl->ts = ts;
                            sl->marker = marker;
                            sl->len = m;
                            sl->rx_ms = now;
                            memcpy(sl->data, pcm, m);
                            ++ro_count;
                            if (seq == ro_next && ro_count > 1)
                                ++ro_reordered;
                        }
                        if (ro_count && !ro[ro_next & (REORDER_N - 1)].have && !ro_gap_since)
                            ro_gap_since = now;
                    }
                }
            }
        } else if (n < 0 && n != -2) {
            break;
        }
        if (ro && ro_count) {
            while (ro[ro_next & (REORDER_N - 1)].have) {
                struct reorder_slot* sl = &ro[ro_next & (REORDER_N - 1)];
                process_audio_packet(s, dec, sl->data, sl->len, sl->ts, sl->seq, sl->marker, last_pt);
                sl->have = 0;
                --ro_count;
                ro_next = (ro_next + 1) & 0xffffu;
            }
            if (!ro_count) {
                ro_gap_since = 0;
            } else {
                unsigned q_cnt;
                int q_wait;
                pthread_mutex_lock(&g_m);
                q_cnt = g_q[Q_MEDIA].count;
                q_wait = g_q[Q_MEDIA].waiting;
                pthread_mutex_unlock(&g_m);
                if (!ro_gap_since)
                    ro_gap_since = ro_earliest(ro);
                if (asked_times && ((ro_next - asked_seq) & 0xffffu) >= asked_n)
                    asked_times = 0;   /* another gap */
                /* not at once: packets overtake each other by some ms; then again 50 ms later, three times at most */
                if (asked_times < 3 && now - (asked_times ? asked_at : ro_gap_since) >= (asked_times ? 50 : 10)) {
                    unsigned k = 1;
                    while (k < REORDER_N && !ro[(ro_next + k) & (REORDER_N - 1)].have)
                        ++k;
                    ask_again(s, &iphone, ro_next, k);
                    asked_seq = ro_next;
                    asked_n = k;
                    asked_at = now;
                    ++asked_times;
                }
                if (now - ro_gap_since >= REORDER_WAIT_MS ||
                    (!q_wait && q_cnt < (unsigned)RATE / 8 && now - ro_gap_since >= 40)) {
                    while (ro_count && !ro[ro_next & (REORDER_N - 1)].have)
                        ro_next = (ro_next + 1) & 0xffffu;
                    while (ro[ro_next & (REORDER_N - 1)].have) {
                        struct reorder_slot* sl = &ro[ro_next & (REORDER_N - 1)];
                        process_audio_packet(s, dec, sl->data, sl->len, sl->ts, sl->seq, sl->marker, last_pt);
                        sl->have = 0;
                        --ro_count;
                        ro_next = (ro_next + 1) & 0xffffu;
                    }
                    ro_gap_since = ro_count ? ro_earliest(ro) : 0;
                }
            }
        }
        if (now - last_log > 30000) {
            last_log = now;
            if (ro)
                say("audio %d: %llu packets, %llu not authentic, %u reordered, %u late, %u asked for again, %u of them came, "
                    "%u lost", s->type, s->packets, s->bad, ro_reordered, ro_late, s->asked, s->came, s->missing);
            else
                say("audio %d: %llu packets, %llu not authentic", s->type, s->packets, s->bad);
        }
    }
    free(ro);
    return 0;
}

int audio_stream_open(int type, const char* audio_type, unsigned long long format, unsigned long long connection,
                      const unsigned char key[32], unsigned short* data_port, unsigned short* control_port)
{
    struct stream* s;
    if (type < 100 || type > 102)
        return -1;
    audio_stream_close(type);
    s = &g_s[type - 100];
    memset(s, 0, sizeof(*s));
    s->type = type;
    snprintf(s->audio_type, sizeof(s->audio_type), "%s", audio_type);
    s->format = format;
    s->connection = connection;
    if (audio_format(format, &s->codec, &s->rate, &s->channels)) {
        say("audio %d (%s): format 0x%llx not taken", type, audio_type, format);
        return -1;
    }
    if (s->codec != CODEC_LPCM && !(s->dec = decoder_open(s->codec, s->rate, s->channels))) {
        say("audio %d (%s): no %s decoder for %d Hz %d channel(s)", type, audio_type, codec_name(s->codec), s->rate,
            s->channels);
        return -1;
    }
    if (s->dec) {
        s->rate = decoder_rate(s->dec);
        s->channels = decoder_channels(s->dec);
    }
    if (s->rate != RATE && !hqrs_table((unsigned)s->rate, (unsigned)RATE))
        say("audio %d (%s): %d Hz to %d Hz by linear interpolation (no filter table)", type, audio_type, s->rate, RATE);
    s->queue = (type == 100 || type == 102) && !strcmp(audio_type, "media") ? Q_MEDIA : Q_PROMPT;
    memcpy(s->key, key, 32);
    s->data = net_udp(0, &s->data_port);
    s->control = net_udp(0, &s->control_port);
    if (s->data < 0 || s->control < 0) {
        net_close(s->data);
        net_close(s->control);
        decoder_close(s->dec);
        s->dec = 0;
        return -1;
    }
    /* the call's stream as it came, while /fs/ram3/nbt-cp-dump-call exists (a WAV in /fs/ram3: to tell the iPhone's
     * sound from ours) */
    if (g_opt.audio_dump || (!strcmp(audio_type, "telephony") && access("/fs/ram3/nbt-cp-dump-call", F_OK) == 0)) {
        char path[300];
        snprintf(path, sizeof(path), "%s/carplay-%d-%s-%lld.wav", g_opt.audio_dump ? g_opt.audio_dump : "/fs/ram3", type,
                 audio_type, ms_now());
        s->wav = fopen(path, "wb");
        if (s->wav)
            wav_header(s->wav, s->rate, s->channels, 0);
    }
    if (g_opt.wireless && s->queue == Q_MEDIA) {
        /* Fresh wireless media stream (after >7 s pause TEARDOWN -> SETUP): clear any leftover QUIET_PAUSE and arm a
         * one-shot 500 ms startup preroll so iOS's 300..500 ms post-SETUP gap does not cause an initial hiccup. */
        pthread_mutex_lock(&g_m);
        if (g_quiet.on == QUIET_PAUSE)
            quiet_end("new media stream");
        g_q[Q_MEDIA].rd = g_q[Q_MEDIA].count = 0;
        g_q[Q_MEDIA].waiting = 1;
        g_q[Q_MEDIA].start_reserve = RATE / 2;
        ++g_quiet.gen;
        pthread_mutex_unlock(&g_m);
    }
    if (pthread_create(&s->thread, 0, stream_thread, s)) {
        net_close(s->data);
        net_close(s->control);
        decoder_close(s->dec);
        s->dec = 0;
        return -1;
    }
    s->on = 1;
    tel_stream(audio_type, 1);
    if (!strcmp(audio_type, "telephony")) {
        s->call = 1;
        if (g_cs) {
            /* the shim starts 40 ms behind the newest sample: silence there, not the end of the last call (user
             * 2026-12-01: heard very shortly when the next call began) */
            memset(g_cs->ring, 0, sizeof(g_cs->ring));
            g_cs->active = 1;
        }
        ++g_calls;
    }
    *data_port = s->data_port;
    *control_port = s->control_port;
    say("audio %d (%s): %s %u Hz, %u channel(s) -> %s, ports %u / %u", type, audio_type, codec_name(s->codec),
        s->rate, s->channels, s->queue == Q_MEDIA ? "media" : "prompts", s->data_port, s->control_port);
    return 0;
}

void audio_stream_control(int type, unsigned short port)
{
    if (type >= 100 && type <= 102 && g_s[type - 100].on)
        g_s[type - 100].peer_control = port;
}

/* Music after the iPhone's call (user 2026-12-01): iOS pauses it for the call and resumes it itself, but the YouTube app
 * sometimes stays paused. So if the music played when the call began (the iPhone reports the call before its pause for
 * it, car 2026-12-01; music paused before the call is left paused), an explicit Play (media HID 1: nothing happens if
 * it plays already) goes 2 s after the call's end (iOS resumed about 1.5 s after it, car 2026-12-01) unless it plays
 * again by then.
 * Car 2026-12-03, five calls: after outgoing ones that Play worked; after incoming ones it was ignored twice (2 s and
 * 4 s), and once the iPhone resumed the music and paused it again 0.6 s later; the driver's play / pause (the HID's
 * play and pause together) 20 s later worked. So the tries go on longer, 2, 4, 7, 10 and 15 s after the end, the
 * first a Play, the later ones the driver's play / pause (sent only while the iPhone reports paused, so it plays),
 * each only while not playing, and none after a media key of the driver's (audio_key_ms) since the call's end. */
volatile long long audio_key_ms;

static void* call_play_thread(void* arg)
{
    static const unsigned waits[] = {2000, 2000, 3000, 3000, 5000};
    const unsigned gen = (unsigned)(size_t)arg;
    const long long end = ms_now();
    unsigned tries;
    for (tries = 1; tries <= sizeof(waits) / sizeof(waits[0]); ++tries) {
        sleep_ms(waits[tries - 1]);
        if (gen != g_call_gen)
            return 0;   /* another call began */
        if (audio_key_ms > end) {
            say("audio: after the call: a media key of the driver's, no more play from us");
            return 0;
        }
        if (audio_playing) {
            say("audio: after the call: music plays%s", tries == 1 ? " (the iPhone resumed it)" : "");
            return 0;
        }
        input_media_key(tries == 1 ? 1 : 3);
        say("audio: after the call: music did not play again, %s sent (%u)", tries == 1 ? "play" : "play / pause",
            tries);
    }
    say("audio: after the call: music still paused, left so");
    return 0;
}

void audio_call_state(int on)
{
    pthread_t t;
    if (on && !g_call_on) {
        g_call_on = 1;
        ++g_call_gen;
        g_call_played = audio_playing;
        say("audio: a call: %s", g_call_played ? "music was playing (played again after it if the iPhone does not)"
                                                : "no music was playing");
    } else if (!on && g_call_on) {
        g_call_on = 0;
        if (g_call_played && pthread_create(&t, 0, call_play_thread, (void*)(size_t)g_call_gen) == 0)
            pthread_detach(t);
        g_call_played = 0;
    }
}

void audio_stream_close(int type)
{
    int i;
    for (i = 0; i < 3; ++i) {
        struct stream* s = &g_s[i];
        if (!s->on || (type >= 0 && s->type != type))
            continue;
        s->closing = 1;
        pthread_join(s->thread, 0);
        net_close(s->data);
        net_close(s->control);
        if (s->wav) {
            wav_header(s->wav, s->rate, s->channels, s->wav_bytes);
            fclose(s->wav);
        }
        decoder_close(s->dec);
        s->dec = 0;
        say("audio %d (%s): closed after %llu packets", s->type, s->audio_type, s->packets);
        tel_stream(s->audio_type, 0);
        if (!strcmp(s->audio_type, "telephony") && g_calls > 0)
            --g_calls;
        if (!g_calls && g_cs)
            g_cs->active = 0;
        pthread_mutex_lock(&g_m);
        if (g_q[s->queue].count)
            g_q[s->queue].waiting = 0;   /* the rest plays even if shorter than the reserve */
        pthread_mutex_unlock(&g_m);
        s->on = 0;
    }
}

void audio_feedback(struct bp* streams, unsigned long long ntp)
{
    int i;
    for (i = 0; i < 3; ++i) {
        const struct stream* s = &g_s[i];
        struct bp* e;
        if (!s->on)
            continue;
        e = bp_add(streams, bp_dict());
        bp_set(e, "type", bp_int(s->type));
        bp_set(e, "sampleRate", bp_int(s->rate));
        if (s->started) {
            const long long elapsed = ms_now() - s->origin_ms;
            bp_set(e, "streamConnectionID", bp_uint(s->connection));
            bp_set(e, "timestamp", bp_uint(ntp));
            bp_set(e, "timestampRawNs", bp_int(ms_now() * 1000000LL));
            bp_set(e, "sampleTime", bp_uint((s->first_sample + (unsigned long long)elapsed * (unsigned)s->rate / 1000) &
                                            0xffffffffULL));
        }
    }
}

/* ---- the outputs ----
 * F3 (user 2026-12-04/06, OrpheeGT's finding): our music plays as main source f3, iDrive's Online Entertainment 1,
 * instead of f6 (GitHub issue #73: in cars with rear-seat screens f6 belongs to the rear and the car refuses it, so no
 * music). f3 plays io-amp input input_multich_0, which takes 8 channels, 16-bit, 44.1 kHz: left on channel 0, right on
 * 1, zeros on 2..7, in 4096-byte buffers (256 frames, 5.8 ms; 11 in flight = about 64 ms of reserve as before, 3 if the
 * input refuses 11). Only the first program to open that input is heard: it is opened at the session start and kept
 * open, and nbt_knob asks for f3 only once /fs/ram3/nbt-cp-out-open says so. The mix runs at this output's rate
 * (g_rate, above). The car accepted f3 on 2026-11-18 (no OE coding). */
#define MULTI_RATE 44100
#define MULTI_CHANNELS 8
#define OUT_OPEN_FLAG "/fs/ram3/nbt-cp-out-open"   /* the main output is open: nbt_knob asks for f3 after it */
#define OUT_WANT_FLAG "/fs/ram3/nbt-cp-out-want"   /* nbt_knob asks us to open input_multich_0 before switching to f3 */
#define AUX_SOURCE_FILE "/fs/ram3/nbt-cp-auxsource"

struct out {
    const char* name;
    char endpoint[48];
    void* h;
    unsigned primed;
    long long last_write, package_ms;
    int multich;                   /* input_multich_0 (f3): 8 channels at 44.1 kHz, else 2 at 48 kHz */
    unsigned rate, frame_bytes, buffers;
};

static struct a2i g_a2i;
static struct out g_main = {"main", "", 0, 0, 0, 0, 0, 0, 0, 0}, g_prompt = {"prompt", "", 0, 0, 0, 0, 0, 0, 0, 0};
static pthread_t g_main_thread, g_prompt_thread;
static int g_running, g_prompt_on;
static volatile int g_audio_stop;
static int g_elsewhere, g_ready;   /* prompts to the prompt output / b8 is built; under g_m */
static double g_duck = 1.0;

static int out_open_with(struct out* o, unsigned buffers)
{
    struct a2i_config c;
    int r;
    memset(&c, 0, sizeof(c));
    o->multich = strstr(o->endpoint, "multich") != 0;
    o->rate = o->multich ? MULTI_RATE : STEREO_RATE;
    o->frame_bytes = (o->multich ? MULTI_CHANNELS : 2) * 2;
    o->buffers = buffers;
    c.magic = 0x02000000;
    c.direction = 0;
    c.one = 1;
    c.buffers = buffers;
    c.buffer_bytes = 4096;
    c.channels = o->multich ? MULTI_CHANNELS : 2;
    c.bytes_per_sample = 2;
    c.rate = o->rate;
    c.endpoint = o->endpoint;
    c.interleaved = 1;
    c.cookie = 0x05555555;
    c.timeout_ms = 2000;
    o->h = 0;
    o->primed = 0;
    o->last_write = 0;
    r = g_a2i.open(&o->h, &c);
    if (r || !o->h) {
        say("audio: %s output %s (%u x 4096 bytes, %u ch %u Hz): open failed (%d %s)", o->name, o->endpoint, buffers,
            c.channels, o->rate, r, g_a2i.error ? g_a2i.error(r) : "");
        o->h = 0;
        return -1;
    }
    o->package_ms = 4096 / o->frame_bytes * 1000 / o->rate;
    if (o->package_ms < 1)
        o->package_ms = 1;
    say("audio: %s output %s open (%u x 4096 bytes, %u ch %u Hz)", o->name, o->endpoint, buffers, c.channels, o->rate);
    return 0;
}

static int out_open(struct out* o)
{
    if (strstr(o->endpoint, "multich"))   /* f3, see above */
        return out_open_with(o, 11) && out_open_with(o, 3) ? -1 : 0;
    return out_open_with(o, 3);
}

static void out_close(struct out* o)
{
    if (o->h) {
        g_a2i.close(&o->h);
        o->h = 0;
        say("audio: %s output closed", o->name);
    }
}

static void clamp(int* v)
{
    if (*v > 32767)
        *v = 32767;
    else if (*v < -32768)
        *v = -32768;
}

/* "Audio gain" (Advanced, user 2026-12-06; range -24 .. +24 dB and live scroll 2026-12-08): audio-gain in the package,
 * in dB (-24 .. +24 in 3 dB steps; none = 0 dB, the level as before), plus /fs/ram3/nbt-cp-gain in RAM while the
 * driver turns the gauge (polled every 50 ms outside the audio threads for real-time feedback). It scales the mixed
 * output (media and prompts, not calls, which go through the car's own call path) at once.
 *
 * Stereo-linked 2-band loudness maximizer (2026-12-08):
 *   - Below / at 0 dB: pure linear scaling with 20 ms click-free smoothing (0.00 dB flat, 0% distortion).
 *   - Above 0 dB: a pure look-ahead peak limiter cancels out positive gain on mastered music whose peaks already sit
 *     near 0 dBFS (G * CEIL / (peak * G) == CEIL / peak). Splitting into bass (< 250 Hz) and mids/highs (> 250 Hz)
 *     via an exact 2nd-order Linkwitz-Riley crossover (LP + (-HP) = exact 0.0000 dB flat all-pass), compressing each
 *     band stereo-linked at 2:1 above threshold with instant attack / 40 ms release, applying smooth tanh saturation
 *     per band (20k bass / 24k highs) and a -0.34 dBFS (31500) output ceiling raises perceived loudness cleanly at
 *     every +3 dB step from 0 to +24 dB while cutting bass-on-vocal intermodulation distortion ~8-15x compared to a
 *     wideband waveshaper. */
#define GAIN_FILE "/var/opt/hmi/data/rw/NbtAppleCarplayRT/audio-gain"
#define GAIN_LIVE "/fs/ram3/nbt-cp-gain"
static const int k_gain_q12[17] = {
    258, 365, 516, 728, 1029, 1453, 2053, 2900, 4096,
    5786, 8173, 11544, 16306, 23034, 32536, 45958, 64917
};   /* 10^(dB/20) x 4096, -24 .. +24 dB */
static volatile int g_gain_q12 = 4096;

/* LR2 crossover at 250 Hz / 48 kHz (Direct Form II Transposed; LP + (-HP) is 0.0000 dB flat, a first-order all-pass:
 * the bands of the limiter above 0 dB) */
#define LR2_B0L  0.000259224668422
#define LR2_B1L  0.000518449336843
#define LR2_B2L  0.000259224668422
#define LR2_B0H  0.968058313599221
#define LR2_B1H -1.936116627198442
#define LR2_B2H  0.968058313599221
#define LR2_A1  -1.935598177861599
#define LR2_A2   0.936635076535285
#define LIM_CEIL 31500.0   /* -0.34 dBFS headroom for 48 -> 44.1 kHz resampler + DAC */
#define LIM_WARM 960       /* frames the crossover runs before the gain may pass 1 (20 ms: 31 of its time constants) */

struct gain_lim {
    int inited;
    int warm;   /* frames the crossover has run since it was last at rest */
    double ll1, ll2, lh1, lh2;
    double rl1, rl2, rh1, rh2;
    double env_l, env_h;
    double gain_smooth;
};

static struct gain_lim g_main_lim, g_prompt_lim;

static void lim_reset(struct gain_lim* lim, double init_gain)
{
    memset(lim, 0, sizeof(*lim));
    lim->gain_smooth = init_gain > 0.0 ? init_gain : 1.0;
    lim->inited = 1;
}

static double lim_softclip(double x, double ceil, double knee)
{
    const double t = knee * ceil;
    const double r = ceil - t;
    const double a = x < 0.0 ? -x : x;
    double u, u2, y;
    if (a <= t)
        return x;
    u = (a - t) / r;
    if (u >= 3.0)
        y = ceil;
    else {
        u2 = u * u;
        y = t + r * (u * (27.0 + u2) / (27.0 + 9.0 * u2));
    }
    return x < 0.0 ? -y : y;
}

static void lim_process(struct gain_lim* lim, int* l, int* r, int gain_q12)
{
    const double target_g = (double)gain_q12 / 4096.0;
    const double in_l = (double)(*l), in_r = (double)(*r);
    double l_lp, l_hp, r_lp, r_hp, fl, fr;
    if (!lim->inited)
        lim_reset(lim, target_g);
    lim->gain_smooth += (target_g - lim->gain_smooth) * (1.0 / 960.0);
    if (fabs(target_g - lim->gain_smooth) < 1e-7)
        lim->gain_smooth = target_g;   /* the glide ends on the setting itself: x1.0 exactly at 0 dB */
    /* At 1 and below the sound is only scaled (2026-12-13): at 0 dB every sample leaves as it came, no all-pass
     * (LP + (-HP) turned the highs over: -90 degrees at 230 Hz, -180 towards 20 kHz), and the crossover rests (it used
     * to run all the time). When the setting goes above 0 dB it starts from rest and runs LIM_WARM frames with the gain
     * held at 1 before the gain may pass 1, so its state is settled by then. Above 1 the dry part of the blend is the
     * input as well, so going past 0 dB the sound crosses over to the limiter within the gain's 20 ms glide. */
    if (target_g <= 1.0 && lim->gain_smooth <= 1.0) {
        if (lim->warm) {
            lim->ll1 = lim->ll2 = lim->lh1 = lim->lh2 = 0.0;
            lim->rl1 = lim->rl2 = lim->rh1 = lim->rh2 = 0.0;
            lim->warm = 0;
        }
        lim->env_l *= (1.0 - 1.0 / 1920.0);
        lim->env_h *= (1.0 - 1.0 / 1920.0);
        if (lim->gain_smooth == 1.0)
            return;   /* x 1: the samples as they are (and no float to int, two x87 control word switches each) */
        fl = in_l * lim->gain_smooth;
        fr = in_r * lim->gain_smooth;
        *l = (int)(fl >= 0.0 ? fl + 0.5 : fl - 0.5);
        *r = (int)(fr >= 0.0 ? fr + 0.5 : fr - 0.5);
        return;
    }
    if (lim->warm < LIM_WARM) {
        ++lim->warm;
        if (lim->gain_smooth > 1.0)
            lim->gain_smooth = 1.0;   /* held at 1 while the crossover settles */
    }
    l_lp = LR2_B0L * in_l + lim->ll1;
    lim->ll1 = LR2_B1L * in_l - LR2_A1 * l_lp + lim->ll2;
    lim->ll2 = LR2_B2L * in_l - LR2_A2 * l_lp;
    l_hp = -(LR2_B0H * in_l + lim->lh1);
    lim->lh1 = LR2_B1H * in_l + LR2_A1 * l_hp + lim->lh2;
    lim->lh2 = LR2_B2H * in_l + LR2_A2 * l_hp;
    r_lp = LR2_B0L * in_r + lim->rl1;
    lim->rl1 = LR2_B1L * in_r - LR2_A1 * r_lp + lim->rl2;
    lim->rl2 = LR2_B2L * in_r - LR2_A2 * r_lp;
    r_hp = -(LR2_B0H * in_r + lim->rh1);
    lim->rh1 = LR2_B1H * in_r + LR2_A1 * r_hp + lim->rh2;
    lim->rh2 = LR2_B2H * in_r + LR2_A2 * r_hp;
    if (lim->gain_smooth <= 1.0) {
        lim->env_l *= (1.0 - 1.0 / 1920.0);
        lim->env_h *= (1.0 - 1.0 / 1920.0);
        fl = in_l * lim->gain_smooth;
        fr = in_r * lim->gain_smooth;
    } else {
        const double g = lim->gain_smooth;
        const double xl_l = l_lp * g, xl_r = r_lp * g;
        const double xh_l = l_hp * g, xh_r = r_hp * g;
        const double al_l = fabs(xl_l), al_r = fabs(xl_r);
        const double ah_l = fabs(xh_l), ah_r = fabs(xh_r);
        const double al = al_l > al_r ? al_l : al_r;
        const double ah = ah_l > ah_r ? ah_l : ah_r;
        double gl, gh, bl_l, bl_r, bh_l, bh_r, ml, mr;
        if (al > lim->env_l)
            lim->env_l = al;
        else
            lim->env_l += (al - lim->env_l) * (1.0 / 1920.0);   /* 40 ms release at 48 kHz */
        if (ah > lim->env_h)
            lim->env_h = ah;
        else
            lim->env_h += (ah - lim->env_h) * (1.0 / 1920.0);
        gl = lim->env_l > 16000.0 ? sqrt(16000.0 / lim->env_l) : 1.0;
        gh = lim->env_h > 16000.0 ? sqrt(16000.0 / lim->env_h) : 1.0;
        bl_l = lim_softclip(xl_l * gl, 20000.0, 0.60);
        bl_r = lim_softclip(xl_r * gl, 20000.0, 0.60);
        bh_l = lim_softclip(xh_l * gh, 24000.0, 0.65);
        bh_r = lim_softclip(xh_r * gh, 24000.0, 0.65);
        ml = lim_softclip(bl_l + bh_l, LIM_CEIL, 0.82);
        mr = lim_softclip(bl_r + bh_r, LIM_CEIL, 0.82);
        if (g < 1.25) {
            const double wet = (g - 1.0) * 4.0;
            const double dl = lim_softclip(in_l * g, LIM_CEIL, 0.85);
            const double dr = lim_softclip(in_r * g, LIM_CEIL, 0.85);
            fl = dl + (ml - dl) * wet;
            fr = dr + (mr - dr) * wet;
        } else {
            fl = ml;
            fr = mr;
        }
    }
    *l = (int)(fl >= 0.0 ? fl + 0.5 : fl - 0.5);
    *r = (int)(fr >= 0.0 ? fr + 0.5 : fr - 0.5);
}

/* every 50 ms from nbt_carplay's watch thread: checks RAM live-scroll override first, falls back to flash every 1 s */
void audio_gain_poll(void)
{
    static long long next_live, next_flash;
    static int last = 4096, was_live = 0;
    const long long now = ms_now();
    char b[16];
    int n, g = 4096, db = 0, have = 0;
    if (now < next_live)
        return;
    next_live = now + 50;
    nbt_sound_look();
    n = file_read(GAIN_LIVE, b, sizeof(b) - 1);
    if (n > 0) {
        was_live = 1;
        have = 1;
    } else if (was_live || now >= next_flash) {
        was_live = 0;
        next_flash = now + 1000;
        n = file_read(GAIN_FILE, b, sizeof(b) - 1);
        have = 1;
    }
    if (!have)
        return;
    if (n > 0) {
        b[n] = 0;
        db = atoi(b);
        if (db < -24)
            db = -24;
        if (db > 24)
            db = 24;
        g = k_gain_q12[(db + 25) / 3];
    }
    if (g != last) {
        say("audio: level x%.2f (%d dB in the settings)", g / 4096.0, n > 0 ? db : 0);
        last = g;
    }
    g_gain_q12 = g;
}

static void mix_main(short* o, unsigned frames)
{
    unsigned i;
    const int gain = g_gain_q12;
    pthread_mutex_lock(&g_m);
    for (i = 0; i < frames; ++i) {
        int ml = 0, mr = 0, pl = 0, pr = 0, l, r;
        const int m = q_take(&g_q[Q_MEDIA], &ml, &mr);
        const int p = !g_elsewhere && q_take(&g_q[Q_PROMPT], &pl, &pr);
        if (p && g_duck > 0.25)
            g_duck -= 1.0 / 2400;
        else if (!p && g_duck < 1.0) {
            g_duck += 1.0 / 24000;
            if (g_duck > 1.0)
                g_duck = 1.0;   /* exactly 1, whatever the rounding of the steps (6e-13 above on a PC) */
        }
        if (m && !g_calls) {
            if (g_media_cut) {
                g_media_cut = 0;
                g_m_fade = 0.0;
                g_m_tail_l = g_m_last_l;
                g_m_tail_r = g_m_last_r;
            }
            if (g_m_fade < 1.0) {
                g_m_fade += 1.0 / 192.0;   /* 4 ms click-free fade-in / crossfade */
                if (g_m_fade > 1.0)
                    g_m_fade = 1.0;
            }
            g_m_last_l = (double)ml * g_m_fade + g_m_tail_l * (1.0 - g_m_fade);
            g_m_last_r = (double)mr * g_m_fade + g_m_tail_r * (1.0 - g_m_fade);
        } else {
            g_m_fade = 0.0;
            g_m_last_l *= 0.985;   /* smooth ~1.4 ms decay on underrun / skip instead of a step click */
            g_m_last_r *= 0.985;
            if (fabs(g_m_last_l) < 1.0)
                g_m_last_l = 0.0;
            if (fabs(g_m_last_r) < 1.0)
                g_m_last_r = 0.0;
            g_m_tail_l = g_m_last_l;
            g_m_tail_r = g_m_last_r;
        }
        if (m && !g_calls && g_m_fade == 1.0 && g_duck == 1.0) {
            l = ml + pl;   /* what the line below gives then (x 1.0 + tail x 0.0), without two float to int */
            r = mr + pr;
        } else {
            l = (int)(g_m_last_l * g_duck) + pl;
            r = (int)(g_m_last_r * g_duck) + pr;
        }
        lim_process(&g_main_lim, &l, &r, gain);
        clamp(&l);
        clamp(&r);
        o[2 * i] = (short)l;
        o[2 * i + 1] = (short)r;
    }
    pthread_mutex_unlock(&g_m);
}

static void mix_prompt(short* o, unsigned frames)
{
    unsigned i;
    const int gain = g_gain_q12;
    pthread_mutex_lock(&g_m);
    for (i = 0; i < frames; ++i) {
        int l = 0, r = 0;
        if (g_elsewhere && g_ready)
            q_take(&g_q[Q_PROMPT], &l, &r);
        lim_process(&g_prompt_lim, &l, &r, gain);
        clamp(&l);
        clamp(&r);
        o[2 * i] = (short)l;
        o[2 * i + 1] = (short)r;
    }
    pthread_mutex_unlock(&g_m);
}

/* one buffer: wait until the input wants it, fill, hand it over; 0 = nothing done. The first buffers are filled at once
 * (2, as before; with more than 3 in flight, all but one: f3's 11), then one per package time. */
static int pump(struct out* o, void (*fill)(short*, unsigned))
{
    void* b = 0;
    size_t size = 0;
    int r;
    if (o->primed >= (o->buffers > 3 ? o->buffers - 1 : 2)) {
        const long long due = o->last_write + o->package_ms - 2, now = ms_now();
        if (due - now > 1) {
            sleep_ms((unsigned)(due - now));
            return 0;
        }
        if (g_a2i.notification(o->h) != 0) {
            sleep_ms(1);
            return 0;
        }
    }
    r = g_a2i.buffer(o->h, &b, &size);
    if (r || !b || !size) {
        sleep_ms(2);
        return 0;
    }
    fill((short*)b, (unsigned)(size / o->frame_bytes));
    if (!g_calls)   /* the web page's copy, only while somebody listens there; never a call */
        nbt_sound_put(o == &g_prompt ? NBT_SOUND_PROMPT : NBT_SOUND_MAIN, (const int16_t*)b, (unsigned)(size / o->frame_bytes),
                      o->frame_bytes / 2, o->rate);
    r = g_a2i.write(o->h, b, size, 0);
    if (r) {
        say("audio: %s output: write failed (%d)", o->name, r);
        sleep_ms(20);
        return 0;
    }
    ++o->primed;
    o->last_write = ms_now();
    return 1;
}

static void raise_priority(void)
{
    raise_priority_to(21);   /* above the normal applications, as aa_media_out */
}

/* An output at another rate than the mix: the stereo mix through the polyphase converter (hq_resample.h; linear
 * interpolation if its table could not be made), taken 64 frames ahead; at the mix's own rate (pos stays 0) every
 * frame as it is. The main output on input_multich_0 (f3) takes 8 channels (L, R, 6 zeros) at 44.1 kHz; the prompt
 * output is stereo at 48 kHz. */
struct rate_step {
    double pos;
    int pl, pr, cl, cr, started;
    short blk[2 * 64];
    unsigned n, i;
    struct hqrs hq;
};
struct rs_source {
    struct rate_step* rs;
    void (*mix)(short*, unsigned);
};
static struct rate_step g_rs, g_prompt_rs;

static void rs_next(struct rate_step* rs, void (*mix)(short*, unsigned), int* l, int* r)
{
    if (rs->i >= rs->n) {
        mix(rs->blk, 64);
        rs->n = 64;
        rs->i = 0;
    }
    *l = rs->blk[2 * rs->i];
    *r = rs->blk[2 * rs->i + 1];
    ++rs->i;
}

static void rs_pull_next(void* src, int* l, int* r)
{
    const struct rs_source* s = (const struct rs_source*)src;
    rs_next(s->rs, s->mix, l, r);
}

static void rs_fill(struct rate_step* rs, void (*mix)(short*, unsigned), unsigned out_rate, unsigned channels, short* o,
                    unsigned frames)
{
    const double step = (double)RATE / out_rate;
    unsigned k, ch;
    if (out_rate != (unsigned)RATE && !hqrs_init(&rs->hq, (unsigned)RATE, out_rate)) {
        struct rs_source src;
        src.rs = rs;
        src.mix = mix;
        for (k = 0; k < frames; ++k) {
            short* f = o + channels * k;
            int l, r;
            hqrs_pull(&rs->hq, rs_pull_next, &src, &l, &r);
            f[0] = (short)l;
            f[1] = (short)r;
            for (ch = 2; ch < channels; ++ch)
                f[ch] = 0;
        }
        return;
    }
    if (!rs->started) {
        rs_next(rs, mix, &rs->pl, &rs->pr);
        rs_next(rs, mix, &rs->cl, &rs->cr);
        rs->pos = 0;
        rs->started = 1;
    }
    for (k = 0; k < frames; ++k) {
        short* f = o + channels * k;
        while (rs->pos >= 1.0) {
            rs->pl = rs->cl;
            rs->pr = rs->cr;
            rs_next(rs, mix, &rs->cl, &rs->cr);
            rs->pos -= 1.0;
        }
        f[0] = (short)(rs->pl + (int)((rs->cl - rs->pl) * rs->pos));
        f[1] = (short)(rs->pr + (int)((rs->cr - rs->pr) * rs->pos));
        for (ch = 2; ch < channels; ++ch)
            f[ch] = 0;
        rs->pos += step;
    }
}

static void fill_multi(short* o, unsigned frames)
{
    rs_fill(&g_rs, mix_main, MULTI_RATE, MULTI_CHANNELS, o, frames);
}

static void fill_prompt(short* o, unsigned frames)   /* only with the mix at another rate than STEREO_RATE */
{
    rs_fill(&g_prompt_rs, mix_prompt, STEREO_RATE, 2, o, frames);
}

static int car_source(void);

/* input_multich_0 is shared with Music Collection (HDD) / CD / USB and io-amp only plays the first client to open it.
 * Keep it open only while f3 is active or nbt_knob is switching to f3 (OUT_WANT_FLAG), so HDD playback is never muted. */
static int main_wanted(void)
{
    int src;
    if (!g_main.multich)
        return 1;
    if (access(OUT_WANT_FLAG, F_OK) == 0)
        return 1;
    src = car_source();
    if (src == (int)g_opt.aux_source)
        return 1;
    if (src == -1 && access(AUX_SOURCE_FILE, F_OK) != 0)
        return 1;   /* standalone run without nbt_knob */
    return 0;
}

static void* main_thread(void* arg)
{
    long long next = ms_now() + 30000, next_want = 0, retry_open = 0;
    void (*fill)(short*, unsigned) = g_main.multich ? fill_multi : mix_main;
    static short discard[2 * 960];   /* 20 ms at 48 kHz, the highest mix rate */
    (void)arg;
    raise_priority();
    while (!g_audio_stop) {
        const long long now = ms_now();
        if (g_main.multich && now >= next_want) {
            const int want = main_wanted();
            next_want = now + 20;
            if (want && !g_main.h && now >= retry_open) {
                memset(&g_rs, 0, sizeof(g_rs));
                lim_reset(&g_main_lim, (double)g_gain_q12 / 4096.0);
                g_m_fade = g_m_last_l = g_m_last_r = g_m_tail_l = g_m_tail_r = 0.0;
                pthread_mutex_lock(&g_m);
                g_media_cut = 0;
                pthread_mutex_unlock(&g_m);
                if (out_open(&g_main) == 0) {
                    flag_set(OUT_OPEN_FLAG, g_main.endpoint);
                    say("audio: main output opened on demand (f3 active/requested)");
                } else {
                    retry_open = now + 250;
                }
            } else if (!want && g_main.h) {
                flag_clear(OUT_OPEN_FLAG);
                out_close(&g_main);
                memset(&g_rs, 0, sizeof(g_rs));
                lim_reset(&g_main_lim, (double)g_gain_q12 / 4096.0);
                g_m_fade = g_m_last_l = g_m_last_r = g_m_tail_l = g_m_tail_r = 0.0;
                pthread_mutex_lock(&g_m);
                g_media_cut = 0;
                pthread_mutex_unlock(&g_m);
                say("audio: main output closed (another car source active)");
            }
        }
        if (g_main.h) {
            pump(&g_main, fill);
        } else {
            mix_main(discard, (unsigned)RATE / 50);   /* 20 ms: drain queues so media never backs up */
            sleep_ms(20);
        }
        if (ms_now() >= next) {
            int i;
            next = ms_now() + 30000;
            pthread_mutex_lock(&g_m);
            for (i = 0; i < Q_N; ++i)
                if (g_q[i].in)
                    say("audio: %s: in %llu out %llu queued %u dry %llu dropped %llu frames", g_q[i].name,
                        g_q[i].in, g_q[i].out, g_q[i].count, g_q[i].dry, g_q[i].dropped);
            pthread_mutex_unlock(&g_m);
        }
    }
    return 0;
}

/* the car's main source from nbt_knob: -1 unknown, -2 none */
static int car_source(void)
{
    char b[16];
    const int n = file_read(SOURCE_FILE, b, sizeof(b) - 1);
    if (n <= 0)
        return -1;
    b[n] = 0;
    if (!strncmp(b, "none", 4))
        return -2;
    return (int)strtoul(b, 0, 16);
}

static void* prompt_thread(void* arg)
{
    int requested = 0, gave_up = 0, mute_on_prompt = 0;
    long long requested_at = 0, last_prompt = 0, next = 0, next_mute = 0;
    (void)arg;
    raise_priority();
    while (!g_audio_stop) {
        const long long now = ms_now();
        if (now >= next) {
            int src, ours, pending, want;
            next = now + 50;
            if (now >= next_mute) {
                next_mute = now + 1000;
                mute_on_prompt = access(PROMPT_MUTE_FILE, F_OK) == 0;
            }
            src = car_source();
            ours = !mute_on_prompt && (src == -1 || src == (int)g_opt.aux_source) &&
                   access(MEDIA_MUTED_FILE, F_OK) != 0;   /* muted: Siri, navigation and calls go over b8 */
            pthread_mutex_lock(&g_m);
            pending = g_q[Q_PROMPT].count || now - g_q[Q_PROMPT].last_in < 300;
            if (pending)
                last_prompt = now;
            if (!pending && !requested && now - last_prompt >= 800) {
                g_elsewhere = !ours;   /* decided between prompts only */
                gave_up = 0;
            }
            want = g_elsewhere && !gave_up && (pending || now - last_prompt < 800);
            pthread_mutex_unlock(&g_m);
            if (want && !requested) {
                flag_set(PROMPT_REQUEST, 0);
                requested = 1;
                requested_at = now;
                say("audio: prompt while source %02x plays: b8 requested", src < 0 ? 0xff : src);
                if (!g_prompt.h) {
                    memset(&g_prompt_rs, 0, sizeof(g_prompt_rs));
                    out_open(&g_prompt);
                }
            }
            if (requested) {
                const int ready = access(PROMPT_READY, F_OK) == 0;
                pthread_mutex_lock(&g_m);
                if (ready && !g_ready)
                    say("audio: b8 built after %lld ms", now - requested_at);
                g_ready = ready && g_prompt.h;
                if (!ready && now - requested_at > 2500 && !gave_up) {
                    gave_up = 1;
                    g_elsewhere = 0;
                    say("audio: b8 not built within 2.5 s: prompts on the main output");
                }
                pthread_mutex_unlock(&g_m);
            }
            if (requested && !want) {
                flag_clear(PROMPT_REQUEST);
                requested = 0;
                pthread_mutex_lock(&g_m);
                g_ready = 0;
                pthread_mutex_unlock(&g_m);
                out_close(&g_prompt);
                say("audio: prompt over, b8 released");
            }
        }
        if (g_prompt.h)
            pump(&g_prompt, RATE == STEREO_RATE ? mix_prompt : fill_prompt);
        else
            sleep_ms(20);
    }
    if (requested)
        flag_clear(PROMPT_REQUEST);
    out_close(&g_prompt);
    return 0;
}

int audio_start(void)
{
    if (g_running)
        return 0;
    g_rate = STEREO_RATE;
    if (g_opt.media_out && strstr(g_opt.media_out, "multich"))
        g_rate = MULTI_RATE;   /* before the queues, whose sizes are times at this rate */
    say("audio: the mix at %d Hz%s", RATE,
        RATE == MULTI_RATE ? " (the main output's rate: 44.1 kHz sound is not resampled)" : "");
    /* the filter tables most needed, made now rather than in an output's first buffer (a few ms each) */
    g_hqrs_off = access(HQRS_OFF_FILE, F_OK) == 0;
    if (g_hqrs_off)
        say("audio: audio-linear: other rates by a straight line between two samples (as before 2026-12-13)");
    (void)hqrs_table(48000, (unsigned)RATE);
    (void)hqrs_table((unsigned)RATE, STEREO_RATE);
    /* Wireless stream 102 has 140..180 ms Wi-Fi / track-load jitter after song changes: 250 ms steady prebuffer
     * prevents post-skip underrun chatter (500 ms one-shot on fresh SETUP absorbs iOS's startup gap), while a 1.2 s ->
     * 0.45 s hysteresis trim keeps CarPlay screen pause/skip latency bounded without per-packet ring wrap. */
    q_init(&g_q[Q_MEDIA], "media", RATE * 4, g_opt.wireless ? RATE / 4 : RATE / 10);
    g_q[Q_MEDIA].max_q = RATE * 6 / 5;
    g_q[Q_MEDIA].cut_to = RATE * 9 / 20;
    q_init(&g_q[Q_PROMPT], "prompts", RATE * 3, RATE / 20);
    callshm_open();
    if (a2i_load(&g_a2i)) {
        say("audio: no liba2i_client.so: the streams are taken but not played");
        return -1;
    }
    if (!g_opt.media_out || !g_opt.media_out[0]) {
        say("audio: no media output");
        return -1;
    }
    snprintf(g_main.endpoint, sizeof(g_main.endpoint), "%s", g_opt.media_out);
    g_main.multich = strstr(g_main.endpoint, "multich") != 0;
    if (g_main.multich) {
        flag_clear(OUT_OPEN_FLAG);   /* main_thread opens input_multich_0 on demand for f3 */
    } else {
        if (out_open(&g_main))
            return -1;
        flag_set(OUT_OPEN_FLAG, g_main.endpoint);
    }
    g_audio_stop = 0;
    if (pthread_create(&g_main_thread, 0, main_thread, 0)) {
        out_close(&g_main);
        return -1;
    }
    if (g_opt.prompt_out && g_opt.prompt_out[0]) {
        snprintf(g_prompt.endpoint, sizeof(g_prompt.endpoint), "%s", g_opt.prompt_out);
        flag_clear(PROMPT_REQUEST);
        g_prompt_on = !pthread_create(&g_prompt_thread, 0, prompt_thread, 0);
    }
    g_running = 1;
    return 0;
}

void audio_stop(void)
{
    audio_stream_close(-1);
    if (!g_running)
        return;
    g_audio_stop = 1;
    pthread_join(g_main_thread, 0);
    if (g_prompt_on)
        pthread_join(g_prompt_thread, 0);
    out_close(&g_main);
    flag_clear(OUT_OPEN_FLAG);
    g_running = 0;
}

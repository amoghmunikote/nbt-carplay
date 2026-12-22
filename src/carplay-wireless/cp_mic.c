/* nbt_carplay: the car's microphone to the iPhone (Siri, calls).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * The iPhone gives its microphone port in the main audio stream's SETUP and takes RTP packets as the audio it sends:
 * 12-byte header (the payload type mic_start is given: 100, cp_airplay.c), big-endian LPCM sealed with ChaCha20-Poly1305 (key "DataStream-Input-Encryption-
 * Key", AAD = header bytes 4..11, nonce = 4 zero bytes + a 64-bit little-endian counter, which follows the tag).
 * Captured as Android Auto's aa_mic does: A2I endpoint /output_multich_0, 22050 Hz, 4 channels (the plain NBT's
 * microphone bus); channels 0 and 1 averaged, resampled to the iPhone's rate, amplified (NBT_MIC_GAIN, default 4).
 * Wireless: the iPhone asks for Opus (mono, 16 / 24 / 48 kHz): each packet is one 20 ms Opus frame (cp_codec.c).
 * /fs/ram3/nbt-cp-mic exists while it runs (nbt_knob: the car's own source is muted meanwhile).
 * Nothing for 1.5 s: closed and opened again (car 2026-12-01: during a call over CarPlay the car's own telephone
 * sometimes held the microphone and the capture got nothing, sometimes not; a new open gets it once it is free).
 * It is the car's hands-free engine natp that holds it, when it opened it first for the call: with libnbt_a2i_shim.so
 * in natp its capture is copied to shared memory (cp_callshm.h) and taken from there whenever it comes; ours otherwise.
 * During a CarPlay call natp's own uplink comes first (cp_callshm.h: echo cancelled against the call's sound, noise
 * reduced, as over Bluetooth; NBT_MIC_HF_GAIN, default 1); MIC_RAW_FLAG: not taken (the shim does not copy it).
 * The CarPlay-only call mode (cp_tel.c, 2026-12-03, not car-tested): while its call plan holds the microphone (from the
 * ringing / the telephony stream to the end of the call) our own capture is closed and Siri's scenario not asked for
 * (MIC_HOLD: the router serves a capture bus to its first reader only, and natp's call scenario needs the
 * microphones); the iPhone gets natp's uplink from the call path's /output_mono_3 instead (echo cancelled, noise
 * reduced, at the NAD rate; NBT_MIC_HF_GAIN), and 20 ms of silence whenever nothing came for 40 ms (the iPhone must get
 * a steady stream, or the far end hears nothing). When the plan lets go (MIC_FREE: the call is over, or its path
 * failed and the call plays in the media mix), our own capture opens again.
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "cp.h"
#include "cp_a2i.h"
#include "cp_callshm.h"
#include "mic_tap.h"
#include "cp_crypto.h"
#include "cp_tel.h"

#define MIC_FLAG "/fs/ram3/nbt-cp-mic"

static pthread_t g_thread;
static int g_on;
static volatile int g_closing;
static struct net_addr g_to;
static unsigned char g_key[32];
static int g_rate, g_channels, g_frames, g_codec;
static int g_payload_type;   /* of our RTP packets: what mic_start was given (until 2026-12-03 fixed at 100 here) */
static int g_call;   /* the main audio stream is a call's (audioType telephony), not Siri's */
static volatile int g_capturing;   /* our own A2I capture is open (cp_tel.c: the microphone is down when it is not) */

int mic_capture_open(void)
{
    return g_capturing;
}
#define SIRI_MIC_WANT "/fs/ram3/nbt-cp-siri-mic-want"   /* to nbt_knob: Siri's microphone is open */
#define SIRI_MIC_OK "/fs/ram3/nbt-cp-siri-mic-ok"       /* from nbt_knob: the scenario runs */
#define SIRI_MIC_ENDPOINT "/output_mono_MIC_Prepro"      /* natp's noise-reduced microphone, 44.1 kHz mono */

/* the packet maker: samples in (any rate, channels 0 and 1 averaged), RTP packets out */
struct mic {
    int s, gain;
    unsigned per_packet, n, pos, seq, ts;
    int prev;
    short* pkt;
    unsigned char* wire;
    unsigned char opus[1500];
    struct encoder* enc;
    unsigned long long counter, sent;
};

static void mic_put(struct mic* m, const short* sm, size_t count, unsigned ch, unsigned rate)
{
    size_t f;
    for (f = 0; f < count; ++f, sm += ch) {
        const int cur = ch > 1 ? (sm[0] + sm[1]) / 2 : sm[0];
        while (m->pos < (unsigned)g_rate) {   /* outputs between prev and cur */
            int v = (m->prev + (int)((long long)(cur - m->prev) * m->pos / g_rate)) * m->gain, k;
            if (v > 32767)
                v = 32767;
            if (v < -32768)
                v = -32768;
            for (k = 0; k < g_channels; ++k)
                m->pkt[m->n * g_channels + k] = (short)v;
            if (++m->n == m->per_packet) {
                unsigned char nonce[12];
                unsigned i;
                unsigned bytes = m->per_packet * 2 * (unsigned)g_channels;
                unsigned char* body = (unsigned char*)m->pkt;
                if (m->enc) {
                    const int k = encoder_run(m->enc, m->pkt, m->per_packet, m->opus, sizeof(m->opus));
                    if (k <= 0) {
                        m->n = 0;
                        m->pos += rate;
                        continue;
                    }
                    body = m->opus;
                    bytes = (unsigned)k;
                } else
                    for (i = 0; i + 1 < bytes; i += 2) {   /* to big-endian */
                        const unsigned char t = body[i];
                        body[i] = body[i + 1];
                        body[i + 1] = t;
                    }
                m->wire[0] = 0x80;
                m->wire[1] = (unsigned char)(g_payload_type & 0x7f);
                put16(m->wire + 2, m->seq & 0xffff);
                put32(m->wire + 4, m->ts);
                memset(m->wire + 8, 0, 4);
                nonce_counter(nonce, m->counter);
                aead_seal(g_key, nonce, m->wire + 4, 8, body, bytes, m->wire + 12);
                put64le(m->wire + 12 + bytes + 16, m->counter);
                net_sendto(m->s, m->wire, (int)(12 + bytes + 16 + 8), &g_to);
                ++m->counter;
                ++m->seq;
                m->ts += m->per_packet;
                ++m->sent;
                m->n = 0;
            }
            m->pos += rate;
        }
        m->pos -= (unsigned)g_rate;
        m->prev = cur;
    }
}

/* The web page's microphone (src/remote/mic_tap.h): while it comes, it goes to the iPhone and the car's microphone, still captured as
 * before, does not (mic_samples); when it stops, the car's is there again at once. */
static int g_web;
static void mic_samples(struct mic* m, const short* sm, size_t count, unsigned ch, unsigned rate)
{
    if (!g_web)
        mic_put(m, sm, count, ch, rate);
}
static void web_mic(struct mic* m, uint32_t* rpos)
{
    const struct nbt_mic* w = nbt_mic_look();
    const int fresh = nbt_mic_fresh(w);
    short t[512];
    int gain;
    if (fresh != g_web) {
        g_web = fresh;
        say("mic: the web page's microphone %s", fresh ? "comes: it goes to the iPhone instead of the car's" : "stopped: the car's again");
        if (fresh)
            *rpos = w->wpos - 320;
    }
    if (!fresh)
        return;
    {
        const uint32_t wp = w->wpos;
        if ((int)(wp - *rpos) < 0 || (int)(wp - *rpos) > (int)NBT_MIC_FRAMES / 2)
            *rpos = wp - 320;
        gain = m->gain;
        m->gain = 1;   /* the browser has levelled it */
        while ((int)(wp - *rpos) > 0) {
            unsigned k = 0;
            while (k < 512 && (int)(wp - *rpos) > 0)
                t[k++] = w->ring[(*rpos)++ & (NBT_MIC_FRAMES - 1)];
            mic_put(m, t, k, 1, NBT_MIC_RATE);
        }
        m->gain = gain;
    }
}

/* natp's capture, copied by libnbt_a2i_shim.so (cp_callshm.h); 0 if there is none */
static struct micshm* mic_shared(void)
{
    static struct micshm* ms;
    static long long tried;
    if (!ms && ms_now() - tried >= 1000) {
        int fd;
        tried = ms_now();
        fd = shm_open(MICSHM_NAME, O_RDONLY, 0);
        if (fd >= 0) {
            void* p = mmap(0, sizeof(struct micshm), PROT_READ, MAP_SHARED, fd, 0);
            close(fd);
            if (p != MAP_FAILED)
                ms = (struct micshm*)p;
        }
    }
    return ms && ms->magic == MICSHM_MAGIC ? ms : 0;
}

static void* mic_thread(void* arg)
{
    struct a2i a;
    struct a2i_config c;
    struct mic m;
    void* h = 0;
    const char* endpoint = getenv("NBT_MIC_ENDPOINT") ? getenv("NBT_MIC_ENDPOINT") : "/output_multich_0";
    const unsigned in_rate = getenv("NBT_MIC_RATE") ? (unsigned)atoi(getenv("NBT_MIC_RATE")) : 22050;
    const unsigned in_ch = getenv("NBT_MIC_CHANNELS") ? (unsigned)atoi(getenv("NBT_MIC_CHANNELS")) : 4;
    int r, reopens = 0, shared = 0, up = 0;
    long long last;
    unsigned long long buffers = 0, shared_frames = 0, up_frames = 0;
    uint32_t rpos = 0, upos = 0, web_pos = 0;
    const int hf_gain = getenv("NBT_MIC_HF_GAIN") ? atoi(getenv("NBT_MIC_HF_GAIN")) : 1;
    const int prepro_on = !getenv("NBT_MIC_PREPRO") || atoi(getenv("NBT_MIC_PREPRO")) != 0;
    const int prepro_gain = getenv("NBT_MIC_PREPRO_GAIN") ? atoi(getenv("NBT_MIC_PREPRO_GAIN")) : 1;
    const unsigned prepro_rate = getenv("NBT_MIC_PREPRO_RATE") ? (unsigned)atoi(getenv("NBT_MIC_PREPRO_RATE")) : 44100;
    int prepro = 0, base_gain, tel_up = 0;
    unsigned tel_pos = 0;
    long long tel_fed = 0;
    unsigned long long tel_frames = 0, tel_pads = 0;
    unsigned cur_rate = in_rate, cur_ch = in_ch;
    long long next_check = 0;
    short tmp[512 * MICSHM_CHANNELS];
    (void)arg;
    memset(&m, 0, sizeof(m));
    m.s = -1;
    m.gain = getenv("NBT_MIC_GAIN") ? atoi(getenv("NBT_MIC_GAIN")) : 4;
    base_gain = m.gain;
    m.per_packet = g_frames > 0 && g_codec != CODEC_OPUS ? (unsigned)g_frames : (unsigned)g_rate / 50;
    m.pkt = (short*)malloc(m.per_packet * 2 * (unsigned)g_channels);
    m.wire = (unsigned char*)malloc(12 + m.per_packet * 2 * (unsigned)g_channels + 16 + 8 + 1500);
    m.enc = g_codec == CODEC_OPUS ? encoder_open(g_rate, g_channels) : 0;
    if (!m.pkt || !m.wire || in_ch < 1 || in_rate < 8000 || (g_codec == CODEC_OPUS && !m.enc) || a2i_load(&a)) {
        say("mic: no microphone (A2I library or memory)");
        goto out;
    }
    m.s = net_udp(0, 0);
    if (m.s < 0)
        goto out;
    memset(&c, 0, sizeof(c));
    c.magic = 0x02000000;
    c.direction = 1;
    c.one = 1;
    c.buffers = 8;
    c.buffer_bytes = 2048;
    c.channels = in_ch;
    c.bytes_per_sample = 2;
    c.rate = in_rate;
    c.endpoint = endpoint;
    c.interleaved = in_ch > 1;
    c.cookie = 0x0ABABABA;
    c.timeout_ms = 2000;
    /* A call: natp first (car 2026-12-01: for calls dialled from CarPlay the iPhone starts the microphone with the
     * dialling, 0.1 s before or after its call state; natp opened the bus 0.25 s after us, got nothing, and the iPhone
     * got the raw microphones instead of natp's uplink; answered calls start it after natp has it). So for a call
     * our capture opens only after up to 1.5 s without natp's capture (a call only over CarPlay: no natp). */
    if (g_call && !tel_mode()) {   /* no shim in the CarPlay-only call mode: no natp capture to wait for */
        const long long t0 = ms_now();
        struct micshm* ms = 0;
        while (!g_closing && !g_stop && ms_now() - t0 < 1500) {
            if ((ms = mic_shared()) && (uint32_t)ms_now() - ms->stamp_ms < 300)
                break;
            ms = 0;
            sleep_ms(20);
        }
        say("mic: a call: %s after %lld ms", ms ? "natp's capture runs" : "no capture by natp, ours opens",
            ms_now() - t0);
    }
    /* Siri (not a call): natp's noise-reduced microphone if nbt_knob gets handsfreed's AmxServerRecognition scenario
     * for it (nbt_knob.cpp, "Siri over CarPlay"; not car-tested). We ask with SIRI_MIC_WANT and wait up to 0.8 s for
     * SIRI_MIC_OK; our raw capture must not open first (one reader per bus: natp's scenario would get nothing). */
    if (!g_call && prepro_on && !tel_mic_held()) {
        const long long t0 = ms_now();
        flag_set(SIRI_MIC_WANT, 0);
        while (!g_closing && !g_stop && ms_now() - t0 < 800 && access(SIRI_MIC_OK, F_OK))
            sleep_ms(20);
        if (!access(SIRI_MIC_OK, F_OK)) {
            prepro = 1;
            cur_rate = prepro_rate;
            cur_ch = 1;
            c.endpoint = SIRI_MIC_ENDPOINT;
            c.channels = 1;
            c.rate = prepro_rate;
            c.interleaved = 0;
            m.gain = prepro_gain;
        }
        say("mic: Siri: %s after %lld ms", prepro ? "natp's noise-reduced microphone" : "none from natp, raw microphones",
            ms_now() - t0);
    }
    if (tel_mic_held()) {   /* the call plan holds the microphone: nothing of ours opens (see the header) */
        say("mic: the call plan holds the microphone: natp's uplink from the call path, no capture of ours");
        r = 0;
        h = 0;
        goto opened;
    }
    r = a.open(&h, &c);
    if ((r || !h) && prepro) {
        say("mic: %s: open failed (%d), raw microphones", SIRI_MIC_ENDPOINT, r);
        prepro = 0;
        cur_rate = in_rate;
        cur_ch = in_ch;
        c.endpoint = endpoint;
        c.channels = in_ch;
        c.rate = in_rate;
        c.interleaved = in_ch > 1;
        m.gain = base_gain;
        h = 0;
        r = a.open(&h, &c);
    }
    if (r || !h) {
        say("mic: %s: open failed (%d)", c.endpoint, r);
        goto out;
    }
    r = a.start(h);
    if (r) {
        say("mic: start failed (%d)", r);
        a.close(&h);
        goto out;
    }
    g_capturing = 1;
opened:
    flag_set(MIC_FLAG, 0);
    say("mic: %s %u Hz %u ch -> %s %d Hz %d ch, %u frames per packet, gain %d", c.endpoint, cur_rate, cur_ch,
        codec_name(g_codec), g_rate, g_channels, m.per_packet, m.gain);
    last = ms_now();
    g_web = 0;
    while (!g_closing && !g_stop) {
        void* buf = 0;
        size_t size = 0;
        struct micshm* ms;
        web_mic(&m, &web_pos);
        if (tel_mic_held()) {   /* the CarPlay-only call mode's call: natp's uplink, or silence */
            unsigned rate = 0;
            int k;
            const long long now = ms_now();
            if (h) {
                a.stop(h);
                a.close(&h);
                h = 0;
                g_capturing = 0;
                prepro = 0;
                flag_clear(SIRI_MIC_WANT);   /* nbt_knob removes Siri's scenario */
                say("mic: the call plan holds the microphone: our capture closed");
            }
            k = tel_uplink_read(&tel_pos, tmp, 512, &rate);
            if (k > 0) {
                const int gain = m.gain;
                if (!tel_up)
                    say("mic: natp's uplink from the call path (%u Hz), gain %d", rate, hf_gain);
                tel_up = 1;
                m.gain = hf_gain;
                mic_samples(&m, tmp, (size_t)k, 1, rate);
                m.gain = gain;
                tel_frames += (unsigned long long)k;
                tel_fed = now;
                continue;
            }
            if (now - tel_fed >= 40) {   /* nothing for 40 ms: 20 ms of silence at the iPhone's rate */
                const unsigned n = (unsigned)g_rate / 50;
                unsigned i;
                for (i = 0; i < n && i < 512; ++i)
                    tmp[i] = 0;
                mic_samples(&m, tmp, i, 1, (unsigned)g_rate);
                tel_fed = now - 20;
                ++tel_pads;
            }
            sleep_ms(5);
            continue;
        }
        if (!h) {   /* the call plan let go (the call is over, or its path failed): our capture again */
            cur_rate = in_rate;
            cur_ch = in_ch;
            c.endpoint = endpoint;
            c.channels = in_ch;
            c.rate = in_rate;
            c.interleaved = in_ch > 1;
            m.gain = base_gain;
            if (a.open(&h, &c) || !h || a.start(h)) {
                say("mic: open after the call plan failed");
                if (h)
                    a.close(&h);
                h = 0;
                break;
            }
            g_capturing = 1;
            say("mic: the call plan let go: our capture (%s) again", c.endpoint);
            last = ms_now();
            continue;
        }
        if (prepro && ms_now() >= next_check) {   /* nbt_knob took the scenario back (a BMW call): raw microphones */
            next_check = ms_now() + 200;
            if (access(SIRI_MIC_OK, F_OK)) {
                say("mic: Siri: natp's noise-reduced microphone taken back, raw microphones");
                a.stop(h);
                a.close(&h);
                h = 0;
                prepro = 0;
                cur_rate = in_rate;
                cur_ch = in_ch;
                c.endpoint = endpoint;
                c.channels = in_ch;
                c.rate = in_rate;
                c.interleaved = in_ch > 1;
                m.gain = base_gain;
                if (a.open(&h, &c) || !h || a.start(h)) {
                    say("mic: open again failed");
                    if (h)
                        a.close(&h);
                    h = 0;
                    break;
                }
                last = ms_now();
                continue;
            }
        }
        ms = prepro ? 0 : mic_shared();   /* natp's capture during the scenario is the raw one: not taken */
        if (ms && ms->version >= 2 && ms->up_rate >= 8000 &&
            (uint32_t)ms_now() - ms->up_stamp_ms < 300) {   /* natp's uplink during a CarPlay call: preferred */
            const uint32_t w = ms->up_wpos;
            const unsigned rate = ms->up_rate;
            const int gain = m.gain;
            if (!up) {
                up = 1;
                shared = 1;
                upos = w - 2048;
                say("mic: natp's uplink (echo cancelled, noise reduced, %u Hz), gain %d", rate, hf_gain);
            }
            if ((int)(w - upos) < 0 || (int)(w - upos) > (int)UPSHM_FRAMES / 2)
                upos = w - 2048;
            m.gain = hf_gain;
            while ((int)(w - upos) > 0) {
                unsigned k = 0;
                while (k < 512 && (int)(w - upos) > 0)
                    tmp[k++] = ms->up_ring[upos++ & (UPSHM_FRAMES - 1)];
                mic_samples(&m, tmp, k, 1, rate);
                up_frames += k;
            }
            m.gain = gain;
            sleep_ms(5);
            continue;
        }
        if (up) {
            up = 0;
            say("mic: natp's uplink stopped (%llu frames taken)", up_frames);
        }
        if (ms) {   /* natp's capture, whenever it runs (only one of the two gets the bus) */
            const uint32_t w = ms->wpos, age = (uint32_t)ms_now() - ms->stamp_ms;
            const unsigned ch = ms->channels, rate = ms->rate;
            if (age < 300 && ch >= 1 && ch <= MICSHM_CHANNELS && rate >= 8000) {
                int lag;
                if (!shared) {
                    shared = 1;
                    rpos = w - 1024;
                    say("mic: taken from the car's hands-free capture (natp, %u Hz %u ch)", rate, ch);
                }
                lag = (int)(w - rpos);
                if (lag < 0 || lag > (int)MICSHM_FRAMES / 2)
                    rpos = w - 1024;
                while ((int)(w - rpos) > 0) {
                    unsigned k = 0, f;
                    while (k < 512 && (int)(w - rpos) > 0) {
                        const int16_t* src = ms->ring + (rpos & (MICSHM_FRAMES - 1)) * MICSHM_CHANNELS;
                        for (f = 0; f < ch; ++f)
                            tmp[k * ch + f] = src[f];
                        ++k;
                        ++rpos;
                    }
                    mic_samples(&m, tmp, k, ch, rate);
                    shared_frames += k;
                }
            } else if (shared) {
                shared = 0;
                say("mic: the hands-free capture stopped (%llu frames taken)", shared_frames);
            }
        }
        if (!shared && ms_now() - last > 1500) {   /* nothing: the microphone is held elsewhere; open it again */
            a.stop(h);
            a.close(&h);
            h = 0;
            sleep_ms(300);
            if (g_closing || g_stop)
                break;
            ++reopens;
            if (a.open(&h, &c) || !h || a.start(h)) {
                say("mic: open again failed");
                if (h)
                    a.close(&h);
                h = 0;
                break;
            }
            if (reopens <= 3 || reopens % 20 == 0)
                say("mic: nothing for 1.5 s, opened again (%d)", reopens);
            last = ms_now();
            continue;
        }
        if (shared) {   /* ours gets nothing meanwhile; its GetNotification would wait 2 s (car 2026-12-01) */
            sleep_ms(5);
            continue;
        }
        if (a.notification(h)) {
            sleep_ms(1);
            continue;
        }
        if (a.buffer(h, &buf, &size) || !buf || !size)
            continue;
        if (!buffers++ || reopens)
            say("mic: %s buffer (%u bytes)%s", buffers == 1 ? "first" : "a", (unsigned)size,
                reopens ? " after opening again" : "");
        reopens = 0;
        last = ms_now();
        mic_samples(&m, (const short*)buf, size / (2 * cur_ch), cur_ch, cur_rate);
    }
    if (h) {
        a.stop(h);
        a.close(&h);
    }
    g_capturing = 0;
    say("mic: closed after %llu packets (%llu buffers, %llu frames from the hands-free capture, %llu from its uplink)",
        m.sent, buffers, shared_frames, up_frames);
    if (tel_frames || tel_pads)
        say("mic: the call path: %llu samples of natp's uplink, %llu times 20 ms of silence", tel_frames, tel_pads);
out:
    encoder_close(m.enc);
    flag_clear(MIC_FLAG);
    flag_clear(SIRI_MIC_WANT);
    net_close(m.s);
    free(m.pkt);
    free(m.wire);
    return 0;
}

void mic_start(const struct net_addr* to, const unsigned char key[32], int codec, int rate, int channels,
               int payload_type, int frames_per_packet, int call)
{
    mic_stop();
    if ((codec != CODEC_LPCM && codec != CODEC_OPUS) || rate < 8000 || channels < 1 || channels > 2) {
        say("mic: the iPhone's format (%s %d Hz %d ch) is not taken", codec_name(codec), rate, channels);
        return;
    }
    g_codec = codec;
    g_to = *to;
    memcpy(g_key, key, 32);
    g_rate = rate;
    g_channels = channels;
    g_frames = frames_per_packet > 0 && frames_per_packet <= 4096 ? frames_per_packet : 0;
    g_payload_type = payload_type;
    g_call = call;
    g_closing = 0;
    g_on = !pthread_create(&g_thread, 0, mic_thread, 0);
}

void mic_stop(void)
{
    if (!g_on)
        return;
    g_closing = 1;
    pthread_join(g_thread, 0);
    g_on = 0;
}

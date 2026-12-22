/* nbt_carplay: the screen stream (step c): H.264 from the iPhone into nbt_decoder's FIFO.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * The iPhone connects to the port we gave in SETUP (stream type 110) and sends messages of a 128-byte header (u32 LE
 * body size at 0, opcode at 4) and a body: opcode 1 = the codec configuration (avcC: SPS and PPS), not encrypted;
 * opcode 0 = one frame, ChaCha20-Poly1305 with the header as AAD and the frame counter as nonce, NAL units with
 * 4-byte (avcC) lengths. Written to the FIFO as Annex B (start codes), SPS / PPS before each key frame, and an access
 * unit delimiter after each frame, so nbt_decoder decodes it at once.
 * --dump FILE keeps a copy of what goes into the FIFO (plays with ffplay).
 * A still screen gets no frames (car 2026-11-23: gaps of several seconds; only opcode 2, an empty message, every
 * second), and nbt_decoder hides its window after decoder.stale ms (5000) without a picture: after 3 s without a frame
 * a key frame is asked for (forceKeyFrame), at most every 3 s.
 * screen_last_message(): when the last message came; wireless, nothing for 10 s means the iPhone left (nbt_carplay.c).
 * Page not on screen (/fs/ram3/nbt-aa-hidden for 0.5 s, with NBT_AA_BG_FOCUS=1 from native_service, user 2026-11-25):
 * the frames are not decrypted and not written, so nbt_decoder decodes nothing. Back on screen a key frame is asked for
 * (every second until it comes) and the frames go to the FIFO again from it.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cp.h"
#include "cp_annexb.h"
#include "cp_crypto.h"

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static int g_on, g_listen = -1, g_conn = -1;
static volatile int g_closing;
static volatile long long g_last_message;
static int g_paused, g_wait_key;
static long long g_hidden_since, g_hidden_check, g_key_asked;
static unsigned char g_key[32];
static int g_fifo = -1;
static FILE* g_dump;
static unsigned char g_params[4096];   /* SPS and PPS in Annex B */
static unsigned g_params_n, g_nal_len = 4;
static unsigned long long g_frames;

static long long g_fifo_retry;

static int fifo_write(const unsigned char* b, unsigned n)
{
    if (g_dump)
        fwrite(b, 1, n, g_dump);
    if (!g_opt.fifo || !g_opt.fifo[0])
        return 0;
    if (g_fifo < 0) {
        if (ms_now() < g_fifo_retry)
            return -1;
        /* not blocking while nobody reads (no nbt_decoder: frames dropped, tried again every second) */
        g_fifo = open(g_opt.fifo, O_WRONLY | O_NONBLOCK);
        if (g_fifo < 0) {
            if (!g_fifo_retry)
                say("screen: %s: %s (frames dropped until the decoder reads it)", g_opt.fifo, strerror(errno));
            g_fifo_retry = ms_now() + 1000;
            return -1;
        }
        fcntl(g_fifo, F_SETFL, fcntl(g_fifo, F_GETFL) & ~O_NONBLOCK);
        g_fifo_retry = 0;
        say("screen: writing into %s", g_opt.fifo);
        if (g_params_n && b != g_params) {   /* a decoder that comes late: parameters, and a key frame soon */
            const unsigned char* keep = g_params;
            if (write(g_fifo, keep, g_params_n) < 0) {
            }
            airplay_key_frame();
        }
    }
    while (n) {
        /* diagnostic: this write blocks without a limit while nbt_decoder does not read; a long one is said once it
         * is over */
        const long long began = ms_now();
        const ssize_t w = write(g_fifo, b, n);
        if (ms_now() - began >= 1000)
            say("screen: the write into the decoder's FIFO took %lld ms (%u bytes)", ms_now() - began, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            say("screen: FIFO: %s (the decoder went away)", strerror(errno));
            close(g_fifo);
            g_fifo = -1;
            g_fifo_retry = ms_now() + 1000;
            return -1;
        }
        b += w;
        n -= (unsigned)w;
    }
    return 0;
}

/* with pause_hidden: 1 while the page has not been on screen for 0.5 s; back on screen, g_wait_key until a key frame */
static int screen_paused(void)
{
    const long long now = ms_now();
    if (!g_opt.pause_hidden || now - g_hidden_check < 200)
        return g_paused;
    g_hidden_check = now;
    if (access("/fs/ram3/nbt-aa-hidden", F_OK) == 0) {
        if (!g_hidden_since)
            g_hidden_since = now;
        if (!g_paused && now - g_hidden_since >= 500) {
            g_paused = 1;
            g_wait_key = 0;
            say("screen: page not on screen: frames not decoded");
        }
    } else {
        g_hidden_since = 0;
        if (g_paused) {
            g_paused = 0;
            g_wait_key = 1;
            g_key_asked = now;
            airplay_key_frame();
            say("screen: page on screen: key frame asked for");
        }
    }
    return g_paused;
}

/* the avcC record in a configuration body: its SPS and PPS as Annex B */
static void config(const unsigned char* b, unsigned n)
{
    unsigned i, at, count, k, out = 0;
    const unsigned char* c = 0;
    unsigned cn = 0;
    for (i = 0; i + 4 <= n; ++i)
        if (!memcmp(b + i, "avcC", 4)) {
            c = b + i + 4;
            cn = n - i - 4;
            break;
        }
    if (!c) {   /* the record itself */
        c = b;
        cn = n;
    }
    if (cn < 7 || c[0] != 1) {
        say("screen: configuration without an avcC record (%u bytes); HEVC is not offered", n);
        hexdump("configuration", b, n < 64 ? n : 64);
        return;
    }
    g_nal_len = (c[4] & 3) + 1u;
    at = 5;
    for (k = 0; k < 2 && at < cn; ++k) {   /* SPS list, then PPS list */
        count = k == 0 ? c[at] & 0x1f : c[at];
        ++at;
        for (i = 0; i < count && at + 2 <= cn; ++i) {
            const unsigned len = get16(c + at);
            at += 2;
            if (at + len > cn || out + 4 + len > sizeof(g_params))
                break;
            memcpy(g_params + out, "\0\0\0\1", 4);
            memcpy(g_params + out + 4, c + at, len);
            out += 4 + len;
            at += len;
        }
    }
    g_params_n = out;
    say("screen: H.264 profile %u level %u, %u-byte NAL lengths, %u bytes of SPS/PPS", c[1], c[3], g_nal_len, out);
    fifo_write(g_params, g_params_n);
}

static int read_all(int s, unsigned char* b, unsigned n)
{
    while (n) {
        const int r = net_recv(s, b, (int)n, 1000);
        if (r == -2) {
            if (g_closing || g_stop)
                return -1;
            continue;
        }
        if (r <= 0)
            return -1;
        b += r;
        n -= (unsigned)r;
    }
    return 0;
}

static void* screen_thread(void* arg)
{
    unsigned char head[128];
    unsigned char *body = 0, *plain = 0, *out = 0;
    unsigned cap = 0;
    unsigned long long counter = 0, bytes = 0, last_frames = 0;
    long long last = ms_now(), first = 0, last_frame = ms_now(), asked = 0;
    int heartbeats = 0;
    struct net_addr peer;
    int c = -1;
    static const unsigned char aud[6] = {0, 0, 0, 1, 0x09, 0xf0};
    (void)arg;
    while (!g_closing && !g_stop) {
        c = net_accept(g_listen, &peer, 1000);
        if (c >= 0 || c == -1)
            break;
    }
    if (c < 0)
        return 0;
    pthread_mutex_lock(&g_m);
    g_conn = c;
    pthread_mutex_unlock(&g_m);
    say("screen: the iPhone connected");
    g_last_message = ms_now();
    while (!g_closing && !g_stop) {
        unsigned size, op;
        if (read_all(c, head, sizeof(head)))
            break;
        size = get32le(head);
        op = head[4];
        g_last_message = ms_now();
        if (size > 8 * 1024 * 1024) {
            say("screen: message of %u bytes: stopping", size);
            break;
        }
        if (size + 64 > cap) {
            cap = size + 65536;
            free(body);
            free(plain);
            free(out);
            body = (unsigned char*)malloc(cap);
            plain = (unsigned char*)malloc(cap);
            out = (unsigned char*)malloc(cap * 2);
            if (!body || !plain || !out)
                break;
        }
        if (size && read_all(c, body, size))
            break;
        screen_paused();
        if (g_wait_key && ms_now() - g_key_asked >= 1000) {
            g_key_asked = ms_now();
            airplay_key_frame();
        }
        if (op != 0 && !g_paused && ms_now() - last_frame >= 3000 && ms_now() - asked >= 3000) {
            asked = ms_now();   /* a still screen: a key frame keeps nbt_decoder's window */
            airplay_key_frame();
        }
        if (op == 1) {
            config(body, size);
            continue;
        }
        if (op != 0) {
            if (op != 2 || !heartbeats++)
                say("screen: message type %u (%u bytes) ignored%s", op, size, op == 2 ? " (comes every second)" : "");
            continue;
        }
        last_frame = ms_now();
        if (g_paused) {   /* not decrypted: only the nonce counter goes on */
            if (size >= 16)
                ++counter;
            continue;
        }
        {
            unsigned char nonce[12];
            const unsigned char* frame = body;
            unsigned fn = size, on;
            int key;
            if (size >= 16) {
                nonce_counter(nonce, counter++);
                if (aead_open(g_key, nonce, head, sizeof(head), body, size, plain)) {
                    say("screen: frame %llu not authentic: stopping", counter - 1);
                    break;
                }
                frame = plain;
                fn = size - 16;
            }
            on = annexb_convert(frame, fn, g_nal_len, out, cap * 2, &key);
            if (g_wait_key && !key)
                continue;
            if (g_wait_key) {
                g_wait_key = 0;
                say("screen: key frame: decoding again");
            }
            if (key && g_params_n)
                fifo_write(g_params, g_params_n);
            if (on)
                fifo_write(out, on);
            fifo_write(aud, sizeof(aud));
            ++g_frames;
            bytes += on;
            if (!first) {
                first = ms_now();
                say("screen: first frame (%u bytes, %s)", on, key ? "key frame" : "not a key frame");
                cp_step(STEP_READY, "ready");
            }
        }
        if (ms_now() - last >= 10000) {
            say("screen: %llu frames (%.1f/s), %.1f Mbit/s", g_frames,
                (double)(g_frames - last_frames) * 1000.0 / (double)(ms_now() - last),
                (double)bytes * 8 / 1000.0 / (double)(ms_now() - last));
            last = ms_now();
            last_frames = g_frames;
            bytes = 0;
        }
        if (g_opt.stop_after == STOP_VIDEO && g_frames >= 60)
            cp_reached(STOP_VIDEO);
    }
    say("screen: stream ended after %llu frames", g_frames);
    g_last_message = 0;
    free(body);
    free(plain);
    free(out);
    pthread_mutex_lock(&g_m);
    g_conn = -1;
    pthread_mutex_unlock(&g_m);
    net_close(c);
    return 0;
}

long long screen_last_message(void)
{
    return g_last_message;
}

int screen_open(const unsigned char key[32], unsigned short* port)
{
    screen_close();
    memcpy(g_key, key, 32);
    g_listen = net_tcp_listen(0, port);
    if (g_listen < 0) {
        say("screen: no port");
        return -1;
    }
    if (g_opt.dump && !g_dump) {
        g_dump = fopen(g_opt.dump, "wb");
        if (!g_dump)
            say("screen: %s: %s", g_opt.dump, strerror(errno));
    }
    signal(SIGPIPE, SIG_IGN);
    g_closing = 0;
    g_paused = g_wait_key = 0;
    g_hidden_since = g_hidden_check = 0;
    g_frames = 0;
    g_last_message = 0;
    g_params_n = 0;
    g_nal_len = 4;
    if (pthread_create(&g_thread, 0, screen_thread, 0)) {
        net_close(g_listen);
        g_listen = -1;
        return -1;
    }
    g_on = 1;
    return 0;
}

void screen_close(void)
{
    if (!g_on)
        return;
    g_closing = 1;
    pthread_join(g_thread, 0);
    g_on = 0;
    g_last_message = 0;   /* no screen stream: nothing to watch */
    net_close(g_listen);
    g_listen = -1;
    if (g_fifo >= 0) {   /* nbt_decoder sees the end of this stream and waits for the next writer */
        close(g_fifo);
        g_fifo = -1;
    }
    if (g_dump)
        fflush(g_dump);
}

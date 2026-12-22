/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu. GNU GPL version 3 with the additional permission in NOTICE.md (GPLv3 parts). */
/* nbt_carplay: the iPhone's second screen (AltScreen, stream 111) with the navigation app's turn card, read for the
 * instrument cluster (owner 2026-12-19: Waze gives CarPlay's route guidance nothing, only its name; its card on the
 * AltScreen is the same at every turn, unlike the main screen's).
 *
 * /info declares, with the Waze arrows on (decoder.screennav, and the arrows not off: no cluster-nav-off) when the
 * iPhone asks, a second display of 1280 x 200 pixels, 292 x 46 mm, no input, 30 pictures a second, that starts on the
 * turn card alone (initialURL maps:/car/instrumentcluster/instructioncard, as ChairPlay, GPL-3.0, asks for it): the
 * size the reader's templates were recorded at (cp_alt_card.h). Turned on later, it comes with the next connection.
 * The SETUP of stream 111 opens a port as the main screen's (cp_screen.c): the same messages (128-byte header, opcode
 * 1 the avcC, 0 a frame in ChaCha20-Poly1305), its own key from its streamConnectionID.
 *
 * Every frame is decoded on the CPU (FFmpeg 2.8's H.264, as nbt_decoder's, in this thread, one thread, below the
 * program's priority): the iPhone sends one key frame and then only changes (W1: 1 key frame in 2929; a still card
 * sends nothing, a sliding one 30 a second). A picture is read only when its luma changed (luma_same: 62 % of W1's
 * pictures were the same again, up to the encoder's noise) and no newer one has arrived; the reading goes into
 * nav.state as Waze's main-screen reader wrote it (src=screen: nbt_cluster shows it with the Waze arrows on, and the
 * speed sign with it), by cp_alt_pub.h's rules: once it stood 300 ms, never over the iPhone's own route guidance.
 * Built without FFmpeg (build_qnx.py: nbt_decoder's libraries missing), nothing is declared and this does nothing. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "cp.h"
#include "cp_bplist.h"

#define ALT_W 1280
#define ALT_H 200
#define ALT_URL "maps:/car/instrumentcluster/instructioncard?showETA=yes&maneuverLayout=topAligned"
#ifndef FLAG_NAV_OFF
#define FLAG_NAV_OFF "/var/opt/hmi/data/rw/NbtAppleCarplayRT/cluster-nav-off"
#endif

/* always unless the arrows are off (an option, decoder.screennav, until 2026-12-21) */
static int reader_on(void)
{
    return access(FLAG_NAV_OFF, F_OK) != 0;
}

void alt_display(struct bp* displays)
{
    struct bp *d = bp_add(displays, bp_dict()), *areas, *area, *safe;
    bp_set(d, "uuid", bp_str(ALT_UUID));
    bp_set(d, "type", bp_int(111));
    bp_set(d, "maxFPS", bp_int(30));
    bp_set(d, "widthPixels", bp_int(ALT_W));
    bp_set(d, "heightPixels", bp_int(ALT_H));
    bp_set(d, "widthPhysical", bp_int(292));
    bp_set(d, "heightPhysical", bp_int(46));
    bp_set(d, "features", bp_int(0));
    bp_set(d, "primaryInputDevice", bp_int(0));
    bp_set(d, "uiAppearanceMode", bp_int(0));
    bp_set(d, "uiAppearanceSetting", bp_int(0));
    bp_set(d, "mapAppearanceMode", bp_int(0));
    bp_set(d, "mapAppearanceSetting", bp_int(0));
    areas = bp_set(d, "viewAreas", bp_array());
    area = bp_add(areas, bp_dict());
    bp_set(area, "widthPixels", bp_int(ALT_W));
    bp_set(area, "heightPixels", bp_int(ALT_H));
    bp_set(area, "originXPixels", bp_int(0));
    bp_set(area, "originYPixels", bp_int(0));
    safe = bp_set(area, "safeArea", bp_dict());
    bp_set(safe, "widthPixels", bp_int(ALT_W));
    bp_set(safe, "heightPixels", bp_int(ALT_H));
    bp_set(safe, "originXPixels", bp_int(0));
    bp_set(safe, "originYPixels", bp_int(0));
    bp_set(safe, "drawUIOutsideSafeArea", bp_bool(1));
    bp_set(d, "initialViewArea", bp_int(0));
    bp_set(d, "initialURL", bp_str(ALT_URL));
}

#ifndef CP_ALT

int alt_wanted(void)
{
    return 0;
}

int alt_open(const unsigned char key[32], unsigned short* port)
{
    (void)key;
    (void)port;
    return -1;
}

void alt_close(void)
{
}

#else

#include "cp_alt_card.h"
#include "cp_alt_pub.h"
#include "cp_annexb.h"
#include "cp_crypto.h"
#include "libavcodec/avcodec.h"

#ifndef NAV_STATE
#define NAV_STATE "/fs/ram3/nbt-cp-native/nav.state"
#endif

static pthread_t g_thread;
static int g_on, g_listen = -1;
static volatile int g_closing;
static unsigned char g_key[32];
static struct alt_pub g_pub;
static unsigned g_seq;

static long long us_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

int alt_wanted(void)
{
    return reader_on();
}

/* nav.state as nbt_decoder's Waze reader wrote it (src=screen) */
static void nav_write(const struct ac_result* r)
{
    char text[640];
    const int m = snprintf(text, sizeof(text),
                           "seq=%u\nstatus=%d\ntype=%d\nangle=%d\nhas_angle=%d\ndist_m=%ld\ndist_text=%s\nunit=%d\n"
                           "road=%s\ntype2=%d\nroad2=\nlanes=%s\nexits=\nexitno=%d\nsrc=screen\n",
                           ++g_seq, r->status, r->status ? r->type : 0, r->status ? r->angle : 0,
                           r->status ? r->has_angle : 0, r->status ? r->dist_m : 0L, r->status ? r->dist_text : "",
                           r->status ? r->unit : 0, r->status ? r->road : "", r->status ? r->type2 : -1,
                           r->status ? r->lanes : "", r->status ? r->exit_no : 0);
    const int fd = open(NAV_STATE ".alt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    if (m > 0 && m < (int)sizeof(text) && write(fd, text, (size_t)m) == m)
        rename(NAV_STATE ".alt", NAV_STATE);
    close(fd);
}

static void nav_none(void)
{
    struct ac_result none;
    memset(&none, 0, sizeof(none));
    none.type2 = -1;
    nav_write(&none);
}

struct reader {
    AVCodecContext* dec;
    AVFrame* pic;
    uint8_t* au;            /* SPS / PPS and the frame as Annex B, with FFmpeg's padding */
    unsigned au_cap;
    unsigned char params[1024];
    unsigned params_n, nal_len;
    uint8_t grid[(ALT_W / 2) * (ALT_H / 2)];   /* the last picture read, every other pixel of every other row */
    int have_grid, on, keys_asked;
    int fresh;              /* pic was decoded and not read yet */
    int unknown_run, unknown_saved;   /* readings in a row with an icon or a letter not known; the picture kept (alt_keep) */
    long long checked, last_read_ms;
    unsigned long long frames, decoded, read, read_us;
};

static void tick(struct reader* rd)
{
    const long long now = ms_now();
    if (now - rd->checked >= 2000) {   /* the Waze arrows turned off (or on again) while connected */
        rd->checked = now;
        const int on = reader_on();
        if (rd->on && !on) {
            if (alt_pub_end(&g_pub))
                nav_none();
            say("altscreen: the Waze arrows are off: not read");
        } else if (!rd->on && on)
            say("altscreen: the Waze arrows are on: read again");
        rd->on = on;
    }
    /* Waze computing its route: logged once each time it stands (the card shown stays, cp_alt_pub.h) */
    static int waiting_said;
    const int waiting = g_pub.have_pend && g_pub.pend.status > 1 && now - g_pub.pend_at >= ALT_SETTLE_MS;
    if (rd->on && waiting && !waiting_said)
        say("altscreen: no card but '%s': %s", ac.words, g_pub.have_shown && g_pub.shown.status == 1 ? "the last card kept" : "no card to keep");
    waiting_said = waiting;
    if (rd->on && alt_pub_tick(&g_pub, now, iap2_nav_active())) {
        nav_write(&g_pub.shown);
        if (g_pub.shown.status)
            say("altscreen: turn %d, %s %s, exit %d, next %d, lanes %s, %d letters of street", g_pub.shown.type,
                g_pub.shown.dist_text, g_pub.shown.unit == 3 ? "km" : "m", g_pub.shown.exit_no, g_pub.shown.type2,
                g_pub.shown.lanes[0] ? g_pub.shown.lanes : "-", (int)strlen(g_pub.shown.road));
        else
            say("altscreen: no card");
    }
}

/* n bytes; on every 100 ms without them a tick. -1 when the stream ends */
static int read_ticking(int c, unsigned char* b, unsigned n, struct reader* rd)
{
    while (n) {
        const int r = net_recv(c, b, (int)n, 100);
        if (r == -2) {
            if (g_closing || g_stop)
                return -1;
            tick(rd);
            continue;
        }
        if (r <= 0)
            return -1;
        b += r;
        n -= (unsigned)r;
    }
    return 0;
}

static void config(struct reader* rd, const unsigned char* b, unsigned n)
{
    unsigned i, at = 5, out = 0;
    const unsigned char* c = 0;
    unsigned cn = 0;
    for (i = 0; i + 4 <= n; ++i)
        if (!memcmp(b + i, "avcC", 4)) {
            c = b + i + 4;
            cn = n - i - 4;
            break;
        }
    if (!c) {
        c = b;
        cn = n;
    }
    if (cn < 7 || c[0] != 1) {
        say("altscreen: configuration without an avcC record (%u bytes)", n);
        return;
    }
    rd->nal_len = (c[4] & 3) + 1u;
    for (unsigned k = 0; k < 2 && at < cn; ++k) {   /* SPS list, then PPS list */
        const unsigned count = k == 0 ? c[at] & 0x1f : c[at];
        ++at;
        for (i = 0; i < count && at + 2 <= cn; ++i) {
            const unsigned len = get16(c + at);
            at += 2;
            if (at + len > cn || out + 4 + len > sizeof(rd->params))
                break;
            memcpy(rd->params + out, "\0\0\0\1", 4);
            memcpy(rd->params + out + 4, c + at, len);
            out += 4 + len;
            at += len;
        }
    }
    rd->params_n = out;
    say("altscreen: H.264 profile %u level %u, %u bytes of SPS/PPS", c[1], c[3], out);
}

/* every other pixel of every other row against the last picture read: the same again is not read. Not to the bit: a
 * picture that shows nothing new still comes back a little different (the encoder's noise: 2851 of W1's 2929 pictures
 * differed somewhere, 1809 in fewer than 20 pixels by more than 8). A digit or an arrow changes about a hundred of
 * these samples by far more than ALT_SAME_LEVEL. */
#define ALT_SAME_LEVEL 24
#define ALT_SAME_COUNT 6
/* a card whose icon (Waze's destination flag, ...: owner 2026-12-19) or a letter of whose street the reader does not
 * know: its picture's luma as snapshots/alt-NN.pgm (1280 x 200, 256 KB) in nbt_decoder's folder, the first free NN (the
 * letters' from 8 on: icons always find room), as its sn-NN.pgm, none once all 16 are there: to be brought home and
 * made known (scripts/alt_card_templates.py). Kept when two readings in a row had it (one alone is a card's animation),
 * once in each run of them */
#ifndef ALT_KEEP_DIR
#define ALT_KEEP_DIR "/var/opt/hmi/data/rw/NbtAppleCarplayRT/snapshots"   /* nbt_decoder.c's RT_DIR "/snapshots" */
#endif
static void alt_keep(const AVFrame* f, const char* what, int i)
{
    char path[sizeof(ALT_KEEP_DIR) + 16];
    mkdir(ALT_KEEP_DIR, 0755);
    do
        snprintf(path, sizeof(path), ALT_KEEP_DIR "/alt-%02d.pgm", i);
    while (access(path, F_OK) == 0 && ++i < 16);
    FILE* out = i < 16 ? fopen(path, "wb") : 0;
    if (!out) {
        say("altscreen: %s not known, its picture NOT kept (%s)", what, i < 16 ? "cannot write" : "16 kept already");
        return;
    }
    fprintf(out, "P5 %d %d 255\n", ALT_W, ALT_H);
    for (int row = 0; row < ALT_H; ++row)
        fwrite(f->data[0] + (size_t)row * (size_t)f->linesize[0], 1, ALT_W, out);
    fclose(out);
    say("altscreen: %s not known, the picture kept as %s", what, path);
}

static int luma_same(struct reader* rd, const AVFrame* f)
{
    int changed = 0;
    for (int y = 0; y < ALT_H; y += 2) {
        const uint8_t* row = f->data[0] + (size_t)y * (size_t)f->linesize[0];
        uint8_t* last = rd->grid + (y / 2) * (ALT_W / 2);
        for (int x = 0; x < ALT_W; x += 2)
            if (abs(row[x] - last[x / 2]) > ALT_SAME_LEVEL)
                ++changed;
    }
    if (rd->have_grid && changed < ALT_SAME_COUNT)
        return 1;
    for (int y = 0; y < ALT_H; y += 2) {
        const uint8_t* row = f->data[0] + (size_t)y * (size_t)f->linesize[0];
        uint8_t* last = rd->grid + (y / 2) * (ALT_W / 2);
        for (int x = 0; x < ALT_W; x += 2)
            last[x / 2] = row[x];
    }
    rd->have_grid = 1;
    return 0;
}

/* one access unit (Annex B, SPS / PPS before a key frame) decoded */
static void picture(struct reader* rd, unsigned n, int key)
{
    AVPacket pkt;
    int got = 0;
    av_init_packet(&pkt);
    pkt.data = rd->au;
    pkt.size = (int)n;
    rd->fresh = 0;   /* the decoder lets go of the picture before this one, also when it gives none */
    if (avcodec_decode_video2(rd->dec, rd->pic, &got, &pkt) < 0 || !got) {
        if (!key && ms_now() - rd->last_read_ms > 3000 && rd->keys_asked < 20) {   /* no picture yet: a key frame */
            rd->last_read_ms = ms_now();
            ++rd->keys_asked;
            airplay_alt_key_frame();
        }
        return;
    }
    ++rd->decoded;
    const AVFrame* f = rd->pic;
    if (f->width != ALT_W || f->height != ALT_H || (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)) {
        if (rd->decoded == 1)
            say("altscreen: pictures of %dx%d (format %d): not read", f->width, f->height, f->format);
        return;
    }
    rd->fresh = 1;
}

/* the picture decoded last, read if it changed */
static void read_card(struct reader* rd)
{
    const AVFrame* f = rd->pic;
    rd->fresh = 0;
    if (!rd->on || luma_same(rd, f))
        return;
    struct ac_result r;
    const long long t0 = us_now();
    ac_read(f->data[0], f->linesize[0], &r);
    rd->read_us += (unsigned long long)(us_now() - t0);
    const int icon = r.type == AC_UNKNOWN || (r.type == 34 && !r.has_angle && !r.exit_no);   /* or a ring's number */
    if (r.status == 1 && (icon || r.left_out)) {
        if (++rd->unknown_run >= 2 && !rd->unknown_saved) {
            rd->unknown_saved = 1;
            alt_keep(f, icon ? "an icon" : "a letter", icon ? 0 : 8);
        }
    } else if (r.status == 1) {
        rd->unknown_run = rd->unknown_saved = 0;
    } else
        rd->unknown_run = 0;
    ++rd->read;
    rd->last_read_ms = ms_now();
    alt_pub_reading(&g_pub, &r, ms_now());
}

static void* alt_thread(void* arg)
{
    unsigned char head[128];
    unsigned char *body = 0, *plain = 0;
    unsigned cap = 0;
    unsigned long long counter = 0;
    long long last_log = ms_now();
    struct net_addr peer;
    struct reader rd;
    int c = -1;
    (void)arg;
    memset(&rd, 0, sizeof(rd));
    rd.nal_len = 4;
    rd.on = reader_on();
    rd.checked = ms_now();
    {   /* below the program's other threads: the cluster can wait, the sound cannot */
        struct sched_param sp;
        int policy;
        if (!pthread_getschedparam(pthread_self(), &policy, &sp) && sp.sched_priority > 2) {
            sp.sched_priority -= 2;
            pthread_setschedparam(pthread_self(), policy, &sp);
        }
    }
    while (!g_closing && !g_stop) {
        c = net_accept(g_listen, &peer, 1000);
        if (c >= 0 || c == -1)
            break;
    }
    if (c < 0)
        return 0;
    say("altscreen: the iPhone connected");
    airplay_alt_show(ALT_URL);   /* the turn card alone, as ChairPlay asks again once the stream is set up */
    {
        static int registered;
        if (!registered) {
            avcodec_register_all();
            registered = 1;
        }
        AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        rd.dec = codec ? avcodec_alloc_context3(codec) : 0;
        rd.pic = av_frame_alloc();
        if (!rd.dec || !rd.pic) {
            say("altscreen: no H.264 decoder");
            goto out;
        }
        rd.dec->thread_count = 1;
        rd.dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
        if (avcodec_open2(rd.dec, codec, 0) < 0) {
            say("altscreen: the H.264 decoder did not open");
            goto out;
        }
    }
    while (!g_closing && !g_stop) {
        unsigned size, op;
        /* only the newest picture is read: a moving card sends one every 33 ms and a reading takes longer; read one after
         * the other they kept the cluster 4 to 6 s behind Waze at each new route (F10, 2026-12-22) */
        if (rd.fresh && (!net_pending(c) || ms_now() - rd.last_read_ms >= 500))
            read_card(&rd);
        if (read_ticking(c, head, sizeof(head), &rd))
            break;
        size = get32le(head);
        op = head[4];
        if (size > 4 * 1024 * 1024) {
            say("altscreen: message of %u bytes: stopping", size);
            break;
        }
        if (size + 64 > cap) {
            cap = size + 65536;
            free(body);
            free(plain);
            free(rd.au);
            body = (unsigned char*)malloc(cap);
            plain = (unsigned char*)malloc(cap);
            rd.au_cap = cap * 2 + sizeof(rd.params) + AV_INPUT_BUFFER_PADDING_SIZE;
            rd.au = (uint8_t*)malloc(rd.au_cap);
            if (!body || !plain || !rd.au)
                break;
        }
        if (size && read_ticking(c, body, size, &rd))
            break;
        tick(&rd);
        if (op == 1) {
            config(&rd, body, size);
            continue;
        }
        if (op != 0 || size < 16)
            continue;
        {
            unsigned char nonce[12];
            int key = 0;
            nonce_counter(nonce, counter++);
            if (aead_open(g_key, nonce, head, sizeof(head), body, size, plain)) {
                say("altscreen: frame %llu not authentic: stopping", counter - 1);
                break;
            }
            ++rd.frames;
            unsigned at = 0;
            const unsigned room = rd.au_cap - AV_INPUT_BUFFER_PADDING_SIZE;
            const unsigned on = annexb_convert(plain, size - 16, rd.nal_len, rd.au + rd.params_n,
                                               room - rd.params_n, &key);
            if (key && rd.params_n) {
                memcpy(rd.au, rd.params, rd.params_n);
                at = rd.params_n + on;
            } else {
                memmove(rd.au, rd.au + rd.params_n, on);
                at = on;
            }
            memset(rd.au + at, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            if (at)
                picture(&rd, at, key);
        }
        if (ms_now() - last_log >= 60000) {
            say("altscreen: %llu frames, %llu decoded, %llu read (%llu us each)", rd.frames, rd.decoded, rd.read,
                rd.read ? rd.read_us / rd.read : 0);
            last_log = ms_now();
        }
    }
out:
    say("altscreen: stream ended after %llu frames (%llu read)", rd.frames, rd.read);
    if (alt_pub_end(&g_pub))
        nav_none();
    if (rd.dec)
        avcodec_free_context(&rd.dec);
    av_frame_free(&rd.pic);
    free(body);
    free(plain);
    free(rd.au);
    net_close(c);
    return 0;
}

int alt_open(const unsigned char key[32], unsigned short* port)
{
    alt_close();
    memcpy(g_key, key, 32);
    g_listen = net_tcp_listen(0, port);
    if (g_listen < 0) {
        say("altscreen: no port");
        return -1;
    }
    g_closing = 0;
    memset(&g_pub, 0, sizeof(g_pub));
    if (pthread_create(&g_thread, 0, alt_thread, 0)) {
        net_close(g_listen);
        g_listen = -1;
        return -1;
    }
    g_on = 1;
    return 0;
}

void alt_close(void)
{
    if (!g_on)
        return;
    g_closing = 1;
    pthread_join(g_thread, 0);
    g_on = 0;
    net_close(g_listen);
    g_listen = -1;
}

#endif

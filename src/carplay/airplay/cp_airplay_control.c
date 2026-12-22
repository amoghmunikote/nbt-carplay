/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: requests on the control connection
#include "airplay_internal.h"

/* ---- requests on the control connection ---- */

static void handle(struct session* s, const struct request* q, struct response* a)
{
    a->status = 200;
    if (!strcmp(q->method, "SETUP")) {
        struct bp* d = bp_decode(q->body, q->body_n);
        const struct bp* streams = bp_get(d, "streams");
        if (!d) {
            a->status = 400;
            return;
        }
        log_plist("SETUP", d);
        if (streams && streams->type == BP_ARRAY)
            setup_streams(s, streams, a);
        else
            setup_session(s, d, a);
        bp_free(d);
        return;
    }
    if (!strcmp(q->method, "RECORD")) {
        say("airplay: RECORD");
        cp_step(STEP_PICTURE, "CarPlay: waiting for the picture");
        return;
    }
    if (!strcmp(q->method, "TEARDOWN")) {
        struct bp* d = bp_decode(q->body, q->body_n);
        teardown(s, d);
        bp_free(d);
        return;
    }
    if (strstr(q->path, "/pair-setup")) {
        pair_setup(s, q, a);
        return;
    }
    if (strstr(q->path, "/pair-verify")) {
        pair_verify(s, q, a);
        return;
    }
    if (strstr(q->path, "/auth-setup")) {
        auth_setup(q, a);
        return;
    }
    if (strstr(q->path, "/info")) {
        struct bp* info = info_plist();
        say("airplay: /info (%ux%u, view %ux%u, %u fps, %s-hand drive)", g_opt.width, g_opt.height, g_opt.width,
            g_opt.view_height > 0 && g_opt.view_height <= g_opt.height ? g_opt.view_height : g_opt.height, g_opt.fps,
            g_opt.right_hand_drive ? "right" : "left");
        plist_answer(a, info);
        return;
    }
    if (!strcmp(q->method, "POST") && strstr(q->path, "/command")) {
        struct bp* d = bp_decode(q->body, q->body_n);
        handle_command(s, d);
        bp_free(d);
        return;
    }
    if (!strcmp(q->method, "POST") && strstr(q->path, "/feedback")) {
        struct bp *d = bp_dict(), *streams = bp_set(d, "streams", bp_array());
        audio_feedback(streams, ntp_now());
        if (streams->n)
            plist_answer(a, d);
        else
            bp_free(d);
        return;
    }
    say("airplay: %s %s (%u bytes): answered 200", q->method, q->path, q->body_n);
}

static int send_answer(struct session* s, const struct request* q, struct response* a)
{
    unsigned n, wn;
    unsigned char* wire = build_response(q, a, &n);
    int r = -1;
    free(a->body);
    if (!wire)
        return -1;
    if (s->encrypted) {
        unsigned char* sealed = seal_frames(&s->c, wire, n, &wn);
        if (sealed) {
            r = net_send(s->s, sealed, (int)wn);
            free(sealed);
        }
    } else
        r = net_send(s->s, wire, (int)n);
    free(wire);
    if (s->encrypt_next) {
        s->encrypt_next = 0;
        s->encrypted = 1;
    }
    return r;
}

static void session_end(struct session* s)
{
    int current;
    s->closing = 1;
    pthread_mutex_lock(&g_m);
    if (g_open > 0)
        --g_open;
    current = g_cur == s;
    if (current)
        g_cur = 0;
    pthread_mutex_unlock(&g_m);
    if (current) {   /* only the session they belong to ends them (see g_cur) */
        mic_stop();
        screen_close();
        audio_stream_close(-1);
    }
    if (s->ev_thread_on)
        pthread_join(s->ev_thread, 0);
    net_close(s->ev_listen);
    if (s->ntp_on) {
        pthread_join(s->ntp_rx, 0);
        if (s->ntp_on == 2)
            pthread_join(s->ntp_tx, 0);
    }
    net_close(s->ntp_s);
    net_close(s->keepalive_s);
    net_close(s->s);
    flag_clear(NBT_RAM_VOICE);
}

void* session_thread(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char* raw = s->raw;
    unsigned char* plain = s->plain;
    unsigned rn = 0, pn = 0;
    char peer[80];
    say("airplay: connection from %s", net_text(&s->peer, peer, sizeof(peer)));
    pthread_mutex_lock(&g_m);
    ++g_sessions;   /* g_cur: at pair-verify */
    ++g_open;
    pthread_mutex_unlock(&g_m);
    while (!g_stop) {
        struct request q;
        int used;
        const int r = net_recv(s->s, s->encrypted ? raw + rn : plain + pn,
                               (int)(s->encrypted ? sizeof(s->raw) - rn : sizeof(s->plain) - pn), 1000);
        if (r == -2)
            continue;
        if (r <= 0) {
            say("airplay: the iPhone closed the connection");
            break;
        }
        if (s->encrypted) {
            rn += (unsigned)r;
            if (open_frames(&s->c, raw, &rn, plain, &pn, sizeof(s->plain))) {
                say("airplay: control frame not authentic");
                break;
            }
        } else
            pn += (unsigned)r;
        while ((used = parse_request(plain, pn, &q)) > 0) {
            struct response a;
            memset(&a, 0, sizeof(a));
            if (!strstr(q.path, "/feedback"))
                say("airplay: <- %s %s (%u bytes)", q.method, q.path, q.body_n);
            handle(s, &q, &a);
            if (send_answer(s, &q, &a))
                break;
            if (s->mic_pending) {   /* after the SETUP answer, as xcertplay */
                s->mic_pending = 0;
                mic_start(&s->mic_to, s->mic_key, s->mic_codec, s->mic_rate, s->mic_channels, MIC_PAYLOAD_TYPE,
                          s->mic_frames, s->mic_call);
            }
            memmove(plain, plain + used, pn - (unsigned)used);
            pn -= (unsigned)used;
        }
        if (used < 0) {
            say("airplay: unreadable request");
            break;
        }
    }
    session_end(s);
    /* the secrets (SRP, K, the shared secret, the control / event / microphone keys) are wiped before the memory goes
     * back (as the GPL fork of this code did); the buffers after them are not */
    mbedtls_platform_zeroize(s, offsetof(struct session, raw));
    free(s);
    say("airplay: session over");
    return 0;
}

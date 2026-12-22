/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: the event connection: what we send to the iPhone
#include "airplay_internal.h"

/* ---- the event connection ---- */

/* a command to the current session's iPhone over the event connection (any thread); takes command */
static int event_send(struct bp* command)
{
    char head[200];
    unsigned char *body, *plain, *wire;
    unsigned bn, wn;
    int k, r = -1;
    struct session* s;
    body = bp_encode(command, &bn);
    bp_free(command);
    if (!body)
        return -1;
    pthread_mutex_lock(&g_m);   /* the session is not freed while this is held (session_end) */
    s = g_cur;
    if (!s || s->ev_s < 0) {
        pthread_mutex_unlock(&g_m);
        free(body);
        return -1;
    }
    k = snprintf(head, sizeof(head), "POST /command RTSP/1.0\r\nContent-Type: " PLIST
                                     "\r\nContent-Length: %u\r\nCSeq: %u\r\n\r\n",
                 bn, ++s->ev_cseq);
    plain = (unsigned char*)malloc((unsigned)k + bn);
    if (plain) {
        memcpy(plain, head, (unsigned)k);
        memcpy(plain + k, body, bn);
        wire = seal_frames(&s->ev, plain, (unsigned)k + bn, &wn);
        if (wire) {
            r = net_send(s->ev_s, wire, (int)wn);
            free(wire);
        }
        free(plain);
    }
    pthread_mutex_unlock(&g_m);
    free(body);
    return r;
}

void* event_thread(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char* buf = s->ev_raw;
    unsigned char* plain = s->ev_plain;
    unsigned bn = 0, pn = 0;
    struct net_addr peer;
    int c = -1;
    while (!s->closing && !g_stop) {
        c = net_accept(s->ev_listen, &peer, 1000);
        if (c >= 0)
            break;
        if (c == -1)
            return 0;
    }
    if (c < 0)
        return 0;
    hkdf512(s->shared, 32, "Events-Salt", "Events-Write-Encryption-Key", s->ev.key_write, 32);
    hkdf512(s->shared, 32, "Events-Salt", "Events-Read-Encryption-Key", s->ev.key_read, 32);
    s->ev.n_read = s->ev.n_write = 0;
    pthread_mutex_lock(&g_m);
    s->ev_s = c;
    pthread_mutex_unlock(&g_m);
    say("airplay: event connection up");
    while (!s->closing && !g_stop) {
        struct request q;
        int used;
        const int r = net_recv(c, buf + bn, (int)(sizeof(s->ev_raw) - bn), 1000);
        if (r == -2)
            continue;
        if (r <= 0)
            break;
        bn += (unsigned)r;
        if (open_frames(&s->ev, buf, &bn, plain, &pn, sizeof(s->ev_plain))) {
            say("airplay: event connection: frame not authentic");
            break;
        }
        while ((used = parse_request(plain, pn, &q)) > 0) {
            if (strncmp(q.method, "RTSP/", 5) && strncmp(q.method, "HTTP/", 5)) {   /* a request, not an answer */
                struct response a;
                unsigned char* wire;
                unsigned wn;
                memset(&a, 0, sizeof(a));
                a.status = 200;
                if (!strcmp(q.method, "POST") && strstr(q.path, "/command")) {
                    struct bp* body = bp_decode(q.body, q.body_n);
                    handle_command(s, body);
                    bp_free(body);
                }
                wire = build_response(&q, &a, &wn);
                if (wire) {
                    unsigned sealed_n;
                    unsigned char* sealed;
                    pthread_mutex_lock(&g_m);
                    sealed = seal_frames(&s->ev, wire, wn, &sealed_n);
                    if (sealed) {
                        net_send(c, sealed, (int)sealed_n);
                        free(sealed);
                    }
                    pthread_mutex_unlock(&g_m);
                    free(wire);
                }
            }
            memmove(plain, plain + used, pn - (unsigned)used);
            pn -= (unsigned)used;
        }
        if (used < 0) {
            say("airplay: event connection: unreadable message");
            break;
        }
    }
    say("airplay: event connection closed");
    pthread_mutex_lock(&g_m);
    s->ev_s = -1;
    pthread_mutex_unlock(&g_m);
    net_close(c);
    return 0;
}

void airplay_hid(unsigned uid, const unsigned char* report, unsigned n)
{
    struct bp* c = bp_dict();
    char id[16];
    snprintf(id, sizeof(id), "%x", uid);
    bp_set(c, "type", bp_str("hidSendReport"));
    bp_set(c, "uuid", bp_str(id));
    bp_set(c, "hidReport", bp_data(report, n));
    event_send(c);
}

void send_simple(const char* type, struct bp* params)
{
    struct bp* c = bp_dict();
    bp_set(c, "type", bp_str(type));
    bp_set(c, "params", params ? params : bp_dict());
    event_send(c);
}

void airplay_siri(void)
{
    struct bp* p = bp_dict();
    bp_set(p, "siriAction", bp_int(2));
    send_simple("requestSiri", p);
    p = bp_dict();
    bp_set(p, "siriAction", bp_int(3));
    send_simple("requestSiri", p);
}

void airplay_key_frame(void)
{
    send_simple("forceKeyFrame", 0);
}

/* the iPhone is asked to show one of its CarPlay apps by its URL ("mobilephone:" for Phone, "maps:" for Maps; none:
 * CarPlay's home). What is known: requestUI is one of the commands the iPhone accepts from the head unit
 * (iOS 27's carEndpoint_processEventCreatingResponse, github.com/luka-dev/mib2q-carplay-rgi, docs/cluster-and-rgi/
 * THIRD_PARTY_NAV_APPS.md), but nothing public gives its parameters; showUI {uuid, url} is documented there and in
 * ChairPlay (GPL-3.0, upstream AirPlaySession.showClusterUrl), though only seen for the cluster display. So: requestUI
 * {url} (as since 2026-12-03), or, with the package file carplay.ui-command saying showUI, showUI {uuid: the main
 * display's, url}: one car test decides (CAR-INPUT(tel-key-url)). Not car-tested. */
void airplay_request_ui(const char* url)
{
    struct bp* p = bp_dict();
    char how[16] = {0};
    const int show = file_read(NBT_SET_CARPLAY_UI_COMMAND, how, sizeof(how) - 1) > 0 &&
                     !strncmp(how, "showUI", 6);
    if (show)
        bp_set(p, "uuid", bp_str(MAIN_UUID));
    if (url && *url)
        bp_set(p, "url", bp_str(url));
    send_simple(show ? "showUI" : "requestUI", p);
    say("airplay: %s %s", show ? "showUI" : "requestUI", url && *url ? url : "(CarPlay's home)");
}

static int g_night_told = -1;   /* what the iPhone was told on this event connection; -1 nothing yet */

/* 1 night, 0 day, -1 unknown (Automatic without the headlights' value: the iPhone keeps its own) */
static int night_wanted(const char** why)
{
    char b[96];
    int n = file_read(COLOR_SCHEME_FILE, b, sizeof(b) - 1);
    const char* p;
    if (n > 0) {
        b[n] = 0;
        if (!strncmp(b, "night", 5)) { *why = "Color scheme: Night"; return 1; }
        if (!strncmp(b, "day", 3)) { *why = "Color scheme: Day"; return 0; }
    }
    n = file_read(HEADLIGHTS_FILE, b, sizeof(b) - 1);
    if (n <= 0)
        return -1;
    b[n] = 0;
    p = strstr(b, "\"headlights\":");
    if (!p || p[13] < '0' || p[13] > '9')
        return -1;
    *why = "Automatic, the headlights";
    return atoi(p + 13) != 0;
}

void airplay_night_poll(void)
{
    static long long next;
    const char* why = "";
    struct bp* p;
    int n;
    if (ms_now() < next)
        return;
    next = ms_now() + 1000;
    if (!airplay_connected()) {
        g_night_told = -1;   /* a new event connection is told again */
        return;
    }
    n = night_wanted(&why);
    if (n < 0 || n == g_night_told)
        return;
    p = bp_dict();
    bp_set(p, "nightMode", bp_bool(n));
    send_simple("setNightMode", p);
    g_night_told = n;
    say("airplay: night mode %s (%s)", n ? "on" : "off", why);
}

int airplay_connected(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_cur && g_cur->ev_s >= 0;
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_sessions(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_sessions;
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_open(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_open;
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_active(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_cur != 0;
    pthread_mutex_unlock(&g_m);
    return r;
}

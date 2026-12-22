/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: the listening socket and start-up (the header comment is in airplay_internal.h)
#include "airplay_internal.h"

static int g_listen = -1;

static void* listen_thread(void* arg)
{
    (void)arg;
    while (!g_stop) {
        struct net_addr peer;
        const int c = net_accept(g_listen, &peer, 1000);
        struct session* s;
        pthread_t t;
        if (c == -2)
            continue;
        if (c < 0) {
            sleep_ms(200);
            continue;
        }
        cp_reached(STOP_NET);   /* the network works: the iPhone reached us */
        s = (struct session*)calloc(1, sizeof(*s));
        if (!s) {
            net_close(c);
            continue;
        }
        s->s = c;
        s->peer = peer;
        s->ev_listen = s->ev_s = s->ntp_s = s->keepalive_s = -1;
        if (pthread_create(&t, 0, session_thread, s)) {
            net_close(c);
            free(s);
            continue;
        }
        pthread_detach(t);
    }
    return 0;
}

int airplay_start(unsigned short port)
{
    pthread_t t;
    unsigned short bound = 0;
    g_listen = net_tcp_listen(port, &bound);
    if (g_listen < 0) {
        say("airplay: port %u not available", port);
        return -1;
    }
    if (pthread_create(&t, 0, listen_thread, 0))
        return -1;
    pthread_detach(t);
    say("airplay: listening on port %u", bound);
    return 0;
}

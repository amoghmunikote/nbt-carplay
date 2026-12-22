/* nbt_carplay: mDNS responder and browser, and the connect request, on lwIP over the USB Wi-Fi stick's network
 * (cp_mdns.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 * One thread on nbt_carplay's sockets (cp_net_lwip.c: dual stack, IPv4 as IPv4-mapped addresses): UDP 5353 (multicast to
 * 224.0.0.251 arrives without IGMP: lwIP takes multicast on an interface with an IPv4 address, lwipopts.h), TTL 255
 * as RFC 6762 asks. It announces our receiver twice at the start
 * and whenever the iPhone joins, answers queries for it, asks for "_carplay-ctrl._tcp.local" every 2 s (then every
 * 5 s) and, once the iPhone's service is known, sends it the connect request; again every 10 s until an AirPlay
 * session comes (airplay_sessions()). A response from the iPhone without an A record: its packet's source address.
 */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "cp.h"
#include "cp_mdns.h"

static struct mdns_info g_m;
static volatile int g_run;
static volatile int g_reannounce;
static volatile unsigned g_invites;
static pthread_t g_t;
static int g_s = -1;

void mdns_reannounce(void)
{
    g_reannounce = 1;
}

unsigned mdns_invites(void)
{
    return g_invites;
}

static void send_to(const unsigned char* b, unsigned n, const unsigned char ip[4], unsigned port)
{
    struct net_addr a;
    net_addr_v4(&a, ip, (unsigned short)port);
    net_sendto(g_s, b, (int)n, &a);
}

static const unsigned char GROUP[4] = {224, 0, 0, 251};

/* the connect request over TCP; 1 if the iPhone answered */
static int invite(const unsigned char ip[4], unsigned port)
{
    char req[400], ans[256];
    struct net_addr to;
    const unsigned n = invite_request(req, sizeof(req), ip, port, g_m.srcvers, g_m.deviceid);
    int s, r = -1;
    if (!n)
        return 0;
    net_addr_v4(&to, ip, (unsigned short)port);
    s = net_tcp_connect(&to, 5000);
    if (s >= 0) {
        if (!net_send(s, req, (int)n))
            r = net_recv(s, ans, sizeof(ans) - 1, 5000);
        net_close(s);
    }
    if (r > 0) {
        char* e;
        ans[r] = 0;
        if ((e = strstr(ans, "\r\n")) != 0)
            *e = 0;
        say("invite: connect request to %u.%u.%u.%u:%u -> %s", ip[0], ip[1], ip[2], ip[3], port, ans);
        return 1;
    }
    say("invite: connect request to %u.%u.%u.%u:%u: %s", ip[0], ip[1], ip[2], ip[3], port,
        s < 0 ? "no connection" : "no answer");
    return 0;
}

static void* run(void* arg)
{
    static unsigned char b[1500], out[1500];
    struct mdns_peer peer;
    long long next_query = 0, next_invite = 0, next_announce = 0;
    unsigned queries = 0, announces = 0;
    int announced_logged = 0;
    (void)arg;
    memset(&peer, 0, sizeof(peer));
    while (g_run) {
        const long long t = ms_now();
        struct net_addr from;
        unsigned char from_ip[4] = {0, 0, 0, 0};
        int r;
        if (g_reannounce) {
            g_reannounce = 0;
            announces = 0;
            next_announce = 0;
            next_query = 0;
        }
        if (announces < 2 && t >= next_announce) {
            const unsigned n = mdns_announce(&g_m, out, sizeof(out));
            if (n)
                send_to(out, n, GROUP, MDNS_PORT);
            if (!announces++) {
                if (!announced_logged) {
                    announced_logged = 1;
                    say("mdns: \"%s\" (_airplay._tcp, %s.local = %u.%u.%u.%u, port %u) announced", g_m.instance,
                        g_m.host, g_m.ip[0], g_m.ip[1], g_m.ip[2], g_m.ip[3], g_m.port);
                } else
                    say("mdns: re-announced \"%s\" (%u.%u.%u.%u:%u)", g_m.instance, g_m.ip[0], g_m.ip[1], g_m.ip[2],
                        g_m.ip[3], g_m.port);
            }
            next_announce = t + 1000;
        }
        if (!airplay_sessions() && t >= next_query) {
            const unsigned n = mdns_browse_query(out, sizeof(out));
            if (n)
                send_to(out, n, GROUP, MDNS_PORT);
            next_query = t + (++queries < 10 ? 2000 : 5000);
        }
        if (!airplay_sessions() && peer.have_srv && peer.port && (peer.have_ip) && t >= next_invite) {
            if (invite(peer.ip, peer.port))
                ++g_invites;
            next_invite = t + 10000;
        }
        r = net_recvfrom(g_s, b, sizeof(b), 200, &from);
        if (r < 12 || net_addr_get_v4(&from, from_ip))
            continue;   /* nothing, or over IPv6 (we ask and answer over IPv4) */
        {   /* what the iPhone says and asks (the first 40 messages from others): the first name in each */
            static unsigned logged;
            unsigned char ip4[4];
            if (logged < 40 && !net_addr_get_v4(&from, ip4) && memcmp(ip4, g_m.ip, 4)) {
                char name[128];
                ++logged;
                mdns_first_name(b, (unsigned)r, name, sizeof(name));
                say("mdns: <- %s from %u.%u.%u.%u:%u (%d bytes): %s", (b[2] & 0x80) ? "response" : "query", ip4[0],
                    ip4[1], ip4[2], ip4[3], from.port, r, name);
            }
        }
        if (b[2] & 0x80) {   /* a response: the iPhone's service? */
            struct mdns_peer before = peer;
            if (mdns_take_response(b, (unsigned)r, &peer)) {
                if (!peer.have_ip && peer.have_srv) {   /* no A record: where the answer came from */
                    memcpy(peer.ip, from_ip, 4);
                    peer.have_ip = 1;
                }
                if (strcmp(before.instance, peer.instance) || before.port != peer.port ||
                    memcmp(before.ip, peer.ip, 4) || before.have_srv != peer.have_srv)
                    say("mdns: iPhone's %s: %s port %u, %u.%u.%u.%u", peer.instance,
                        peer.have_srv ? peer.target : "(no SRV yet)", peer.port, peer.ip[0], peer.ip[1], peer.ip[2],
                        peer.ip[3]);
                if (peer.have_srv && peer.have_ip && !before.have_srv)
                    next_invite = 0;
            }
        } else {
            const unsigned from_port = from.port;
            const int legacy = from_port != MDNS_PORT;
            const unsigned n = mdns_answer(&g_m, b, (unsigned)r, legacy, out, sizeof(out));
            if (n) {
                if (legacy)
                    send_to(out, n, from_ip, from_port);
                else
                    send_to(out, n, GROUP, MDNS_PORT);
            }
        }
    }
    return 0;
}

int mdns_start(const struct mdns_info* m)
{
    unsigned short bound = 0;
    g_m = *m;
    g_s = net_udp(MDNS_PORT, &bound);
    if (g_s < 0) {
        say("mdns: port %u not available", MDNS_PORT);
        return -1;
    }
    net_set_ttl(g_s, 255);
    g_reannounce = 0;
    g_run = 1;
    if (pthread_create(&g_t, 0, run, 0)) {
        g_run = 0;
        net_close(g_s);
        g_s = -1;
        return -1;
    }
    return 0;
}

void mdns_stop(void)
{
    if (!g_run)
        return;
    g_run = 0;
    pthread_join(g_t, 0);
    net_close(g_s);
    g_s = -1;
}

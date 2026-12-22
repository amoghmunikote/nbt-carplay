/* nbt_carplay, local wireless mode (docs/WIRELESS-LOCAL-WIFI.md): mDNS (RFC 6762 / 6763) on the USB Wi-Fi stick's
 * network, what avahi and nbt-bridge.py do on the bridge board: our AirPlay receiver published as _airplay._tcp, the
 * iPhone's _carplay-ctrl._tcp browsed for, and the iPhone asked to connect (GET /ctrl-int/1/connect).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_CARPLAY_MDNS_H
#define NBT_CARPLAY_MDNS_H

#define MDNS_PORT 5353
#define MDNS_MAX_TXT 12

struct mdns_info {
    char instance[64];            /* "BMW NBT" */
    char host[64];                /* "NBT-CarPlay" (.local) */
    unsigned char ip[4];          /* our IPv4 address */
    unsigned port;                /* AirPlay: 7000 */
    char txt[MDNS_MAX_TXT][200];  /* "deviceid=...", "features=...", ... */
    unsigned ntxt;
    char deviceid[18];            /* the AirPlay device id "aa:bb:cc:dd:ee:ff" (CarPlayStartSession's) */
    char srcvers[16];
};

/* ---- cp_mdns_msg.c: the messages (no sockets; test_mdns_host.c) ---- */

/* our records for the questions in a query (0 = nothing asked of ours): a response into out, its length; *legacy: the
 * query came from a port other than 5353 (an answer to that port, with its id and questions) */
unsigned mdns_answer(const struct mdns_info* m, const unsigned char* q, unsigned qn, int legacy, unsigned char* out,
                     unsigned size);
/* every record of ours, unasked (an announcement) */
unsigned mdns_announce(const struct mdns_info* m, unsigned char* out, unsigned size);
/* the question "PTR _carplay-ctrl._tcp.local" */
unsigned mdns_browse_query(unsigned char* out, unsigned size);

/* an iPhone's _carplay-ctrl service, from the answers of a response (with what earlier responses gave) */
struct mdns_peer {
    char instance[128];   /* "<name>._carplay-ctrl._tcp.local" */
    char target[128];     /* its host ("....local") */
    unsigned port;
    unsigned char ip[4];
    int have_srv, have_ip;
};
/* 1 if the response named a _carplay-ctrl instance or gave its SRV / A record (p updated), else 0 */
int mdns_take_response(const unsigned char* r, unsigned n, struct mdns_peer* p);
/* the first name in a message (question or record), for the log; "?" */
void mdns_first_name(const unsigned char* m, unsigned n, char* out, unsigned size);
/* the request that asks the iPhone to connect to the receiver deviceid (as nbt-bridge.py / xcertplay) */
unsigned invite_request(char* out, unsigned size, const unsigned char ip[4], unsigned port, const char* srcvers,
                        const char* deviceid);

/* ---- cp_mdns.c: the thread on lwIP ---- */

int mdns_start(const struct mdns_info* m);   /* responder, browser, invite; 0, -1 */
void mdns_stop(void);
void mdns_reannounce(void);                  /* announce our receiver again now (iPhone joined / DHCP) */
unsigned mdns_invites(void);                 /* connect requests the iPhone answered */

#endif

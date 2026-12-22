/* nbt_wifi: the DHCP server (wifi_dhcp.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#include <stdio.h>
#include <string.h>
#include "wifi_dhcp.h"

enum { DISCOVER = 1, OFFER, REQUEST, DECLINE, ACK, NAK, RELEASE, INFORM };
static const char* const NAMES[] = {"?", "DISCOVER", "OFFER", "REQUEST", "DECLINE", "ACK", "NAK", "RELEASE", "INFORM"};

void dhcp_init(struct dhcp_server* d, const unsigned char mac[6], const unsigned char ip[4],
               const unsigned char mask[4], unsigned first, unsigned last, unsigned lease_s)
{
    memset(d, 0, sizeof(*d));
    memcpy(d->mac, mac, 6);
    memcpy(d->ip, ip, 4);
    memcpy(d->mask, mask, 4);
    d->first = first;
    d->last = last;
    d->lease_s = lease_s;
}

unsigned ip_checksum(const unsigned char* p, unsigned n)
{
    unsigned long sum = 0;
    unsigned i;
    for (i = 0; i + 1 < n; i += 2)
        sum += (unsigned)p[i] << 8 | p[i + 1];
    if (n & 1)
        sum += (unsigned)p[n - 1] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (unsigned)(~sum & 0xffff);
}

/* the lease of mac, or a new one (a free host, else the oldest lease); requested: the host the client asks for */
static int lease_for(struct dhcp_server* d, const unsigned char mac[6], unsigned requested, long long now)
{
    int i, free_i = -1, old_i = 0;
    unsigned h;
    for (i = 0; i < DHCP_LEASES; ++i)
        if (d->leases[i].host && !memcmp(d->leases[i].mac, mac, 6))
            return i;
    for (i = 0; i < DHCP_LEASES; ++i) {
        if (!d->leases[i].host || d->leases[i].until_ms < now) {
            if (free_i < 0)
                free_i = i;
        } else if (d->leases[i].until_ms < d->leases[old_i].until_ms)
            old_i = i;
    }
    i = free_i >= 0 ? free_i : old_i;
    memcpy(d->leases[i].mac, mac, 6);
    d->leases[i].host = 0;
    /* the requested address if it is in the pool and nobody else's, else the first free one */
    for (h = requested; h; h = 0) {
        int j, taken = 0;
        if (h < d->first || h > d->last)
            break;
        for (j = 0; j < DHCP_LEASES; ++j)
            if (j != i && d->leases[j].host == h && d->leases[j].until_ms >= now)
                taken = 1;
        if (!taken) {
            d->leases[i].host = (unsigned char)h;
            return i;
        }
    }
    for (h = d->first; h <= d->last; ++h) {
        int j, taken = 0;
        for (j = 0; j < DHCP_LEASES; ++j)
            if (j != i && d->leases[j].host == h && d->leases[j].until_ms >= now)
                taken = 1;
        if (!taken) {
            d->leases[i].host = (unsigned char)h;
            return i;
        }
    }
    return -1;
}

static unsigned opt(unsigned char* p, unsigned at, unsigned code, const void* v, unsigned n)
{
    p[at] = (unsigned char)code;
    p[at + 1] = (unsigned char)n;
    memcpy(p + at + 2, v, n);
    return at + 2 + n;
}

static void put32(unsigned char* p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

/* the answer: Ethernet + IPv4 + UDP 67 -> 68 + BOOTP reply with the options */
static unsigned answer(struct dhcp_server* d, const unsigned char* req, unsigned type, const unsigned char yi[4],
                       unsigned char* out, unsigned out_size)
{
    const unsigned char* bootp = req;
    unsigned char* e = out;
    unsigned char* ip = out + 14;
    unsigned char* udp = ip + 20;
    unsigned char* b = udp + 8;
    unsigned at, len, sum;
    unsigned char t[4];
    const unsigned char flags_broadcast = bootp[10] & 0x80;
    if (out_size < 14 + 20 + 8 + 300)
        return 0;
    memset(out, 0, 14 + 20 + 8 + 300);
    /* BOOTP */
    b[0] = 2;   /* reply */
    b[1] = 1;
    b[2] = 6;
    memcpy(b + 4, bootp + 4, 4);    /* xid */
    memcpy(b + 10, bootp + 10, 2);  /* flags */
    memcpy(b + 12, bootp + 12, 4);  /* ciaddr */
    if (type != NAK)
        memcpy(b + 16, yi, 4);      /* yiaddr */
    memcpy(b + 20, d->ip, 4);       /* siaddr */
    memcpy(b + 28, bootp + 28, 16); /* chaddr */
    b[236] = 99;
    b[237] = 130;
    b[238] = 83;
    b[239] = 99;
    at = 240;
    t[0] = (unsigned char)type;
    at = opt(b, at, 53, t, 1);
    at = opt(b, at, 54, d->ip, 4);
    if (type == OFFER || type == ACK) {
        if (yi[0] || yi[1] || yi[2] || yi[3]) {   /* not for INFORM */
            put32(t, d->lease_s);
            at = opt(b, at, 51, t, 4);
            put32(t, d->lease_s / 2);
            at = opt(b, at, 58, t, 4);
            put32(t, d->lease_s * 7 / 8);
            at = opt(b, at, 59, t, 4);
        }
        at = opt(b, at, 1, d->mask, 4);
    }
    b[at++] = 255;
    if (at < 300)
        at = 300;   /* BOOTP's minimum */
    /* UDP 67 -> 68 */
    len = 8 + at;
    udp[0] = 0;
    udp[1] = 67;
    udp[2] = 0;
    udp[3] = 68;
    udp[4] = (unsigned char)(len >> 8);
    udp[5] = (unsigned char)len;
    /* IPv4: to the new address and the client's MAC, or broadcast when the client asked for it or for a NAK */
    ip[0] = 0x45;
    ip[2] = (unsigned char)((20 + len) >> 8);
    ip[3] = (unsigned char)(20 + len);
    ip[8] = 64;
    ip[9] = 17;
    memcpy(ip + 12, d->ip, 4);
    if (flags_broadcast || type == NAK || !(yi[0] || yi[1] || yi[2] || yi[3])) {
        if (type == ACK && (bootp[12] | bootp[13] | bootp[14] | bootp[15]) && !flags_broadcast)
            memcpy(ip + 16, bootp + 12, 4);   /* INFORM: to ciaddr */
        else
            memset(ip + 16, 0xff, 4);
    } else
        memcpy(ip + 16, yi, 4);
    sum = ip_checksum(ip, 20);
    ip[10] = (unsigned char)(sum >> 8);
    ip[11] = (unsigned char)sum;
    {   /* the UDP checksum over the pseudo header */
        unsigned char ph[12 + 8 + 312];
        if (len <= sizeof(ph) - 12) {
            memcpy(ph, ip + 12, 8);
            ph[8] = 0;
            ph[9] = 17;
            ph[10] = (unsigned char)(len >> 8);
            ph[11] = (unsigned char)len;
            memcpy(ph + 12, udp, len);
            sum = ip_checksum(ph, 12 + len);
            if (!sum)
                sum = 0xffff;
            udp[6] = (unsigned char)(sum >> 8);
            udp[7] = (unsigned char)sum;
        }
    }
    /* Ethernet */
    if (ip[16] == 0xff && ip[17] == 0xff)
        memset(e, 0xff, 6);
    else
        memcpy(e, bootp + 28, 6);
    memcpy(e + 6, d->mac, 6);
    e[12] = 0x08;
    e[13] = 0x00;
    return 14 + 20 + len;
}

int dhcp_input(struct dhcp_server* d, const unsigned char* frame, unsigned n, long long now_ms, unsigned char* out,
               unsigned out_size, unsigned* out_n, char* log, unsigned log_size, unsigned char leased[4])
{
    const unsigned char *ip, *udp, *b;
    unsigned ihl, ulen, at, type = 0, requested = 0, server_given = 0, i;
    unsigned char server[4] = {0, 0, 0, 0}, yi[4];
    char mac[18];
    *out_n = 0;
    log[0] = 0;
    memset(leased, 0, 4);
    if (n < 14 + 20 + 8 + 240 || frame[12] != 0x08 || frame[13] != 0x00)
        return 0;
    ip = frame + 14;
    ihl = (ip[0] & 0x0f) * 4u;
    if ((ip[0] >> 4) != 4 || ihl < 20 || ip[9] != 17 || 14 + ihl + 8 > n)
        return 0;
    udp = ip + ihl;
    if (udp[0] != 0 || udp[1] != 68 || udp[2] != 0 || udp[3] != 67)
        return 0;
    ulen = (unsigned)udp[4] << 8 | udp[5];
    if (ulen < 8 + 240 || 14 + ihl + ulen > n)
        return 1;   /* to our server port, but broken: taken, no answer */
    b = udp + 8;
    if (b[0] != 1 || b[1] != 1 || b[2] != 6 || b[236] != 99 || b[237] != 130 || b[238] != 83 || b[239] != 99)
        return 1;
    for (at = 240; at < ulen - 8;) {
        const unsigned code = b[at];
        unsigned len;
        if (code == 255)
            break;
        if (code == 0) {
            ++at;
            continue;
        }
        if (at + 2 > ulen - 8)
            break;
        len = b[at + 1];
        if (at + 2 + len > ulen - 8)
            break;
        if (code == 53 && len == 1)
            type = b[at + 2];
        else if (code == 50 && len == 4 && !memcmp(b + at + 2, d->ip, 3))
            requested = b[at + 5];
        else if (code == 54 && len == 4) {
            memcpy(server, b + at + 2, 4);
            server_given = 1;
        }
        at += 2 + len;
    }
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", b[28], b[29], b[30], b[31], b[32], b[33]);
    if (type < DISCOVER || type > INFORM)
        return 1;
    if (type == DISCOVER || type == REQUEST) {
        int l;
        /* a REQUEST for another server: that client is not ours any more */
        if (type == REQUEST && server_given && memcmp(server, d->ip, 4))
            return 1;
        if (type == REQUEST && !requested && (b[12] || b[13] || b[14] || b[15]) && !memcmp(b + 12, d->ip, 3))
            requested = b[15];   /* renewing: ciaddr */
        l = lease_for(d, b + 28, requested, now_ms);
        if (l < 0) {
            snprintf(log, log_size, "DHCP %s from %s: the pool is full", NAMES[type], mac);
            return 1;
        }
        memcpy(yi, d->ip, 3);
        yi[3] = d->leases[l].host;
        if (type == REQUEST && requested && requested != d->leases[l].host) {
            *out_n = answer(d, b, NAK, yi, out, out_size);
            snprintf(log, log_size, "DHCP REQUEST %u.%u.%u.%u from %s: NAK", d->ip[0], d->ip[1], d->ip[2], requested,
                     mac);
            d->leases[l].host = 0;
            return 1;
        }
        d->leases[l].until_ms = now_ms + (type == DISCOVER ? 60000LL : (long long)d->lease_s * 1000);
        *out_n = answer(d, b, type == DISCOVER ? OFFER : ACK, yi, out, out_size);
        snprintf(log, log_size, "DHCP %s %u.%u.%u.%u to %s", type == DISCOVER ? "OFFER" : "ACK", yi[0], yi[1], yi[2],
                 yi[3], mac);
        if (type == REQUEST)
            memcpy(leased, yi, 4);
        return 1;
    }
    if (type == RELEASE || type == DECLINE) {
        for (i = 0; i < DHCP_LEASES; ++i)
            if (d->leases[i].host && !memcmp(d->leases[i].mac, b + 28, 6))
                d->leases[i].host = 0;
        snprintf(log, log_size, "DHCP %s from %s", NAMES[type], mac);
        return 1;
    }
    if (type == INFORM) {
        memset(yi, 0, 4);
        *out_n = answer(d, b, ACK, yi, out, out_size);
        snprintf(log, log_size, "DHCP INFORM from %s: ACK", mac);
        return 1;
    }
    return 1;
}

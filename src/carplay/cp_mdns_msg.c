/* nbt_carplay: mDNS messages and the connect request (cp_mdns.h); no sockets here (test_mdns_host.c).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cp_mdns.h"

enum { T_A = 1, T_PTR = 12, T_TXT = 16, T_AAAA = 28, T_SRV = 33, T_ANY = 255 };
#define C_IN 1
#define C_FLUSH 0x8000
#define TTL_HOST 120
#define TTL_OTHER 4500

static const char AIRPLAY[] = "_airplay._tcp.local";
static const char CTRL[] = "_carplay-ctrl._tcp.local";
static const char SERVICES[] = "_services._dns-sd._udp.local";

struct w {
    unsigned char* p;
    unsigned n, size;
    int bad;
};

static void put(struct w* w, const void* d, unsigned k)
{
    if (w->n + k > w->size) {
        w->bad = 1;
        return;
    }
    memcpy(w->p + w->n, d, k);
    w->n += k;
}

static void put8(struct w* w, unsigned v)
{
    unsigned char b = (unsigned char)v;
    put(w, &b, 1);
}

static void put16(struct w* w, unsigned v)
{
    put8(w, v >> 8);
    put8(w, v);
}

static void put32(struct w* w, unsigned v)
{
    put16(w, v >> 16);
    put16(w, v);
}

/* a name as labels: "BMW NBT._airplay._tcp.local" -> 7 BMW NBT 8 _airplay 4 _tcp 5 local 0 (the instance's own label
 * may hold dots: first is the number of leading labels taken as one) */
static void put_name(struct w* w, const char* first, const char* rest)
{
    if (first) {
        const unsigned k = (unsigned)strlen(first);
        put8(w, k > 63 ? 63 : k);
        put(w, first, k > 63 ? 63 : k);
    }
    while (rest && *rest) {
        const char* dot = strchr(rest, '.');
        const unsigned k = dot ? (unsigned)(dot - rest) : (unsigned)strlen(rest);
        put8(w, k);
        put(w, rest, k);
        rest += k + (dot ? 1 : 0);
    }
    put8(w, 0);
}

static void header(struct w* w, unsigned id, unsigned flags, unsigned qd, unsigned an, unsigned ar)
{
    put16(w, id);
    put16(w, flags);
    put16(w, qd);
    put16(w, an);
    put16(w, 0);
    put16(w, ar);
}

static void rr_head(struct w* w, const char* first, const char* rest, unsigned type, unsigned cls, unsigned ttl)
{
    put_name(w, first, rest);
    put16(w, type);
    put16(w, cls);
    put32(w, ttl);
}

static void rr_ptr(struct w* w, const struct mdns_info* m, unsigned cls_flush)
{
    unsigned at;
    rr_head(w, 0, AIRPLAY, T_PTR, C_IN | cls_flush, TTL_OTHER);
    at = w->n;
    put16(w, 0);
    put_name(w, m->instance, AIRPLAY);
    if (!w->bad) {
        w->p[at] = (unsigned char)((w->n - at - 2) >> 8);
        w->p[at + 1] = (unsigned char)(w->n - at - 2);
    }
}

static void rr_srv(struct w* w, const struct mdns_info* m)
{
    unsigned at;
    rr_head(w, m->instance, AIRPLAY, T_SRV, C_IN | C_FLUSH, TTL_HOST);
    at = w->n;
    put16(w, 0);
    put16(w, 0);   /* priority */
    put16(w, 0);   /* weight */
    put16(w, m->port);
    put_name(w, m->host, "local");
    if (!w->bad) {
        w->p[at] = (unsigned char)((w->n - at - 2) >> 8);
        w->p[at + 1] = (unsigned char)(w->n - at - 2);
    }
}

static void rr_txt(struct w* w, const struct mdns_info* m)
{
    unsigned at, i;
    rr_head(w, m->instance, AIRPLAY, T_TXT, C_IN | C_FLUSH, TTL_OTHER);
    at = w->n;
    put16(w, 0);
    for (i = 0; i < m->ntxt; ++i) {
        const unsigned k = (unsigned)strlen(m->txt[i]);
        put8(w, k > 255 ? 255 : k);
        put(w, m->txt[i], k > 255 ? 255 : k);
    }
    if (!w->bad) {
        w->p[at] = (unsigned char)((w->n - at - 2) >> 8);
        w->p[at + 1] = (unsigned char)(w->n - at - 2);
    }
}

static void rr_a(struct w* w, const struct mdns_info* m)
{
    rr_head(w, m->host, "local", T_A, C_IN | C_FLUSH, TTL_HOST);
    put16(w, 4);
    put(w, m->ip, 4);
}

static void rr_services(struct w* w)
{
    unsigned at;
    rr_head(w, 0, SERVICES, T_PTR, C_IN, TTL_OTHER);
    at = w->n;
    put16(w, 0);
    put_name(w, 0, AIRPLAY);
    if (!w->bad) {
        w->p[at] = (unsigned char)((w->n - at - 2) >> 8);
        w->p[at + 1] = (unsigned char)(w->n - at - 2);
    }
}

/* a name at p[at] in the message (with compression) as text "a.b.c" (case kept), its end in *next: 0, -1 */
static int read_name(const unsigned char* m, unsigned n, unsigned at, char* out, unsigned size, unsigned* next)
{
    unsigned o = 0, hops = 0, end = 0;
    int jumped = 0;
    out[0] = 0;
    for (;;) {
        unsigned k;
        if (at >= n)
            return -1;
        k = m[at];
        if ((k & 0xc0) == 0xc0) {
            if (at + 1 >= n || ++hops > 16)
                return -1;
            if (!jumped)
                end = at + 2;
            jumped = 1;
            at = (k & 0x3f) << 8 | m[at + 1];
            continue;
        }
        if (k & 0xc0)
            return -1;
        if (!k) {
            if (!jumped)
                end = at + 1;
            break;
        }
        if (at + 1 + k > n || o + k + 2 > size)
            return -1;
        if (o)
            out[o++] = '.';
        memcpy(out + o, m + at + 1, k);
        o += k;
        at += 1 + k;
    }
    out[o] = 0;
    *next = end;
    return 0;
}

static int same(const char* a, const char* b)
{
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

unsigned mdns_answer(const struct mdns_info* m, const unsigned char* q, unsigned qn, int legacy, unsigned char* out,
                     unsigned size)
{
    char name[256], inst[160], host[80];
    unsigned at = 12, i, qd;
    int want_ptr = 0, want_srv = 0, want_txt = 0, want_a = 0, want_services = 0;
    unsigned qstart = 12, qend = 12;
    struct w w = {out, 0, size, 0};
    if (qn < 12 || (q[2] & 0x80))
        return 0;   /* not a query */
    qd = (unsigned)q[4] << 8 | q[5];
    snprintf(inst, sizeof(inst), "%s.%s", m->instance, AIRPLAY);
    snprintf(host, sizeof(host), "%s.local", m->host);
    for (i = 0; i < qd; ++i) {
        unsigned type;
        if (read_name(q, qn, at, name, sizeof(name), &at) || at + 4 > qn)
            return 0;
        type = (unsigned)q[at] << 8 | q[at + 1];
        at += 4;
        qend = at;
        if (same(name, AIRPLAY) && (type == T_PTR || type == T_ANY))
            want_ptr = 1;
        else if (same(name, inst) && (type == T_SRV || type == T_TXT || type == T_ANY)) {
            want_srv |= type != T_TXT;
            want_txt |= type != T_SRV;
        } else if (same(name, host) && (type == T_A || type == T_ANY))
            want_a = 1;
        else if (same(name, SERVICES) && (type == T_PTR || type == T_ANY))
            want_services = 1;
    }
    if (!want_ptr && !want_srv && !want_txt && !want_a && !want_services)
        return 0;
    {
        const unsigned an = (unsigned)want_ptr + (unsigned)want_srv + (unsigned)want_txt + (unsigned)want_a +
                            (unsigned)want_services;
        /* a PTR answer brings SRV, TXT and A as additional records; an SRV answer the A record */
        const unsigned ar = want_ptr ? 3u - (unsigned)want_srv - (unsigned)want_txt - (unsigned)want_a
                          : want_srv && !want_a ? 1u : 0u;
        header(&w, legacy ? (unsigned)q[0] << 8 | q[1] : 0, 0x8400, legacy ? qd : 0, an, ar);
        if (legacy)
            put(&w, q + qstart, qend - qstart);   /* the questions back */
        if (want_services)
            rr_services(&w);
        if (want_ptr)
            rr_ptr(&w, m, 0);
        if (want_srv)
            rr_srv(&w, m);
        if (want_txt)
            rr_txt(&w, m);
        if (want_a)
            rr_a(&w, m);
        if (want_ptr) {
            if (!want_srv)
                rr_srv(&w, m);
            if (!want_txt)
                rr_txt(&w, m);
            if (!want_a)
                rr_a(&w, m);
        } else if (want_srv && !want_a)
            rr_a(&w, m);
    }
    return w.bad ? 0 : w.n;
}

unsigned mdns_announce(const struct mdns_info* m, unsigned char* out, unsigned size)
{
    struct w w = {out, 0, size, 0};
    header(&w, 0, 0x8400, 0, 4, 0);
    rr_ptr(&w, m, 0);
    rr_srv(&w, m);
    rr_txt(&w, m);
    rr_a(&w, m);
    return w.bad ? 0 : w.n;
}

unsigned mdns_browse_query(unsigned char* out, unsigned size)
{
    struct w w = {out, 0, size, 0};
    header(&w, 0, 0, 1, 0, 0);
    put_name(&w, 0, CTRL);
    put16(&w, T_PTR);
    put16(&w, C_IN);
    return w.bad ? 0 : w.n;
}

int mdns_take_response(const unsigned char* r, unsigned n, struct mdns_peer* p)
{
    char name[256], data[256];
    unsigned at = 12, i, total, qd;
    int took = 0;
    if (n < 12 || !(r[2] & 0x80))
        return 0;
    qd = (unsigned)r[4] << 8 | r[5];
    total = ((unsigned)r[6] << 8 | r[7]) + ((unsigned)r[8] << 8 | r[9]) + ((unsigned)r[10] << 8 | r[11]);
    for (i = 0; i < qd; ++i)
        if (read_name(r, n, at, name, sizeof(name), &at) || (at += 4) > n)
            return 0;
    /* two passes: PTR first (the instance), then SRV / A for it, whatever their order in the message */
    {
        unsigned pass;
        const unsigned start = at;
        for (pass = 0; pass < 2; ++pass) {
            at = start;
            for (i = 0; i < total; ++i) {
                unsigned type, len, next;
                if (read_name(r, n, at, name, sizeof(name), &at) || at + 10 > n)
                    return took;
                type = (unsigned)r[at] << 8 | r[at + 1];
                len = (unsigned)r[at + 8] << 8 | r[at + 9];
                at += 10;
                if (at + len > n)
                    return took;
                next = at + len;
                if (pass == 0 && type == T_PTR && same(name, CTRL)) {
                    unsigned e;
                    if (!read_name(r, n, at, data, sizeof(data), &e) && !same(data, p->instance)) {
                        snprintf(p->instance, sizeof(p->instance), "%.127s", data);
                        p->have_srv = 0;
                        took = 1;
                    } else if (!read_name(r, n, at, data, sizeof(data), &e))
                        took = 1;
                } else if (pass == 1 && type == T_SRV && p->instance[0] && same(name, p->instance) && len >= 7) {
                    unsigned e;
                    p->port = (unsigned)r[at + 4] << 8 | r[at + 5];
                    if (!read_name(r, n, at + 6, data, sizeof(data), &e))
                        snprintf(p->target, sizeof(p->target), "%.127s", data);
                    p->have_srv = 1;
                    took = 1;
                } else if (pass == 1 && type == T_A && len == 4 && p->target[0] && same(name, p->target)) {
                    memcpy(p->ip, r + at, 4);
                    p->have_ip = 1;
                    took = 1;
                }
                at = next;
            }
        }
    }
    return took;
}

void mdns_first_name(const unsigned char* m, unsigned n, char* out, unsigned size)
{
    char name[256];
    unsigned next;
    if (n < 12 || read_name(m, n, 12, name, sizeof(name), &next))
        snprintf(out, size, "?");
    else
        snprintf(out, size, "%s", name);
}

unsigned invite_request(char* out, unsigned size, const unsigned char ip[4], unsigned port, const char* srcvers,
                        const char* deviceid)
{
    unsigned long long dev = 0;
    unsigned i, v[6];
    int n;
    if (sscanf(deviceid, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6)
        return 0;
    for (i = 0; i < 6; ++i)
        dev = dev << 8 | (v[i] & 0xff);
    n = snprintf(out, size,
                 "GET /ctrl-int/1/connect HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\nUser-Agent: AirPlay/%s\r\n"
                 "AirPlay-Receiver-Device-ID: %llu\r\nConnection: close\r\n\r\n",
                 ip[0], ip[1], ip[2], ip[3], port, srcvers, dev);
    return n > 0 && (unsigned)n < size ? (unsigned)n : 0;
}

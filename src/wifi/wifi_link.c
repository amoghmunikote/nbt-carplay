/* The nbt_wifi <-> nbt_carplay link records (wifi_link.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#include <string.h>
#include "wifi_link.h"

unsigned wl_put(unsigned char* out, unsigned size, unsigned type, const void* payload, unsigned n)
{
    if (n > WL_MAX || 3 + n > size)
        return 0;
    out[0] = (unsigned char)type;
    out[1] = (unsigned char)(n >> 8);
    out[2] = (unsigned char)n;
    if (n)
        memcpy(out + 3, payload, n);
    return 3 + n;
}

/* channel, BSSID, security, SSID (length + bytes), passphrase (length + bytes), IPv4 address, netmask */
unsigned wl_up_put(unsigned char* out, unsigned size, const struct wl_up* up)
{
    unsigned char p[160];
    const unsigned sl = (unsigned)strlen(up->ssid), pl = (unsigned)strlen(up->passphrase);
    unsigned n = 0;
    if (sl > 32 || pl > 63)
        return 0;
    p[n++] = (unsigned char)up->channel;
    memcpy(p + n, up->bssid, 6);
    n += 6;
    p[n++] = (unsigned char)up->security;
    p[n++] = (unsigned char)sl;
    memcpy(p + n, up->ssid, sl);
    n += sl;
    p[n++] = (unsigned char)pl;
    memcpy(p + n, up->passphrase, pl);
    n += pl;
    memcpy(p + n, up->ip, 4);
    n += 4;
    memcpy(p + n, up->netmask, 4);
    n += 4;
    return wl_put(out, size, WL_LINK_UP, p, n);
}

int wl_up_get(const unsigned char* p, unsigned n, struct wl_up* up)
{
    unsigned at = 0, sl, pl;
    memset(up, 0, sizeof(*up));
    if (n < 9)
        return -1;
    up->channel = p[at++];
    memcpy(up->bssid, p + at, 6);
    at += 6;
    up->security = p[at++];
    sl = p[at++];
    if (sl > 32 || at + sl + 1 > n)
        return -1;
    memcpy(up->ssid, p + at, sl);
    at += sl;
    pl = p[at++];
    if (pl > 63 || at + pl + 8 > n)
        return -1;
    memcpy(up->passphrase, p + at, pl);
    at += pl;
    memcpy(up->ip, p + at, 4);
    memcpy(up->netmask, p + at + 4, 4);
    return 0;
}

void wl_init(struct wl_reader* r)
{
    r->n = r->taken = 0;
}

static void drop_taken(struct wl_reader* r)
{
    if (r->taken) {
        memmove(r->b, r->b + r->taken, r->n - r->taken);
        r->n -= r->taken;
        r->taken = 0;
    }
}

unsigned wl_feed(struct wl_reader* r, const unsigned char* data, unsigned n)
{
    unsigned room;
    drop_taken(r);
    room = (unsigned)sizeof(r->b) - r->n;
    if (n > room)
        n = room;
    memcpy(r->b + r->n, data, n);
    r->n += n;
    return n;
}

int wl_next(struct wl_reader* r, unsigned* type, const unsigned char** p, unsigned* n)
{
    unsigned len;
    drop_taken(r);
    if (r->n < 3)
        return 0;
    len = (unsigned)r->b[1] << 8 | r->b[2];
    if (len > WL_MAX || !r->b[0])
        return -1;
    if (r->n < 3 + len)
        return 0;
    *type = r->b[0];
    *p = r->b + 3;
    *n = len;
    r->taken = 3 + len;
    return 1;
}

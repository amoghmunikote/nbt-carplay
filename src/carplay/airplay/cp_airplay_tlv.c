/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: TLV8
#include "airplay_internal.h"

/* ---- TLV8 ---- */

/* the value of a type (fragments of 255 bytes joined); its length, -1 = not there */
int tlv_get(const unsigned char* b, unsigned n, unsigned type, unsigned char* out, unsigned size)
{
    unsigned at = 0, len = 0;
    int found = 0, last = -1;
    while (at + 2 <= n) {
        const unsigned t = b[at], l = b[at + 1];
        if (at + 2 + l > n)
            break;
        if (t == type) {
            if (!(found && last == (int)type))
                len = 0;   /* a new item of this type: the last one wins, as xcertplay */
            if (len + l > size)
                return -1;
            memcpy(out + len, b + at + 2, l);
            len += l;
            found = 1;
        }
        last = (int)t;
        at += 2 + l;
    }
    return found ? (int)len : -1;
}

void tlv_put(unsigned char* b, unsigned* at, unsigned type, const unsigned char* v, unsigned n)
{
    unsigned off = 0;
    do {
        const unsigned k = n - off > 255 ? 255 : n - off;
        b[(*at)++] = (unsigned char)type;
        b[(*at)++] = (unsigned char)k;
        memcpy(b + *at, v + off, k);
        *at += k;
        off += k;
    } while (off < n);
}

void tlv_byte(unsigned char* b, unsigned* at, unsigned type, unsigned v)
{
    const unsigned char x = (unsigned char)v;
    tlv_put(b, at, type, &x, 1);
}

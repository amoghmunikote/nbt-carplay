/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: one control connection: encrypted frames and RTSP messages
#include "airplay_internal.h"

pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;   /* g_cur and event sends */

/* The current session: the last one that finished pair-verify (before, the last connection, also one that
 * only asked for /info). The screen, the audio streams and the microphone belong to the whole process: only the
 * current session sets them up (SETUP of streams), tears them down (TEARDOWN) or ends them with its own end; a SETUP of
 * streams from an older session is refused (403), its TEARDOWN ignored, as in the GPL fork of this code ("Modified by
 * OrpheeGT"). Before, an older session's SETUP or end closed the current one's screen and sound. */
struct session* g_cur;

int g_sessions;

int g_open;

/* ---- encrypted frames: {u16 LE length, ciphertext, 16-byte tag}, AAD = the length, nonce = counter ---- */

unsigned char* seal_frames(struct cipher* c, const unsigned char* in, unsigned n, unsigned* out_n)
{
    const unsigned frames = n ? (n + 0x3fff) / 0x4000 : 1;
    unsigned char* out = (unsigned char*)malloc(n + frames * 18);
    unsigned off = 0, at = 0;
    if (!out)
        return 0;
    do {
        unsigned char nonce[12];
        const unsigned k = n - off > 0x4000 ? 0x4000 : n - off;
        put16le(out + at, k);
        nonce_counter(nonce, c->n_write++);
        aead_seal(c->key_write, nonce, out + at, 2, in + off, k, out + at + 2);
        at += 2 + k + 16;
        off += k;
    } while (off < n);
    *out_n = at;
    return out;
}

/* whole frames from buf (moved out of it) into plain; -1 = not authentic */
int open_frames(struct cipher* c, unsigned char* buf, unsigned* bufn, unsigned char* plain, unsigned* plainn,
                       unsigned plain_size)
{
    unsigned at = 0;
    while (*bufn - at >= 2) {
        const unsigned k = get16le(buf + at);
        unsigned char nonce[12];
        if (*bufn - at < 2 + k + 16)
            break;
        if (*plainn + k > plain_size)
            return -1;
        nonce_counter(nonce, c->n_read++);
        if (aead_open(c->key_read, nonce, buf + at, 2, buf + at + 2, k + 16, plain + *plainn))
            return -1;
        *plainn += k;
        at += 2 + k + 16;
    }
    memmove(buf, buf + at, *bufn - at);
    *bufn -= at;
    return 0;
}

/* one whole request at the start of buf: its length, 0 = not complete yet, -1 = garbage */
int parse_request(const unsigned char* buf, unsigned n, struct request* r)
{
    const char* end = 0;
    unsigned i, head, clen = 0;
    char line[512];
    for (i = 0; i + 3 < n; ++i)
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            end = (const char*)buf + i;
            break;
        }
    if (!end)
        return n > 16384 ? -1 : 0;
    head = (unsigned)(end - (const char*)buf) + 4;
    memset(r, 0, sizeof(*r));
    {
        const char* p = (const char*)buf;
        while (p < end) {
            const char* e = p;
            unsigned k;
            while (e < end && *e != '\r')
                ++e;
            k = (unsigned)(e - p) < sizeof(line) - 1 ? (unsigned)(e - p) : sizeof(line) - 1;
            memcpy(line, p, k);
            line[k] = 0;
            if (p == (const char*)buf) {
                if (sscanf(line, "%15s %127s %15s", r->method, r->path, r->protocol) < 2)
                    return -1;
                if (!r->protocol[0])
                    strcpy(r->protocol, "RTSP/1.0");
            } else if (!strncasecmp(line, "content-length:", 15))
                clen = (unsigned)strtoul(line + 15, 0, 10);
            else if (!strncasecmp(line, "cseq:", 5)) {
                r->cseq = (unsigned)strtoul(line + 5, 0, 10);
                r->has_cseq = 1;
            }
            p = e + 2;
        }
    }
    if (clen > 4 * 1024 * 1024)
        return -1;
    if (n < head + clen)
        return 0;
    r->body = buf + head;
    r->body_n = clen;
    return (int)(head + clen);
}

unsigned char* build_response(const struct request* q, const struct response* a, unsigned* n)
{
    char head[512];
    int k = snprintf(head, sizeof(head), "%s %d %s\r\n", q->protocol, a->status,
                     a->status == 200   ? "OK"
                     : a->status == 400 ? "Bad Request"
                     : a->status == 403 ? "Forbidden"
                     : a->status == 404 ? "Not Found"
                                        : "Internal Server Error");
    unsigned char* out;
    if (a->type)
        k += snprintf(head + k, sizeof(head) - k, "Content-Type: %s\r\n", a->type);
    if (q->has_cseq)
        k += snprintf(head + k, sizeof(head) - k, "CSeq: %u\r\n", q->cseq);
    k += snprintf(head + k, sizeof(head) - k, "Content-Length: %u\r\n\r\n", a->body_n);
    out = (unsigned char*)malloc((unsigned)k + a->body_n);
    if (!out)
        return 0;
    memcpy(out, head, (unsigned)k);
    if (a->body_n)
        memcpy(out + k, a->body, a->body_n);
    *n = (unsigned)k + a->body_n;
    return out;
}

void plist_answer(struct response* a, struct bp* v)
{
    a->body = bp_encode(v, &a->body_n);
    a->type = PLIST;
    if (!a->body)
        a->status = 500;
    bp_free(v);
}

void log_plist(const char* what, const struct bp* v)
{
    char b[1200];
    bp_print(v, b, sizeof(b));
    say("airplay: %s %s", what, b);
}

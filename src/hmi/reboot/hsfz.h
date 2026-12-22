/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * hsfz.h - BMW's diagnosis over TCP (HSFZ) to the head unit's own diagnostic server, for nbt_reset.
 *
 * The server is NbtDiagHuHighApp on the head unit, port 6801. It binds to every interface (sin_addr 0.0.0.0 in its
 * socket setup; user's analysis of the car's binary, 2026-12-07), so the head unit reaches it at 127.0.0.1 itself, with
 * nothing to search for. Its packet filter (pf_OBD_*.conf) only covers the external interface.
 * CAR-INPUT(diag-local): that it accepts and answers a connection from 127.0.0.1 is not car-tested yet.
 *
 * Frame (as EdiabasLib's EdInterfaceEnet.cs sends and reads it): 4 bytes length (big endian, = UDS bytes + 2), 2 bytes
 * control word, then for control word 0x0001 (diagnosis) the source and target address and the UDS bytes. The server
 * first acknowledges a request with control word 0x0002 (an echo), then answers with 0x0001 from 0x63 to us. An alive
 * check (0x0012) is answered with 0x0013 and our address. The tester address is 0xF4, EDIABAS's over Ethernet.
 *
 * Replies: 7F <service> 78 (responsePending) means wait on; 7F <service> 21 (busyRepeatRequest) means send again
 * (EDIABAS's jobs repeat it, nbt.prg); any other 7F is the server's refusal.
 */
#ifndef NBT_HSFZ_H
#define NBT_HSFZ_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define HSFZ_HOST "127.0.0.1"
#define HSFZ_PORT 6801
#define HSFZ_TESTER 0xF4
#define HSFZ_HU 0x63

/* results of hsfz_request besides a reply length > 0 */
#define HSFZ_ERR_SEND -1        /* the request could not be sent */
#define HSFZ_ERR_TIMEOUT -2     /* no answer in time */
#define HSFZ_ERR_CLOSED -3      /* the server closed the connection */
#define HSFZ_ERR_FRAME -4       /* a frame that makes no sense (length) */
#define HSFZ_ERR_BUSY -5        /* 7F xx 21 every time */
#define HSFZ_ERR_SERVER -6      /* a control word for an error (0x40..0x4F, EdiabasLib) */

static int hsfz_wait(int fd, int write, int ms)
{
    fd_set set;
    struct timeval tv;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return select(fd + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv);
}

/* a socket connected to host:port within ms, or -1 (errno set; err gets a short reason) */
static int hsfz_connect(const char* host, int port, int ms, char* err, size_t errsize)
{
    struct sockaddr_in to;
    int s, flags, soerr = 0;
    socklen_t len = sizeof(soerr);
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((unsigned short)port);
    to.sin_addr.s_addr = inet_addr(host);
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { snprintf(err, errsize, "socket: %s", strerror(errno)); return -1; }
    flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
    if (connect(s, (struct sockaddr *)&to, sizeof(to)) < 0 && errno != EINPROGRESS) {
        snprintf(err, errsize, "%s", strerror(errno));
        close(s);
        return -1;
    }
    if (hsfz_wait(s, 1, ms) <= 0) { snprintf(err, errsize, "no answer within %d ms", ms); close(s); return -1; }
    getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &len);
    if (soerr) { snprintf(err, errsize, "%s", strerror(soerr)); close(s); return -1; }
    fcntl(s, F_SETFL, flags);
    return s;
}

static int hsfz_read_exact(int s, unsigned char* b, unsigned n, int ms)
{
    unsigned got = 0;
    while (got < n) {
        int r;
        if (hsfz_wait(s, 0, ms) <= 0) return HSFZ_ERR_TIMEOUT;
        r = read(s, b + got, n - got);
        if (r <= 0) return HSFZ_ERR_CLOSED;
        got += (unsigned)r;
    }
    return 0;
}

static int hsfz_write_all(int s, const unsigned char* b, unsigned n)
{
    unsigned done = 0;
    while (done < n) {
        int w = write(s, b + done, n - done);
        if (w <= 0) return -1;
        done += (unsigned)w;
    }
    return 0;
}

static void hsfz_hex(FILE* log, const char* what, const unsigned char* b, unsigned n)
{
    unsigned i, shown = n > 48 ? 48 : n;
    if (!log) return;
    fprintf(log, "%s (%u):", what, n);
    for (i = 0; i < shown; ++i) fprintf(log, " %02X", b[i]);
    if (shown < n) fprintf(log, " ...");
    fprintf(log, "\n");
    fflush(log);
}

/* send one UDS request to the head unit; its reply's UDS bytes (positive, or a final 7F) into resp (cap bytes).
 * Returns the reply length, or an HSFZ_ERR_*. ms: how long to wait for each frame (responsePending waits again). */
static int hsfz_request(int s, const unsigned char* req, unsigned n, unsigned char* resp, unsigned cap, int ms,
                        FILE* log)
{
    static unsigned char frame[8 + 65536];
    unsigned char hdr[6];
    int busy;
    if (n > sizeof(frame) - 8) return HSFZ_ERR_SEND;
    for (busy = 0; busy < 10; ++busy) {
        const unsigned len = n + 2;
        frame[0] = (unsigned char)(len >> 24); frame[1] = (unsigned char)(len >> 16);
        frame[2] = (unsigned char)(len >> 8); frame[3] = (unsigned char)len;
        frame[4] = 0x00; frame[5] = 0x01; frame[6] = HSFZ_TESTER; frame[7] = HSFZ_HU;
        memcpy(frame + 8, req, n);
        hsfz_hex(log, "  ->", req, n);
        if (hsfz_write_all(s, frame, n + 8) < 0) return HSFZ_ERR_SEND;
        for (;;) {
            unsigned plen, ctrl;
            int r = hsfz_read_exact(s, hdr, 6, ms);
            if (r < 0) return r;
            plen = ((unsigned)hdr[0] << 24) | ((unsigned)hdr[1] << 16) | ((unsigned)hdr[2] << 8) | hdr[3];
            ctrl = ((unsigned)hdr[4] << 8) | hdr[5];
            if (plen > cap + 2) { if (log) fprintf(log, "  frame of %u bytes, too long\n", plen); return HSFZ_ERR_FRAME; }
            if (plen && (r = hsfz_read_exact(s, resp, plen, ms)) < 0) return r;
            if (ctrl == 0x0002) continue;                         /* the acknowledgement of our request */
            if (ctrl == 0x0012) {                                 /* alive check */
                static const unsigned char alive[8] = {0, 0, 0, 2, 0x00, 0x13, 0x00, HSFZ_TESTER};
                hsfz_write_all(s, alive, sizeof(alive));
                continue;
            }
            if (ctrl >= 0x0040 && ctrl <= 0x004F) {
                if (log) fprintf(log, "  server error, control word %04X\n", ctrl);
                return HSFZ_ERR_SERVER;
            }
            if (ctrl != 0x0001 || plen < 3) {
                if (log) fprintf(log, "  control word %04X, %u bytes: ignored\n", ctrl, plen);
                continue;
            }
            plen -= 2;
            memmove(resp, resp + 2, plen);                        /* source and target address off */
            if (plen >= 3 && resp[0] == 0x7F && resp[2] == 0x78) { hsfz_hex(log, "  <-", resp, plen); continue; }
            if (plen >= 3 && resp[0] == 0x7F && resp[2] == 0x21) { hsfz_hex(log, "  <-", resp, plen); break; }
            hsfz_hex(log, "  <-", resp, plen);
            return (int)plen;
        }
        sleep(1);                                                 /* busyRepeatRequest: send it again */
    }
    return HSFZ_ERR_BUSY;
}

static const char* hsfz_error(int r)
{
    switch (r) {
    case HSFZ_ERR_SEND: return "send failed";
    case HSFZ_ERR_TIMEOUT: return "no answer";
    case HSFZ_ERR_CLOSED: return "closed";
    case HSFZ_ERR_FRAME: return "bad frame";
    case HSFZ_ERR_BUSY: return "busy";
    case HSFZ_ERR_SERVER: return "server error";
    }
    return "error";
}

#endif

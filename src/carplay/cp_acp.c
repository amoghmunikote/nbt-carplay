/* nbt_carplay: the car's Apple authentication chip (ACP 2.0B on I2C bus 0, dev-i2c node below).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Car 2026-11-23 (nbt_carplay_probe acp): registers are read by writing the register number and reading after a
 * pause (an immediate read fails with EIO while the chip wakes up); version 03 = 2.0B, protocol 2.0, RSA-1024 /
 * SHA-1, certificate 908 bytes; a signature takes about 1.5 s. Used by iAP2 (authentication) and AirPlay
 * (auth-setup), one at a time. BMW's iPod driver (io-fs-media) uses the chip too, under a lock of its own
 * (ipod_i2c_lock): at the start in configuration 2, and when the iPhone opens Bluetooth iAP (acp_sign).
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "cp.h"
#include "cp_crypto.h"

#ifndef ACP_NODE
#define ACP_NODE "/dev/i2c/i2c_0/acp"
#endif

static int g_fd = -1;
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static unsigned char g_cert[1280];
static unsigned g_certn;
static unsigned char g_version[4];
static int g_nocheck;   /* the certificate check never fits this chip's signatures: off (acp_sign) */
static int g_kept;      /* g_cert is the one on the flash: read from there, or written there */

/* The certificate kept in the state folder: reading it from the chip takes some 250 ms of every first connection (car
 * 2026-12-22/23), and it never changes. Kept only once a signature fitted it, so never a disturbed read (JayJay #165,
 * below), and dropped when a signature does not fit it or the iPhone refuses it (another head unit's or chip's). The
 * file: the check (FNV-1a, 8 hex digits), a newline, the certificate. */
#define CERT_FILE "acp-certificate"
#define CERT_HEAD 9

static unsigned cert_check(const unsigned char* p, unsigned n)
{
    unsigned i, h = 2166136261u;
    for (i = 0; i < n; ++i)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static void cert_load(void)
{
    unsigned char b[CERT_HEAD + sizeof(g_cert) + 1];
    char head[CERT_HEAD + 1];
    const int n = state_read(CERT_FILE, b, sizeof(b));
    if (n <= CERT_HEAD || (unsigned)n > CERT_HEAD + sizeof(g_cert))
        return;
    snprintf(head, sizeof(head), "%08x\n", cert_check(b + CERT_HEAD, (unsigned)n - CERT_HEAD));
    if (memcmp(b, head, CERT_HEAD))
        return;
    g_certn = (unsigned)n - CERT_HEAD;
    memcpy(g_cert, b + CERT_HEAD, g_certn);
    g_kept = 1;
    say("acp: certificate %u bytes, check %.8s, kept from before", g_certn, head);
}

static void cert_keep(void)
{
    unsigned char b[CERT_HEAD + sizeof(g_cert)];
    char head[CERT_HEAD + 1];
    snprintf(head, sizeof(head), "%08x\n", cert_check(g_cert, g_certn));
    memcpy(b, head, CERT_HEAD);
    memcpy(b + CERT_HEAD, g_cert, g_certn);
    g_kept = 1;   /* one try per run */
    state_write(CERT_FILE, b, CERT_HEAD + g_certn);
}

static void cert_drop(void)   /* under g_m */
{
    if (!g_kept)
        return;
    say("acp: the kept certificate is dropped, the next one is read from the chip");
    state_write(CERT_FILE, "", 0);
    g_kept = 0;
    g_certn = 0;
}

void acp_cert_refused(void)
{
    pthread_mutex_lock(&g_m);
    cert_drop();
    pthread_mutex_unlock(&g_m);
}

/* Pacing. Addressed while it is busy, the chip does not acknowledge, and BMW's I2C driver takes 500 ms to say so. Car
 * 2026-12-24 (slog, dev-i2c): the challenge written right after its length, the start right after the challenge and the
 * status read 20 ms after the start each ran into that: 1.1 to 1.6 s for a signature that was there at the first read
 * after such a pause. So a few ms between the writes (more when one is still blocked), and no read before the signature
 * is ready. How long the chip signs is not known: g_wait ms after the start it was ready (530 with the margin, as in
 * every log so far), g_short ms after it was not; acp_pace() narrows that down once. Kept in the state folder:
 * "gap wait short". */
#define TIMING_FILE "acp-timing"
#define BLOCKED_MS 250     /* an access that took longer ran into the driver's 500 ms */
#define GAP_MS 5
#define GAP_MAX 40
#define WAIT_SAFE 515
#define WAIT_MARGIN 15
#define WAIT_SHORT 20
#define WAIT_FINE 24       /* g_wait and g_short this close: found */
static unsigned g_gap = GAP_MS, g_wait = WAIT_SAFE, g_short = WAIT_SHORT;
static int g_timing;       /* the file has been read */

static void timing_load(void)   /* under g_m */
{
    char b[40];
    unsigned gap, wait, tooshort;
    int n;
    if (g_timing)
        return;
    g_timing = 1;
    n = state_read(TIMING_FILE, b, sizeof(b) - 1);
    if (n <= 0)
        return;
    b[n] = 0;
    if (sscanf(b, "%u %u %u", &gap, &wait, &tooshort) != 3 || gap < GAP_MS || gap > GAP_MAX || wait > WAIT_SAFE ||
        tooshort < WAIT_SHORT || tooshort >= wait)
        return;
    g_gap = gap;
    g_wait = wait;
    g_short = tooshort;
}

static void timing_keep(void)
{
    char b[40];
    const int n = snprintf(b, sizeof(b), "%u %u %u\n", g_gap, g_wait, g_short);
    state_write(TIMING_FILE, b, (unsigned)n);
}

static int raw_write(const unsigned char* data, unsigned n)
{
    int tries;
    for (tries = 0; tries < 50; ++tries) {
        if (write(g_fd, data, n) == (ssize_t)n)
            return 0;
        usleep(1000);
    }
    say("acp: write of register 0x%02x failed: %s", data[0], strerror(errno));
    return -1;
}

static int reg_read(unsigned reg, unsigned char* out, unsigned n)
{
    const unsigned char r = (unsigned char)reg;
    int tries, k;
    for (tries = 0; tries < 5; ++tries) {
        if (raw_write(&r, 1))
            return -1;
        for (k = 0; k < 20; ++k) {
            usleep(1000);
            if (read(g_fd, out, n) == (ssize_t)n)
                return 0;
        }
    }
    say("acp: read of register 0x%02x (%u bytes) failed: %s", reg, n, strerror(errno));
    return -1;
}

static int reg_write(unsigned reg, const unsigned char* data, unsigned n)
{
    unsigned char b[1 + 128];
    if (n > 128)
        return -1;
    b[0] = (unsigned char)reg;
    memcpy(b + 1, data, n);
    return raw_write(b, n + 1);
}

/* a register right after another one */
static int reg_write_next(unsigned reg, const unsigned char* data, unsigned n)
{
    long long t;
    int r;
    usleep(g_gap * 1000);
    t = ms_now();
    r = reg_write(reg, data, n);
    if (!r && ms_now() - t >= BLOCKED_MS && g_gap < GAP_MAX) {
        g_gap = g_gap * 4 < GAP_MAX ? g_gap * 4 : GAP_MAX;
        say("acp: the chip was still busy at register 0x%02x: %u ms between the writes from now on", reg, g_gap);
        timing_keep();
    }
    return r;
}

int acp_open(void)
{
    int tries;
    pthread_mutex_lock(&g_m);
    if (g_fd >= 0) {
        pthread_mutex_unlock(&g_m);
        return 0;
    }
    g_fd = open(ACP_NODE, O_RDWR);
    if (g_fd < 0) {
        say("acp: %s: %s", ACP_NODE, strerror(errno));
        goto fail;
    }
    /* the first answer after a pause can be ff ff ff ff (car 2026-11-23): asked again */
    for (tries = 0; tries < 3; ++tries)
        if (!reg_read(0x00, g_version, 4) && g_version[0] != 0xff)
            break;
    if (tries == 3)
        goto fail;
    say("acp: version 0x%02x (%s), protocol %u.%u", g_version[0],
        g_version[0] == 0x03 ? "2.0B" : g_version[0] == 0x05 ? "2.0C" : g_version[0] == 0x07 ? "3.0" : "?",
        g_version[2], g_version[3]);
    pthread_mutex_unlock(&g_m);
    return 0;
fail:
    if (g_fd >= 0)
        close(g_fd);
    g_fd = -1;
    pthread_mutex_unlock(&g_m);
    return -1;
}

/* The certificate is read at the iPhone's first request (aa00), not at the start: nbt_carplay starts while the iPhone
 * is in configuration 2, where BMW's iPod driver (io-fs-media) reads the chip too, and its reads land between our
 * pointer write and our read. JayJay #165 (car 2026-12-15): slog 00:06:24-25 shows the two interleaved, the
 * certificate read then took 810 ms instead of about 250, its check (FNV-1a below) was 632372c4 against ca549663 in
 * the good run right after, and the iPhone answered aa01 with aa04. By aa00 usb_open has ended BMW's driver, and in
 * configuration 6 it does not start again. */
int acp_cert(const unsigned char** cert, unsigned* n)
{
    unsigned char b[2];
    unsigned i, len;
    int r = -1;
    if (acp_open())
        return -1;
    pthread_mutex_lock(&g_m);
    if (!g_certn)
        cert_load();
    if (!g_certn) {
        if (reg_read(0x30, b, 2))
            goto out;
        len = get16(b);
        if (!len || len > sizeof(g_cert)) {
            say("acp: certificate length %u", len);
            goto out;
        }
        for (i = 0; i * 128 < len; ++i)
            if (reg_read(0x31 + i, g_cert + i * 128, len - i * 128 < 128 ? len - i * 128 : 128))
                goto out;
        /* the chip's certificate never changes: one car prints one value */
        say("acp: certificate %u bytes, check %08x", len, cert_check(g_cert, len));
        g_certn = len;
    }
    *cert = g_cert;
    *n = g_certn;
    r = 0;
out:
    pthread_mutex_unlock(&g_m);
    return r;
}

int acp_major(void)
{
    return g_version[2] ? g_version[2] : 2;
}

/* challenge length, challenge, start; wait ms later the status, polled until "signature ready" (0x10), up to 5 s.
 * late: not ready at the first look */
static int sign_once(const unsigned char* challenge, unsigned clen, unsigned char* sig, unsigned* slen, unsigned* reads,
                     unsigned wait, int* late)
{
    unsigned char b[2];
    unsigned i, status = 0, n;
    const long long t0 = ms_now();
    put16(b, clen);
    if (reg_write(0x20, b, 2) || reg_write_next(0x21, challenge, clen))
        return -1;
    b[0] = 1;
    if (reg_write_next(0x10, b, 1))
        return -1;
    *late = 0;
    usleep(wait * 1000);
    for (i = 0; i < 250; ++i) {
        const long long t = ms_now();
        const int got = reg_read(0x10, b, 1) == 0;
        if (got)
            status = b[0];
        if (!i)
            *late = !got || ms_now() - t >= BLOCKED_MS || !((status & 0x70) == 0x10 || (status & 0x80));
        if (got && ((status & 0x70) == 0x10 || (status & 0x80)))
            break;
        usleep(20000);
    }
    *reads += i + 1;   /* 20 ms each if none blocks */
    if ((status & 0x70) != 0x10) {
        say("acp: signing ended with status 0x%02x after %lld ms", status, ms_now() - t0);
        if (reg_read(0x05, b, 1) == 0)
            say("acp: error code 0x%02x", b[0]);
        return -1;
    }
    if (reg_read(0x11, b, 2))
        return -1;
    n = get16(b);
    if (n == 0 || n > 128 || reg_read(0x12, sig, n))
        return -1;
    *slen = n;
    return 0;
}

/* BMW's driver signs when the iPhone opens Bluetooth iAP, about 2.4 s after pair-verify, and can write its challenge
 * after our start (car 2026-12-15, iOS 27.3, slog: ACP_EXCLUSIVE, Send:23 after our Send:2): the chip then signs
 * BMW's, our signing took 2.6 s instead of 1.6, and the iPhone refused auth-setup ("accessory not supported"); on the
 * replug ours landed last and BMW's failed. So each signature is checked against the certificate (cp_crypto.c) and
 * the chip signs again when it does not fit, at most three times; the same signature twice that does not fit means
 * the check is wrong for this chip, and it stays off. */
int acp_sign(const unsigned char* challenge, unsigned clen, unsigned char* sig, unsigned* slen)
{
    unsigned char prev[128];
    unsigned prevn = 0, reads = 0, tries;
    const long long t0 = ms_now();
    int r = -1, fit = -1, late = 0;
    if (clen == 0 || clen > 128 || acp_open())
        return -1;
    pthread_mutex_lock(&g_m);
    timing_load();
    for (tries = 1; tries <= 3; ++tries) {
        if ((r = sign_once(challenge, clen, sig, slen, &reads, g_wait + WAIT_MARGIN, &late)) != 0)
            break;
        if (late && g_wait < WAIT_SAFE) {   /* that was too short after all */
            g_short = g_wait;
            g_wait = g_wait + 40 < WAIT_SAFE ? g_wait + 40 : WAIT_SAFE;
            timing_keep();
        }
        fit = g_nocheck || !g_certn ? -1 : acp_signature_fits(g_cert, g_certn, challenge, clen, sig, *slen);
        if (fit)
            break;
        if (*slen == prevn && !memcmp(prev, sig, prevn)) {
            if (g_kept)   /* rather the kept certificate that is wrong */
                break;
            g_nocheck = 1;
            say("acp: the same signature twice and it does not fit the certificate: not checked from now on");
            break;
        }
        say("acp: signature %u does not fit the certificate (BMW's iPod driver on the chip?): signing again", tries);
        memcpy(prev, sig, prevn = *slen);
    }
    if (!r)
        say("acp: signed %u bytes in %lld ms, %u status reads%s, %s (%u ms between writes, status after %u ms)", clen,
            ms_now() - t0, reads, late ? " (too early)" : "",
            fit > 0 ? "checked" : fit < 0 ? "not checked" : "does not fit", g_gap, g_wait + WAIT_MARGIN);
    if (!r && fit > 0 && !g_kept)
        cert_keep();
    else if (!r && !fit)
        cert_drop();
    pthread_mutex_unlock(&g_m);
    return r;
}

/* One step of the search for the time the chip signs (see "Pacing"): a signature of random bytes, its status first read
 * halfway between what was too short and what was enough. Only while nobody waits for the chip (nbt_carplay.c). 1 = more
 * steps to go, 0 = found, or the chip did not play along. */
int acp_pace(void)
{
    unsigned char challenge[20], sig[128];
    unsigned slen = 0, reads = 0, wait;
    int late = 0, more = 0;
    if (acp_open())
        return 0;
    cp_random(challenge, sizeof(challenge));
    pthread_mutex_lock(&g_m);
    timing_load();
    if (g_wait > g_short + WAIT_FINE) {
        wait = (g_wait + g_short) / 2;
        if (!g_certn)
            cert_load();
        if (!sign_once(challenge, sizeof(challenge), sig, &slen, &reads, wait, &late) &&
            (g_nocheck || !g_certn || acp_signature_fits(g_cert, g_certn, challenge, sizeof(challenge), sig, slen))) {
            if (late)
                g_short = wait;
            else
                g_wait = wait;
            timing_keep();
            more = g_wait > g_short + WAIT_FINE;
            say("acp: %u ms after the start the signature was %s%s", wait, late ? "not ready" : "ready",
                more ? "" : ": the chip's time is found");
        }
    }
    pthread_mutex_unlock(&g_m);
    return more;
}

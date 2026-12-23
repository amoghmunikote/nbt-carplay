/* nbt_carplay, local wireless mode (docs/WIRELESS-LOCAL-WIFI.md): iAP2 over the car's own Bluetooth. /dev/IAP1 is the
 * iAP channel of the iPhone connected to the car's Bluetooth; it exists only with BTAS_IAP coded aktiv in the head
 * unit. BMW's iPod driver (io-fs-media -dipod, serial transport) opens it; nbt_iapgate keeps that driver away from it.
 * Its bytes are the iPhone's iAP2 link (what the bridge board's RFCOMM relay gave in board mode).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 * Car 2026-12-15: /dev/IAP1 carries the raw iAP2 stream (marker, link, identification, authentication, the Wi-Fi
 * configuration). Not seen yet: that a read gives 0 when the iPhone's Bluetooth connection goes. A reader thread fills
 * a buffer, so no select()/readcond() support of BMW's server is needed.
 * The head unit's own Bluetooth address (for the identification's Bluetooth transport) is in BMW's
 * /fs/sda1/opt/conn/bdaddr.txt (its format is not known here: the first 12 hex digits are taken), or NBT_BT_ADDRESS.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cp.h"
#include "cp_clock.h"

#define IAP1 "/dev/IAP1"

static int g_fd = -1;
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_c;
static unsigned char g_buf[65536];
static unsigned g_head, g_count;
static volatile int g_ended;
static unsigned long long g_in, g_out;

static void* reader(void* arg)
{
    unsigned char b[4096];
    (void)arg;
    for (;;) {
        const ssize_t n = read(g_fd, b, sizeof(b));
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            say(n == 0 ? "bt: %s ended (end of data: the iPhone's Bluetooth connection is gone)"
                       : "bt: %s read failed: %s", IAP1, n == 0 ? "" : strerror(errno));
            break;
        }
        pthread_mutex_lock(&g_m);
        if (g_in == 0)
            say("bt: first %d bytes from the iPhone", (int)n);
        g_in += (unsigned long long)n;
        if (g_count + (unsigned)n > sizeof(g_buf)) {
            say("bt: buffer full, %d bytes dropped", (int)n);
        } else {
            unsigned i;
            for (i = 0; i < (unsigned)n; ++i)
                g_buf[(g_head + g_count + i) % sizeof(g_buf)] = b[i];
            g_count += (unsigned)n;
        }
        pthread_cond_broadcast(&g_c);
        pthread_mutex_unlock(&g_m);
    }
    pthread_mutex_lock(&g_m);
    g_ended = 1;
    pthread_cond_broadcast(&g_c);
    pthread_mutex_unlock(&g_m);
    return 0;
}

int bt_present(void)   /* no open: nbt_iapgate counts and logs those */
{
    return access(IAP1, F_OK) == 0;
}

int bt_open(void)
{
    static int said_errno = -1;
    pthread_t t;
    const int fd = open(IAP1, O_RDWR);
    if (fd < 0) {
        const int err = errno;
        if (err != said_errno) {
            say("bt: %s not open (%s): waiting for the iPhone on the car's Bluetooth", IAP1, strerror(err));
            said_errno = err;
        }
        return err == EBUSY ? -2 : -1;
    }
    said_errno = -1;
    cond_init_mono(&g_c);
    g_fd = fd;
    g_head = g_count = 0;
    g_ended = 0;
    g_in = g_out = 0;
    if (pthread_create(&t, 0, reader, 0)) {
        close(fd);
        g_fd = -1;
        return -1;
    }
    pthread_detach(t);
    say("bt: %s open: the iPhone's iAP channel", IAP1);
    return 0;
}

int bt_write(void* ctx, const unsigned char* b, unsigned n)
{
    (void)ctx;
    while (n) {
        const ssize_t r = write(g_fd, b, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            say("bt: write of %u bytes failed: %s", n, r < 0 ? strerror(errno) : "nothing written");
            return -1;
        }
        g_out += (unsigned long long)r;
        b += r;
        n -= (unsigned)r;
    }
    return 0;
}

int bt_read(void* ctx, unsigned char* b, unsigned n, unsigned ms)
{
    struct timespec t;
    unsigned k = 0;
    (void)ctx;
    deadline_mono(&t, ms);
    pthread_mutex_lock(&g_m);
    while (!g_count && !g_ended) {
        if (pthread_cond_timedwait(&g_c, &g_m, &t) == ETIMEDOUT)
            break;
    }
    while (k < n && g_count) {
        b[k++] = g_buf[g_head];
        g_head = (g_head + 1) % sizeof(g_buf);
        --g_count;
    }
    if (!k && g_ended) {
        pthread_mutex_unlock(&g_m);
        return -1;
    }
    pthread_mutex_unlock(&g_m);
    return (int)k;
}

void bt_close(void)
{
    if (g_fd >= 0) {
        say("bt: %s closed: %llu bytes in, %llu out", IAP1, g_in, g_out);
        close(g_fd);   /* the reader's read ends */
        g_fd = -1;
    }
}

int bt_ended(void)
{
    return g_ended;
}

/* the first run of hex digits and ':' / '-' with exactly 12 digits in a text, as a MAC address (so a "BD_ADDR=" before
 * it is no part of it) */
int bt_head_unit_address(unsigned char m[6])
{
    char text[256];
    const char* env = getenv("NBT_BT_ADDRESS");
    int n;
    if (env && !hex12(env, m))
        return 0;
    n = file_read(BDADDR, text, sizeof(text) - 1);
    if (n > 0) {
        text[n] = 0;
        if (!hex12(text, m))
            return 0;
        say("bt: %s does not start with an address: \"%.40s\"", BDADDR, text);
    } else
        say("bt: %s not readable", BDADDR);
    return -1;
}

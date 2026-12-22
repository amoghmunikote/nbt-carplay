/* nbt_carplay, local wireless mode: the car's web server (nbt_remote, docs/REMOTE.md) for the phones on the car's Wi-Fi.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 * The phones' network ends in this program (lwIP, 192.168.105.1), nbt_remote listens on the head unit's own. So connections
 * to 192.168.105.1:<port of remote.conf> are passed on to 127.0.0.1:<port>, http and https alike, only while "Enable web
 * server" is ticked. The login is nbt_remote's, as for everybody; to it a phone here is 127.0.0.1.
 *
 * Two threads a connection, at most MOST at once: 32 sockets is all lwIP has, and CarPlay comes first.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "cp.h"
#include "cp_web.h"

#define RT "/var/opt/hmi/data/rw/NbtAppleCarplayRT/"
#define MOST 10

struct relay {
    int phone, car;          /* lwIP's socket, the head unit's */
    volatile int over;
    int threads;
};
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static int g_relays, g_said;

static void leave(struct relay* r)
{
    int last;
    r->over = 1;
    shutdown(r->car, SHUT_RDWR);
    pthread_mutex_lock(&g_m);
    last = --r->threads == 0;
    if (last)
        --g_relays;
    pthread_mutex_unlock(&g_m);
    if (last) {
        net_close(r->phone);
        close(r->car);
        free(r);
    }
}

static void* to_car(void* arg)
{
    struct relay* r = (struct relay*)arg;
    char b[4096];
    while (!r->over && !g_stop) {
        const int n = net_recv(r->phone, b, sizeof(b), 1000);
        int at = 0;
        if (n == -2)
            continue;
        if (n <= 0)
            break;
        while (at < n) {
            const int k = (int)send(r->car, b + at, (size_t)(n - at), 0);
            if (k <= 0 && !(k < 0 && errno == EINTR))
                break;
            at += k > 0 ? k : 0;
        }
        if (at < n)
            break;
    }
    leave(r);
    return 0;
}

static void* to_phone(void* arg)
{
    struct relay* r = (struct relay*)arg;
    char b[8192];
    while (!r->over && !g_stop) {
        const int n = (int)recv(r->car, b, sizeof(b), 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            continue;
        if (n <= 0 || net_send(r->phone, b, n))
            break;
    }
    leave(r);
    return 0;
}

static unsigned short port(void)
{
    char text[4096];
    const int n = file_read(RT "remote.conf", text, sizeof(text) - 1);
    const char* p = text;
    unsigned v = 8000, x;
    text[n > 0 ? n : 0] = 0;
    while (p) {
        if (sscanf(p, " port = %u", &x) == 1 && x >= 1 && x <= 65535)
            v = x;
        p = strchr(p, '\n');
        p = p ? p + 1 : 0;
    }
    return (unsigned short)v;
}

static int pass_on(int phone, unsigned short to)
{
    struct relay* r;
    struct sockaddr_in a;
    struct timeval tv = {1, 0};
    pthread_attr_t attr;
    pthread_t t;
    const int one = 1;
    int full;
    const int car = socket(AF_INET, SOCK_STREAM, 0);
    if (car < 0)
        return -1;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(to);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    r = (struct relay*)calloc(1, sizeof(*r));
    if (!r || connect(car, (struct sockaddr*)&a, sizeof(a))) {
        free(r);
        close(car);
        return -1;
    }
    setsockopt(car, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(car, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    r->phone = phone;
    r->car = car;
    r->threads = 2;
    pthread_mutex_lock(&g_m);
    full = g_relays >= MOST;
    g_relays += !full;
    pthread_mutex_unlock(&g_m);
    if (full) {
        free(r);
        close(car);
        return -1;
    }
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&t, &attr, to_car, r)) {   /* neither runs */
        r->threads = 1;
        leave(r);
    } else if (pthread_create(&t, &attr, to_phone, r))
        leave(r);                                 /* the other one ends with it */
    pthread_attr_destroy(&attr);
    return 0;
}

static void* web(void* arg)
{
    const unsigned short p = port();
    const int s = net_tcp_listen(p, 0);
    (void)arg;
    if (s < 0) {
        say("web: port %u cannot be listened on", p);
        return 0;
    }
    while (!g_stop) {
        const int c = net_accept(s, 0, 1000);
        if (c == -2)
            continue;
        if (c < 0) {
            sleep(1);
            continue;
        }
        if (access(RT "web-server", F_OK) || pass_on(c, p)) {
            net_close(c);
            continue;
        }
        if (!g_said++)
            say("web: a phone opened the car's web server (port %u)", p);
    }
    net_close(s);
    return 0;
}

void web_start(void)
{
    pthread_t t;
    pthread_create(&t, 0, web, 0);
}

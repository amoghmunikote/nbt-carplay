/* nbt_carplay: sockets on the iPhone's NCM link, through lwIP (in this process; the car's own network stack is not
 * touched).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#include <string.h>
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
#include "cp.h"

#define MAX_SOCKETS 64

static int g_timeout[MAX_SOCKETS];   /* the receive timeout set on each socket (ms + 1; 0 = none set yet) */

static void timeout(int s, int ms)
{
    struct timeval tv;
    if (ms < 0)
        ms = 0;   /* 0 = wait for ever */
    if (s < 0 || s >= MAX_SOCKETS || g_timeout[s] == ms + 1)
        return;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    g_timeout[s] = ms + 1;
}

/* an IPv6 address, or an IPv4 one as IPv4-mapped IPv6 (::ffff:a.b.c.d): lwip_accept() gives IPv4 peers of a dual-stack
 * socket as AF_INET (local wireless mode, 2026-12-14); sending to the mapped address reaches them (lwip_sendto unmaps) */
static void from_sockaddr(const struct sockaddr_in6* a, struct net_addr* out)
{
    memset(out, 0, sizeof(*out));
    if (a->sin6_family == AF_INET) {
        const struct sockaddr_in* a4 = (const struct sockaddr_in*)(const void*)a;
        out->ip[10] = out->ip[11] = 0xff;
        memcpy(out->ip + 12, &a4->sin_addr, 4);
        out->port = lwip_ntohs(a4->sin_port);
        return;
    }
    memcpy(out->ip, &a->sin6_addr, 16);
    out->port = lwip_ntohs(a->sin6_port);
}

static void to_sockaddr(const struct net_addr* a, struct sockaddr_in6* out)
{
    memset(out, 0, sizeof(*out));
    out->sin6_len = sizeof(*out);
    out->sin6_family = AF_INET6;
    out->sin6_port = lwip_htons(a->port);
    memcpy(&out->sin6_addr, a->ip, 16);
}

static void done(void* arg)
{
    *(volatile int*)arg = 1;
}

int net_init(void)
{
    static volatile int ready;
    tcpip_init(done, (void*)&ready);
    while (!ready)
        sleep_ms(5);
    return 0;
}

static int bind_any(int s, unsigned short port, unsigned short* bound)
{
    struct sockaddr_in6 a;
    socklen_t n = sizeof(a);
    const int one = 1;
    memset(&a, 0, sizeof(a));
    a.sin6_len = sizeof(a);
    a.sin6_family = AF_INET6;
    a.sin6_port = lwip_htons(port);
    lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (lwip_bind(s, (struct sockaddr*)&a, sizeof(a)) < 0)
        return -1;
    if (bound) {
        if (lwip_getsockname(s, (struct sockaddr*)&a, &n) < 0)
            return -1;
        *bound = lwip_ntohs(a.sin6_port);
    }
    return 0;
}

int net_tcp_listen(unsigned short port, unsigned short* bound)
{
    const int s = lwip_socket(AF_INET6, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
    if (s >= MAX_SOCKETS || bind_any(s, port, bound) || lwip_listen(s, 4) < 0) {
        lwip_close(s);
        return -1;
    }
    g_timeout[s] = 0;
    return s;
}

int net_accept(int s, struct net_addr* peer, int timeout_ms)
{
    struct sockaddr_in6 a;
    socklen_t n = sizeof(a);
    int c;
    timeout(s, timeout_ms);
    c = lwip_accept(s, (struct sockaddr*)&a, &n);
    if (c < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK ? -2 : -1;
    if (c >= MAX_SOCKETS) {
        lwip_close(c);
        return -1;
    }
    g_timeout[c] = 0;
    {
        const int one = 1;
        lwip_setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    if (peer)
        from_sockaddr(&a, peer);
    return c;
}

int net_recv(int s, void* b, int n, int timeout_ms)
{
    int r;
    timeout(s, timeout_ms);
    r = lwip_recv(s, b, (size_t)n, 0);
    if (r < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK ? -2 : -1;
    return r;
}

int net_pending(int s)
{
    char b;
    return lwip_recv(s, &b, 1, MSG_PEEK | MSG_DONTWAIT) > 0;
}

int net_recv_all(int s, void* b, int n, int timeout_ms)
{
    unsigned char* p = (unsigned char*)b;
    while (n > 0) {
        const int r = net_recv(s, p, n, timeout_ms);
        if (r <= 0)
            return -1;
        p += r;
        n -= r;
    }
    return 0;
}

void net_send_timeout(int s, int ms)
{
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    lwip_setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void net_shutdown(int s)
{
    if (s >= 0)
        lwip_shutdown(s, SHUT_RDWR);
}

int net_send(int s, const void* b, int n)
{
    const unsigned char* p = (const unsigned char*)b;
    while (n > 0) {
        const int r = lwip_send(s, p, (size_t)n, 0);
        if (r <= 0)
            return -1;
        p += r;
        n -= r;
    }
    return 0;
}

int net_udp(unsigned short port, unsigned short* bound)
{
    const int s = lwip_socket(AF_INET6, SOCK_DGRAM, 0);
    if (s < 0)
        return -1;
    if (s >= MAX_SOCKETS || bind_any(s, port, bound)) {
        lwip_close(s);
        return -1;
    }
    g_timeout[s] = 0;
    return s;
}

int net_recvfrom(int s, void* b, int n, int timeout_ms, struct net_addr* from)
{
    struct sockaddr_in6 a;
    socklen_t k = sizeof(a);
    int r;
    timeout(s, timeout_ms);
    r = lwip_recvfrom(s, b, (size_t)n, 0, (struct sockaddr*)&a, &k);
    if (r < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK ? -2 : -1;
    if (from)
        from_sockaddr(&a, from);
    return r;
}

int net_sendto(int s, const void* b, int n, const struct net_addr* to)
{
    struct sockaddr_in6 a;
    to_sockaddr(to, &a);
    return lwip_sendto(s, b, (size_t)n, 0, (struct sockaddr*)&a, sizeof(a)) == n ? 0 : -1;
}

int net_peer(int s, struct net_addr* out)
{
    struct sockaddr_in6 a;
    socklen_t n = sizeof(a);
    if (lwip_getpeername(s, (struct sockaddr*)&a, &n) < 0)
        return -1;
    from_sockaddr(&a, out);
    return 0;
}

void net_close(int s)
{
    if (s < 0)
        return;
    lwip_shutdown(s, SHUT_RDWR);
    lwip_close(s);
}

const char* net_text(const struct net_addr* a, char* buf, unsigned size)
{
    char ip[64];
    if (!lwip_inet_ntop(AF_INET6, a->ip, ip, sizeof(ip)))
        strcpy(ip, "?");
    snprintf(buf, size, "[%s]:%u", ip, a->port);
    return buf;
}

void net_addr_v4(struct net_addr* a, const unsigned char ip[4], unsigned short port)
{
    memset(a, 0, sizeof(*a));
    a->ip[10] = a->ip[11] = 0xff;   /* IPv4-mapped: the dual-stack sockets reach it (lwip_sendto unmaps) */
    memcpy(a->ip + 12, ip, 4);
    a->port = port;
}

int net_addr_get_v4(const struct net_addr* a, unsigned char ip[4])
{
    static const unsigned char MAPPED[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(a->ip, MAPPED, 12))
        return -1;
    memcpy(ip, a->ip + 12, 4);
    return 0;
}

void net_set_ttl(int s, int ttl)
{
    lwip_setsockopt(s, IPPROTO_IP, IP_TTL, &ttl, sizeof(ttl));
}

int net_tcp_connect(const struct net_addr* to, int timeout_ms)
{
    struct sockaddr_in6 a;
    struct timeval tv;
    const int s = lwip_socket(AF_INET6, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
    if (s >= MAX_SOCKETS) {
        lwip_close(s);
        return -1;
    }
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    lwip_setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    to_sockaddr(to, &a);
    if (lwip_connect(s, (struct sockaddr*)&a, sizeof(a)) < 0) {
        lwip_close(s);
        return -1;
    }
    g_timeout[s] = 0;
    return s;
}

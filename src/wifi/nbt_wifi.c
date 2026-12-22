/* nbt_wifi: the access point for wireless CarPlay on the head unit's own Wi-Fi module.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu (upstream nbt-aacp's nbt_wifi.c; here only its --onboard mode)
 *
 *   wifi_onboard.c  the module: BMW's uaputl sets its access point up (WPA2 is the module's work), Ethernet frames go
 *                   through the packet filter device on its interface uap0
 *   wifi_dhcp.c     DHCP for the iPhone: 192.168.105.10..99, the car is 192.168.105.1
 *   wifi_link.c     the socket to nbt_carplay (WIFI_LINK_PATH): Ethernet frames both ways, the access point's data
 *
 * One nbt_carplay at a time is connected to the socket; it gets the access point's data (WL_LINK_UP) at once and again
 * after every restart of the access point.
 *
 * usage: nbt_wifi [--conf FILE] [--socket PATH] [--probe]
 *   --probe   exit status 0: the module is there and answers, 1: not
 * Exit status: 0 stopped (SIGTERM), 1 could not start (wifi.conf), 2 wrong arguments.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "../common/nbt_paths.h"
#include "vin7.h"
#include "wifi_conf.h"
#include "wifi_dhcp.h"
#include "wifi_link.h"
#include "wifi_onboard.h"

static volatile int g_stop;
static pthread_mutex_t g_log = PTHREAD_MUTEX_INITIALIZER;

void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char* fmt, ...)
{
    struct timespec ts;
    va_list ap;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    pthread_mutex_lock(&g_log);
    printf("%5ld.%03ld ", (long)ts.tv_sec % 100000, ts.tv_nsec / 1000000);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    pthread_mutex_unlock(&g_log);
}

static long long ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void random_bytes(unsigned char* out, unsigned n)
{
    int fd = open("/dev/urandom", O_RDONLY);
    unsigned got = 0;
    if (fd < 0)
        fd = open("/dev/random", O_RDONLY);
    while (fd >= 0 && got < n) {
        const ssize_t r = read(fd, out + got, n - got);
        if (r <= 0)
            break;
        got += (unsigned)r;
    }
    if (fd >= 0)
        close(fd);
    if (got < n) {   /* not expected on the NBT: the clock as a last resort */
        unsigned long long x = (unsigned long long)ms_now() * 6364136223846793005ULL + (unsigned long long)getpid();
        for (; got < n; ++got) {
            x = x * 6364136223846793005ULL + 1442695040888963407ULL;
            out[got] = (unsigned char)(x >> 56);
        }
    }
}

static const char* mac_text(const unsigned char* m, char* b)
{
    sprintf(b, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    return b;
}

/* ---- the link to nbt_carplay ---- */

static const char* g_socket = WIFI_LINK_PATH;
static pthread_mutex_t g_link_m = PTHREAD_MUTEX_INITIALIZER;
static int g_client = -1;
static struct wl_up g_up;          /* the access point's data while it is up */
static volatile int g_up_valid;
static unsigned char g_sta_mac[6];
static volatile int g_sta_joined;
static unsigned char g_lease[10];
static volatile int g_lease_valid;

static void link_send(unsigned type, const void* p, unsigned n)
{
    unsigned char b[3 + WL_MAX];
    const unsigned k = wl_put(b, sizeof(b), type, p, n);
    pthread_mutex_lock(&g_link_m);
    if (g_client >= 0 && k) {
        unsigned at = 0;
        while (at < k) {
            const ssize_t r = send(g_client, b + at, k - at, 0);
            if (r <= 0) {
                say("link: nbt_carplay's socket broke");
                close(g_client);
                g_client = -1;
                break;
            }
            at += (unsigned)r;
        }
    }
    pthread_mutex_unlock(&g_link_m);
}

/* WIFI_AP_FILE for nbt_btlink (through .tmp + rename); removed when the access point goes down */
static void ap_file(int up)
{
    char m[18];
    FILE* f;
    if (!up) {
        unlink(WIFI_AP_FILE);
        return;
    }
    f = fopen(WIFI_AP_FILE ".tmp", "w");
    if (!f)
        return;
    fchmod(fileno(f), 0600);
    fprintf(f, "ssid %s\npassphrase %s\nchannel %u\nbssid %s\n", g_up.ssid, g_up.passphrase, g_up.channel,
            mac_text(g_up.bssid, m));
    if (fclose(f) == 0)
        rename(WIFI_AP_FILE ".tmp", WIFI_AP_FILE);
}

static void link_up_send(void)
{
    unsigned char b[200];
    unsigned k;
    if (!g_up_valid)
        return;
    k = wl_up_put(b, sizeof(b), &g_up);
    if (k)
        link_send(WL_LINK_UP, b + 3, k - 3);
}

/* ---- frames from the iPhone ---- */

static struct dhcp_server g_dhcp;
static unsigned long long g_rx_frames;
static volatile unsigned long long g_write_failed;

static void to_stack(const unsigned char* eth, unsigned n)
{
    unsigned char out[600], leased[4];
    unsigned out_n = 0;
    char log[160];
    if (dhcp_input(&g_dhcp, eth, n, ms_now(), out, sizeof(out), &out_n, log, sizeof(log), leased)) {
        if (log[0])
            say("wifi: %s", log);
        if (out_n)
            onboard_write(out, out_n);
        if (leased[0]) {
            unsigned char l[10];
            memcpy(l, eth + 6, 6);
            memcpy(l + 6, leased, 4);
            pthread_mutex_lock(&g_link_m);
            memcpy(g_lease, l, 10);
            g_lease_valid = 1;
            pthread_mutex_unlock(&g_link_m);
            link_send(WL_LEASE, l, 10);
        }
        return;
    }
    link_send(WL_FRAME_TO_STACK, eth, n);
}

/* ---- nbt_carplay's socket ---- */

static void* link_thread(void* arg)
{
    int ls;
    struct sockaddr_un a;
    (void)arg;
    unlink(g_socket);   /* a stale one from an earlier run */
    ls = socket(AF_UNIX, SOCK_STREAM, 0);
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", g_socket);
    if (ls < 0 || bind(ls, (struct sockaddr*)&a, sizeof(a)) < 0 || listen(ls, 2) < 0) {
        say("link: %s could not be made: %s", g_socket, strerror(errno));
        return 0;
    }
    chmod(g_socket, 0600);
    say("link: waiting for nbt_carplay on %s", g_socket);
    while (!g_stop) {
        static struct wl_reader r;
        unsigned char buf[4096];
        int c = accept(ls, 0, 0), hello = 0;
        if (c < 0) {
            if (errno != EINTR)
                usleep(200000);
            continue;
        }
        {   /* the hello first */
            unsigned char h[64];
            const unsigned k = wl_put(h, sizeof(h), WL_HELLO, WIFI_LINK_HELLO, (unsigned)strlen(WIFI_LINK_HELLO));
            if (send(c, h, k, 0) != (ssize_t)k) {
                close(c);
                continue;
            }
        }
        {
            const int sbuf = 262144;
            setsockopt(c, SOL_SOCKET, SO_SNDBUF, &sbuf, sizeof(sbuf));
            setsockopt(c, SOL_SOCKET, SO_RCVBUF, &sbuf, sizeof(sbuf));
        }
        pthread_mutex_lock(&g_link_m);
        if (g_client >= 0) {
            say("link: a new nbt_carplay replaces the old one");
            close(g_client);
        }
        g_client = c;
        pthread_mutex_unlock(&g_link_m);
        say("link: nbt_carplay connected");
        link_up_send();
        {
            unsigned char mac[6], lease[10];
            int joined, leased;
            pthread_mutex_lock(&g_link_m);
            joined = g_sta_joined;
            if (joined)
                memcpy(mac, g_sta_mac, 6);
            leased = g_lease_valid;
            if (leased)
                memcpy(lease, g_lease, 10);
            pthread_mutex_unlock(&g_link_m);
            if (joined)
                link_send(WL_STA_JOINED, mac, 6);
            if (leased)
                link_send(WL_LEASE, lease, 10);
        }
        wl_init(&r);
        for (;;) {
            const ssize_t n = recv(c, buf, sizeof(buf), 0);
            unsigned at = 0, type, len;
            const unsigned char* p;
            int got;
            if (n <= 0)
                break;
            while (at < (unsigned)n) {
                at += wl_feed(&r, buf + at, (unsigned)n - at);
                while ((got = wl_next(&r, &type, &p, &len)) == 1) {
                    if (!hello) {
                        if (type != WL_HELLO || len != strlen(WIFI_LINK_HELLO) || memcmp(p, WIFI_LINK_HELLO, len)) {
                            say("link: not nbt_carplay's hello: dropped");
                            got = -1;
                            break;
                        }
                        hello = 1;
                    } else if (type == WL_FRAME_TO_AIR && g_up_valid && onboard_write(p, len))
                        ++g_write_failed;
                }
                if (got < 0)
                    break;
            }
            if (got < 0)
                break;
        }
        pthread_mutex_lock(&g_link_m);
        if (g_client == c) {
            close(c);
            g_client = -1;
            say("link: nbt_carplay went");
        }
        pthread_mutex_unlock(&g_link_m);
    }
    close(ls);
    unlink(g_socket);
    return 0;
}

/* ---- the passphrase ---- */

static int make_passphrase(char* out, unsigned size)
{
    static const char set[] = "abcdefghijkmnpqrstuvwxyz23456789";
    unsigned char r[16];
    char tmp[300];
    FILE* f;
    unsigned i;
    if (size < 17)
        return -1;
    random_bytes(r, 16);
    for (i = 0; i < 16; ++i)
        out[i] = set[r[i] % (sizeof(set) - 1)];
    out[16] = 0;
    snprintf(tmp, sizeof(tmp), "%s.tmp", WIFI_PSK_FILE);
    f = fopen(tmp, "w");
    if (!f || fprintf(f, "%s\n", out) < 0 || fclose(f)) {
        say("wifi: %s could not be written: the passphrase lasts only this run", WIFI_PSK_FILE);
        return 0;
    }
    chmod(tmp, 0600);
    rename(tmp, WIFI_PSK_FILE);
    say("wifi: a passphrase was made (kept in %s; the iPhone gets it over Bluetooth)", WIFI_PSK_FILE);
    return 0;
}

/* ---- the head unit's own module ---- */

static unsigned char g_phone[6];
static long long g_phone_ms;   /* its last frame; 0: no phone */

static void phone_left(unsigned reason)
{
    unsigned char b[8];
    char m[18];
    if (!g_phone_ms)
        return;
    g_phone_ms = 0;
    say("wifi: station %s gone (reason %u)", mac_text(g_phone, m), reason);
    pthread_mutex_lock(&g_link_m);
    g_sta_joined = 0;
    g_lease_valid = 0;
    pthread_mutex_unlock(&g_link_m);
    memcpy(b, g_phone, 6);
    b[6] = 0;
    b[7] = (unsigned char)reason;
    link_send(WL_STA_LEFT, b, 8);
}

/* a frame from the air: its sender is through WPA2 (the module's part), so the first one is "joined". A second phone on the
 * network gets its address too, but is "the phone" only once the first has been silent for 10 s */
static void onboard_frame(const unsigned char* f, unsigned n)
{
    const long long t = ms_now();
    char m[18];
    if (f[12] == 0x88 && f[13] == 0x8e)   /* EAPOL: the module's own business */
        return;
    ++g_rx_frames;
    if (!g_phone_ms || (memcmp(g_phone, f + 6, 6) && t - g_phone_ms > 10000)) {
        memcpy(g_phone, f + 6, 6);
        g_phone_ms = t;
        say("wifi: station %s on the network", mac_text(g_phone, m));
        pthread_mutex_lock(&g_link_m);
        memcpy(g_sta_mac, g_phone, 6);
        g_sta_joined = 1;
        pthread_mutex_unlock(&g_link_m);
        link_send(WL_STA_JOINED, g_phone, 6);
    } else if (!memcmp(g_phone, f + 6, 6))
        g_phone_ms = t;
    to_stack(f, n);
}

static int run(const struct wifi_conf* conf)
{
    unsigned char mac[6], reason;
    unsigned channel = 0;
    char m[18];
    int rc = 0;
    long long next_stats = ms_now() + 30000;
    g_rx_frames = g_write_failed = 0;
    g_phone_ms = 0;
    if (onboard_start(conf, mac, &channel))
        return -1;
    {   /* before the picture's decoding, so frames do not wait for it (the sound's thread in nbt_carplay has 18) */
        struct sched_param p;
        int policy;
        if (!pthread_getschedparam(pthread_self(), &policy, &p)) {
            p.sched_priority = 19;
            pthread_setschedparam(pthread_self(), SCHED_RR, &p);
        }
    }
    dhcp_init(&g_dhcp, mac, (const unsigned char*)"\xc0\xa8\x69\x01", (const unsigned char*)"\xff\xff\xff\x00", 10, 99,
              3600);
    say("wifi: access point \"%s\" up on channel %u, BSSID %s, the head unit's own module", conf->ssid, channel,
        mac_text(mac, m));
    memset(&g_up, 0, sizeof(g_up));
    g_up.channel = channel;
    memcpy(g_up.bssid, mac, 6);
    g_up.security = 2;
    snprintf(g_up.ssid, sizeof(g_up.ssid), "%s", conf->ssid);
    snprintf(g_up.passphrase, sizeof(g_up.passphrase), "%s", conf->passphrase);
    memcpy(g_up.ip, "\xc0\xa8\x69\x01", 4);
    memcpy(g_up.netmask, "\xff\xff\xff\x00", 4);
    g_up_valid = 1;
    ap_file(1);
    link_up_send();
    while (!g_stop && (rc = onboard_read(onboard_frame)) >= 0) {
        const long long t = ms_now();
        if (g_phone_ms && t - g_phone_ms > 120000)
            phone_left(4);   /* inactivity */
        if (t >= next_stats) {
            next_stats = t + 30000;
            say("wifi: %llu frames in, %llu dropped (buffer full), %llu not sent; station %s", g_rx_frames, onboard_dropped(),
                g_write_failed, g_phone_ms ? "connected" : "none");
            if (!g_rx_frames)   /* a station in this list but no frames: the interface's driver hands none to BPF */
                onboard_stations();
        }
    }
    phone_left(3);
    g_up_valid = 0;
    ap_file(0);
    reason = (unsigned char)(g_stop ? WL_DOWN_STOP : WL_DOWN_ERROR);
    link_send(WL_LINK_DOWN, &reason, 1);
    say("wifi: access point down (%s)", g_stop ? "stopping" : "the module's interface failed");
    onboard_stop();
    return rc < 0 ? -1 : 0;
}

static void stopped(int s)
{
    (void)s;
    g_stop = 1;
}

static int usage(void)
{
    fprintf(stderr, "usage: nbt_wifi [--conf FILE] [--socket PATH] [--probe]\n");
    return 2;
}

int main(int argc, char** argv)
{
    const char* conf_path = WIFI_CONF_FILE;
    struct wifi_conf conf;
    char err[200], vin7[8] = "";
    int i, wait = 5;
    pthread_t lt;
    setvbuf(stdout, 0, _IOLBF, 0);
    for (i = 1; i < argc; ++i) {
        const char* v = i + 1 < argc ? argv[i + 1] : 0;
        if (!strcmp(argv[i], "--conf") && v) {
            conf_path = v;
            ++i;
        } else if (!strcmp(argv[i], "--socket") && v) {
            g_socket = v;
            ++i;
        } else if (!strcmp(argv[i], "--probe"))
            return onboard_present() ? 0 : 1;
        else
            return usage();
    }
    signal(SIGTERM, stopped);
    signal(SIGINT, stopped);
    signal(SIGPIPE, SIG_IGN);
    if (wifi_conf_load(conf_path, WIFI_PSK_FILE, &conf, err, sizeof(err))) {
        say("wifi: %s: %s", conf_path, err);
        return 1;
    }
    vin7_read(VIN7_KEPT, vin7);
    wifi_ssid_auto(&conf, vin7);   /* only when wifi.conf names none */
    if (!conf.passphrase[0] && make_passphrase(conf.passphrase, sizeof(conf.passphrase)))
        return 1;
    say("wifi: \"%s\", the head unit's own module (%s)", conf.ssid, conf_path);
    if (pthread_create(&lt, 0, link_thread, 0))
        return 1;
    while (!g_stop)
        if (run(&conf)) {   /* again after 5 s, 10 s, ... 2 minutes: every try is some 15 lines in the log */
            say("wifi: again in %d s", wait);
            for (i = 0; i < wait * 5 && !g_stop; ++i)
                usleep(200000);
            wait = wait < 60 ? wait * 2 : 120;
        }
    unlink(g_socket);
    unlink(WIFI_AP_FILE);
    say("wifi: stopped");
    return 0;
}

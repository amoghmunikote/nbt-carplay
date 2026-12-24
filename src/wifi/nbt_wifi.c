/* nbt_wifi: the access point for wireless CarPlay on a USB Wi-Fi stick with an RTL8188EUS (TP-Link TL-WN725N v2 / v3,
 * 0bda:8179, 2.4 GHz) plugged into the NBT.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu (upstream nbt-aacp's nbt_wifi.c, here cut down to the one chip)
 *
 *   wifi_usb.c      the stick (QNX usbdi): registers, bulk pipes, plugged / unplugged; wifi_usb_libusb.c on a PC
 *   rtwn_r88eu.c    the RTL8188EU: FreeBSD's chip code (freebsd/) and what drives it
 *   wifi_ap.c       the access point: beacons, association, WPA2-PSK (CCMP), power save
 *   wifi_dhcp.c     DHCP for the station: 192.168.105.10..99, the car is 192.168.105.1
 *   wifi_link.c     the socket to nbt_carplay (WIFI_LINK_PATH): Ethernet frames both ways, the access point's data
 *
 * Waits for the stick (also plugged in later), brings the access point up, and when the stick goes (unplugged, an error)
 * takes it down and waits again. One nbt_carplay at a time is connected to the socket; it gets the access point's data
 * (WL_LINK_UP) at once and again after every restart of the access point.
 *
 * The stick stays on from the head unit's start for as long as it is plugged in. When nbt_carplay goes (its session is
 * over) the phone is put off the network, nothing else. While NBT_RAM_WIFI_HOLD is there (the head unit sleeps) no phone
 * is let in and the network is not to be seen, so a phone near the parked car keeps its own Wi-Fi; the radio, its
 * firmware and the keys stay as they are, and the network is back at once.
 *
 * usage: nbt_wifi [--conf FILE] [--firmware FILE] [--socket PATH] [--probe]
 *   --probe   lists the sticks the USB stack reports (2 s) and ends
 * Exit status: 0 stopped (SIGTERM), 1 could not start (wifi.conf, firmware), 2 wrong arguments, 3 switched off
 * (NBT_WIFI=0).
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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
#include "mbedtls/sha256.h"
#include "../common/nbt_paths.h"
#include "rtwn_r88eu.h"
#include "vin7.h"
#include "wifi_ap.h"
#include "wifi_conf.h"
#include "wifi_dhcp.h"
#include "wifi_health.h"
#include "wifi_link.h"
#include "wifi_usb.h"

const struct wusb_id WUSB_IDS[] = {
    {0x0bda, 0x8179, "RTL8188EUS", 0},   /* TP-Link TL-WN725N v2 / v3 */
    {0, 0, 0, 0}};
#define FIRMWARE_DIR "/var/opt/hmi/data/rw/NbtAppleCarplayRT/wifi-firmware/"
#define FIRMWARE_FILE "rtwn-rtl8188eufw.fw"
#define FIRMWARE_SIZE 13904u
#define FIRMWARE_SHA256 "1241ddbfc87f0495e0bf09d8b94c94680b60a3d8eeab89462b3c4d8d3e8a1ee0"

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

/* ---- the chip ---- */

static struct r88eu* g_chip;
static struct wusb* g_usb;

void rtwn_log(const char* fmt, ...)
{
    char b[256];
    size_t n;
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    n = strlen(b);
    while (n && b[n - 1] == '\n')
        b[--n] = 0;
    say("rtwn: %s", b);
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
    fprintf(f, "ssid %s\npassphrase %s\nchannel %u\nbssid %s\n", g_up.ssid, g_up.passphrase, g_up.channel,
            mac_text(g_up.bssid, m));
    fclose(f);
    chmod(WIFI_AP_FILE ".tmp", 0600);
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

/* ---- the access point ---- */

static pthread_mutex_t g_ap_m = PTHREAD_MUTEX_INITIALIZER;
static struct ap g_ap;
static struct dhcp_server g_dhcp;
static volatile int g_beacon_dirty;
static long long g_beacons_off_until;
static volatile int g_hold;   /* NBT_RAM_WIFI_HOLD, as the access point has it */

static int ap_send(void* ctx, const unsigned char* f, unsigned n, int mgmt, int mcast, unsigned rate, int sgi)
{
    (void)ctx;
    return r88eu_tx(g_chip, f, n, mgmt, mcast, rate, sgi);
}

static void ap_to_stack(void* ctx, const unsigned char* eth, unsigned n)
{
    unsigned char out[600], leased[4];
    unsigned out_n = 0;
    char log[160];
    (void)ctx;
    if (dhcp_input(&g_dhcp, eth, n, ms_now(), out, sizeof(out), &out_n, log, sizeof(log), leased)) {
        if (log[0])
            say("wifi: %s", log);
        if (out_n)
            ap_from_stack(&g_ap, out, out_n);   /* within ap_rx, under g_ap_m */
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

static void ap_event(void* ctx, int ev, const unsigned char mac[6], unsigned arg)
{
    char m[18];
    unsigned char b[8];
    (void)ctx;
    if (ev == AP_BEACON_CHANGED) {
        g_beacon_dirty = 1;
    } else if (ev == AP_JOINED) {
        say("wifi: station %s joined (AID %u)", mac_text(mac, m), arg);
        r88eu_media_status(g_chip, 2, 1);   /* rtwn_newassoc(): the firmware's MSR report for its macid */
    } else if (ev == AP_CONNECTED) {
        say("wifi: station %s joined, handshake done", mac_text(mac, m));
        pthread_mutex_lock(&g_link_m);
        memcpy(g_sta_mac, mac, 6);
        g_sta_joined = 1;
        pthread_mutex_unlock(&g_link_m);
        link_send(WL_STA_JOINED, mac, 6);
    } else if (ev == AP_LEFT) {
        say("wifi: station %s left (reason %u)", mac_text(mac, m), arg);
        pthread_mutex_lock(&g_link_m);
        g_sta_joined = 0;
        g_lease_valid = 0;
        pthread_mutex_unlock(&g_link_m);
        if (!r88eu_gone(g_chip))
            r88eu_media_status(g_chip, 2, 0);   /* rtwn_node_free() */
        memcpy(b, mac, 6);
        b[6] = (unsigned char)(arg >> 8);
        b[7] = (unsigned char)arg;
        link_send(WL_STA_LEFT, b, 8);
    }
}

static void ap_log(void* ctx, const char* text)
{
    (void)ctx;
    say("wifi: %s", text);
}

static void ap_random(void* ctx, unsigned char* out, unsigned n)
{
    (void)ctx;
    random_bytes(out, n);
}

static long long ap_now(void* ctx)
{
    (void)ctx;
    return ms_now();
}

/* the beacon into the chip (again after a TIM change); 0 = ok, -1 = failed */
static int push_beacon(void)
{
    unsigned char b[512];
    unsigned n;
    pthread_mutex_lock(&g_ap_m);
    n = ap_beacon(&g_ap, b, sizeof(b));
    g_beacon_dirty = 0;
    pthread_mutex_unlock(&g_ap_m);
    if (n && r88eu_beacon(g_chip, b, (int)n)) {
        say("wifi: the beacon could not be put into the chip");
        g_beacon_dirty = 1;   /* again in 200 ms (run) */
        return -1;
    }
    return 0;
}

static void beacon_enable(int on)
{
    r88eu_beacon_enable(g_chip, on);
}

/* ---- threads: received frames; nbt_carplay's socket ---- */

/* the phone put off the network; the access point stays */
static void phone_off(void)
{
    pthread_mutex_lock(&g_ap_m);
    if (g_up_valid)
        ap_deauth(&g_ap, 3);   /* leaving */
    pthread_mutex_unlock(&g_ap_m);
}

static void hold(int on)
{
    if (on) {
        phone_off();
        g_hold = 1;
        phone_off();   /* one that came in between */
        beacon_enable(0);
    } else {
        g_hold = 0;
        beacon_enable(1);
        g_beacon_dirty = 1;
    }
    say("wifi: %s", on ? "on hold (the head unit sleeps): the stick stays on, no phone is let in" : "the network is open again");
}

static volatile int g_rx_run;
static unsigned long long g_rx_transfers, g_rx_frames;

static void rx_frame(const unsigned char* f, unsigned n)
{
    ++g_rx_frames;
    if (g_hold)
        return;
    pthread_mutex_lock(&g_ap_m);
    ap_rx(&g_ap, f, n);
    pthread_mutex_unlock(&g_ap_m);
}

static void* rx_thread(void* arg)
{
    static unsigned char b[32768];
    (void)arg;
    while (g_rx_run && !r88eu_gone(g_chip) && !wusb_gone(g_usb) && !wusb_wedged(g_usb)) {
        const int n = wusb_in(g_usb, b, sizeof(b), 500);
        int at = 0;
        if (n < 0)
            break;
        if (!n)
            continue;
        ++g_rx_transfers;
        while (at < n) {
            int used = 0, flen = 0, rssi = 0;
            const uint8_t* f = r88eu_rx_next(g_chip, b + at, n - at, &used, &flen, &rssi);
            if (f)
                rx_frame(f, (unsigned)flen);
            if (used <= 0)
                break;
            at += used;
        }
    }
    return 0;
}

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
                    } else if (type == WL_FRAME_TO_AIR && g_up_valid) {
                        pthread_mutex_lock(&g_ap_m);
                        ap_from_stack(&g_ap, p, len);
                        pthread_mutex_unlock(&g_ap_m);
                    } else if (type == WL_BEACONS && len == 2) {
                        const unsigned s = (unsigned)p[0] << 8 | p[1];
                        g_beacons_off_until = s ? ms_now() + s * 1000LL : 0;
                        say("link: beacons %s", s ? "off for a while" : "on");
                        if (g_up_valid)
                            beacon_enable(!s && !g_hold);
                    }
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
        phone_off();   /* the session is over */
    }
    close(ls);
    unlink(g_socket);
    return 0;
}

/* ---- the firmware, the passphrase ---- */

/* the firmware for the chip : the file at path, else in FIRMWARE_DIR */
static unsigned char* load_firmware(const char* path, unsigned* size)
{
    unsigned char hash[32];
    char hex[65], name[160];
    unsigned char* b;
    FILE* f;
    long n;
    unsigned i;
    if (!path) {
        snprintf(name, sizeof(name), "%s%s", FIRMWARE_DIR, FIRMWARE_FILE);
        path = name;
    }
    f = fopen(path, "rb");
    if (!f) {
        say("wifi: firmware %s missing (installed from local/wifi/ with the package)", path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = n > 0 ? (unsigned char*)malloc((size_t)n) : 0;
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(b);
        say("wifi: firmware %s could not be read", path);
        return 0;
    }
    fclose(f);
    mbedtls_sha256(b, (size_t)n, hash, 0);
    for (i = 0; i < 32; ++i)
        sprintf(hex + 2 * i, "%02x", hash[i]);
    if ((unsigned)n != FIRMWARE_SIZE || strcmp(hex, FIRMWARE_SHA256)) {
        say("wifi: firmware %s: %ld bytes, SHA-256 %s; expected %u bytes, %s", path, n, hex, FIRMWARE_SIZE,
            FIRMWARE_SHA256);
        free(b);
        return 0;
    }
    say("wifi: firmware %s (%ld bytes, SHA-256 ok)", path, n);
    *size = (unsigned)n;
    return b;
}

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

/* the last 7 characters of the VIN: VIN7_FILE, else the ones kept from an earlier start, else "". Not waited for: nothing
 * writes VIN7_FILE in this package, and the 20 s this once waited for it kept the network down till after the iPhone was on
 * the car's Bluetooth (car 2026-12-23: 45.7 s after the start instead of some 25) */
static void vin7_get(char out[8])
{
    char kept[8] = "";
    out[0] = 0;
    vin7_read(VIN7_KEPT, kept);
    if (!vin7_read(VIN7_FILE, out)) {
        memcpy(out, kept, 8);
        return;
    }
    if (strcmp(out, kept)) {
        FILE* f = fopen(VIN7_KEPT ".tmp", "w");
        if (f) {
            fprintf(f, "%s\n", out);
            if (!fclose(f)) {
                chmod(VIN7_KEPT ".tmp", 0600);
                rename(VIN7_KEPT ".tmp", VIN7_KEPT);
            }
        }
    }
}

/* ---- one access point run: the stick from plugged in to gone ---- */

static void stopped(int s)
{
    (void)s;
    g_stop = 1;
}

static int run(const struct wifi_conf* conf, const unsigned char* fw, unsigned fw_size, const struct wusb_id* id,
               int* need_exit)
{
    struct ap_cfg cfg;
    struct ap_io io;
    struct wifi_health health;
    pthread_t rx;
    char m[18];
    unsigned char mac[6];
    int rc, left = 0;
    long long next_stats = ms_now() + 30000, next_tick = 0, next_beacon = 0, next_hold = 0;
    /* 2.4 GHz only */
    const unsigned channel = conf->channel >= 1 && conf->channel <= 13 ? conf->channel : WIFI_DEFAULT_CHANNEL;
    memset(&health, 0, sizeof(health));
    *need_exit = 0;
    g_beacon_dirty = 0;
    g_beacons_off_until = 0;
    g_hold = 0;
    g_rx_transfers = g_rx_frames = 0;
    g_usb = wusb_open();
    if (!g_usb)
        return -1;
    g_chip = r88eu_open(g_usb, fw, fw_size, mac);
    if (!g_chip) {
        rc = -1;
        goto out;
    }
    rc = r88eu_start(g_chip, channel);
    if (rc) {
        say("wifi: the chip's start failed (%d)", rc);
        goto out;
    }
    say("wifi: firmware V%u downloaded and ready", r88eu_fw_version(g_chip));
    say("wifi %04x:%04x %s, MAC %s, %u bulk-out pipes", id->vendor, id->product, id->name, mac_text(mac, m),
        wusb_nout(g_usb));
    say("wifi: radio on, channel %u (%u MHz) set; receiving", channel, 2407 + 5 * channel);
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.ssid, sizeof(cfg.ssid), "%s", conf->ssid);
    snprintf(cfg.passphrase, sizeof(cfg.passphrase), "%s", conf->passphrase);
    snprintf(cfg.country, sizeof(cfg.country), "%s", conf->country);
    cfg.channel = channel;
    memcpy(cfg.bssid, mac, 6);
    cfg.beacon_tu = 100;
    memset(&io, 0, sizeof(io));
    io.send = ap_send;
    io.to_stack = ap_to_stack;
    io.event = ap_event;
    io.log = ap_log;
    io.random = ap_random;
    io.now_ms = ap_now;
    pthread_mutex_lock(&g_ap_m);
    rc = ap_init(&g_ap, &cfg, &io);
    pthread_mutex_unlock(&g_ap_m);
    if (rc) {
        say("wifi: the WPA2 key could not be made");
        goto out;
    }
    /* 7 days (1 hour until 2026-12-24): with a lease that still runs the iPhone can ask for its address again at once
     * instead of looking for a server first, some 1 s less after a stop (seconds from OFFER to ACK, car 2026-12-23) */
    dhcp_init(&g_dhcp, cfg.bssid, (const unsigned char*)"\xc0\xa8\x69\x01", (const unsigned char*)"\xff\xff\xff\x00",
              10, 99, 7 * 24 * 3600);
    rc = r88eu_run_ap(g_chip, cfg.bssid, 100);
    if (rc) {
        say("wifi: access point mode could not be set (%d)", rc);
        goto out;
    }
    if (push_beacon()) {
        say("wifi: initial beacon failed: resetting");
        health.beacon_wedged = 1;
        rc = -1;
        goto out;
    }
    g_rx_run = 1;
    if (pthread_create(&rx, 0, rx_thread, 0)) {
        g_rx_run = 0;
        rc = -1;
        goto out;
    }
    say("wifi: access point \"%s\" up on channel %u, BSSID %s, WPA2-PSK (CCMP)", cfg.ssid, cfg.channel,
        mac_text(cfg.bssid, m));
    memset(&g_up, 0, sizeof(g_up));
    g_up.channel = cfg.channel;
    memcpy(g_up.bssid, cfg.bssid, 6);
    g_up.security = 2;
    snprintf(g_up.ssid, sizeof(g_up.ssid), "%s", cfg.ssid);
    snprintf(g_up.passphrase, sizeof(g_up.passphrase), "%s", cfg.passphrase);
    memcpy(g_up.ip, "\xc0\xa8\x69\x01", 4);
    memcpy(g_up.netmask, "\xff\xff\xff\x00", 4);
    g_up_valid = 1;
    ap_file(1);
    link_up_send();
    while (!g_stop && !r88eu_gone(g_chip) && !wusb_gone(g_usb) && !wusb_wedged(g_usb)) {
        const long long t = ms_now();
        if (t >= next_tick) {
            next_tick = t + 100;
            pthread_mutex_lock(&g_ap_m);
            ap_tick(&g_ap);
            pthread_mutex_unlock(&g_ap_m);
        }
        if (t >= next_hold) {
            const int want = access(NBT_RAM_WIFI_HOLD, F_OK) == 0;
            next_hold = t + 200;
            if (want != g_hold)
                hold(want);
        }
        if (g_beacon_dirty && !g_hold && t >= next_beacon) {
            if (wifi_health_beacon(&health, push_beacon() == 0)) {
                say("wifi: beacon push failed %u times in a row: resetting", health.beacon_fails);
                break;
            }
            next_beacon = health.beacon_fails ? t + 200 : 0;
        }
        if (g_beacons_off_until && t >= g_beacons_off_until) {
            g_beacons_off_until = 0;
            beacon_enable(!g_hold);
            say("wifi: beacons on again");
        }
        if (t >= next_stats) {
            next_stats = t + 30000;
            /* the station's own frames and everything heard (a busy channel: others' beacons and data) */
            say("wifi: %llu transfers in, %llu frames (%llu management, %llu data, %llu other); station %s, "
                "%llu frames in (%llu never came), %llu out", g_rx_transfers, g_rx_frames, g_ap.rx_mgmt, g_ap.rx_data,
                g_ap.rx_other, g_ap.sta.state == 3 ? "connected" : g_ap.sta.state ? "joining" : "none",
                g_ap.sta.rx_frames, g_ap.sta.rx_missed, g_ap.sta.tx_frames);
        }
        usleep(20000);
    }
    health.unplugged = r88eu_gone(g_chip) || wusb_gone(g_usb);
    health.usb_wedged = wusb_wedged(g_usb);
    g_up_valid = 0;
    pthread_mutex_lock(&g_link_m);
    g_sta_joined = 0;
    g_lease_valid = 0;
    pthread_mutex_unlock(&g_link_m);
    ap_file(0);
    {
        const unsigned char reason = (unsigned char)(g_stop ? WL_DOWN_STOP
                                                            : (health.usb_wedged || health.beacon_wedged)
                                                                  ? WL_DOWN_ERROR
                                                                  : WL_DOWN_UNPLUGGED);
        pthread_mutex_lock(&g_ap_m);
        if (g_stop || (health.beacon_wedged && !health.unplugged && !health.usb_wedged))
            ap_deauth(&g_ap, 3);   /* leaving */
        else if (g_ap.sta.state) {
            unsigned char b[8];
            memcpy(b, g_ap.sta.mac, 6);
            b[6] = 0;
            b[7] = 1;
            link_send(WL_STA_LEFT, b, 8);
            memset(&g_ap.sta, 0, sizeof(g_ap.sta));
        }
        pthread_mutex_unlock(&g_ap_m);
        link_send(WL_LINK_DOWN, &reason, 1);
    }
    say("wifi: access point down (%s)", g_stop ? "stopping"
                                               : health.usb_wedged    ? "USB transfer wedged"
                                               : health.beacon_wedged ? "beacon queue wedged"
                                                                      : "the stick is gone");
    g_rx_run = 0;
    pthread_join(rx, 0);
    rc = (health.usb_wedged || health.beacon_wedged) ? -1 : 0;
out:
    r88eu_close(g_chip);
    g_chip = 0;
    left = wusb_close(g_usb);
    g_usb = 0;
    *need_exit = wifi_health_need_exit(&health, left);
    return rc;
}

static int usage(void)
{
    fprintf(stderr, "usage: nbt_wifi [--conf FILE] [--firmware FILE] [--socket PATH] [--probe]\n");
    return 2;
}

int main(int argc, char** argv)
{
    const char* conf_path = WIFI_CONF_FILE;
    const char* fw_path = 0;
    struct wifi_conf conf;
    char err[200];
    unsigned char* fw = 0;
    unsigned fw_size = 0;
    int i, probe = 0, waiting_said = 0, exit_code = 0;
    pthread_t lt;
    setvbuf(stdout, 0, _IOLBF, 0);
    for (i = 1; i < argc; ++i) {
        const char* v = i + 1 < argc ? argv[i + 1] : 0;
        if (!strcmp(argv[i], "--conf") && v) {
            conf_path = v;
            ++i;
        } else if (!strcmp(argv[i], "--firmware") && v) {
            fw_path = v;
            ++i;
        } else if (!strcmp(argv[i], "--socket") && v) {
            g_socket = v;
            ++i;
        } else if (!strcmp(argv[i], "--probe"))
            probe = 1;
        else
            return usage();
    }
    signal(SIGTERM, stopped);
    signal(SIGINT, stopped);
    signal(SIGPIPE, SIG_IGN);
    if (probe) {
        const struct wusb_id* id;
        if (wusb_start())
            return 1;
        sleep(2);
        id = wusb_present();
        printf("%s\n", id ? id->name : "no stick");
        wusb_stop();
        return id ? 0 : 1;
    }
    if (wifi_disabled()) {
        say("wifi: switched off (NBT_WIFI=0)");
        return 3;
    }
    if (wifi_conf_load(conf_path, WIFI_PSK_FILE, &conf, err, sizeof(err))) {
        say("wifi: %s: %s", conf_path, err);
        return 1;
    }
    if (!conf.ssid[0]) {
        char vin7[8];
        vin7_get(vin7);
        if (!vin7[0])
            say("wifi: the car's VIN is not known");
        wifi_ssid_auto(&conf, vin7);
    }
    if (!conf.passphrase[0] && make_passphrase(conf.passphrase, sizeof(conf.passphrase)))
        return 1;
    say("wifi: \"%s\", country %s (%s)", conf.ssid, conf.country, conf_path);
    if (pthread_create(&lt, 0, link_thread, 0))
        return 1;
    if (wusb_start())
        return 1;
    while (!g_stop) {
        const struct wusb_id* id = wusb_present();
        if (!id) {
            if (!waiting_said) {
                const struct wusb_id* stick;
                for (stick = WUSB_IDS; stick->vendor; ++stick)
                    say("wifi: waiting for a stick, supported %04x:%04x %s", stick->vendor, stick->product, stick->name);
                waiting_said = 1;
            }
            usleep(500000);
            continue;
        }
        waiting_said = 0;
        if (!fw && !(fw = load_firmware(fw_path, &fw_size)))
            return 1;
        {
            int need_exit = 0;
            const int rrc = run(&conf, fw, fw_size, id, &need_exit);
            if (need_exit && !g_stop) {
                say("wifi: exiting so the USB stack starts fresh on the next run");
                exit_code = 1;
                break;
            }
            if (rrc && !g_stop)
                sleep(3);   /* a failed start: again in a moment (the stick may still be settling) */
            else if (!g_stop)
                sleep(1);
        }
    }
    wusb_stop();
    unlink(g_socket);
    unlink(WIFI_AP_FILE);
    say("wifi: stopped");
    return exit_code;
}

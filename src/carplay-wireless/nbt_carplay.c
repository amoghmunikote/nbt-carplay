/* nbt_carplay: wired CarPlay on the NBT, one iPhone session (started by native_service when an iPhone is plugged in;
 * docs/CARPLAY.md).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 *   USB (cp_usb.c)        the iPhone's CarPlay configuration: multiplexor + NCM
 *   network (cp_ncm.c)    NCM <-> lwIP, IPv6 link-local (step a)
 *   lockdown, iAP2        pairing ("Trust", once), carkit service, identification, authentication with the car's
 *                         chip, CarPlayStartSession (cp_lockdown.c, cp_iap2.c)
 *   AirPlay (step b)      the iPhone connects to port 7000: pairing, auth-setup, streams (cp_airplay.c)
 *   screen (step c)       H.264 into nbt_decoder's FIFO (cp_screen.c)
 *   audio, microphone     the car's audio manager (cp_audio.c, cp_mic.c)
 *   keys                  nbt_knob's key lines -> knob / media HID, Siri (cp_input.c)
 *
 * Local wireless (--wireless-local, docs/WIRELESS-LOCAL-WIFI.md): no board. nbt_wifi makes the access point on a USB
 * Wi-Fi stick and carries our network frames over its socket (cp_wifi.c: lwIP, 192.168.105.1/24); iAP2 runs over the
 * car's own Bluetooth (/dev/IAP1, cp_bt.c; nbt_iapgate keeps iDrive's iPod handler away from it); mDNS and the
 * connect request are ours (cp_mdns.c). Otherwise as with the board: one phone session per run, the same session end.
 *
 * Wireless (--wireless, docs/WIRELESS-BRIDGE.md): the bridge board (USB gadget 1d6b:0104) instead of the iPhone.
 * Its NCM function carries our lwIP link, bridged on the board to its Wi-Fi access point; the board's relay connects
 * to our port 7100, tells us its Bluetooth and Wi-Fi (text lines), gets what it publishes over mDNS for us, then
 * relays the iPhone's iAP2 RFCOMM bytes ("iap2 <address>" line, then raw). iAP2 runs over that (cp_iap2.c, Bluetooth
 * link), the iPhone joins the Wi-Fi and comes to the AirPlay receiver, and moves iAP2 into the AirPlay tunnel. One
 * phone session per run: it ends when the AirPlay session ends, when the relay ends before the iPhone came, or when
 * the screen stream is silent for 10 s (the iPhone went out of range: its connections just go quiet); native_service
 * starts the next run and the board reconnects when the iPhone is back.
 *
 * usage: nbt_carplay [--wireless | --wireless-local] [--stop-after usb|iap2|net|airplay|video [--seconds N]] [--pcap FILE] [--dump FILE]
 *                    [--audio-dump DIR] [--no-audio] [--no-mic] [--fps N] [--knob-invert] [--state DIR]
 *                    [--fifo PATH|none] [--input PATH] [--hold FILE]
 *   --hold         native_service, an iPhone plugged in while iDrive boots: the USB part now, the rest (the chip,
 *                  AirPlay, the sound, iAP2) once FILE is there (native_service creates it after nbt_decoder's start)
 *   --stop-after   end N seconds (default 15) after that step worked: usb = configuration and pipes, iap2 =
 *                  CarPlayStartSession sent, net = the iPhone connected to us over NCM, airplay = pairing and the
 *                  screen stream set up, video = 60 frames written
 * Environment (native_service): NBT_CP_MEDIA_OUT (default input_multich_0, f3's input; input_stereo_1 for f6 until
 * 2026-12-06), NBT_CP_PROMPT_OUT (prompts while another source plays, e.g. input_stereo_3), NBT_AUX_SOURCE (our main
 * source, default f3), NBT_KNOB_INVERT=1,
 * NBT_CAR_GPS=1 (boot.sh, "Use the car's GPS in CarPlay / Android Auto": the car's position for the iPhone,
 * cp_loc_feed.c; not set: nothing of it), NBT_LOCATION_TRACE=1 (debugging: its sentences to a file),
 * NBT_CP_BG_FOCUS=1 (no frames to nbt_decoder while the page is not on screen, cp_screen.c), NBT_DRIVE_SIDE=right
 * (right-hand drive: the dock on the right, /info rightHandDrive; native_service decides it).
 * Exit status: 0 after a session, 1 when it could not start, 2 wrong arguments.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "psa/crypto.h"
#include "nbt_devices.h"
#include "cp.h"
#include "cp_lockdown.h"
#include "cp_mdns.h"
#include "cp_tel.h"
#include "cp_usb.h"
#include "cp_web.h"
#include "nbt_keygen.h"
#include "../wifi/vin7.h"
#include "../wifi/wifi_link.h"

struct cp_options g_opt;
volatile int g_stop;

static volatile long long g_reached_at;
static volatile int g_relay_up;   /* wireless: the board's relay is connected (an end of the AirPlay session ends us) */
static volatile int g_local_armed;      /* local wireless: the access point was up when the session began ... */
static volatile unsigned g_local_downs; /* ... and had gone down this often then (a change: the stick went) */

void cp_reached(int step)
{
    if (g_opt.stop_after == step && !g_reached_at) {
        g_reached_at = ms_now();
        say("nbt_carplay: step reached; ending in %d s (--stop-after)", g_opt.seconds);
    }
}

/* Wireless: over Wi-Fi an iPhone that is gone closes nothing, so the session ends here. A thread of its own that takes no lock
 * of the other parts: a send to an iPhone that is gone can block for minutes with cp_airplay.c's lock held, and watch() waits
 * for that lock (car 2026-12-17: the iPhone gone at 154 s, "Device connected" still there at 480 s; pidin: three threads on
 * the mutex of one that waits). If the end itself hangs for 2 s, the program is ended as it is. */
static void* gone_watch(void* arg)
{
    long long stop_since = 0;
    (void)arg;
    for (;;) {
        const long long now = ms_now(), picture = screen_last_message(), heard = wifi_link_heard_ms();
        /* local wireless: at the edge of the range the picture stops while the sound still comes (car 2026-12-17): the picture
         * gets 15 s then (with 30 s it did not come back either, twice the same day) */
        if (!g_stop && g_relay_up && picture && now - picture > 10000 &&
            (!g_opt.wireless_local || now - heard > 10000 || now - picture > 15000)) {
            say("nbt_carplay: no picture message from the iPhone for %lld ms%s: session over", now - picture,
                g_opt.wireless_local && now - heard <= 10000 ? " (it is still on the Wi-Fi)" : " (out of range?)");
            g_stop = 1;
        }
        if (g_stop && !stop_since)
            stop_since = now;
        if (g_stop && now - stop_since > 2000) {
            say("nbt_carplay: the end hangs: ended without it");
            signal(SIGALRM, SIG_DFL);
            alarm(2);   /* should this hang as well */
            if (g_opt.wireless_local)
                wifi_link_hang_up();
            _exit(1);
        }
        sleep_ms(100);
    }
    return 0;
}

static void* watch(void* arg)
{
    long long idle_since = 0;
    int seen = 0;
    (void)arg;
    while (!g_stop) {
        if (g_reached_at && ms_now() - g_reached_at >= g_opt.seconds * 1000LL) {
            say("nbt_carplay: --stop-after: done");
            g_stop = 1;
        }
        if (usb_gone())
            g_stop = 1;
        if (g_opt.wireless_local && g_local_armed && wifi_link_downs() != g_local_downs) {
            say("nbt_carplay: the Wi-Fi stick's access point went down: session over");
            g_stop = 1;
        }
        if (g_opt.wireless_local && !airplay_sessions())
            wifi_link_hang_up_old();
        airplay_night_poll();
        audio_gain_poll();
        location_poll();
        if (g_opt.wireless && g_relay_up) {   /* the session is over 5 s after all AirPlay connections ended */
            if (airplay_open() || airplay_active()) {
                seen = 1;
                idle_since = 0;
            } else if (seen && !idle_since)
                idle_since = ms_now();
            else if (seen && ms_now() - idle_since > 5000) {
                say("nbt_carplay: the AirPlay session is over");
                g_stop = 1;
            }
        }
        sleep_ms(50);
    }
    return 0;
}

static void stopped(int s)
{
    (void)s;
    g_stop = 1;
}

static struct usb g_usb;

static unsigned long long g_send_errors;

static int ncm_send(void* ctx, const unsigned char* block, unsigned n)
{
    unsigned actual = 0;
    const int rc = usb_xfer(&g_usb.ncm_out, (void*)block, n, 1000, &actual);
    (void)ctx;
    if (rc || actual != n) {
        if (++g_send_errors <= 5)
            say("ncm: send of %u bytes: result %d, status %08x, %u sent", n, rc, g_usb.ncm_out.status, actual);
        return -1;
    }
    return 0;
}

/* NCM in, with what the transfers end with (car 2026-11-23: no frame came from the iPhone; the reads may fail) */
static void* ncm_rx(void* arg)
{
    static unsigned char b[65536];
    unsigned long long reads = 0, empty = 0, bytes = 0, fin, fout;
    unsigned last_status = 0, logged = 0;
    long long next = ms_now() + 10000;
    (void)arg;
    while (!g_stop && !usb_gone()) {
        unsigned actual = 0;
        const int rc = usb_xfer(&g_usb.ncm_in, b, g_usb.ntb_in + 2048, 1000, &actual);
        if (actual) {
            if (!reads++)
                hexdump("ncm: first transfer in", b, actual < 48 ? actual : 48);
            bytes += actual;
            ncm_input(b, actual);
        } else {
            ++empty;
            if (g_usb.ncm_in.status != last_status && logged < 8) {
                ++logged;
                say("ncm: read ended without data: result %d, status %08x", rc, g_usb.ncm_in.status);
            }
            last_status = g_usb.ncm_in.status;
            if (rc && rc != ETIMEDOUT)
                sleep_ms(100);
        }
        if (ms_now() >= next) {
            next = ms_now() + 10000;
            ncm_counts(&fin, &fout);
            say("ncm: %llu transfers in (%llu bytes), %llu empty, frames %llu in / %llu out, %llu send errors", reads,
                bytes, empty, fin, fout, g_send_errors);
        }
    }
    return 0;
}

static void* ncm_notify(void* arg)
{
    unsigned char b[64];
    unsigned n = 0;
    (void)arg;
    while (!g_stop && !usb_gone()) {
        unsigned actual = 0;
        const int rc = usb_xfer(&g_usb.ncm_int, b, sizeof(b), 1000, &actual);
        if (actual && n++ < 10)
            hexdump("ncm: notification", b, actual);
        else if (!actual && rc && rc != ETIMEDOUT)
            sleep_ms(500);
    }
    return 0;
}

/* ---- wireless: the bridge board's relay ---- */

#define RELAY_PORT 7100

static struct {
    int s;
    unsigned char pre[4096];   /* read past the text lines */
    unsigned pren;
} g_relay = {-1, {0}, 0};

static int relay_write(void* ctx, const unsigned char* b, unsigned n)
{
    (void)ctx;
    return net_send(g_relay.s, b, (int)n) ? -1 : 0;
}

static int relay_read(void* ctx, unsigned char* b, unsigned n, unsigned ms)
{
    int r;
    (void)ctx;
    if (g_relay.pren) {
        r = (int)(g_relay.pren < n ? g_relay.pren : n);
        memcpy(b, g_relay.pre, (unsigned)r);
        memmove(g_relay.pre, g_relay.pre + r, g_relay.pren - (unsigned)r);
        g_relay.pren -= (unsigned)r;
        return r;
    }
    r = net_recv(g_relay.s, b, (int)n, (int)ms);
    return r == -2 ? 0 : r <= 0 ? -1 : r;
}

static const struct iap2_io RELAY_IO = {relay_write, relay_read, 0};

/* one text line from the relay, without its end; timeout_ms < 0: no limit. -1 = ended, too long, timed out */
static int relay_line(char* out, unsigned size, int timeout_ms)
{
    const long long until = ms_now() + timeout_ms;
    for (;;) {
        const unsigned char* nl = (const unsigned char*)memchr(g_relay.pre, '\n', g_relay.pren);
        int r;
        if (nl) {
            unsigned k = (unsigned)(nl - g_relay.pre);
            if (k >= size)
                return -1;
            memcpy(out, g_relay.pre, k);
            out[k] = 0;
            if (k && out[k - 1] == '\r')
                out[k - 1] = 0;
            memmove(g_relay.pre, nl + 1, g_relay.pren - k - 1);
            g_relay.pren -= k + 1;
            return 0;
        }
        if (g_relay.pren == sizeof(g_relay.pre) || g_stop || usb_gone() || (timeout_ms >= 0 && ms_now() > until))
            return -1;
        r = net_recv(g_relay.s, g_relay.pre + g_relay.pren, (int)(sizeof(g_relay.pre) - g_relay.pren), 1000);
        if (r == -2)
            continue;
        if (r <= 0)
            return -1;
        g_relay.pren += (unsigned)r;
    }
}

static int relay_printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static int relay_printf(const char* fmt, ...)
{
    char b[512];
    va_list a;
    int n;
    va_start(a, fmt);
    n = vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    return n < 0 || n >= (int)sizeof(b) ? -1 : net_send(g_relay.s, b, n);
}

static int parse_mac(const char* s, unsigned char m[6])
{
    unsigned v[6], i;
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6)
        return -1;
    for (i = 0; i < 6; ++i)
        m[i] = (unsigned char)v[i];
    return 0;
}

/* the relay's connection, its lines (bt, bssid, ssid, psk, channel, security, end), ours (what the board publishes
 * over mDNS: deviceid, features, pk, pi, srcvers, model, name, address, port, end), its "iap2" line, then iAP2 over
 * Bluetooth; afterwards (the iPhone moved to Wi-Fi) until the AirPlay session is over. 0 = an AirPlay session was. */
static int wireless(struct iap2_carplay* cp)
{
    static char ssid[64], psk[80], line[256];
    unsigned char bt[6], check[6];
    struct net_addr peer;
    char text[80];
    int ls, c = -1, have_bt = 0;
    long long until;
    unsigned short bound = 0;
    const unsigned long long f = airplay_features();
    ls = net_tcp_listen(RELAY_PORT, &bound);
    if (ls < 0) {
        say("wireless: port %u not available", RELAY_PORT);
        return 1;
    }
    say("wireless: waiting for the bridge board's relay on port %u", bound);
    cp_step(STEP_BOARD, "Wireless: waiting for the bridge board");
    while (!g_stop && !usb_gone()) {
        c = net_accept(ls, &peer, 1000);
        if (c >= 0)
            break;
        if (c == -1)
            sleep_ms(500);
    }
    net_close(ls);
    if (c < 0)
        return 1;
    g_relay.s = c;
    say("wireless: relay from %s", net_text(&peer, text, sizeof(text)));
    if (relay_line(line, sizeof(line), 10000) || strncmp(line, "nbt-bridge 1", 12)) {
        say("wireless: not the relay");
        return 1;
    }
    cp->channel = 36;
    cp->security = 2;
    while (!relay_line(line, sizeof(line), 10000) && strcmp(line, "end")) {
        const char* v = strchr(line, ' ');
        if (!v)
            continue;
        ++v;
        if (!strncmp(line, "bt ", 3) && !parse_mac(v, bt)) {
            have_bt = 1;
            snprintf(g_opt.bt_id, sizeof(g_opt.bt_id), "%s", v);
        } else if (!strncmp(line, "bssid ", 6) && !parse_mac(v, check))
            snprintf(g_opt.device_id, sizeof(g_opt.device_id), "%s", v);
        else if (!strncmp(line, "ssid ", 5))
            snprintf(ssid, sizeof(ssid), "%s", v);
        else if (!strncmp(line, "psk ", 4))
            snprintf(psk, sizeof(psk), "%s", v);
        else if (!strncmp(line, "channel ", 8))
            cp->channel = (unsigned)atoi(v);
        else if (!strncmp(line, "security ", 9))
            cp->security = (unsigned)atoi(v);
    }
    if (strcmp(line, "end") || !have_bt || !ssid[0] || !g_opt.device_id[0]) {
        say("wireless: the relay's lines are incomplete");
        return 1;
    }
    memcpy(cp->bt_mac, bt, 6);
    cp->wireless = 1;
    cp->ssid = ssid;
    cp->passphrase = psk;
    cp->mac = g_opt.device_id;
    airplay_wireless(cp);
    cp_step(STEP_BOARD_READY, "Wireless: bridge board ready (Wi-Fi \"%s\")", ssid);
    cp_step(STEP_WAIT_PHONE, "Wireless: waiting for the iPhone over Bluetooth");
    say("wireless: board Bluetooth %s, Wi-Fi \"%s\" (%s), channel %u", g_opt.bt_id, ssid, g_opt.device_id,
        cp->channel);
    if (relay_printf("deviceid %s\nfeatures 0x%x,0x%x\npk %s\npi %s\nsrcvers %s\nmodel NBT\nname BMW NBT\n"
                     "address %s\nport %u\nend\n",
                     g_opt.device_id, (unsigned)(f & 0xffffffffu), (unsigned)(f >> 32), cp->public_key,
                     airplay_pairing_id(), cp->source_version, cp->address, cp->port))
        return 1;
    g_relay_up = 1;
    do {
        if (relay_line(line, sizeof(line), -1)) {
            say("wireless: the relay ended before an iPhone came");
            return 1;
        }
    } while (strncmp(line, "iap2", 4));
    say("wireless: iPhone %s over Bluetooth", line + 4);
    cp_step(STEP_PHONE_BT, "Wireless: iPhone on Bluetooth");
    if (iap2_run(&RELAY_IO, cp, IAP2_BLUETOOTH) && !airplay_sessions())
        return 1;
    until = ms_now() + 30000;   /* the iPhone on its way over Wi-Fi */
    while (!g_stop && !usb_gone() && !airplay_sessions() && ms_now() < until)
        sleep_ms(200);
    if (!airplay_sessions()) {
        say("wireless: the iPhone did not come over Wi-Fi");
        return 1;
    }
    while (!g_stop && !usb_gone())   /* watch() ends us after the AirPlay session */
        sleep_ms(200);
    return 0;
}

/* ---- local wireless: the USB Wi-Fi stick (nbt_wifi) and the car's Bluetooth ---- */

/* The car's name (g_opt.car_name), and what the iPhone knows it by (AirPlay's deviceID): one made of the head unit's Bluetooth address (car_address), over Wi-Fi and over the cable.
 * Each car has its own and it stays. Until 2026-12-17 it was the access point's address, and the head unit's own Wi-Fi
 * module names that one way or another (car: zeros, aa:bb:cc:dd:ee:ff, zeros again after off and on): another one is
 * another car to the iPhone, which then pairs again. 0, or -1: not known, id as it was */
static int car_id(char id[18])
{
    unsigned char m[6];
    char vin7[8] = "";
    if (!vin7_read(VIN7_FILE, vin7))
        vin7_read(VIN7_KEPT, vin7);
    car_name(vin7, g_opt.car_name, sizeof(g_opt.car_name));   /* as its Wi-Fi and its Bluetooth */
    if (bt_head_unit_address(m))
        return -1;
    car_address(m);
    snprintf(id, 18, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    return 0;
}

/* the access point (nbt_wifi), mDNS, iAP2 over /dev/IAP1, then (the iPhone moved to Wi-Fi) until the AirPlay session
 * is over. 0 = an AirPlay session was. */
static int wireless_local(struct iap2_carplay* cp)
{
    static struct wl_up up;
    static char devid[18];
    static struct mdns_info m;
    struct iap2_io io = {bt_write, bt_read, 0};
    unsigned char bt[6] = {0, 0, 0, 0, 0, 0};
    const unsigned long long f = airplay_features();
    long long until;
    int r;
    say("wireless: waiting for nbt_wifi's access point");
    cp_step(STEP_BOARD, "Wireless: waiting for the Wi-Fi stick");
    flag_set(BT_WAIT_FLAG, 0);   /* the car connects the iPhone (some 14 s) while the access point comes up (some 7 s) */
    if (wifi_link_wait(&up, -1)) {
        flag_clear(BT_WAIT_FLAG);
        return 1;
    }
    g_local_downs = wifi_link_downs();
    g_local_armed = 1;
    snprintf(devid, sizeof(devid), "%02x:%02x:%02x:%02x:%02x:%02x", up.bssid[0], up.bssid[1], up.bssid[2],
             up.bssid[3], up.bssid[4], up.bssid[5]);
    car_id(devid);
    snprintf(g_opt.device_id, sizeof(g_opt.device_id), "%s", devid);
    if (bt_head_unit_address(bt))
        say("wireless: the head unit's Bluetooth address is not known: the identification names 00:00:00:00:00:00 "
            "(NBT_BT_ADDRESS=aa:bb:cc:dd:ee:ff sets it)");
    snprintf(g_opt.bt_id, sizeof(g_opt.bt_id), "%02x:%02x:%02x:%02x:%02x:%02x", bt[0], bt[1], bt[2], bt[3], bt[4],
             bt[5]);
    memcpy(cp->bt_mac, bt, 6);
    cp->wireless = 1;
    cp->ssid = up.ssid;
    cp->passphrase = up.passphrase;
    cp->channel = up.channel;
    cp->security = up.security ? up.security : 2;
    cp->mac = devid;
    cp->address = wifi_link_address();
    airplay_wireless(cp);
    memset(&m, 0, sizeof(m));
    snprintf(m.instance, sizeof(m.instance), "%s", CAR_NAME);
    snprintf(m.host, sizeof(m.host), "NBT-CarPlay");
    memcpy(m.ip, up.ip, 4);
    m.port = cp->port;
    snprintf(m.deviceid, sizeof(m.deviceid), "%s", devid);
    snprintf(m.srcvers, sizeof(m.srcvers), "%s", cp->source_version);
    /* the TXT keys the board publishes (radxa/nbt-bridge.py) */
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "deviceid=%s", devid);
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "features=0x%x,0x%x", (unsigned)(f & 0xffffffffu),
             (unsigned)(f >> 32));
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "flags=0x4");
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "model=NBT");
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "srcvers=%s", cp->source_version);
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "protovers=1.1");
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "pi=%s", airplay_pairing_id());
    snprintf(m.txt[m.ntxt++], sizeof(m.txt[0]), "pk=%s", cp->public_key);
    if (mdns_start(&m))
        say("wireless: mDNS could not start (the iPhone may still connect by the address in CarPlayStartSession)");
    web_start();
    cp_step(STEP_BOARD_READY, "Wireless: Wi-Fi \"%s\" ready", up.ssid);
    cp_step(STEP_WAIT_PHONE, "Wireless: waiting for a phone over Bluetooth");
    say("wireless: Wi-Fi \"%s\" (%s), channel %u, our address %s; head unit Bluetooth %s", up.ssid, devid,
        cp->channel, cp->address, g_opt.bt_id);
    /* the iPhone over the car's Bluetooth (iAP2 there first), or straight over Wi-Fi: an iPhone set up over the cable
     * joins our network by itself and answers the connect request (cp_mdns.c); whichever comes first.
     * BT_WAIT_FLAG while we wait: nbt_knob asks the car to connect the iPhone again and again (car 2026-12-15: after
     * the iPhone went out of range, the car's one connect after the session was answered while it was still away,
     * and nothing connected it when it came back) */
    {
        int busy_n = 0, busy_set = 0;
        flag_set(BT_WAIT_FLAG, 0);
        while (!g_stop && !airplay_sessions()) {
            const int br = bt_open();
            if (br == 0)
                break;
            if (br == -2) {
                /* /dev/IAP1 exists but is held open (io-fs-media grabbed it before nbt_iapgate started): tell nbt_knob
                 * to cycle Bluetooth audio (profile 3) so io-fs-media releases it and nbt_iapgate blocks the reopen */
                if (++busy_n >= 2 && !busy_set) {
                    flag_set(BT_WAIT_FLAG, "busy");
                    busy_set = 1;
                }
            } else {
                busy_n = 0;
                if (busy_set) {
                    flag_set(BT_WAIT_FLAG, 0);
                    busy_set = 0;
                }
            }
            if (wifi_link_downs() != g_local_downs) {
                flag_clear(BT_WAIT_FLAG);
                return 1;
            }
            sleep_ms(1000);
        }
        flag_clear(BT_WAIT_FLAG);
    }
    if (g_stop)
        return 1;
    g_relay_up = 1;   /* watch(): the wireless session end */
    if (airplay_sessions())
        say("wireless: the iPhone came over Wi-Fi (no Bluetooth link): iAP2 runs in the AirPlay tunnel");
    else {
        cp_step(STEP_PHONE_BT, "Wireless: iPhone on Bluetooth");
        r = iap2_run(&io, cp, IAP2_BLUETOOTH);
        if (r && !airplay_sessions())
            return 1;
    }
    until = ms_now() + 30000;   /* the iPhone on its way over Wi-Fi */
    while (!g_stop && !airplay_sessions() && ms_now() < until)
        sleep_ms(200);
    if (!airplay_sessions()) {
        say("wireless: the iPhone did not come over Wi-Fi");
        return 1;
    }
    while (!g_stop)   /* watch() ends us after the AirPlay session */
        sleep_ms(200);
    return 0;
}

/* wired, with the USB Wi-Fi stick's access point up (WIFI_AP_FILE, nbt_wifi): wireless CarPlay offered over the
 * cable, so the iPhone keeps the network and later comes over Wi-Fi without Bluetooth (docs/WIRELESS-LOCAL-WIFI.md,
 * "set up over the cable"). The car has the same ID as in the local wireless sessions (car_id). */
static void wired_offer(struct iap2_carplay* cp)
{
    static char ssid[33], psk[64], bssid[18];
    char text[512], line[128];
    const char* p = text;
    unsigned channel = 0;
    /* the stick's access point now, else the one it had last (kept on flash: one USB port, so usually no stick
     * during a wired session) */
    int n = file_read(WIFI_AP_FILE, text, sizeof(text) - 1);
    if (n <= 0)
        n = file_read(WIFI_AP_KEPT, text, sizeof(text) - 1);
    /* only while a phone is ticked for wireless (Settings > Connections > Wireless); which phone this one is, its 4e0e
     * says (cp_iap2.c, bt_phone: one that is not ticked gets no network) */
    if (n <= 0 || g_opt.wireless || !nbt_bt_any(NBT_BT_DIR) ||
        (getenv("NBT_WIFI_OFFER") && !strcmp(getenv("NBT_WIFI_OFFER"), "0")))
        return;
    text[n] = 0;
    while (*p) {
        const char* e = strchr(p, '\n');
        const size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k < sizeof(line)) {
            memcpy(line, p, k);
            line[k] = 0;
            if (!strncmp(line, "ssid ", 5))
                snprintf(ssid, sizeof(ssid), "%s", line + 5);
            else if (!strncmp(line, "passphrase ", 11))
                snprintf(psk, sizeof(psk), "%s", line + 11);
            else if (!strncmp(line, "channel ", 8))
                channel = (unsigned)atoi(line + 8);
            else if (!strncmp(line, "bssid ", 6))
                snprintf(bssid, sizeof(bssid), "%s", line + 6);
        }
        p += k + (e ? 1 : 0);
    }
    if (!ssid[0] || !psk[0] || !channel || strlen(bssid) != 17)
        return;
    cp->wireless_offer = 1;
    cp->ssid = ssid;
    cp->passphrase = psk;
    cp->channel = channel;
    cp->security = 2;
    if (!g_opt.device_id[0])
        snprintf(g_opt.device_id, sizeof(g_opt.device_id), "%s", bssid);
    cp->mac = g_opt.device_id;
    cp->bt_known = !bt_head_unit_address(cp->bt_mac);
    say("wired: wireless CarPlay offered too: Wi-Fi \"%s\" (the USB Wi-Fi stick, %s), channel %u%s", ssid, bssid,
        channel, cp->bt_known ? ", with the car's Bluetooth" : "");
}

static int carkit_write(void* ctx, const unsigned char* b, unsigned n)
{
    return stream_write((struct stream*)ctx, b, n);
}

static int carkit_read(void* ctx, unsigned char* b, unsigned n, unsigned ms)
{
    return stream_read_some((struct stream*)ctx, b, n, ms);
}

/* --hold: the iPhone is in CarPlay mode with its NCM link up; the rest waits until iDrive is up (native_service creates
 * the file after nbt_decoder's start). The chip is opened only now: BMW's iPod driver, ended in usb_open, used it
 * while iDrive booted */
static int hold(void)
{
    const long long t0 = ms_now();
    say("hold: the USB part done, the rest once %s is there (iDrive starting)", g_opt.hold);
    while (!g_stop && access(g_opt.hold, F_OK))
        usleep(100000);
    if (g_stop)
        return -1;
    say("hold: over after %lld ms", ms_now() - t0);
    if (acp_open()) {
        say("nbt_carplay: the authentication chip does not answer");
        return -1;
    }
    return 0;
}

/* nbt_keygen is making the pairing keys (the first start after an installation): until it is done the iPhone is left
 * alone. It ended without them, or never ran: they are made while pairing (cp_lockdown.c, stored_key) */
static void wait_for_keys(void)
{
    const long long t0 = ms_now();
    int waited = 0;
    while (!g_stop && (!keygen_have(g_opt.state_dir, KEYGEN_ROOT) || !keygen_have(g_opt.state_dir, KEYGEN_HOST)) &&
           keygen_running()) {
        if (!waited++)
            cp_step(STEP_USB, "CarPlay: preparing for the first use");
        sleep(1);
    }
    if (waited)
        say("keys: waited %lld ms for nbt_keygen", ms_now() - t0);
}

static int usage(void)
{
    fprintf(stderr, "usage: nbt_carplay [--wireless | --wireless-local] [--stop-after usb|iap2|net|airplay|video [--seconds N]] [--pcap FILE] "
                    "[--dump FILE] [--audio-dump DIR] [--no-audio] [--no-mic] [--size WxH] [--fps N] [--knob-invert] "
                    "[--state DIR] [--fifo PATH|none] [--input PATH] [--hold FILE]\n");
    return 2;
}

int main(int argc, char** argv)
{
    static const char* steps[] = {"", "usb", "iap2", "net", "airplay", "video"};
    struct iap2_carplay cp;
    struct stream* carkit;
    char mac[20];
    pthread_t t;
    int i, r;
    setvbuf(stdout, 0, _IOLBF, 0);
    g_opt.width = 1280;
    g_opt.height = 480;       /* native 1280x480; nbt_decoder reconfigures INvVideo in-place when switching with 1280x720 Android Auto */
    g_opt.view_height = 480;
    g_opt.fps = 60;
    g_opt.width_mm = 243;     /* 10.25 inch, 8:3 */
    g_opt.height_mm = 91;
    g_opt.seconds = 15;
    g_opt.state_dir = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/carplay";
    g_opt.fifo = "/fs/ram3/nbt-cp-native/annexb.fifo";
    g_opt.input = "/fs/ram3/nbt-cp-native/input.fifo";
    g_opt.audio = g_opt.mic = 1;
    g_opt.media_out = getenv("NBT_CP_MEDIA_OUT") ? getenv("NBT_CP_MEDIA_OUT") : "input_multich_0";
    g_opt.prompt_out = getenv("NBT_CP_PROMPT_OUT");
    g_opt.aux_source = getenv("NBT_AUX_SOURCE") ? (unsigned)strtoul(getenv("NBT_AUX_SOURCE"), 0, 16) : 0xf3;
    g_opt.knob_invert = getenv("NBT_KNOB_INVERT") && !strcmp(getenv("NBT_KNOB_INVERT"), "1");
    g_opt.right_hand_drive = getenv("NBT_DRIVE_SIDE") && !strcmp(getenv("NBT_DRIVE_SIDE"), "right");
    /* "Prefer rounded corners" (iDrive's Advanced page, 2026-12-03): read once per run, so it applies at the next
     * connection (cp_airplay.c, info_plist) */
    g_opt.rounded = access("/var/opt/hmi/data/rw/NbtAppleCarplayRT/carplay.rounded", F_OK) == 0;
    /* "Enable MINI screen": not in split screen; the safe area is left out, the MINI's corners are in the black margins */
    g_opt.mini = access("/var/opt/hmi/data/rw/NbtAppleCarplayRT/mini-screen", F_OK) == 0 &&
                 access("/var/opt/hmi/data/rw/NbtAppleCarplayRT/split800", F_OK) != 0;
    if (g_opt.mini)
        g_opt.rounded = 0;
    for (i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : 0;
        if (!strcmp(a, "--stop-after") && v) {
            unsigned k;
            for (k = 1; k < sizeof(steps) / sizeof(steps[0]) && strcmp(v, steps[k]); ++k) {
            }
            if (k == sizeof(steps) / sizeof(steps[0]))
                return usage();
            g_opt.stop_after = (int)k;
            ++i;
        } else if (!strcmp(a, "--seconds") && v) {
            g_opt.seconds = atoi(v);
            ++i;
        } else if (!strcmp(a, "--pcap") && v) {
            g_opt.pcap = v;
            ++i;
        } else if (!strcmp(a, "--dump") && v) {
            g_opt.dump = v;
            ++i;
        } else if (!strcmp(a, "--audio-dump") && v) {
            g_opt.audio_dump = v;
            ++i;
        } else if (!strcmp(a, "--state") && v) {
            g_opt.state_dir = v;
            ++i;
        } else if (!strcmp(a, "--fifo") && v) {
            g_opt.fifo = strcmp(v, "none") ? v : 0;
            ++i;
        } else if (!strcmp(a, "--input") && v) {
            g_opt.input = v;
            ++i;
        } else if (!strcmp(a, "--size") && v) {
            if (sscanf(v, "%dx%d", &g_opt.width, &g_opt.height) != 2 || g_opt.width < 320 || g_opt.height < 240)
                return usage();
            g_opt.view_height = g_opt.height < 480 ? g_opt.height : 480;
            g_opt.width_mm = (243 * g_opt.width + 640) / 1280;
            g_opt.height_mm = (91 * g_opt.height + 240) / 480;
            ++i;
        } else if (!strcmp(a, "--fps") && v) {
            g_opt.fps = atoi(v);
            ++i;
        } else if (!strcmp(a, "--hold") && v) {
            g_opt.hold = v;
            ++i;
        } else if (!strcmp(a, "--no-audio"))
            g_opt.audio = g_opt.mic = 0;
        else if (!strcmp(a, "--no-mic"))
            g_opt.mic = 0;
        else if (!strcmp(a, "--knob-invert"))
            g_opt.knob_invert = 1;
        else if (!strcmp(a, "--wireless"))
            g_opt.wireless = 1;
        else if (!strcmp(a, "--wireless-local"))
            g_opt.wireless = g_opt.wireless_local = 1;
        else
            return usage();
    }
    {
        const char* bg = getenv("NBT_CP_BG_FOCUS");
        g_opt.pause_hidden = bg && !strcmp(bg, "1");
    }
    if (g_opt.fps < 15 || g_opt.fps > 60 || g_opt.seconds < 0)
        return usage();
    signal(SIGTERM, stopped);
    signal(SIGINT, stopped);
    signal(SIGPIPE, SIG_IGN);
    say("nbt_carplay: %dx%d (view %dx%d, %dx%d mm) at %d fps, state in %s%s%s%s", g_opt.width, g_opt.height,
        g_opt.width, g_opt.view_height, g_opt.width_mm, g_opt.height_mm, g_opt.fps, g_opt.state_dir,
        g_opt.wireless_local ? ", wireless (USB Wi-Fi stick)" : g_opt.wireless ? ", wireless" : "",
        g_opt.stop_after ? ", stop after " : "",
        g_opt.stop_after ? steps[g_opt.stop_after] : "");
    tel_init();   /* "Maintain Bluetooth" unticked: the CarPlay-only call mode (cp_tel.c); after the options (--wireless) */
    if (cp_random_init() || psa_crypto_init() != PSA_SUCCESS) {
        say("nbt_carplay: no random numbers");
        return 1;
    }
    cp_step(STEP_CHIP, g_opt.wireless ? "CarPlay: checking the authentication chip" : "CarPlay: starting");
    if (!g_opt.hold && acp_open()) {
        say("nbt_carplay: the authentication chip does not answer");
        return 1;
    }
    airplay_identity();
    location_start();   /* before watch(), which polls it */
    if (g_opt.wireless && pthread_create(&t, 0, gone_watch, 0))
        return 1;
    if (pthread_create(&t, 0, watch, 0))
        return 1;
    if (g_opt.wireless_local) {   /* no USB of ours: the network comes over nbt_wifi's socket */
        if (net_init() || wifi_link_start())
            return 1;
    } else {
        if (!g_opt.wireless) {
            wait_for_keys();
            car_id(g_opt.device_id);
        }
        cp_step(STEP_USB, g_opt.wireless ? "Wireless: connecting to the bridge board"
                                         : "CarPlay: waiting for the iPhone on USB");
        if (usb_open(&g_usb, 60))
            return 1;
        if (g_opt.pcap)
            ncm_pcap(g_opt.pcap);
        if (net_init() || ncm_start(g_usb.mac, ncm_send, 0) || pthread_create(&t, 0, ncm_rx, 0))
            return 1;
        if (g_usb.have_int)
            pthread_create(&t, 0, ncm_notify, 0);
    }
    cp_reached(STOP_USB);
    r = -1;
    if (g_opt.hold && hold())
        goto over;
    if (g_opt.hold)
        car_id(g_opt.device_id);   /* the VIN may have come meanwhile */
    if (airplay_start(AIRPLAY_PORT))
        return 1;
    if (g_opt.audio)
        audio_start();
    if (g_opt.audio)
        tel_start();   /* the CarPlay-only call mode's call runtime (cp_tel.c) */
    input_start();
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", g_usb.mac[0], g_usb.mac[1], g_usb.mac[2],
             g_usb.mac[3], g_usb.mac[4], g_usb.mac[5]);
    memset(&cp, 0, sizeof(cp));
    cp.address = ncm_address();
    cp.port = AIRPLAY_PORT;
    cp.mac = mac;
    cp.public_key = airplay_public_hex();
    cp.source_version = SOURCE_VERSION;
    cp.ncm_interface = g_usb.ncm_ctrl;
    if (!g_opt.wireless) {
        wired_offer(&cp);
        cp_step(STEP_PAIRING, "CarPlay: connecting to the iPhone");   /* the question itself: cp_lockdown.c */
    }
    if (g_opt.wireless_local) {
        r = g_stop ? 1 : wireless_local(&cp);
        wifi_link_hang_up();
        g_stop = 1;
        mdns_stop();
        bt_close();
    } else if (g_opt.wireless) {
        r = g_stop ? 1 : wireless(&cp);
        g_stop = 1;
        net_close(g_relay.s);
    } else if (!g_stop && !carkit_connect(&g_usb, &carkit)) {
        struct iap2_io io = {carkit_write, carkit_read, 0};
        io.ctx = carkit;
        r = iap2_run(&io, &cp, IAP2_WIRED);
    }
over:
    g_stop = 1;
    carkit_close();
    tel_stop();
    audio_stop();
    location_end();
    usb_close(&g_usb);
    say("nbt_carplay: over");
    return r ? 1 : 0;
}

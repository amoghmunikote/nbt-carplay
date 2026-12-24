/* nbt_carplay: wireless CarPlay on the NBT, one iPhone session per run (started by native_service).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu (upstream nbt-aacp; here only its wireless mode over the car's own radios)
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 *   network (cp_wifi.c)   nbt_wifi has the access point (the USB Wi-Fi stick) and carries our network frames
 *                         over its socket: lwIP, 192.168.105.1/24
 *   iAP2 (cp_bt.c)        over the car's own Bluetooth (/dev/IAP1; nbt_btlink opens it, nbt_iapgate keeps iDrive's iPod
 *                         driver away): identification, authentication with the car's chip, the Wi-Fi's name and
 *                         passphrase, CarPlayStartSession (cp_iap2.c)
 *   mDNS (cp_mdns.c)      our announcement and the connect request
 *   AirPlay               the iPhone connects to port 7000: pairing, auth-setup, streams (cp_airplay.c)
 *   screen                H.264 into nbt_decoder's FIFO (cp_screen.c)
 *   audio, microphone     the car's audio manager (cp_audio.c, cp_mic.c)
 *   keys                  nbt_knob's key lines -> knob / media HID, Siri (cp_input.c)
 *
 * The run ends when the AirPlay session ends, when the access point goes down, or when the screen stream is silent for
 * 10 s (the iPhone went out of range: its connections just go quiet); native_service starts the next one.
 *
 * usage: nbt_carplay [--stop-after iap2|airplay|video [--seconds N]] [--dump FILE] [--audio-dump DIR] [--no-audio]
 *                    [--no-mic] [--size WxH] [--fps N] [--knob-invert] [--state DIR] [--fifo PATH|none] [--input PATH]
 *   --stop-after   end N seconds (default 15) after that step worked: iap2 = CarPlayStartSession sent, airplay =
 *                  pairing and the screen stream set up, video = 60 frames written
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
#include "cp.h"
#include "cp_mdns.h"
#include "cp_tel.h"
#include "cp_web.h"
#include "../wifi/vin7.h"
#include "../wifi/wifi_link.h"

struct cp_options g_opt;
volatile int g_stop;

static volatile long long g_reached_at;
static volatile int g_relay_up;   /* an iPhone has come (an end of the AirPlay session ends us) */
static volatile int g_local_armed;      /* local wireless: the access point was up when the session began ... */
static volatile unsigned g_local_downs; /* ... and had gone down this often then (a change: it went down) */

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
        if (g_opt.wireless_local && g_local_armed && wifi_link_downs() != g_local_downs) {
            say("nbt_carplay: the car's access point went down: session over");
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

/* The time the chip takes to sign is searched for once (acp_pace, five signatures of random bytes), in a running session:
 * its own three are long done by then, and nobody waits for the chip */
static void* chip_pace(void* arg)
{
    long long since = 0;
    (void)arg;
    while (!g_stop) {
        if (!airplay_sessions())
            since = 0;
        else if (!since)
            since = ms_now();
        else if (ms_now() - since >= 30000) {
            if (!acp_pace())
                break;
            sleep_ms(2000);
        }
        sleep_ms(1000);
    }
    return 0;
}

static void stopped(int s)
{
    (void)s;
    g_stop = 1;
}

/* ---- the session: the car's Wi-Fi (nbt_wifi, the USB stick) and its Bluetooth ---- */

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
    cp_step(STEP_BOARD, "Wireless: starting the Wi-Fi stick");
    flag_set(BT_WAIT_FLAG, 0);   /* the car connects the iPhone (some 14 s) while the access point comes up (some 7 s) */
    if (wifi_link_wait(&up, 40000)) {   /* some 7 s when the module works */
        if (!g_stop) {
            say("wireless: no access point after 40 s, waiting on (wifi.log says why)");
            cp_step(STEP_BOARD, "Wireless: the Wi-Fi stick does not start");
        }
        if (g_stop || wifi_link_wait(&up, -1)) {
            flag_clear(BT_WAIT_FLAG);
            return 1;
        }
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
        int busy_n = 0, busy_set = 0, there = 0;
        long long tried = 0;
        flag_set(BT_WAIT_FLAG, 0);
        while (!g_stop && !airplay_sessions()) {
            const int was = there;
            int br;
            if (wifi_link_downs() != g_local_downs) {
                flag_clear(BT_WAIT_FLAG);
                return 1;
            }
            there = bt_present();
            if ((!there || was) && tried && ms_now() - tried < 1000) {   /* at once when the channel appears, else every second */
                sleep_ms(100);
                continue;
            }
            tried = ms_now();
            br = bt_open();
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
            sleep_ms(100);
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

static int usage(void)
{
    fprintf(stderr, "usage: nbt_carplay [--stop-after iap2|airplay|video [--seconds N]] [--dump FILE] [--audio-dump DIR] "
                    "[--no-audio] [--no-mic] [--size WxH] [--fps N] [--knob-invert] [--state DIR] [--fifo PATH|none] "
                    "[--input PATH]\n");
    return 2;
}

int main(int argc, char** argv)
{
    static const char* steps[] = {"", "usb", "iap2", "net", "airplay", "video"};
    struct iap2_carplay cp;
    pthread_t t;
    int i, r;
    setvbuf(stdout, 0, _IOLBF, 0);
    g_opt.wireless = g_opt.wireless_local = 1;   /* the only mode here: cp_airplay.c, cp_audio.c, ... ask for it */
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
        } else if (!strcmp(a, "--no-audio"))
            g_opt.audio = g_opt.mic = 0;
        else if (!strcmp(a, "--no-mic"))
            g_opt.mic = 0;
        else if (!strcmp(a, "--knob-invert"))
            g_opt.knob_invert = 1;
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
    say("nbt_carplay: %dx%d (view %dx%d, %dx%d mm) at %d fps, state in %s, wireless%s%s", g_opt.width, g_opt.height,
        g_opt.width, g_opt.view_height, g_opt.width_mm, g_opt.height_mm, g_opt.fps, g_opt.state_dir,
        g_opt.stop_after ? ", stop after " : "", g_opt.stop_after ? steps[g_opt.stop_after] : "");
    tel_init();   /* "Maintain Bluetooth" unticked: the CarPlay-only call mode (cp_tel.c); after the options (--wireless) */
    if (cp_random_init() || psa_crypto_init() != PSA_SUCCESS) {
        say("nbt_carplay: no random numbers");
        return 1;
    }
    cp_step(STEP_CHIP, "CarPlay: checking the authentication chip");
    if (acp_open()) {
        say("nbt_carplay: the authentication chip does not answer");
        return 1;
    }
    airplay_identity();
    location_start();   /* before watch(), which polls it */
    if (pthread_create(&t, 0, gone_watch, 0))
        return 1;
    if (pthread_create(&t, 0, watch, 0))
        return 1;
    if (!pthread_create(&t, 0, chip_pace, 0))
        pthread_detach(t);
    if (net_init() || wifi_link_start())   /* the network comes over nbt_wifi's socket */
        return 1;
    if (airplay_start(AIRPLAY_PORT))
        return 1;
    if (g_opt.audio)
        audio_start();
    if (g_opt.audio)
        tel_start();   /* the CarPlay-only call mode's call runtime (cp_tel.c) */
    input_start();
    memset(&cp, 0, sizeof(cp));
    cp.port = AIRPLAY_PORT;
    cp.public_key = airplay_public_hex();
    cp.source_version = SOURCE_VERSION;
    r = g_stop ? 1 : wireless_local(&cp);
    wifi_link_hang_up();
    g_stop = 1;
    mdns_stop();
    bt_close();
    tel_stop();
    audio_stop();
    location_end();
    say("nbt_carplay: over");
    return r ? 1 : 0;
}

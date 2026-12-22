/* The link between nbt_wifi (the access point on the USB Wi-Fi stick) and nbt_carplay (lwIP, AirPlay): a stream
 * socket (AF_UNIX) at WIFI_LINK_PATH, nbt_wifi listening, records both ways (docs/WIRELESS-LOCAL-WIFI.md).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 * A record: type (1 byte), payload length (2 bytes, big endian), payload. The first record each way is WL_HELLO
 * ("nbt-wifi-link 1"); a peer that sends anything else first is dropped.
 */
#ifndef NBT_WIFI_LINK_H
#define NBT_WIFI_LINK_H

#define WIFI_LINK_PATH "/fs/ram3/nbt-cp-native/wifi.sock"
#define WIFI_LINK_HELLO "nbt-wifi-link 1"
/* while the access point is up (nbt_wifi, 0600, RAM): "ssid ...", "passphrase ...", "channel N", "bssid aa:..",
 * one per line; wired nbt_carplay offers that network to the iPhone ("set up over the cable") */
#define WIFI_AP_FILE "/fs/ram3/nbt-wifi-ap"
/* the same, kept on flash (rewritten only when it changes): the car has one USB port, so the wired session that offers
 * the network usually runs without the stick (user 2026-12-14) */
#define WIFI_AP_KEPT "/var/opt/hmi/data/rw/NbtAppleCarplayRT/wifi.ap"
#define WL_MAX 2048   /* the largest payload */

enum {
    WL_HELLO = 1,          /* the text WIFI_LINK_HELLO */
    WL_LINK_UP = 2,        /* nbt_wifi: the access point beacons: struct wl_up (wl_up_put / wl_up_get) */
    WL_LINK_DOWN = 3,      /* nbt_wifi: no access point any more (1 byte: the reason, WL_DOWN_*) */
    WL_FRAME_TO_STACK = 4, /* nbt_wifi -> nbt_carplay: an Ethernet frame from the station (decrypted) */
    WL_FRAME_TO_AIR = 5,   /* nbt_carplay -> nbt_wifi: an Ethernet frame for the station */
    WL_STA_JOINED = 6,     /* the station's MAC address (6 bytes): associated and through WPA2 */
    WL_STA_LEFT = 7,       /* the station's MAC address (6), the reason (2, big endian) */
    WL_LEASE = 8,          /* DHCP: the station's MAC address (6), its IPv4 address (4) */
    WL_BEACONS = 9         /* nbt_carplay -> nbt_wifi: beacons off for N seconds (2, big endian; 0 = on again) */
};
enum { WL_DOWN_STOP = 0, WL_DOWN_UNPLUGGED = 1, WL_DOWN_ERROR = 2 };

struct wl_up {
    unsigned channel;           /* 36, 1..13 */
    unsigned char bssid[6];     /* also our Ethernet address on the link */
    unsigned security;          /* as iAP2's 5703: 2 = WPA2 */
    char ssid[33];
    char passphrase[64];
    unsigned char ip[4];        /* our IPv4 address (192.168.105.1) */
    unsigned char netmask[4];
};

/* one record into out (size bytes): its length, 0 if it does not fit */
unsigned wl_put(unsigned char* out, unsigned size, unsigned type, const void* payload, unsigned n);
unsigned wl_up_put(unsigned char* out, unsigned size, const struct wl_up* up);
int wl_up_get(const unsigned char* p, unsigned n, struct wl_up* up);   /* 0, -1 */

/* records from a byte stream, in any pieces */
struct wl_reader {
    unsigned char b[3 + WL_MAX];
    unsigned n;
    unsigned taken;   /* the record wl_next handed out last: dropped at the next wl_feed / wl_next */
};
/* bytes in; then wl_next until it returns 0: 1 = a record (*type, *p, *n valid until the next wl_feed), -1 = a
 * broken stream (too long a record) */
void wl_init(struct wl_reader* r);
unsigned wl_feed(struct wl_reader* r, const unsigned char* data, unsigned n);   /* bytes taken (the rest: again
                                                                                  after wl_next) */
int wl_next(struct wl_reader* r, unsigned* type, const unsigned char** p, unsigned* n);

#endif

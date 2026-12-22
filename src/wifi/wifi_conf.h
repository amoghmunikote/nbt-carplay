/* wifi.conf: the access point nbt_wifi makes on the USB Wi-Fi stick, also read by nbt_carplay (docs/WIRELESS-LOCAL-
 * WIFI.md). Lines "key=value", '#' comments, blank lines; keys: ssid (1..32 bytes; empty: "BMW " and
 * the last 5 characters of the VIN, vin7.h), passphrase (8..63 printable ASCII
 * characters; empty: nbt_wifi makes a random one and keeps it in WIFI_PSK_FILE), country (2 letters), channel (auto, 36
 * or 1..13; auto = 6: the RTL8188EU is 2.4 GHz only, 36 is taken as auto).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_CONF_H
#define NBT_WIFI_CONF_H

#define WIFI_CONF_FILE "/var/opt/hmi/data/rw/NbtAppleCarplayRT/wifi.conf"
#define WIFI_PSK_FILE "/var/opt/hmi/data/rw/NbtAppleCarplayRT/wifi.psk"   /* the made passphrase */
#define WIFI_DEFAULT_CHANNEL 6

struct wifi_conf {
    char ssid[33];   /* "": automatic (wifi_ssid_auto) */
    char passphrase[64];
    char country[3];
    unsigned channel;
};

void wifi_conf_defaults(struct wifi_conf* c);
/* the text of a wifi.conf over the defaults: 0, or -1 with the first problem in err ("line 3: passphrase: ...") */
int wifi_conf_parse(const char* text, struct wifi_conf* c, char* err, unsigned err_size);
/* wifi.conf (missing: the defaults), then WIFI_PSK_FILE if the passphrase is empty (still empty: "") */
int wifi_conf_load(const char* path, const char* psk_path, struct wifi_conf* c, char* err, unsigned err_size);
void wifi_ssid_auto(struct wifi_conf* c, const char* vin7);   /* an empty ssid: "BMW " and the last 5 of vin7, as the car's
                                                                  Bluetooth name; "BMW NBT" without it */
int wifi_passphrase_ok(const char* p);   /* 8..63 printable ASCII characters */
int wifi_disabled(void);                 /* NBT_WIFI=0 (wifi.off until 2026-12-21: native_service starts nbt_wifi only
                                            while a phone is ticked for wireless, Settings > Connections > Wireless) */

#endif

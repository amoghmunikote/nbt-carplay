/* nbt_wifi: the RTL8188EU (TP-Link TL-WN725N v2 / v3) as an access point. The only interface between nbt_wifi's own
 * code and the FreeBSD chip code, which has its own net80211 stand-ins (compat/bsd.h).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef NBT_RTWN_R88EU_H
#define NBT_RTWN_R88EU_H
#include <stdint.h>

struct wusb;
struct r88eu;

#define R88EU_TXDESC 32

/* power on, efuse (MAC address); NULL = failed (logged) */
struct r88eu* r88eu_open(struct wusb* usb, const uint8_t* fw, unsigned fw_size, uint8_t mac[6]);
/* firmware, MAC / baseband / RF, the channel (1..13): 0 = ok */
int r88eu_start(struct r88eu* d, unsigned channel);
unsigned r88eu_fw_version(const struct r88eu* d);
int r88eu_run_ap(struct r88eu* d, const uint8_t bssid[6], uint16_t interval);
int r88eu_beacon(struct r88eu* d, const uint8_t* frame, int len);
void r88eu_beacon_enable(struct r88eu* d, int on);
/* one frame (at most 2400 bytes); ridx is FreeBSD's rate index */
int r88eu_tx(struct r88eu* d, const uint8_t* frame, unsigned len, int mgmt, int mcast, unsigned ridx, int short_gi);
/* one frame of a bulk-in transfer (FCS removed) or 0; *used = bytes to the next one */
const uint8_t* r88eu_rx_next(struct r88eu* d, const uint8_t* buf, int len, int* used, int* flen, int* rssi);
void r88eu_media_status(struct r88eu* d, int macid, int connected);
int r88eu_gone(const struct r88eu* d);
void r88eu_close(struct r88eu* d);   /* powers the chip off */

#endif

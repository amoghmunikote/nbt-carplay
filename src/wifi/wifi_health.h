/* nbt_wifi: pure recovery decisions for beacon queue / USB wedge handling (tested by test_wifi_host.c).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_HEALTH_H
#define NBT_WIFI_HEALTH_H

#define WIFI_BEACON_FAIL_MAX 5u   /* consecutive failed push_beacon() calls (25 chip retries) -> reset */

struct wifi_health {
    unsigned beacon_fails;
    int beacon_wedged;
    int usb_wedged;
    int unplugged;
};

/* Record one push_beacon() outcome (ok != 0 on success). Returns 1 once WIFI_BEACON_FAIL_MAX failures happen in a row. */
static inline int wifi_health_beacon(struct wifi_health* h, int ok)
{
    if (ok) {
        h->beacon_fails = 0;
        return 0;
    }
    ++h->beacon_fails;
    if (h->beacon_fails >= WIFI_BEACON_FAIL_MAX) {
        h->beacon_wedged = 1;
        return 1;
    }
    return 0;
}

/* After one stick run ends: exit the nbt_wifi process so QNX io-usb releases every handle/URB and native_service
 * spawns a fresh process whenever the stick was unplugged, a bulk-out abort wedged, the beacon queue wedged, or
 * wusb_close() left transfers with the stack. */
static inline int wifi_health_need_exit(const struct wifi_health* h, int close_left)
{
    return h->unplugged || h->usb_wedged || h->beacon_wedged || close_left > 0;
}

#endif

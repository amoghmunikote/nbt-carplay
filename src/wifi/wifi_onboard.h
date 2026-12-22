/* The NBT's own Wi-Fi module as the access point for wireless CarPlay (from upstream nbt-aacp's next, a2c385d): BMW's uaputl sets the module's access point up (WPA2 and the 802.11 side are the module's),
 * Ethernet frames go in and out of its interface uap0 through the network stack's packet filter device (/dev/bpf), so the
 * rest is ours: DHCP, nbt_carplay's own TCP/IP stack, 192.168.105.1.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_ONBOARD_H
#define NBT_WIFI_ONBOARD_H

#include <string.h>
#include "wifi_conf.h"

#define ONBOARD_IF "uap0"
#define ONBOARD_ADDRESS "172.16.222.1"   /* the car's own stack on uap0; the phones are on nbt_carplay's 192.168.105.x */
#define ONBOARD_CHANNEL 6                /* told to the iPhone when uaputl does not say which channel is used */

int onboard_present(void);   /* 1: uap0 has an address and the module answers (uaputl sys_cfg_channel names a channel) */
/* the access point up (0, or -1 with a line in the log): its MAC address and channel */
int onboard_start(const struct wifi_conf* conf, unsigned char mac[6], unsigned* channel);
void onboard_stop(void);
/* frames from the phones, waiting at most about 500 ms: how many, -1 = the interface is gone */
int onboard_read(void (*frame)(const unsigned char* f, unsigned n));
int onboard_write(const unsigned char* f, unsigned n);   /* 0, -1 */
unsigned long long onboard_dropped(void);   /* frames that found BPF's buffer full, since the start */
void onboard_stations(void);   /* uaputl's list of stations into the log */

/* ---- parts of it without the module ---- */

/* the channel in what "uaputl sys_cfg_channel" prints: the first number after "channel" on the same line, 1..196; 0: none */
static inline unsigned onboard_channel(const char* t)
{
    while ((t = strpbrk(t, "cC")) != 0) {
        unsigned n = 0;
        if (strncmp(t + 1, "hannel", 6)) {
            ++t;
            continue;
        }
        t += 7;
        while (*t && *t != '\n' && (*t < '0' || *t > '9') && *t != 'c' && *t != 'C')
            ++t;
        while (*t >= '0' && *t <= '9' && n < 1000)
            n = n * 10 + (unsigned)(*t++ - '0');
        if (n >= 1 && n <= 196)
            return n;
    }
    return 0;
}

/* one packet of a BPF read: caplen, hdrlen of the record at b (n bytes left). *f, *fn the frame; returns the bytes to go on
 * by (to the next record, 4-byte steps), 0 = broken or the end */
static inline unsigned onboard_record(const unsigned char* b, unsigned n, unsigned caplen, unsigned hdrlen,
                                      const unsigned char** f, unsigned* fn)
{
    unsigned step;
    if (hdrlen < 18 || hdrlen > n || caplen > n - hdrlen)
        return 0;
    *f = b + hdrlen;
    *fn = caplen;
    step = (hdrlen + caplen + 3u) & ~3u;
    return step > n ? n : step;
}

#endif

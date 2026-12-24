/* nbt_btlink: the phones' Bluetooth side of wireless CarPlay and Android Auto, for as long as a phone is ticked for
 * wireless (native_service starts it with nbt_wifi and nbt_iapgate). Which phone comes decides which of the two runs;
 * neither needs a coding of the head unit. The work is in aa_bt.c (its header has the whole picture); here: the access
 * point's data for the phone (WIFI_AP_FILE, nbt_wifi) and the clock.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../wifi/wifi_link.h"
#include "aa_bt.h"

#define AA_PORT 5277   /* aa_wifi.c listens there */

static volatile sig_atomic_t g_stop;

static void stopped(int s)
{
    (void)s;
    g_stop = 1;
}

/* WIFI_AP_FILE: 1 = the access point is up */
static int access_point(struct wl_up* up)
{
    static const unsigned char ip[4] = {192, 168, 105, 1}, mask[4] = {255, 255, 255, 0};   /* nbt_wifi's */
    char line[128];
    unsigned m[6], i;
    int bssid = 0;
    FILE* f = fopen(WIFI_AP_FILE, "r");
    memset(up, 0, sizeof(*up));
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "ssid ", 5))
            snprintf(up->ssid, sizeof(up->ssid), "%s", line + 5);
        else if (!strncmp(line, "passphrase ", 11))
            snprintf(up->passphrase, sizeof(up->passphrase), "%s", line + 11);
        else if (!strncmp(line, "channel ", 8))
            up->channel = (unsigned)atoi(line + 8);
        else if (sscanf(line, "bssid %x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
            for (i = 0; i < 6; ++i)
                up->bssid[i] = (unsigned char)m[i];
            bssid = 1;
        }
    }
    fclose(f);
    up->security = 2;
    memcpy(up->ip, ip, 4);
    memcpy(up->netmask, mask, 4);
    return up->ssid[0] && up->passphrase[0] && bssid;
}

int main(void)
{
    static struct wl_up last, now;
    int was = 0;
    unsigned n;
    setvbuf(stdout, 0, _IOLBF, 0);
    signal(SIGTERM, stopped);
    signal(SIGINT, stopped);
    signal(SIGPIPE, SIG_IGN);
    if (aa_bt_start(AA_PORT)) {
        bt_say("BTLINK_THREAD_FAILED");
        return 1;
    }
    for (n = 0; !g_stop; ++n) {
        if (n % 5 == 0) {
            const int is = access_point(&now);
            if (is != was || (is && memcmp(&now, &last, sizeof(now)))) {
                aa_bt_update(is ? &now : 0);
                bt_say(is ? "BTLINK_ACCESS_POINT up" : "BTLINK_ACCESS_POINT gone");
                last = now;
                was = is;
            }
        }
        aa_bt_tick();
        usleep(100000);
    }
    aa_bt_stop();
    return 0;
}

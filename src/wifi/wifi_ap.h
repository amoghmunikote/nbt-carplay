/* nbt_wifi: the access point - one station (the iPhone), WPA2-PSK with CCMP, 802.11a/g + HT 20 MHz, WMM, no
 * aggregation (block ack requests are declined), legacy power save (TIM, PS-Poll). No I/O of its own: frames go out
 * and events up through struct ap_io (nbt_wifi.c on the stick, test_wifi_host.c with synthetic frames).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_AP_H
#define NBT_WIFI_AP_H

struct ap_cfg {
    char ssid[33];
    char passphrase[64];
    char country[3];
    unsigned channel;           /* 36 (5 GHz) or 1..13 */
    unsigned char bssid[6];
    unsigned beacon_tu;         /* the beacon interval (100) */
    int ht_40;                  /* 40 MHz HT40+ (ch 36+40) on 2x2 RTL8812BU */
    int ht_2ss;                 /* 2 spatial streams (MCS 0..15) on 2x2 RTL8812BU */
};

enum { AP_JOINED = 1,     /* associated (WPA2 starts) */
       AP_CONNECTED,      /* the 4-way handshake is done: data flows */
       AP_LEFT,           /* disassociated / deauthenticated / timed out: reason in the event */
       AP_BEACON_CHANGED  /* the beacon changed (TIM): push ap_beacon() into the chip again */
};

/* the frame's rate for the chip (RTWN_RIDX_*: 4 = OFDM 6 Mbit/s, 11 = OFDM 54, 12 + n = HT MCS n) */
#define AP_RATE_OFDM6 4
#define AP_RATE_OFDM54 11
#define AP_RATE_MCS(n) (12 + (n))

struct ap_io {
    void* ctx;
    /* an 802.11 frame out (header first, no FCS): mgmt 1 = a management frame, mcast 1 = no ACK; rate; sgi = short
     * guard interval; 0, -1 */
    int (*send)(void* ctx, const unsigned char* frame, unsigned n, int mgmt, int mcast, unsigned rate, int sgi);
    void (*to_stack)(void* ctx, const unsigned char* eth, unsigned n);   /* an Ethernet frame from the station */
    void (*event)(void* ctx, int ev, const unsigned char mac[6], unsigned arg);   /* AP_*; arg: AID / reason */
    void (*log)(void* ctx, const char* text);
    void (*random)(void* ctx, unsigned char* out, unsigned n);
    long long (*now_ms)(void* ctx);
};

#define AP_PSQ 64   /* frames kept for a dozing station */

struct ap_sta {
    int state;                       /* 0 none, 1 authenticated, 2 associated (handshake), 3 connected */
    unsigned char mac[6];
    unsigned aid;
    int qos, ht, sgi20, ht40, sgi40, ht2ss;  /* WMM, HT capabilities, 40 MHz, 2x2 MIMO */
    unsigned char rsn_ie[64];        /* the station's RSN element (association request), for message 2 */
    unsigned rsn_ie_n;
    unsigned char anonce[32], snonce[32];
    unsigned char ptk[48];
    unsigned long long replay;       /* our EAPOL-Key replay counter */
    int msg;                         /* 1: M1 sent (waiting for M2), 3: M3 sent (waiting for M4) */
    int tries;
    long long sent_ms, last_rx_ms, assoc_ms;
    unsigned long long tx_pn;
    unsigned long long rx_pn[17];    /* the last PN received per TID (0..15) and for frames without QoS (16) */
    unsigned rx_pn_valid;            /* a bit per rx_pn entry */
    unsigned seq;                    /* our QoS data sequence number (TID 0) */
    int dozing;
    struct {
        unsigned char f[1600];
        unsigned n;
    } psq[AP_PSQ];
    unsigned ps_head, ps_count;
    unsigned long long rx_frames, tx_frames, rx_bad_mic, rx_replays, ps_dropped;
    unsigned long long rx_pn_max, rx_missed;   /* the highest PN taken; PNs below it not taken (lost on the way) */
};

struct ap {
    struct ap_cfg cfg;
    struct ap_io io;
    unsigned char pmk[32];
    unsigned char gtk[16];
    unsigned long long gtk_pn;
    unsigned char rsn_ie[22];        /* ours */
    int five_ghz;
    struct ap_sta sta;               /* one station */
    int tim_bit;                     /* the TIM in the beacon has the station's AID set */
    unsigned long long rx_mgmt, rx_data, rx_other;
};

int ap_init(struct ap* ap, const struct ap_cfg* cfg, const struct ap_io* io);   /* 0, -1 (PMK) */
unsigned ap_beacon(struct ap* ap, unsigned char* out, unsigned size);            /* the beacon frame: its length */
void ap_rx(struct ap* ap, const unsigned char* frame, unsigned n);                /* an 802.11 frame from the air */
void ap_from_stack(struct ap* ap, const unsigned char* eth, unsigned n);          /* an Ethernet frame to send */
void ap_tick(struct ap* ap);   /* every 100 ms or so: EAPOL retries, the station's silence */
void ap_deauth(struct ap* ap, unsigned reason);   /* the station (if any) */
#define AP_SILENCE_MS 60000   /* a station silent that long is taken as gone */

#endif

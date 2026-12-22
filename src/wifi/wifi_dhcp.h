/* nbt_wifi: a small DHCP server (RFC 2131) on the access point's side: Ethernet frames in, Ethernet frames out.
 * The car is 192.168.105.1/24, the stations get 192.168.105.10..99; no router and no DNS server are given (the iPhone
 * keeps its mobile data for the internet).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_DHCP_H
#define NBT_WIFI_DHCP_H

#define DHCP_LEASES 8

struct dhcp_server {
    unsigned char mac[6];        /* ours (the Ethernet source of the answers) */
    unsigned char ip[4], mask[4];
    unsigned first, last;        /* the pool: the last byte of the address */
    unsigned lease_s;
    struct {
        unsigned char mac[6];
        unsigned char host;      /* the last byte; 0 = unused */
        long long until_ms;
    } leases[DHCP_LEASES];
};

void dhcp_init(struct dhcp_server* d, const unsigned char mac[6], const unsigned char ip[4],
               const unsigned char mask[4], unsigned first, unsigned last, unsigned lease_s);
/* an Ethernet frame from a station: 0 = not for the DHCP server (pass it on); 1 = taken, an answer (Ethernet frame) of
 * *out_n bytes in out (0: none), what happened in log (text, maybe empty), the address given in leased[4] (all 0:
 * none) */
int dhcp_input(struct dhcp_server* d, const unsigned char* frame, unsigned n, long long now_ms, unsigned char* out,
               unsigned out_size, unsigned* out_n, char* log, unsigned log_size, unsigned char leased[4]);

/* the IPv4 header checksum (also used by the tests) */
unsigned ip_checksum(const unsigned char* p, unsigned n);

#endif

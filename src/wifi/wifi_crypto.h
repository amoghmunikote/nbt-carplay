/* nbt_wifi: WPA2-PSK and CCMP (IEEE 802.11-2016 12.7 and 12.5.3), with Mbed TLS (SHA-1, HMAC, PBKDF2, AES, CCM,
 * the AES key wrap).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_WIFI_CRYPTO_H
#define NBT_WIFI_CRYPTO_H

/* PMK = PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 32): 0, -1 */
int wpa_pmk(const char* passphrase, const unsigned char* ssid, unsigned ssid_len, unsigned char pmk[32]);

/* PRF-n (12.7.1.2): HMAC-SHA1(key, label || 0 || data || i), i = 0, 1, ..., out_len bytes */
void wpa_prf(const unsigned char* key, unsigned key_len, const char* label, const unsigned char* data,
             unsigned data_len, unsigned char* out, unsigned out_len);

/* PTK = PRF-384(PMK, "Pairwise key expansion", min(AA,SPA) || max(AA,SPA) || min(ANonce,SNonce) ||
 * max(ANonce,SNonce)): KCK (16), KEK (16), TK (16) */
#define PTK_KCK 0
#define PTK_KEK 16
#define PTK_TK 32
void wpa_ptk(const unsigned char pmk[32], const unsigned char aa[6], const unsigned char spa[6],
             const unsigned char anonce[32], const unsigned char snonce[32], unsigned char ptk[48]);

/* the EAPOL-Key MIC of key descriptor version 2: HMAC-SHA1-128 over the whole EAPOL frame (MIC field zero) */
void wpa_mic(const unsigned char kck[16], const unsigned char* eapol, unsigned n, unsigned char mic[16]);

/* AES key wrap (RFC 3394) with the KEK: n (a multiple of 8, >= 16) bytes into n + 8; unwrap: n + 8 into n. 0, -1 */
int wpa_wrap(const unsigned char kek[16], const unsigned char* plain, unsigned n, unsigned char* out);
int wpa_unwrap(const unsigned char kek[16], const unsigned char* in, unsigned n_in, unsigned char* out);

/* CCMP. encrypt: an MPDU of n bytes with an 802.11 header of hl bytes -> out: the header (Protected set), the CCMP
 * header (PN, key id), the data encrypted, the 8-byte MIC; returns its length (n + 16), -1. decrypt: the reverse,
 * out = header (Protected cleared) + data; returns its length, -1 (too short, not ExtIV, MIC wrong); *pn: its PN */
int ccmp_encrypt(const unsigned char tk[16], const unsigned char* mpdu, unsigned hl, unsigned n, unsigned long long pn,
                 unsigned keyid, unsigned char* out);
int ccmp_decrypt(const unsigned char tk[16], const unsigned char* mpdu, unsigned hl, unsigned n, unsigned char* out,
                 unsigned long long* pn);

/* the 802.11 header's length (24, 30 with a fourth address, + 2 with QoS control, + 4 with HT control): 0 if not
 * a data or management frame or too short */
unsigned ieee80211_hdrlen(const unsigned char* f, unsigned n);

#endif

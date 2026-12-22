/* nbt_wifi: WPA2-PSK and CCMP (IEEE 802.11-2016 12.7 and 12.5.3), with Mbed TLS.
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 * Host test: src/wifi/test_wifi_host.c (the IEEE 802.11i passphrase and PRF vectors, RFC 3394 key wrap, the IEEE
 * 802.11 CCMP vector).
 */
#include <string.h>
#include "mbedtls/ccm.h"
#include "mbedtls/md.h"
#include "mbedtls/nist_kw.h"
#include "mbedtls/pkcs5.h"
#include "wifi_crypto.h"

int wpa_pmk(const char* passphrase, const unsigned char* ssid, unsigned ssid_len, unsigned char pmk[32])
{
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA1, (const unsigned char*)passphrase, strlen(passphrase), ssid,
                                         ssid_len, 4096, 32, pmk)
               ? -1
               : 0;
}

void wpa_prf(const unsigned char* key, unsigned key_len, const char* label, const unsigned char* data,
             unsigned data_len, unsigned char* out, unsigned out_len)
{
    const mbedtls_md_info_t* sha1 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    unsigned char hash[20], i = 0, zero = 0;
    unsigned at = 0;
    while (at < out_len) {
        mbedtls_md_context_t m;
        unsigned k;
        mbedtls_md_init(&m);
        mbedtls_md_setup(&m, sha1, 1);
        mbedtls_md_hmac_starts(&m, key, key_len);
        mbedtls_md_hmac_update(&m, (const unsigned char*)label, strlen(label));
        mbedtls_md_hmac_update(&m, &zero, 1);
        mbedtls_md_hmac_update(&m, data, data_len);
        mbedtls_md_hmac_update(&m, &i, 1);
        mbedtls_md_hmac_finish(&m, hash);
        mbedtls_md_free(&m);
        k = out_len - at < 20 ? out_len - at : 20;
        memcpy(out + at, hash, k);
        at += k;
        ++i;
    }
}

void wpa_ptk(const unsigned char pmk[32], const unsigned char aa[6], const unsigned char spa[6],
             const unsigned char anonce[32], const unsigned char snonce[32], unsigned char ptk[48])
{
    unsigned char d[76];
    const int a_first = memcmp(aa, spa, 6) < 0, n_first = memcmp(anonce, snonce, 32) < 0;
    memcpy(d, a_first ? aa : spa, 6);
    memcpy(d + 6, a_first ? spa : aa, 6);
    memcpy(d + 12, n_first ? anonce : snonce, 32);
    memcpy(d + 44, n_first ? snonce : anonce, 32);
    wpa_prf(pmk, 32, "Pairwise key expansion", d, sizeof(d), ptk, 48);
}

void wpa_mic(const unsigned char kck[16], const unsigned char* eapol, unsigned n, unsigned char mic[16])
{
    unsigned char hash[20];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), kck, 16, eapol, n, hash);
    memcpy(mic, hash, 16);
}

int wpa_wrap(const unsigned char kek[16], const unsigned char* plain, unsigned n, unsigned char* out)
{
    mbedtls_nist_kw_context kw;
    size_t len = 0;
    int r;
    if (n < 16 || n % 8)
        return -1;
    mbedtls_nist_kw_init(&kw);
    r = mbedtls_nist_kw_setkey(&kw, MBEDTLS_CIPHER_ID_AES, kek, 128, 1);
    if (!r)
        r = mbedtls_nist_kw_wrap(&kw, MBEDTLS_KW_MODE_KW, plain, n, out, &len, n + 8);
    mbedtls_nist_kw_free(&kw);
    return r || len != n + 8 ? -1 : 0;
}

int wpa_unwrap(const unsigned char kek[16], const unsigned char* in, unsigned n_in, unsigned char* out)
{
    mbedtls_nist_kw_context kw;
    size_t len = 0;
    int r;
    if (n_in < 24 || n_in % 8)
        return -1;
    mbedtls_nist_kw_init(&kw);
    r = mbedtls_nist_kw_setkey(&kw, MBEDTLS_CIPHER_ID_AES, kek, 128, 0);
    if (!r)
        r = mbedtls_nist_kw_unwrap(&kw, MBEDTLS_KW_MODE_KW, in, n_in, out, &len, n_in - 8);
    mbedtls_nist_kw_free(&kw);
    return r || len != n_in - 8 ? -1 : 0;
}

unsigned ieee80211_hdrlen(const unsigned char* f, unsigned n)
{
    unsigned type, hl;
    if (n < 24)
        return 0;
    type = (f[0] >> 2) & 3;
    if (type == 0)   /* management */
        return 24;
    if (type != 2)
        return 0;
    hl = (f[1] & 3) == 3 ? 30 : 24;   /* ToDS and FromDS: a fourth address */
    if (f[0] & 0x80) {                /* QoS data */
        hl += 2;
        if (f[1] & 0x80)              /* Order: HT control */
            hl += 4;
    }
    return hl <= n ? hl : 0;
}

/* the CCM nonce and the AAD of an MPDU (12.5.3.3.3 / 12.5.3.3.4); returns the AAD's length */
static unsigned ccm_parts(const unsigned char* h, unsigned hl, unsigned long long pn, unsigned char nonce[13],
                          unsigned char aad[32])
{
    const int data = ((h[0] >> 2) & 3) == 2, qos = data && (h[0] & 0x80);
    unsigned at = 0, i;
    /* FC: in data frames the subtype bits 4..6 masked; Retry, PwrMgt, MoreData masked; Protected set; Order masked
     * when a QoS control field is present */
    aad[at++] = data ? (unsigned char)(h[0] & 0x8f) : h[0];
    aad[at++] = (unsigned char)((h[1] & ~(0x08 | 0x10 | 0x20 | (qos ? 0x80 : 0))) | 0x40);
    memcpy(aad + at, h + 4, 18);   /* A1, A2, A3 */
    at += 18;
    aad[at++] = h[22] & 0x0f;      /* sequence control: the fragment number only */
    aad[at++] = 0;
    if ((h[1] & 3) == 3) {
        memcpy(aad + at, h + 24, 6);
        at += 6;
    }
    if (qos) {
        const unsigned qc = (h[1] & 3) == 3 ? 30 : 24;
        aad[at++] = h[qc] & 0x0f;  /* the TID */
        aad[at++] = 0;
    }
    nonce[0] = qos ? (unsigned char)(h[(h[1] & 3) == 3 ? 30 : 24] & 0x0f) : 0;   /* priority; management: 0 */
    memcpy(nonce + 1, h + 10, 6);                                               /* A2 */
    for (i = 0; i < 6; ++i)
        nonce[7 + i] = (unsigned char)(pn >> (8 * (5 - i)));                     /* PN5 .. PN0 */
    (void)hl;
    return at;
}

static mbedtls_ccm_context* ccm_for_key(const unsigned char tk[16])
{
    static mbedtls_ccm_context ctx;
    static unsigned char last_tk[16];
    static int ready;
    if (ready && !memcmp(last_tk, tk, 16))
        return &ctx;
    if (ready)
        mbedtls_ccm_free(&ctx);
    mbedtls_ccm_init(&ctx);
    if (mbedtls_ccm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, tk, 128)) {
        mbedtls_ccm_free(&ctx);
        ready = 0;
        return 0;
    }
    memcpy(last_tk, tk, 16);
    ready = 1;
    return &ctx;
}

int ccmp_encrypt(const unsigned char tk[16], const unsigned char* mpdu, unsigned hl, unsigned n, unsigned long long pn,
                 unsigned keyid, unsigned char* out)
{
    mbedtls_ccm_context* ccm;
    unsigned char nonce[13], aad[32];
    unsigned alen;
    int r;
    if (hl < 24 || n < hl)
        return -1;
    memcpy(out, mpdu, hl);
    out[1] |= 0x40;   /* Protected */
    out[hl + 0] = (unsigned char)pn;
    out[hl + 1] = (unsigned char)(pn >> 8);
    out[hl + 2] = 0;
    out[hl + 3] = (unsigned char)(0x20 | (keyid << 6));   /* ExtIV, key id */
    out[hl + 4] = (unsigned char)(pn >> 16);
    out[hl + 5] = (unsigned char)(pn >> 24);
    out[hl + 6] = (unsigned char)(pn >> 32);
    out[hl + 7] = (unsigned char)(pn >> 40);
    alen = ccm_parts(out, hl, pn, nonce, aad);
    ccm = ccm_for_key(tk);
    if (!ccm)
        return -1;
    r = mbedtls_ccm_encrypt_and_tag(ccm, n - hl, nonce, 13, aad, alen, mpdu + hl, out + hl + 8, out + n + 8, 8);
    return r ? -1 : (int)(n + 16);
}

int ccmp_decrypt(const unsigned char tk[16], const unsigned char* mpdu, unsigned hl, unsigned n, unsigned char* out,
                 unsigned long long* pn)
{
    mbedtls_ccm_context* ccm;
    unsigned char nonce[13], aad[32];
    const unsigned char* c = mpdu + hl;
    unsigned long long p;
    unsigned alen;
    int r;
    if (hl < 24 || n < hl + 16 || !(c[3] & 0x20))
        return -1;
    p = (unsigned long long)c[0] | (unsigned long long)c[1] << 8 | (unsigned long long)c[4] << 16 |
        (unsigned long long)c[5] << 24 | (unsigned long long)c[6] << 32 | (unsigned long long)c[7] << 40;
    alen = ccm_parts(mpdu, hl, p, nonce, aad);
    ccm = ccm_for_key(tk);
    if (!ccm)
        return -1;
    r = mbedtls_ccm_auth_decrypt(ccm, n - hl - 16, nonce, 13, aad, alen, c + 8, out + hl, mpdu + n - 8, 8);
    if (r)
        return -1;
    memcpy(out, mpdu, hl);
    out[1] &= (unsigned char)~0x40;
    if (pn)
        *pn = p;
    return (int)(n - 16);
}

/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: pairing and authentication
#include "airplay_internal.h"

/* ---- pairing ---- */

static void tlv_error(struct response* a, unsigned state)
{
    unsigned at = 0;
    a->body = (unsigned char*)malloc(6);
    if (!a->body) {
        a->status = 500;
        return;
    }
    tlv_byte(a->body, &at, T_STATE, state);
    tlv_byte(a->body, &at, T_ERROR, 2);
    a->body_n = at;
    a->type = "application/pairing+tlv8";
}

void pair_setup(struct session* s, const struct request* q, struct response* a)
{
    unsigned char st[1], A[400], proof[64], data[1024], plain[1024], sub[512], out[1100];
    int k;
    unsigned at = 0;
    if (tlv_get(q->body, q->body_n, T_STATE, st, 1) != 1) {
        tlv_error(a, 0);
        return;
    }
    a->type = "application/pairing+tlv8";
    if (st[0] == 1) {   /* M1 -> M2: salt and B */
        const long long t0 = ms_now();
        if (srp_start(&s->srp, "Pair-Setup", "3939")) {
            tlv_error(a, 2);
            return;
        }
        s->srp_ready = 1;
        say("airplay: pair-setup M1 -> M2 (SRP in %lld ms)", ms_now() - t0);
        cp_step(STEP_AIRPLAY_PAIR, "CarPlay: securing the connection");
        tlv_byte(out, &at, T_STATE, 2);
        {
            const unsigned char* bp = s->srp.B;
            unsigned bn = (unsigned)sizeof(s->srp.B);
            while (bn > 1 && !*bp) {
                ++bp;
                --bn;
            }
            tlv_put(out, &at, T_KEY, bp, bn);
        }
        tlv_put(out, &at, T_SALT, s->srp.salt, sizeof(s->srp.salt));
    } else if (st[0] == 3) {   /* M3 -> M4: the proofs */
        unsigned char M2[64];
        const int an = tlv_get(q->body, q->body_n, T_KEY, A, sizeof(A));
        const int pn = tlv_get(q->body, q->body_n, T_PROOF, proof, sizeof(proof));
        if (!s->srp_ready || an <= 0 || pn != 64 ||
            srp_verify(&s->srp, A, (unsigned)an, proof, (unsigned)pn, s->K, M2)) {
            say("airplay: pair-setup M3: wrong proof (A %d bytes)", an);
            tlv_error(a, 4);
            return;
        }
        s->have_K = 1;
        say("airplay: pair-setup M3 -> M4");
        tlv_byte(out, &at, T_STATE, 4);
        tlv_put(out, &at, T_PROOF, M2, 64);
    } else if (st[0] == 5) {   /* M5 -> M6: Ed25519 identities */
        unsigned char key[32], nonce[12], sign_key[32], ltpk[32], sig[64], msg[200];
        char id[64];
        int idn;
        unsigned m, sn = 0;
        k = tlv_get(q->body, q->body_n, T_DATA, data, sizeof(data));
        if (!s->have_K || k < 16) {
            tlv_error(a, 6);
            return;
        }
        hkdf512(s->K, 64, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info", key, 32);
        nonce_label(nonce, "PS-Msg05");
        if (aead_open(key, nonce, 0, 0, data, (unsigned)k, plain)) {
            say("airplay: pair-setup M5 not authentic");
            tlv_error(a, 6);
            return;
        }
        m = (unsigned)k - 16;
        idn = tlv_get(plain, m, T_ID, (unsigned char*)id, sizeof(id) - 1);
        if (idn <= 0 || tlv_get(plain, m, T_KEY, ltpk, 32) != 32 || tlv_get(plain, m, T_SIG, sig, 64) != 64) {
            tlv_error(a, 6);
            return;
        }
        id[idn] = 0;
        hkdf512(s->K, 64, "Pair-Setup-Controller-Sign-Salt", "Pair-Setup-Controller-Sign-Info", sign_key, 32);
        memcpy(msg, sign_key, 32);
        memcpy(msg + 32, id, (unsigned)idn);
        memcpy(msg + 32 + idn, ltpk, 32);
        if (ed25519_verify(sig, ltpk, msg, 64 + (unsigned)idn)) {
            say("airplay: pair-setup M5: the iPhone's signature is wrong");
            tlv_error(a, 6);
            return;
        }
        pairing_save(id, ltpk);
        say("airplay: pair-setup M5: iPhone %s paired", id);
        hkdf512(s->K, 64, "Pair-Setup-Accessory-Sign-Salt", "Pair-Setup-Accessory-Sign-Info", sign_key, 32);
        memcpy(msg, sign_key, 32);
        memcpy(msg + 32, g_pairing_id, strlen(g_pairing_id));
        memcpy(msg + 32 + strlen(g_pairing_id), g_public, 32);
        ed25519_sign(sig, g_secret, msg, 64 + (unsigned)strlen(g_pairing_id));
        tlv_put(sub, &sn, T_ID, (const unsigned char*)g_pairing_id, (unsigned)strlen(g_pairing_id));
        tlv_put(sub, &sn, T_KEY, g_public, 32);
        tlv_put(sub, &sn, T_SIG, sig, 64);
        nonce_label(nonce, "PS-Msg06");
        aead_seal(key, nonce, 0, 0, sub, sn, data);
        tlv_byte(out, &at, T_STATE, 6);
        tlv_put(out, &at, T_DATA, data, sn + 16);
    } else {
        tlv_error(a, st[0] + 1u);
        return;
    }
    a->body = (unsigned char*)malloc(at);
    if (!a->body) {
        a->status = 500;
        return;
    }
    memcpy(a->body, out, at);
    a->body_n = at;
}

void pair_verify(struct session* s, const struct request* q, struct response* a)
{
    unsigned char st[1], out[600], sub[200], data[300], nonce[12], sig[64], msg[200];
    unsigned at = 0, sn = 0;
    if (tlv_get(q->body, q->body_n, T_STATE, st, 1) != 1) {
        tlv_error(a, 0);
        return;
    }
    a->type = "application/pairing+tlv8";
    if (st[0] == 1) {   /* M1 -> M2 */
        const unsigned idn = (unsigned)strlen(g_pairing_id);
        if (tlv_get(q->body, q->body_n, T_KEY, s->peer_eph, 32) != 32) {
            tlv_error(a, 2);
            return;
        }
        x25519_keys(s->eph_secret, s->eph_public);
        x25519_shared(s->shared, s->eph_secret, s->peer_eph);
        s->have_shared = 0;
        hkdf512(s->shared, 32, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info", s->verify_key, 32);
        memcpy(msg, s->eph_public, 32);
        memcpy(msg + 32, g_pairing_id, idn);
        memcpy(msg + 32 + idn, s->peer_eph, 32);
        ed25519_sign(sig, g_secret, msg, 64 + idn);
        tlv_put(sub, &sn, T_ID, (const unsigned char*)g_pairing_id, idn);
        tlv_put(sub, &sn, T_SIG, sig, 64);
        nonce_label(nonce, "PV-Msg02");
        aead_seal(s->verify_key, nonce, 0, 0, sub, sn, data);
        tlv_byte(out, &at, T_STATE, 2);
        tlv_put(out, &at, T_KEY, s->eph_public, 32);
        tlv_put(out, &at, T_DATA, data, sn + 16);
        say("airplay: pair-verify M1 -> M2");
        cp_step(STEP_AIRPLAY_PAIR, "CarPlay: securing the connection");
    } else if (st[0] == 3) {   /* M3 -> M4: the iPhone proves it is the paired one; control keys */
        char id[64];
        int idn;
        const unsigned char* ltpk;
        const int k = tlv_get(q->body, q->body_n, T_DATA, data, sizeof(data));
        nonce_label(nonce, "PV-Msg03");
        /* data (300) holds more than sub (200), and mbedtls_chachapoly_auth_decrypt writes all k - 16 bytes before it
         * checks the tag: a longer T_DATA ran past sub on the stack, before pairing is checked. A real M3 is about
         * 120 bytes (T_ID, T_SIG, the tag). */
        if (k < 16 || (unsigned)k - 16 > sizeof(sub) || aead_open(s->verify_key, nonce, 0, 0, data, (unsigned)k, sub)) {
            say("airplay: pair-verify M3 not authentic");
            tlv_error(a, 4);
            return;
        }
        idn = tlv_get(sub, (unsigned)k - 16, T_ID, (unsigned char*)id, sizeof(id) - 1);
        if (idn <= 0 || tlv_get(sub, (unsigned)k - 16, T_SIG, sig, 64) != 64) {
            tlv_error(a, 4);
            return;
        }
        id[idn] = 0;
        ltpk = pairing_key(id);
        if (!ltpk) {
            say("airplay: pair-verify: iPhone %s is not paired with us (it pairs again)", id);
            tlv_error(a, 4);
            return;
        }
        memcpy(msg, s->peer_eph, 32);
        memcpy(msg + 32, id, (unsigned)idn);
        memcpy(msg + 32 + idn, s->eph_public, 32);
        if (ed25519_verify(sig, ltpk, msg, 64 + (unsigned)idn)) {
            say("airplay: pair-verify: the iPhone's signature is wrong");
            tlv_error(a, 4);
            return;
        }
        hkdf512(s->shared, 32, "Control-Salt", "Control-Write-Encryption-Key", s->c.key_read, 32);
        hkdf512(s->shared, 32, "Control-Salt", "Control-Read-Encryption-Key", s->c.key_write, 32);
        s->c.n_read = s->c.n_write = 0;
        s->have_shared = 1;
        s->encrypt_next = 1;   /* after this answer */
        pthread_mutex_lock(&g_m);
        g_cur = s;             /* the current session from now on (see g_cur) */
        pthread_mutex_unlock(&g_m);
        tlv_byte(out, &at, T_STATE, 4);
        say("airplay: pair-verify done: iPhone %s, control connection encrypted from now on", id);
    } else {
        tlv_error(a, st[0] + 1u);
        return;
    }
    a->body = (unsigned char*)malloc(at);
    if (!a->body) {
        a->status = 500;
        return;
    }
    memcpy(a->body, out, at);
    a->body_n = at;
}

/* MFi authentication: {1, the iPhone's X25519 key} -> our key, the chip's certificate, its signature of
 * SHA-1(our key | the iPhone's key) encrypted with AES-128-CTR (key and IV from the X25519 secret) */
void auth_setup(const struct request* q, struct response* a)
{
    unsigned char secret[32], pub[32], shared[32], h[20], key[20], iv[20], digest[32], sig[128], enc[128];
    const unsigned char* cert;
    unsigned certn, sl, dn, i, nz = 0;
    if (q->body_n != 33 || q->body[0] != 1 || acp_cert(&cert, &certn)) {
        say("airplay: auth-setup: %u bytes, or no chip", q->body_n);
        a->status = 400;
        return;
    }
    x25519_keys(secret, pub);
    x25519_shared(shared, secret, q->body + 1);
    for (i = 0; i < 32; ++i)
        nz |= shared[i];
    if (!nz) {
        a->status = 400;
        return;
    }
    sha1_of(key, (const unsigned char*)"AES-KEY", 7, shared, 32);
    sha1_of(iv, (const unsigned char*)"AES-IV", 6, shared, 32);
    if (acp_major() >= 3) {   /* 3.0 chips sign SHA-256 */
        sha256_of(digest, pub, 32, q->body + 1, 32);
        dn = 32;
    } else {
        sha1_of(h, pub, 32, q->body + 1, 32);
        memcpy(digest, h, 20);
        dn = 20;
    }
    if (acp_sign(digest, dn, sig, &sl)) {
        a->status = 500;
        return;
    }
    aes128_ctr(key, iv, sig, sl, enc);
    a->body = (unsigned char*)malloc(32 + 4 + certn + 4 + sl);
    if (!a->body) {
        a->status = 500;
        return;
    }
    memcpy(a->body, pub, 32);
    put32(a->body + 32, certn);
    memcpy(a->body + 36, cert, certn);
    put32(a->body + 36 + certn, sl);
    memcpy(a->body + 40 + certn, enc, sl);
    a->body_n = 40 + certn + sl;
    a->type = "application/octet-stream";
    say("airplay: auth-setup: chip certificate and signature sent");
}

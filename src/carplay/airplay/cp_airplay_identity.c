/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu */
// AirPlay receiver: our identity and the iPhones paired with us
#include "airplay_internal.h"

/* ---- our identity (persistent: state file airplay-identity) and the iPhones paired with us (airplay-pairings) ---- */

unsigned char g_seed[32], g_secret[64], g_public[32];

char g_pairing_id[40], g_public_hex[65];

int airplay_identity(void)
{
    char b[256], hex[65];
    unsigned i;
    const int n = state_read("airplay-identity", b, sizeof(b) - 1);
    if (n > 0) {
        b[n] = 0;
        if (sscanf(b, "seed=%64s\nid=%39s", hex, g_pairing_id) == 2 && strlen(hex) == 64) {
            for (i = 0; i < 32; ++i) {
                unsigned v;
                sscanf(hex + 2 * i, "%2x", &v);
                g_seed[i] = (unsigned char)v;
            }
            goto keys;
        }
    }
    cp_random(g_seed, 32);
    {
        unsigned char r[16];
        cp_random(r, 16);
        r[6] = (unsigned char)((r[6] & 0x0f) | 0x40);
        r[8] = (unsigned char)((r[8] & 0x3f) | 0x80);
        sprintf(g_pairing_id, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", r[0], r[1],
                r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    }
    tohex(hex, g_seed, 32);
    snprintf(b, sizeof(b), "seed=%s\nid=%s\n", hex, g_pairing_id);
    state_write("airplay-identity", b, (unsigned)strlen(b));
    say("airplay: new identity %s", g_pairing_id);
keys:
    ed25519_keys(g_seed, g_secret, g_public);
    tohex(g_public_hex, g_public, 32);
    say("airplay: identity %s, key %.16s...", g_pairing_id, g_public_hex);
    return 0;
}

const char* airplay_pairing_id(void)
{
    return g_pairing_id;
}

unsigned long long airplay_features(void)
{
    return FEATURES;
}

const char* airplay_public_hex(void)
{
    return g_public_hex;
}

static struct {
    char id[64];
    unsigned char key[32];
} g_pairings[MAX_PAIRINGS];

static unsigned g_npairings;

static int g_pairings_loaded;

static void pairings_load(void)
{
    char b[4096], *line, *save = 0;
    const int n = state_read("airplay-pairings", b, sizeof(b) - 1);
    g_pairings_loaded = 1;
    if (n <= 0)
        return;
    b[n] = 0;
    for (line = strtok_r(b, "\n", &save); line && g_npairings < MAX_PAIRINGS; line = strtok_r(0, "\n", &save)) {
        char id[64], hex[65];
        unsigned i;
        if (sscanf(line, "%63s %64s", id, hex) != 2 || strlen(hex) != 64)
            continue;
        snprintf(g_pairings[g_npairings].id, sizeof(g_pairings[0].id), "%s", id);
        for (i = 0; i < 32; ++i) {
            unsigned v;
            sscanf(hex + 2 * i, "%2x", &v);
            g_pairings[g_npairings].key[i] = (unsigned char)v;
        }
        ++g_npairings;
    }
}

const unsigned char* pairing_key(const char* id)
{
    unsigned i;
    if (!g_pairings_loaded)
        pairings_load();
    for (i = 0; i < g_npairings; ++i)
        if (!strcmp(g_pairings[i].id, id))
            return g_pairings[i].key;
    return 0;
}

void pairing_save(const char* id, const unsigned char key[32])
{
    char b[4096], hex[65];
    unsigned i, at = 0, slot;
    if (!g_pairings_loaded)
        pairings_load();
    for (slot = 0; slot < g_npairings && strcmp(g_pairings[slot].id, id); ++slot) {
    }
    if (slot == g_npairings) {
        if (g_npairings == MAX_PAIRINGS) {   /* the oldest goes */
            memmove(g_pairings, g_pairings + 1, sizeof(g_pairings[0]) * (MAX_PAIRINGS - 1));
            slot = MAX_PAIRINGS - 1;
        } else
            ++g_npairings;
    }
    snprintf(g_pairings[slot].id, sizeof(g_pairings[0].id), "%s", id);
    memcpy(g_pairings[slot].key, key, 32);
    for (i = 0; i < g_npairings; ++i) {
        tohex(hex, g_pairings[i].key, 32);
        at += (unsigned)snprintf(b + at, sizeof(b) - at, "%s %s\n", g_pairings[i].id, hex);
    }
    state_write("airplay-pairings", b, at);
}

/* wifi.conf (wifi_conf.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vin7.h"
#include "wifi_conf.h"

void wifi_conf_defaults(struct wifi_conf* c)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->country, sizeof(c->country), "DE");
    c->channel = WIFI_DEFAULT_CHANNEL;
}

void wifi_ssid_auto(struct wifi_conf* c, const char* vin7)
{
    if (!c->ssid[0])
        car_name(vin7, c->ssid, sizeof(c->ssid));
}

int wifi_passphrase_ok(const char* p)
{
    const size_t n = strlen(p);
    size_t i;
    if (n < 8 || n > 63)
        return 0;
    for (i = 0; i < n; ++i)
        if ((unsigned char)p[i] < 0x20 || (unsigned char)p[i] > 0x7e)
            return 0;
    return 1;
}

static void trim(char* s)
{
    size_t n = strlen(s), k = 0;
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        s[--n] = 0;
    while (s[k] == ' ' || s[k] == '\t')
        ++k;
    memmove(s, s + k, n - k + 1);
}

int wifi_conf_parse(const char* text, struct wifi_conf* c, char* err, unsigned err_size)
{
    unsigned line = 0;
    const char* p = text;
    while (*p) {
        char l[256], *eq, *key, *val;
        const char* e = strchr(p, '\n');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        ++line;
        if (n >= sizeof(l)) {
            snprintf(err, err_size, "line %u: too long", line);
            return -1;
        }
        memcpy(l, p, n);
        l[n] = 0;
        p += n + (e ? 1 : 0);
        trim(l);
        if (!l[0] || l[0] == '#')
            continue;
        eq = strchr(l, '=');
        if (!eq) {
            snprintf(err, err_size, "line %u: no '=' in \"%.40s\"", line, l);
            return -1;
        }
        *eq = 0;
        key = l;
        val = eq + 1;
        trim(key);
        trim(val);
        if (!strcmp(key, "ssid")) {
            if (strlen(val) > 32) {
                snprintf(err, err_size, "line %u: ssid: at most 32 bytes (empty: \"BMW \" and the VIN's last 5)", line);
                return -1;
            }
            snprintf(c->ssid, sizeof(c->ssid), "%s", val);
        } else if (!strcmp(key, "passphrase")) {
            if (val[0] && !wifi_passphrase_ok(val)) {
                snprintf(err, err_size, "line %u: passphrase: 8 to 63 printable characters (or empty: a random one)",
                         line);
                return -1;
            }
            snprintf(c->passphrase, sizeof(c->passphrase), "%s", val);
        } else if (!strcmp(key, "country")) {
            if (strlen(val) != 2 || val[0] < 'A' || val[0] > 'Z' || val[1] < 'A' || val[1] > 'Z') {
                snprintf(err, err_size, "line %u: country: 2 capital letters (DE, GB, US, ...)", line);
                return -1;
            }
            snprintf(c->country, sizeof(c->country), "%s", val);
        } else if (!strcmp(key, "channel")) {
            char* end = 0;
            const long ch = strcmp(val, "auto") ? strtol(val, &end, 10) : WIFI_DEFAULT_CHANNEL;
            if ((end && *end) || !(ch == WIFI_DEFAULT_CHANNEL || (ch >= 1 && ch <= 13))) {
                snprintf(err, err_size, "line %u: channel: auto or 1..13", line);
                return -1;
            }
            c->channel = (unsigned)ch;
        } else {
            snprintf(err, err_size, "line %u: unknown key \"%.32s\"", line, key);
            return -1;
        }
    }
    /* channels 12 and 13 are not allowed in North America */
    if (c->channel >= 12 && c->channel <= 13 && (!strcmp(c->country, "US") || !strcmp(c->country, "CA"))) {
        snprintf(err, err_size, "channel %u is not allowed in %s", c->channel, c->country);
        return -1;
    }
    return 0;
}

static int read_text(const char* path, char* b, unsigned size)
{
    FILE* f = fopen(path, "r");
    size_t n;
    if (!f)
        return -1;
    n = fread(b, 1, size - 1, f);
    fclose(f);
    b[n] = 0;
    return (int)n;
}

int wifi_conf_load(const char* path, const char* psk_path, struct wifi_conf* c, char* err, unsigned err_size)
{
    char text[4096];
    wifi_conf_defaults(c);
    if (read_text(path, text, sizeof(text)) >= 0 && wifi_conf_parse(text, c, err, err_size))
        return -1;
    if (!c->passphrase[0] && psk_path && read_text(psk_path, text, sizeof(text)) > 0) {
        char* nl = strpbrk(text, "\r\n");
        if (nl)
            *nl = 0;
        if (wifi_passphrase_ok(text))
            snprintf(c->passphrase, sizeof(c->passphrase), "%.63s", text);
    }
    return 0;
}

int wifi_disabled(void)
{
    const char* e = getenv("NBT_WIFI");
    return e && !strcmp(e, "0");
}

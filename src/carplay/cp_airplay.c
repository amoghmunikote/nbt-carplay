/* nbt_carplay: the AirPlay receiver CarPlay talks to (step b), as xcertplay (GPL-3.0, github.com/shilapi/xcertplay).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * After CarPlayStartSession (iAP2 4301: our address, port 7000 and Ed25519 key) the iPhone connects over the NCM link:
 *   GET /info              what we are: screen 1280x480, knob, audio formats, HID devices (binary plist)
 *   POST /pair-setup       SRP-6a (PIN 3939), Ed25519 identities exchanged (TLV8); the iPhone's key is kept
 *   POST /pair-verify      X25519 + Ed25519: the shared secret; from then on the control connection is encrypted
 *                          (ChaCha20-Poly1305 frames {u16 LE length, ciphertext, tag}, counters as nonces)
 *   POST /auth-setup       the car's authentication chip signs SHA-1(our X25519 key | the iPhone's), AES-CTR
 *   SETUP (no streams)     timing (NTP-like, UDP) and event ports; enabled features
 *   SETUP streams          screen 110 (TCP), audio 100 / 101 (UDP); per stream keys from the shared secret
 *   RECORD, TEARDOWN, POST /command (modes, UI requests), POST /feedback (audio clocks)
 * The event connection (we listen, the iPhone connects) carries our commands: HID reports (knob, media keys), Siri,
 * key frame requests.
 * Wireless (docs/WIRELESS-BRIDGE.md): deviceID and bluetoothIDs are the bridge board's Wi-Fi and Bluetooth addresses,
 * and the iPhone moves iAP2 into stream 130 (clientTypeUUID E9459FD0-..., as xcertplay's IapTunnel): it connects to
 * the data port we give and sends ChaCha20-Poly1305 frames (key from "DataStream-Salt<seed>" /
 * "DataStream-Output-Encryption-Key") of packages {u32 BE size, ..., u32 BE type at 16, body at 32}; the bodies of type
 * "comm" are iAP2 bytes. Ours go back as the command iAPSendMessage {data} on the event connection. cp_iap2.c runs
 * the link (identification, authentication again) as long as the stream lasts.
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "cp.h"
#include "cp_bplist.h"
#include "cp_clock.h"
#include "cp_crypto.h"
#include "cp_tel.h"
#include "mbedtls/platform_util.h"

#define MAIN_UUID "e5f7a68d-7b0f-4305-984b-974f677a150b"
#define DEVICE_ID (g_opt.device_id[0] ? g_opt.device_id : "02:00:00:00:00:02")
#define BT_ID (g_opt.bt_id[0] ? g_opt.bt_id : "02:00:00:00:00:01")
#define IAP_STREAM_UUID "E9459FD0-BCAD-4C45-820F-1E72447EF2F2"
#define FEATURES 0x615653aee2ULL
#define PLIST "application/x-apple-binary-plist"
/* The RTP payload type of our microphone packets: 100, as sent since the first CarPlay calls (car-tested). Nothing in
 * the SETUP names one; cp_mic.c now uses the value it is given instead of its own constant (2026-12-03, as the GPL fork
 * of this code). The iPhone's own packets on stream 100 log theirs (cp_audio.c "first packet"), to compare. */
#define MIC_PAYLOAD_TYPE 100

/* ---- our identity (persistent: state file airplay-identity) and the iPhones paired with us (airplay-pairings) ---- */

static unsigned char g_seed[32], g_secret[64], g_public[32];
static char g_pairing_id[40], g_public_hex[65];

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

#define MAX_PAIRINGS 16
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

static const unsigned char* pairing_key(const char* id)
{
    unsigned i;
    if (!g_pairings_loaded)
        pairings_load();
    for (i = 0; i < g_npairings; ++i)
        if (!strcmp(g_pairings[i].id, id))
            return g_pairings[i].key;
    return 0;
}

static void pairing_save(const char* id, const unsigned char key[32])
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

/* ---- TLV8 ---- */

/* the value of a type (fragments of 255 bytes joined); its length, -1 = not there */
static int tlv_get(const unsigned char* b, unsigned n, unsigned type, unsigned char* out, unsigned size)
{
    unsigned at = 0, len = 0;
    int found = 0, last = -1;
    while (at + 2 <= n) {
        const unsigned t = b[at], l = b[at + 1];
        if (at + 2 + l > n)
            break;
        if (t == type) {
            if (!(found && last == (int)type))
                len = 0;   /* a new item of this type: the last one wins, as xcertplay */
            if (len + l > size)
                return -1;
            memcpy(out + len, b + at + 2, l);
            len += l;
            found = 1;
        }
        last = (int)t;
        at += 2 + l;
    }
    return found ? (int)len : -1;
}

static void tlv_put(unsigned char* b, unsigned* at, unsigned type, const unsigned char* v, unsigned n)
{
    unsigned off = 0;
    do {
        const unsigned k = n - off > 255 ? 255 : n - off;
        b[(*at)++] = (unsigned char)type;
        b[(*at)++] = (unsigned char)k;
        memcpy(b + *at, v + off, k);
        *at += k;
        off += k;
    } while (off < n);
}

static void tlv_byte(unsigned char* b, unsigned* at, unsigned type, unsigned v)
{
    const unsigned char x = (unsigned char)v;
    tlv_put(b, at, type, &x, 1);
}

enum { T_METHOD = 0, T_ID = 1, T_SALT = 2, T_KEY = 3, T_PROOF = 4, T_DATA = 5, T_STATE = 6, T_ERROR = 7, T_SIG = 10 };

/* ---- one session (the control connection) ---- */

struct cipher {
    unsigned char key_read[32], key_write[32];
    unsigned long long n_read, n_write;
};

struct session {
    int s;
    struct net_addr peer;
    /* pair-setup */
    struct srp srp;
    int srp_ready;
    unsigned char K[64];
    int have_K;
    /* pair-verify */
    unsigned char eph_secret[32], eph_public[32], peer_eph[32], shared[32], verify_key[32];
    int have_shared;
    /* control encryption */
    int encrypted, encrypt_next;
    struct cipher c;
    /* event connection */
    int ev_listen, ev_s;
    struct cipher ev;
    unsigned ev_cseq;
    int ev_busy;              /* event_send()s on this session right now (under g_m): it is freed only at 0 */
    unsigned ev_answered;     /* the iPhone's answers to them (event_thread) */
    long long ev_backlog_ms;  /* when the backlog was last logged */
    pthread_t ev_thread;
    int ev_thread_on;
    /* timing */
    int ntp_s;
    unsigned short ntp_peer_port;
    pthread_t ntp_rx, ntp_tx;
    int ntp_on;
    /* streams */
    int screen, alt, audio[3], mic_pending, mic_call;   /* alt: the AltScreen's stream (111, cp_alt.c) is open */
    int alt_decided, alt_on;   /* the session's SETUP decided on the AltScreen (altScreen enabled): /info follows it */
    struct net_addr mic_to;
    unsigned char mic_key[32];
    int mic_rate, mic_channels, mic_frames, mic_codec;
    int keepalive_s;
    int tunnel;                                         /* the iAP2 stream (130) is ours */
    unsigned char raw[1 << 17], plain[1 << 18];         /* control connection: received, decrypted */
    unsigned char ev_raw[1 << 16], ev_plain[1 << 16];   /* event connection */
    volatile int closing;
};

static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;   /* g_cur, g_open, g_sessions, a session's ev_s / ev_busy */
/* The event connection's sending (its sealing counter and the socket), ours and our answers: taken before g_m, never
 * while g_m is held. Until 2026-12-19 event_send sent while holding g_m, with no time limit: a send the iPhone did not
 * take (the knob turned fast, two messages a step, over Wi-Fi) held g_m, and with it the control connection's requests
 * (is_current), so the iPhone stopped its picture and the session ended, its end hanging (car 2026-12-19, 19:32) */
static pthread_mutex_t g_ev_tx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ev_idle = PTHREAD_COND_INITIALIZER;   /* a session's ev_busy went down (session_thread waits) */
/* an event message the iPhone has not taken in this long: the event connection is broken. 3 s until 2026-12-19 cut a
 * stall the iPhone would have come out of (car 2026-12-19: throttled, 19 pictures a second, it stopped answering for
 * 25 s; with the old code the same stall passed in another session): only the sending thread waits meanwhile, the
 * session goes on, and the senders hold back while it is behind (cp_input.c turns, cp_iap2.c the car's position) */
#define EV_SEND_MS 20000
/* The current session: the last one that finished pair-verify (2026-12-03; before, the last connection, also one that
 * only asked for /info). The screen, the audio streams and the microphone belong to the whole process: only the
 * current session sets them up (SETUP of streams), tears them down (TEARDOWN) or ends them with its own end; a SETUP of
 * streams from an older session is refused (403), its TEARDOWN ignored, as in the GPL fork of this code ("Modified by
 * OrpheeGT"). Before, an older session's SETUP or end closed the current one's screen and sound. */
static struct session* g_cur;
static int g_sessions;
static int g_open;
static int g_alt;                                           /* /info declared the AltScreen (cp_alt.c) */
static const struct iap2_carplay* g_wireless;              /* wireless: the iAP2 tunnel's CarPlay parameters */

/* ---- encrypted frames: {u16 LE length, ciphertext, 16-byte tag}, AAD = the length, nonce = counter ---- */

static unsigned char* seal_frames(struct cipher* c, const unsigned char* in, unsigned n, unsigned* out_n)
{
    const unsigned frames = n ? (n + 0x3fff) / 0x4000 : 1;
    unsigned char* out = (unsigned char*)malloc(n + frames * 18);
    unsigned off = 0, at = 0;
    if (!out)
        return 0;
    do {
        unsigned char nonce[12];
        const unsigned k = n - off > 0x4000 ? 0x4000 : n - off;
        put16le(out + at, k);
        nonce_counter(nonce, c->n_write++);
        aead_seal(c->key_write, nonce, out + at, 2, in + off, k, out + at + 2);
        at += 2 + k + 16;
        off += k;
    } while (off < n);
    *out_n = at;
    return out;
}

/* whole frames from buf (moved out of it) into plain; -1 = not authentic */
static int open_frames(struct cipher* c, unsigned char* buf, unsigned* bufn, unsigned char* plain, unsigned* plainn,
                       unsigned plain_size)
{
    unsigned at = 0;
    while (*bufn - at >= 2) {
        const unsigned k = get16le(buf + at);
        unsigned char nonce[12];
        if (*bufn - at < 2 + k + 16)
            break;
        if (*plainn + k > plain_size)
            return -1;
        nonce_counter(nonce, c->n_read++);
        if (aead_open(c->key_read, nonce, buf + at, 2, buf + at + 2, k + 16, plain + *plainn))
            return -1;
        *plainn += k;
        at += 2 + k + 16;
    }
    memmove(buf, buf + at, *bufn - at);
    *bufn -= at;
    return 0;
}

/* ---- RTSP messages ---- */

struct request {
    char method[16], path[128], protocol[16];
    unsigned cseq;
    int has_cseq;
    const unsigned char* body;
    unsigned body_n;
};

/* one whole request at the start of buf: its length, 0 = not complete yet, -1 = garbage */
static int parse_request(const unsigned char* buf, unsigned n, struct request* r)
{
    const char* end = 0;
    unsigned i, head, clen = 0;
    char line[512];
    for (i = 0; i + 3 < n; ++i)
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            end = (const char*)buf + i;
            break;
        }
    if (!end)
        return n > 16384 ? -1 : 0;
    head = (unsigned)(end - (const char*)buf) + 4;
    memset(r, 0, sizeof(*r));
    {
        const char* p = (const char*)buf;
        while (p < end) {
            const char* e = p;
            unsigned k;
            while (e < end && *e != '\r')
                ++e;
            k = (unsigned)(e - p) < sizeof(line) - 1 ? (unsigned)(e - p) : sizeof(line) - 1;
            memcpy(line, p, k);
            line[k] = 0;
            if (p == (const char*)buf) {
                if (sscanf(line, "%15s %127s %15s", r->method, r->path, r->protocol) < 2)
                    return -1;
                if (!r->protocol[0])
                    strcpy(r->protocol, "RTSP/1.0");
            } else if (!strncasecmp(line, "content-length:", 15))
                clen = (unsigned)strtoul(line + 15, 0, 10);
            else if (!strncasecmp(line, "cseq:", 5)) {
                r->cseq = (unsigned)strtoul(line + 5, 0, 10);
                r->has_cseq = 1;
            }
            p = e + 2;
        }
    }
    if (clen > 4 * 1024 * 1024)
        return -1;
    if (n < head + clen)
        return 0;
    r->body = buf + head;
    r->body_n = clen;
    return (int)(head + clen);
}

struct response {
    int status;
    const char* type;
    unsigned char* body;   /* malloc'ed or 0 */
    unsigned body_n;
};

static unsigned char* build_response(const struct request* q, const struct response* a, unsigned* n)
{
    char head[512];
    int k = snprintf(head, sizeof(head), "%s %d %s\r\n", q->protocol, a->status,
                     a->status == 200   ? "OK"
                     : a->status == 400 ? "Bad Request"
                     : a->status == 403 ? "Forbidden"
                     : a->status == 404 ? "Not Found"
                                        : "Internal Server Error");
    unsigned char* out;
    if (a->type)
        k += snprintf(head + k, sizeof(head) - k, "Content-Type: %s\r\n", a->type);
    if (q->has_cseq)
        k += snprintf(head + k, sizeof(head) - k, "CSeq: %u\r\n", q->cseq);
    k += snprintf(head + k, sizeof(head) - k, "Content-Length: %u\r\n\r\n", a->body_n);
    out = (unsigned char*)malloc((unsigned)k + a->body_n);
    if (!out)
        return 0;
    memcpy(out, head, (unsigned)k);
    if (a->body_n)
        memcpy(out + k, a->body, a->body_n);
    *n = (unsigned)k + a->body_n;
    return out;
}

static void plist_answer(struct response* a, struct bp* v)
{
    a->body = bp_encode(v, &a->body_n);
    a->type = PLIST;
    if (!a->body)
        a->status = 500;
    bp_free(v);
}

static void log_plist(const char* what, const struct bp* v)
{
    char b[1200];
    bp_print(v, b, sizeof(b));
    say("airplay: %s %s", what, b);
}

/* ---- /info ---- */

static struct bp* hid_device(unsigned uid, const char* name, const unsigned char* descriptor, unsigned n)
{
    struct bp* d = bp_dict();
    char id[16];
    snprintf(id, sizeof(id), "%x", uid);
    bp_set(d, "hidProductID", bp_int(1));
    bp_set(d, "hidVendorID", bp_int(2));
    bp_set(d, "hidCountryCode", bp_int(0));
    bp_set(d, "uuid", bp_str(id));
    bp_set(d, "name", bp_str(name));
    bp_set(d, "displayUUID", bp_str(MAIN_UUID));
    bp_set(d, "hidDescriptor", bp_data(descriptor, n));
    return d;
}

/* HID report descriptors as xcertplay's (AirPlayHid.kt): knob {buttons select / home / back, x, y, wheel}; media
 * (one byte: 1 play, 2 pause, 3 play/pause, 4 next, 5 previous, 6 ...); telephony (one byte) */
static const unsigned char KNOB_DESCRIPTOR[] = {
    0x05, 0x01, 0x09, 0x08, 0xa1, 0x01, 0x05, 0x09, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81,
    0x02, 0x05, 0x0c, 0x0a, 0x23, 0x02, 0x0a, 0x24, 0x02, 0x95, 0x02, 0x81, 0x02, 0x95, 0x05, 0x81, 0x01, 0x05, 0x01,
    0x09, 0x01, 0xa1, 0x00, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02, 0xc0,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0};
static const unsigned char MEDIA_DESCRIPTOR[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x06, 0x05, 0x0c, 0x0a, 0x00, 0x00, 0x0a, 0xb0, 0x00, 0x0a,
    0xb1, 0x00, 0x0a, 0xcd, 0x00, 0x0a, 0xb5, 0x00, 0x0a, 0xb6, 0x00, 0x0a, 0x9e, 0x02, 0x75, 0x08, 0x95, 0x01, 0x81,
    0x00, 0xc0};
static const unsigned char PHONE_DESCRIPTOR[] = {
    0x05, 0x0b, 0x09, 0x07, 0xa1, 0x01, 0x15, 0x00, 0x25, 0x11, 0x05, 0x0b, 0x09, 0x00, 0x09, 0x20, 0x09, 0x21,
    0x09, 0x26, 0x09, 0x2f, 0x09, 0xb0, 0x09, 0xb1, 0x09, 0xb2, 0x09, 0xb3, 0x09, 0xb4, 0x09, 0xb5, 0x09, 0xb6,
    0x09, 0xb7, 0x09, 0xb8, 0x09, 0xb9, 0x09, 0xba, 0x09, 0xbb, 0x05, 0x07, 0x09, 0x2a, 0x75, 0x08, 0x95, 0x01,
    0x81, 0x00, 0xc0};

static struct bp* resource(int id)
{
    struct bp* r = bp_dict();
    bp_set(r, "resourceID", bp_int(id));
    bp_set(r, "transferType", bp_int(1));
    bp_set(r, "transferPriority", bp_int(100));
    bp_set(r, "takeConstraint", bp_int(100));
    bp_set(r, "borrowConstraint", bp_int(100));
    bp_set(r, "unborrowConstraint", bp_int(100));
    return r;
}

static struct bp* app_state(int id, const char* key, long long v, int boolean)
{
    struct bp* a = bp_dict();
    bp_set(a, "appStateID", bp_int(id));
    bp_set(a, key, boolean ? bp_bool((int)v) : bp_int(v));
    return a;
}

static void latency(struct bp* list, int type, const char* audio_type)
{
    struct bp* e = bp_add(list, bp_dict());
    bp_set(e, "type", bp_int(type));
    if (audio_type)
        bp_set(e, "audioType", bp_str(audio_type));
    bp_set(e, "inputLatencyMicros", bp_int(0));
    bp_set(e, "outputLatencyMicros", bp_int(0));
}

static void format(struct bp* list, int type, const char* audio_type, unsigned long long out, unsigned long long in)
{
    struct bp* e = bp_add(list, bp_dict());
    bp_set(e, "type", bp_int(type));
    bp_set(e, "audioType", bp_str(audio_type));
    bp_set(e, "audioOutputFormats", bp_uint(out));
    if (in)
        bp_set(e, "audioInputFormats", bp_uint(in));
}

/* LPCM format bits (xcertplay CarPlayAudioFormats, wired): bit 2+2i mono / 3+2i stereo for 8, 16, 24, 32, 44.1 kHz,
 * 14 / 15 for 48 kHz. Assistant mono 24-48 kHz, navigation / alerts mono or stereo 44.1 / 48 kHz, telephony mono
 * 8-24 kHz, media stereo 44.1 / 48 kHz, microphone mono 8 / 16 kHz.
 * Wireless (xcertplay's wireless table, Opus on): media also as AAC-LC 44.1 / 48 kHz stereo on stream 102 (bits 22,
 * 23), the iPhone picks it over Wi-Fi; the rest Opus mono (bits 28 / 29 / 30 = 16 / 24 / 48 kHz): assistant 24 / 48,
 * navigation / alerts 48, telephony 16 / 24 / 48, microphone 16 kHz. Decoded / encoded in cp_codec.c. */
#define F_ASSISTANT 0x4540ULL
#define F_NAVIGATION 0xcc00ULL
#define F_PHONE 0x54ULL
#define F_MEDIA 0x8800ULL
#define F_MEDIA_44K 0x800ULL   /* media 44.1 kHz stereo only: see media_formats() */
#define F_MIC 0x14ULL
#define F_8K_MONO 0x04ULL    /* the CarPlay-only call mode: telephony at the NAD links' rate (cp_tel.c) */
#define F_16K_MONO 0x10ULL
#define F_W_ASSISTANT 0x60000000ULL
#define F_W_NAVIGATION 0x40000000ULL
#define F_W_PHONE 0x70000000ULL
#define F_W_MIC 0x10000000ULL
#define F_W_MEDIA_AAC 0xc00000ULL

/* "Prefer rounded corners" (Advanced, carplay.rounded; user 2026-12-03): unticked (the default) square corners, ticked
 * CarPlay's own rounded ones. The keys are those ChairPlay (GPL-3.0, its display.corners, square by default; car-proven
 * there) sends, written here again: square = cornerMasks true in the main display's description (the screen masks its
 * corners itself, so the iPhone draws none) and no safe area in the view area when none is set; rounded = neither, a
 * full-screen safe area drawn over, which is what this code sent before (the iPhone's rounded default). A guessed
 * cornerRadius key, sent for "rounded" until now, did nothing (car 2026-12-03: rounded either way) and is gone. */

/* The car's own icon in CarPlay (user 2026-12-03, as Android Auto's "BMW"): oemIconVisible, oemIconLabel and oemIcons
 * (PNG data, its size, prerendered) in /info, the keys ChairPlay (GPL-3.0) sends, written here again. Pressing it, the
 * iPhone sends requestUI (enhancedRequestCarUI is declared): nbt_knob does the car's action (/fs/ram3/nbt-cp-oem; MENU,
 * or favourite 8 with "BMW to favourite 8"). The label: the package file carplay.oem-label, else "BMW". The picture,
 * the first there is: carplay.oem-icon.png in the package (a PNG of at most 192 x 192 and 200 KB); the car's own logo
 * (oem_icon_car: the NBT's iPod logo, read from the head unit at each start; no picture is shipped); a plain round
 * one drawn here. Not car-tested. */
#define OEM_DIR "/var/opt/hmi/data/rw/NbtAppleCarplayRT/"

/* Wired media formats (2026-12-13). The main output on input_multich_0 (f3) plays 16-bit 44.1 kHz, and with both rates
 * offered the iPhone sent music at 44.1 kHz mostly, but at times at 48 kHz (a user's log, 2026-12-12: media switched
 * to 48000 Hz in the middle of a drive), which then had to be converted. With 44.1 kHz only, the iPhone's music reaches
 * the amplifier bit for bit (cp_audio.c). Another media output (stereo, 48 kHz): both rates, as before. The package
 * file carplay.media-48k offers both again. Not car-tested. */
static unsigned long long media_formats(void)
{
    if (!g_opt.media_out || !strstr(g_opt.media_out, "multich") || access(OEM_DIR "carplay.media-48k", F_OK) == 0)
        return F_MEDIA;
    return F_MEDIA_44K;
}
static unsigned png_crc(const unsigned char* p, unsigned n, unsigned c)
{
    static unsigned t[256];
    static int made;
    unsigned i, k;
    if (!made) {
        for (i = 0; i < 256; ++i) {
            unsigned v = i;
            for (k = 0; k < 8; ++k)
                v = v & 1 ? 0xedb88320u ^ (v >> 1) : v >> 1;
            t[i] = v;
        }
        made = 1;
    }
    for (i = 0; i < n; ++i)
        c = t[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}

static unsigned png_chunk(unsigned char* o, unsigned at, const char* type, const unsigned char* d, unsigned n)
{
    put32(o + at, n);
    memcpy(o + at + 4, type, 4);
    if (n)
        memcpy(o + at + 8, d, n);
    put32(o + at + 8 + n, png_crc(o + at + 4, n + 4, 0xffffffffu) ^ 0xffffffffu);
    return at + 12 + n;
}

/* a square RGBA picture (size x size, rows of 4 * size bytes) as a PNG, the image data as one stored deflate block
 * (size <= 120: under 64 KB) */
static unsigned char* png_rgba(unsigned size, const unsigned char* rgba, unsigned* out_n)
{
    const unsigned row = 1 + 4 * size, raw_n = row * size;
    unsigned char* raw = (unsigned char*)calloc(1, raw_n);
    unsigned char* z = (unsigned char*)malloc(raw_n + 11);
    unsigned char* o = (unsigned char*)malloc(raw_n + 128);
    unsigned char ihdr[13];
    unsigned y, a = 1, b = 0, i, at;
    if (!raw || !z || !o || raw_n > 65535) {
        free(raw);
        free(z);
        free(o);
        return 0;
    }
    for (y = 0; y < size; ++y)   /* filter byte 0, then the row */
        memcpy(raw + y * row + 1, rgba + y * 4 * size, 4 * size);
    z[0] = 0x78;
    z[1] = 0x01;
    z[2] = 1;   /* the final block, stored */
    z[3] = (unsigned char)raw_n;
    z[4] = (unsigned char)(raw_n >> 8);
    z[5] = (unsigned char)~raw_n;
    z[6] = (unsigned char)(~raw_n >> 8);
    memcpy(z + 7, raw, raw_n);
    for (i = 0; i < raw_n; ++i) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    put32(z + 7 + raw_n, (b << 16) | a);
    memcpy(o, "\x89PNG\r\n\x1a\n", 8);
    put32(ihdr, size);
    put32(ihdr + 4, size);
    ihdr[8] = 8;
    ihdr[9] = 6;
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    at = png_chunk(o, 8, "IHDR", ihdr, 13);
    at = png_chunk(o, at, "IDAT", z, raw_n + 11);
    at = png_chunk(o, at, "IEND", 0, 0);
    free(raw);
    free(z);
    *out_n = at;
    return o;
}

/* a plain round icon */
static unsigned char* oem_icon_drawn(unsigned size, unsigned* out_n)
{
    unsigned char* px = (unsigned char*)malloc(4 * size * size);
    unsigned char* png;
    unsigned x, y;
    const double c = (size - 1) / 2.0, r = size / 2.0 - 1;
    if (!px)
        return 0;
    for (y = 0; y < size; ++y)
        for (x = 0; x < size; ++x) {
            unsigned char* p = px + 4 * (y * size + x);
            const double d = sqrt((x - c) * (x - c) + (y - c) * (y - c));
            double cover = r + 0.5 - d;   /* antialiased edge */
            const int ring = d > r - 5;
            cover = cover < 0 ? 0 : cover > 1 ? 1 : cover;
            p[0] = p[1] = p[2] = (unsigned char)(ring ? 200 : 32);
            p[3] = (unsigned char)(255 * cover);
        }
    png = png_rgba(size, px, out_n);
    free(px);
    return png;
}

/* The car's own logo: the NBT keeps the logo it shows on an iPod in /opt/mm/data/ipodlogo (car 2026-12-03):
 * [width u16][height u16][row bytes u32], little endian, then RGB565 (little endian) rows; bmw_310_168.logo holds a
 * 206 x 168 picture, the round logo on a light grey ground. Its round logo is found by its dark outer ring (the
 * bounding box of the dark pixels), cut out as a circle (outside it transparent, the edge smoothed) and scaled to
 * size x size, 4 x 4 samples per pixel. 0 when there is no such file or no dark ring in it. */
static unsigned char* oem_icon_car(unsigned size, unsigned* out_n)
{
    static const char* const files[] = {"/fs/sda0/opt/mm/data/ipodlogo/bmw_310_168.logo",
                                        "/fs/sda0/opt/mm/data/ipodlogo/bmw_166_76.logo"};
    unsigned char* f = (unsigned char*)malloc(160 * 1024);
    unsigned char *px = 0, *png = 0;
    unsigned k, w = 0, h = 0, stride = 0, x, y;
    int n = -1, x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
    if (!f)
        return 0;
    for (k = 0; k < sizeof(files) / sizeof(files[0]); ++k) {
        n = file_read(files[k], f, 160 * 1024);
        if (n < 8)
            continue;
        w = get16le(f);
        h = get16le(f + 2);
        stride = get32le(f + 4);
        if (w >= 32 && h >= 32 && w <= 1024 && stride >= 2 * w && (unsigned)n >= 8 + stride * h)
            break;
        n = -1;
    }
    if (n < 0) {
        free(f);
        return 0;
    }
#define LOGO_PX(xx, yy) get16le(f + 8 + (yy) * stride + 2 * (xx))
    for (y = 0; y < h; ++y)   /* the dark outer ring's bounding box */
        for (x = 0; x < w; ++x) {
            const unsigned v = LOGO_PX(x, y);
            const unsigned luma = ((v >> 11) * 8 * 3 + ((v >> 5) & 63) * 4 * 6 + (v & 31) * 8) / 10;
            if (luma < 48) {
                if ((int)x < x0)
                    x0 = (int)x;
                if ((int)x > x1)
                    x1 = (int)x;
                if ((int)y < y0)
                    y0 = (int)y;
                if ((int)y > y1)
                    y1 = (int)y;
            }
        }
    if (x1 - x0 < 24 || y1 - y0 < 24 || !(px = (unsigned char*)malloc(4 * size * size))) {
        say("airplay: the car's logo %s: no round logo found in it", files[k]);
        free(f);
        return 0;
    }
    {
        const double cx = (x0 + x1 + 1) / 2.0, cy = (y0 + y1 + 1) / 2.0;
        const double r = ((x1 - x0 + 1) > (y1 - y0 + 1) ? (x1 - x0 + 1) : (y1 - y0 + 1)) / 2.0;
        const double scale = 2 * r / size;   /* source pixels per icon pixel */
        for (y = 0; y < size; ++y)
            for (x = 0; x < size; ++x) {
                unsigned sr = 0, sg = 0, sb = 0, in = 0, i, j;
                unsigned char* p = px + 4 * (y * size + x);
                for (j = 0; j < 4; ++j)
                    for (i = 0; i < 4; ++i) {
                        const double sx = cx - r + (x + (i + 0.5) / 4) * scale;
                        const double sy = cy - r + (y + (j + 0.5) / 4) * scale;
                        int ix = (int)sx, iy = (int)sy;
                        unsigned v;
                        if ((sx - cx) * (sx - cx) + (sy - cy) * (sy - cy) > r * r)
                            continue;   /* outside the circle: transparent */
                        ix = ix < 0 ? 0 : ix >= (int)w ? (int)w - 1 : ix;
                        iy = iy < 0 ? 0 : iy >= (int)h ? (int)h - 1 : iy;
                        v = LOGO_PX(ix, iy);
                        sr += (v >> 11) * 255 / 31;
                        sg += ((v >> 5) & 63) * 255 / 63;
                        sb += (v & 31) * 255 / 31;
                        ++in;
                    }
                p[0] = (unsigned char)(in ? sr / in : 0);
                p[1] = (unsigned char)(in ? sg / in : 0);
                p[2] = (unsigned char)(in ? sb / in : 0);
                p[3] = (unsigned char)(in * 255 / 16);
            }
        say("airplay: the car's logo from %s (%ux%u, its circle %.0f px across at %.0f,%.0f) as a %ux%u icon",
            files[k], w, h, 2 * r, cx, cy, size, size);
    }
#undef LOGO_PX
    png = png_rgba(size, px, out_n);
    free(px);
    free(f);
    return png;
}

static void oem_icon(struct bp* d)
{
    static unsigned char* png;
    static unsigned png_n, w, h;
    char label[64] = "BMW";
    struct bp *icons, *icon;
    int n = file_read(OEM_DIR "carplay.oem-label", label, sizeof(label) - 1);
    if (n > 0) {
        label[n] = 0;
        label[strcspn(label, "\r\n")] = 0;
        if (!label[0])
            strcpy(label, "BMW");
    } else
        strcpy(label, "BMW");
    if (!png) {
        unsigned char* f = (unsigned char*)malloc(200 * 1024);
        n = f ? file_read(OEM_DIR "carplay.oem-icon.png", f, 200 * 1024) : -1;
        if (n > 24 && !memcmp(f, "\x89PNG", 4) && !memcmp(f + 12, "IHDR", 4) && get32(f + 16) >= 16 &&
            get32(f + 16) <= 192 && get32(f + 20) >= 16 && get32(f + 20) <= 192) {
            png = f;
            png_n = (unsigned)n;
            w = get32(f + 16);
            h = get32(f + 20);
            say("airplay: /info the car's icon from carplay.oem-icon.png (%ux%u, %u bytes)", w, h, png_n);
        } else {
            if (n > 0)
                say("airplay: carplay.oem-icon.png is no PNG of 16..192 px: the car's logo instead");
            free(f);
            png = oem_icon_car(120, &png_n);
            if (!png)
                png = oem_icon_drawn(120, &png_n);
            w = h = 120;
        }
    }
    if (!png)
        return;
    bp_set(d, "oemIconVisible", bp_bool(1));
    bp_set(d, "oemIconLabel", bp_str(label));
    icons = bp_set(d, "oemIcons", bp_array());
    icon = bp_add(icons, bp_dict());
    bp_set(icon, "imageData", bp_data(png, png_n));
    bp_set(icon, "widthPixels", bp_int(w));
    bp_set(icon, "heightPixels", bp_int(h));
    bp_set(icon, "prerendered", bp_bool(1));
    say("airplay: /info the car's icon \"%s\"", label);
}

static struct bp* info_plist(const struct session* s)
{
    struct bp* displays;
    struct bp* d = bp_dict();
    struct bp *modes, *list, *disp, *area, *safe;
    const int w = g_opt.wireless;
    const unsigned long long mic = !g_opt.mic ? 0 : w ? F_W_MIC : F_MIC;
    const unsigned long long assistant = w ? F_W_ASSISTANT : F_ASSISTANT, navigation = w ? F_W_NAVIGATION : F_NAVIGATION;
    /* "Maintain Bluetooth" unticked (wired): telephony and its microphone only at the car's NAD rate, 8 kHz mono (16 kHz
     * with nad-16k), so the voice needs no resampling on its way to and from natp (2026-12-03, not car-tested; as the
     * knowledge base shared with us). Ticked: 8 / 16 / 24 kHz as before. Wireless keeps its Opus formats. */
    const int nad = !w && tel_mode();
    const unsigned long long nad_fmt = tel_nad_rate() == 16000 ? F_16K_MONO : F_8K_MONO;
    const unsigned long long phone = w ? F_W_PHONE : nad ? nad_fmt : F_PHONE;
    const unsigned long long phone_mic = !g_opt.mic ? 0 : nad ? nad_fmt : mic;
    bp_set(d, "sourceVersion", bp_str(SOURCE_VERSION));
    bp_set(d, "features", bp_uint(FEATURES));
    bp_set(d, "statusFlags", bp_int(4));
    bp_set(d, "model", bp_str("NBT"));
    bp_set(d, "manufacturer", bp_str("BMW"));
    bp_set(d, "deviceID", bp_str(DEVICE_ID));
    list = bp_set(d, "bluetoothIDs", bp_array());
    bp_add(list, bp_str(BT_ID));
    {   /* "Maintain Bluetooth" unticked: the car's own Bluetooth address too (nbt_knob reads it from 204C into
         * /fs/ram3/nbt-bt-own-addr), after ours, so the iPhone takes the car's Bluetooth for this CarPlay car and
         * leaves it while CarPlay runs, as with a car that has CarPlay built in (car 2026-12-03: the iPhone stayed
         * connected to it; only the bridge board's address was listed). CAR-INPUT(bt-own-id): whether the iPhone then
         * leaves it, and whether wireless CarPlay still finds the bridge board afterwards. The package file
         * carplay.no-car-btid leaves it out. 2026-12-03, not car-tested. */
        char own[24];
        const int use = tel_mode() && access("/var/opt/hmi/data/rw/NbtAppleCarplayRT/carplay.no-car-btid", F_OK) != 0;
        int n = use ? file_read("/fs/ram3/nbt-bt-own-addr", own, sizeof(own) - 1) : 0;
        if (use && n < 17)   /* not read yet this boot (car 2026-12-03: /info can come first): the one kept before */
            n = file_read("/var/opt/hmi/data/rw/NbtAppleCarplayRT/bt-own-addr", own, sizeof(own) - 1);
        if (n >= 17) {
            own[17] = 0;
            if (strcmp(own, BT_ID)) {
                bp_add(list, bp_str(own));
                say("airplay: /info bluetoothIDs: %s and the car's own %s (Maintain Bluetooth off)", BT_ID, own);
            }
        } else if (tel_mode())
            say("airplay: /info bluetoothIDs: %s only (the car's own address not read yet)", BT_ID);
    }
    bp_set(d, "name", bp_str(CAR_NAME));
    bp_set(d, "rightHandDrive", bp_bool(g_opt.right_hand_drive));   /* the dock on the driver's side (2026-12-03) */
    bp_set(d, "keepAliveLowPower", bp_bool(0));
    bp_set(d, "keepAliveSendStatsAsBody", bp_bool(0));
    modes = bp_set(d, "modes", bp_dict());
    list = bp_set(modes, "resources", bp_array());
    bp_add(list, resource(1));
    bp_add(list, resource(2));
    list = bp_set(modes, "appStates", bp_array());
    bp_add(list, app_state(2, "state", 0, 1));
    bp_add(list, app_state(1, "speechMode", -1, 0));
    bp_add(list, app_state(3, "state", 0, 1));
    if (g_opt.audio) {
        list = bp_set(d, "audioLatencies", bp_array());
        latency(list, 100, 0);
        latency(list, 100, "default");
        latency(list, 100, "media");
        latency(list, 100, "telephony");
        latency(list, 100, "speechRecognition");
        latency(list, 100, "alert");
        latency(list, 101, 0);
        latency(list, 101, "default");
        if (w)
            latency(list, 102, "default");
        list = bp_set(d, "audioFormats", bp_array());
        format(list, 100, "compatibility", assistant, mic);
        format(list, 101, "compatibility", navigation, 0);
        format(list, 100, "default", assistant, mic);
        format(list, 100, "alert", navigation, 0);
        format(list, 100, "media", media_formats(), 0);
        say("airplay: /info media LPCM %s", media_formats() == F_MEDIA_44K ? "44.1 kHz only (bit for bit to the car)" :
            "44.1 / 48 kHz");
        format(list, 100, "telephony", phone, phone_mic);
        format(list, 100, "speechRecognition", assistant, mic);
        format(list, 101, "default", navigation, 0);
        if (w)
            format(list, 102, "media", F_W_MEDIA_AAC, 0);
    }
    list = bp_set(d, "extendedFeatures", bp_array());
    bp_add(list, bp_str("vocoderInfo"));
    bp_add(list, bp_str("enhancedRequestCarUI"));
    list = bp_set(d, "displays", bp_array());
    displays = list;
    disp = bp_add(list, bp_dict());
    bp_set(disp, "uuid", bp_str(MAIN_UUID));
    bp_set(disp, "type", bp_int(110));
    bp_set(disp, "maxFPS", bp_int(g_opt.fps));
    bp_set(disp, "widthPixels", bp_int(g_opt.width));
    bp_set(disp, "heightPixels", bp_int(g_opt.height));
    bp_set(disp, "widthPixelsMax", bp_int(g_opt.width));
    bp_set(disp, "heightPixelsMax", bp_int(g_opt.height));
    bp_set(disp, "widthPhysical", bp_int(g_opt.width_mm));
    bp_set(disp, "heightPhysical", bp_int(g_opt.height_mm));
    /* features: knobs (0x02), no touch; primary input: the knob (3; 1 = touch screen, 2 = touch pad: a guess from
     * Apple's AirPlay constants, xcertplay only uses 1) */
    bp_set(disp, "features", bp_int(0x02));
    bp_set(disp, "primaryInputDevice", bp_int(3));
    /* the initial UI and map appearance: automatic (0), so the iPhone follows setNightMode (see airplay_night_poll);
     * the keys ChairPlay (GPL-3.0, upstream docs/TANG21_APPEARANCE.md: car-tested there, CarPlay followed the head
     * unit's light / dark only once these were declared) sends, written here again */
    bp_set(disp, "uiAppearanceMode", bp_int(0));
    bp_set(disp, "uiAppearanceSetting", bp_int(0));
    bp_set(disp, "mapAppearanceMode", bp_int(0));
    bp_set(disp, "mapAppearanceSetting", bp_int(0));
    list = bp_set(disp, "viewAreas", bp_array());
    area = bp_add(list, bp_dict());
    {
        const int vh = g_opt.view_height > 0 && g_opt.view_height <= g_opt.height ? g_opt.view_height : g_opt.height;
        const int mini = g_opt.mini && g_opt.width == 1280 ? 40 : 0;   /* "Enable MINI screen": 1200 wide, 40 px in */
        bp_set(area, "viewAreaIndex", bp_int(0));
        bp_set(area, "widthPixels", bp_int(g_opt.width - 2 * mini));
        bp_set(area, "heightPixels", bp_int(vh));
        bp_set(area, "originXPixels", bp_int(mini));
        bp_set(area, "originYPixels", bp_int(0));
        bp_set(area, "viewAreaTransitionControl", bp_int(0));
        bp_set(area, "viewAreaStatusBarEdge", bp_int(0));
        bp_set(area, "viewAreaSupportsFocusTransfer", bp_bool(0));
        if (g_opt.rounded) {   /* rounded corners: safe area over the visible view area */
            safe = bp_set(area, "safeArea", bp_dict());
            bp_set(safe, "widthPixels", bp_int(g_opt.width));
            bp_set(safe, "heightPixels", bp_int(vh));
            bp_set(safe, "originXPixels", bp_int(0));
            bp_set(safe, "originYPixels", bp_int(0));
            /* drawUIOutsideSafeArea=0 when the view area is shorter than the stream canvas (1280x480 inside 1280x720)
             * so all four corners round cleanly to black without wallpaper bleeding behind the dock */
            bp_set(safe, "drawUIOutsideSafeArea", bp_bool(vh == g_opt.height ? 1 : 0));
        }
    }
    bp_set(disp, "initialViewArea", bp_int(0));
    bp_set(disp, "adjacentViewAreas", bp_array());
    if (!g_opt.rounded)   /* square corners: the screen masks its own (see above) */
        bp_set(disp, "cornerMasks", bp_bool(1));
    say("airplay: /info corners: %s", g_opt.rounded ? "rounded (Prefer rounded corners)" : "square (cornerMasks)");
    /* the second screen with the turn card, read for the cluster (cp_alt.c): as the session's SETUP enabled it (the iPhone
     * asks for /info after it, car 2026-12-19: a display declared there without altScreen enabled in SETUP, and the
     * iPhone ended the session at RECORD, again and again); before a SETUP, by the setting */
    g_alt = s && s->alt_decided ? s->alt_on : alt_wanted();
    if (g_alt)
        alt_display(displays);
    say("airplay: /info AltScreen (turn card for the cluster): %s", g_alt ? "1280x200 declared" : "not declared");
    list = bp_set(d, "hidDevices", bp_array());
    bp_add(list, hid_device(HID_KNOB, "BMW iDrive Controller", KNOB_DESCRIPTOR, sizeof(KNOB_DESCRIPTOR)));
    bp_add(list, hid_device(HID_MEDIA, "BMW Media Keys", MEDIA_DESCRIPTOR, sizeof(MEDIA_DESCRIPTOR)));
    bp_add(list, hid_device(HID_PHONE, "BMW Telephony", PHONE_DESCRIPTOR, sizeof(PHONE_DESCRIPTOR)));
    oem_icon(d);
    return d;
}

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

static void pair_setup(struct session* s, const struct request* q, struct response* a)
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
        if (srp_next(&s->srp)) {
            tlv_error(a, 2);
            return;
        }
        s->srp_ready = 1;
        say("airplay: pair-setup M1 -> M2 (SRP in %lld ms)", ms_now() - t0);
        cp_step(STEP_AIRPLAY_PAIR, g_opt.wireless ? "CarPlay: AirPlay pairing" : "CarPlay: securing the connection");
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
        const long long t0 = ms_now();
        if (!s->srp_ready || an <= 0 || pn != 64 ||
            srp_verify(&s->srp, A, (unsigned)an, proof, (unsigned)pn, s->K, M2)) {
            say("airplay: pair-setup M3: wrong proof (A %d bytes)", an);
            tlv_error(a, 4);
            return;
        }
        s->have_K = 1;
        say("airplay: pair-setup M3 -> M4 (SRP in %lld ms)", ms_now() - t0);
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

static void pair_verify(struct session* s, const struct request* q, struct response* a)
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
        cp_step(STEP_AIRPLAY_PAIR, g_opt.wireless ? "CarPlay: AirPlay pairing" : "CarPlay: securing the connection");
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
static void auth_setup(const struct request* q, struct response* a)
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

/* ---- the event connection ---- */

/* a command to the current session's iPhone over the event connection (any thread); takes command. Sent outside g_m
 * (g_ev_tx), at most EV_SEND_MS: a message not taken by then leaves a part of a frame on the wire, so the connection
 * is shut down (event_thread ends it, the session goes on without it until it ends) rather than waiting for ever */
static int event_send(struct bp* command)
{
    char head[200];
    unsigned char *body, *plain, *wire;
    unsigned bn, wn, sent;
    int k, fd, r = -1;
    struct session* s;
    body = bp_encode(command, &bn);
    bp_free(command);
    if (!body)
        return -1;
    pthread_mutex_lock(&g_ev_tx);
    pthread_mutex_lock(&g_m);
    s = g_cur;
    if (!s || s->ev_s < 0) {
        pthread_mutex_unlock(&g_m);
        pthread_mutex_unlock(&g_ev_tx);
        free(body);
        return -1;
    }
    fd = s->ev_s;
    ++s->ev_busy;   /* the session is not freed until this send is over (session_thread) */
    k = snprintf(head, sizeof(head), "POST /command RTSP/1.0\r\nContent-Type: " PLIST
                                     "\r\nContent-Length: %u\r\nCSeq: %u\r\n\r\n",
                 bn, ++s->ev_cseq);
    sent = s->ev_cseq;
    pthread_mutex_unlock(&g_m);
    /* the backlog: messages the iPhone has not answered yet, logged at most once in 5 s from 20 on */
    if (sent - s->ev_answered >= 20 && ms_now() - s->ev_backlog_ms >= 5000) {
        s->ev_backlog_ms = ms_now();
        say("airplay: event connection: %u messages not answered yet", sent - s->ev_answered);
    }
    plain = (unsigned char*)malloc((unsigned)k + bn);
    if (plain) {
        memcpy(plain, head, (unsigned)k);
        memcpy(plain + k, body, bn);
        wire = seal_frames(&s->ev, plain, (unsigned)k + bn, &wn);
        if (wire) {
            const long long t0 = ms_now();
            r = net_send(fd, wire, (int)wn);
            if (r) {
                say("airplay: event connection: a message not taken in %lld ms (%u not answered): shut down",
                    ms_now() - t0, sent - s->ev_answered);
                net_shutdown(fd);
            }
            free(wire);
        }
        free(plain);
    }
    pthread_mutex_lock(&g_m);
    --s->ev_busy;
    pthread_cond_broadcast(&g_ev_idle);
    pthread_mutex_unlock(&g_m);
    pthread_mutex_unlock(&g_ev_tx);
    free(body);
    return r;
}

static void handle_command(struct session* s, const struct bp* body);

static void* event_thread(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char* buf = s->ev_raw;
    unsigned char* plain = s->ev_plain;
    unsigned bn = 0, pn = 0;
    struct net_addr peer;
    int c = -1;
    while (!s->closing && !g_stop) {
        c = net_accept(s->ev_listen, &peer, 1000);
        if (c >= 0)
            break;
        if (c == -1)
            return 0;
    }
    if (c < 0)
        return 0;
    hkdf512(s->shared, 32, "Events-Salt", "Events-Write-Encryption-Key", s->ev.key_write, 32);
    hkdf512(s->shared, 32, "Events-Salt", "Events-Read-Encryption-Key", s->ev.key_read, 32);
    s->ev.n_read = s->ev.n_write = 0;
    net_send_timeout(c, EV_SEND_MS);
    pthread_mutex_lock(&g_m);
    s->ev_s = c;
    pthread_mutex_unlock(&g_m);
    say("airplay: event connection up");
    while (!s->closing && !g_stop) {
        struct request q;
        int used;
        const int r = net_recv(c, buf + bn, (int)(sizeof(s->ev_raw) - bn), 1000);
        if (r == -2)
            continue;
        if (r <= 0)
            break;
        bn += (unsigned)r;
        if (open_frames(&s->ev, buf, &bn, plain, &pn, sizeof(s->ev_plain))) {
            say("airplay: event connection: frame not authentic");
            break;
        }
        while ((used = parse_request(plain, pn, &q)) > 0) {
            if (!strncmp(q.method, "RTSP/", 5) || !strncmp(q.method, "HTTP/", 5))
                ++s->ev_answered;   /* the iPhone's answer to one of ours (event_send's backlog) */
            else {   /* a request, not an answer */
                struct response a;
                unsigned char* wire;
                unsigned wn;
                memset(&a, 0, sizeof(a));
                a.status = 200;
                if (!strcmp(q.method, "POST") && strstr(q.path, "/command")) {
                    struct bp* body = bp_decode(q.body, q.body_n);
                    handle_command(s, body);
                    bp_free(body);
                }
                wire = build_response(&q, &a, &wn);
                if (wire) {
                    unsigned sealed_n;
                    unsigned char* sealed;
                    pthread_mutex_lock(&g_ev_tx);
                    sealed = seal_frames(&s->ev, wire, wn, &sealed_n);
                    if (sealed) {
                        if (net_send(c, sealed, (int)sealed_n))
                            say("airplay: event connection: our answer not taken in %d ms", EV_SEND_MS);
                        free(sealed);
                    }
                    pthread_mutex_unlock(&g_ev_tx);
                    free(wire);
                }
            }
            memmove(plain, plain + used, pn - (unsigned)used);
            pn -= (unsigned)used;
        }
        if (used < 0) {
            say("airplay: event connection: unreadable message");
            break;
        }
    }
    say("airplay: event connection closed");
    pthread_mutex_lock(&g_ev_tx);   /* no send on it any more (event_send holds g_ev_tx while it sends) */
    pthread_mutex_lock(&g_m);
    s->ev_s = -1;
    pthread_mutex_unlock(&g_m);
    net_close(c);
    pthread_mutex_unlock(&g_ev_tx);
    return 0;
}

void airplay_hid(unsigned uid, const unsigned char* report, unsigned n)
{
    struct bp* c = bp_dict();
    char id[16];
    snprintf(id, sizeof(id), "%x", uid);
    bp_set(c, "type", bp_str("hidSendReport"));
    bp_set(c, "uuid", bp_str(id));
    bp_set(c, "hidReport", bp_data(report, n));
    event_send(c);
}

static void send_simple(const char* type, struct bp* params)
{
    struct bp* c = bp_dict();
    bp_set(c, "type", bp_str(type));
    bp_set(c, "params", params ? params : bp_dict());
    event_send(c);
}

void airplay_siri(void)
{
    struct bp* p = bp_dict();
    bp_set(p, "siriAction", bp_int(2));
    send_simple("requestSiri", p);
    p = bp_dict();
    bp_set(p, "siriAction", bp_int(3));
    send_simple("requestSiri", p);
}

void airplay_key_frame(void)
{
    send_simple("forceKeyFrame", 0);
}

/* the AltScreen's: forceKeyFrame and showUI with its uuid, as ChairPlay (GPL-3.0, upstream showClusterUrl) sends them */
void airplay_alt_key_frame(void)
{
    struct bp* p = bp_dict();
    bp_set(p, "uuid", bp_str(ALT_UUID));
    send_simple("forceKeyFrame", p);
}

void airplay_alt_show(const char* url)
{
    struct bp* p = bp_dict();
    bp_set(p, "uuid", bp_str(ALT_UUID));
    bp_set(p, "url", bp_str(url));
    send_simple("showUI", p);
    say("airplay: showUI %s on the AltScreen", url);
}

/* the iPhone is asked to show one of its CarPlay apps by its URL ("mobilephone:" for Phone, "maps:" for Maps; none:
 * CarPlay's home). What is known (2026-12-06): requestUI is one of the commands the iPhone accepts from the head unit
 * (iOS 27's carEndpoint_processEventCreatingResponse, github.com/luka-dev/mib2q-carplay-rgi, docs/cluster-and-rgi/
 * THIRD_PARTY_NAV_APPS.md), but nothing public gives its parameters; showUI {uuid, url} is documented there and in
 * ChairPlay (GPL-3.0, upstream AirPlaySession.showClusterUrl), though only seen for the cluster display. So: requestUI
 * {url} (as since 2026-12-03), or, with the package file carplay.ui-command saying showUI, showUI {uuid: the main
 * display's, url}: one car test decides (CAR-INPUT(tel-key-url)). Not car-tested. */
void airplay_request_ui(const char* url)
{
    struct bp* p = bp_dict();
    char how[16] = {0};
    const int show = file_read("/var/opt/hmi/data/rw/NbtAppleCarplayRT/carplay.ui-command", how, sizeof(how) - 1) > 0 &&
                     !strncmp(how, "showUI", 6);
    if (show)
        bp_set(p, "uuid", bp_str(MAIN_UUID));
    if (url && *url)
        bp_set(p, "url", bp_str(url));
    send_simple(show ? "showUI" : "requestUI", p);
    say("airplay: %s %s", show ? "showUI" : "requestUI", url && *url ? url : "(CarPlay's home)");
}

/* Night mode (user 2026-12-06: "Color scheme" in Advanced, color-scheme in the package: "day" / "night"; none =
 * Automatic, by the headlights as for Android Auto: the HMI plugin writes CDS controls.headlights to
 * /fs/ram3/nbt-cp-headlights as '{"headlights":N}', 0 = day). The iPhone is told with the command setNightMode
 * {params: {nightMode: bool}} on the event connection, once it is up and whenever the value changes (checked once a
 * second, airplay_night_poll from nbt_carplay's watch thread), as ChairPlay (GPL-3.0, upstream AirPlaySession
 * setNightMode: a pending value sent when the event channel is ready) does; /info declares the automatic UI and map
 * appearance it needs (the display's uiAppearance* / mapAppearance* keys). Not car-tested here. */
#define COLOR_SCHEME_FILE "/var/opt/hmi/data/rw/NbtAppleCarplayRT/color-scheme"
#define HEADLIGHTS_FILE "/fs/ram3/nbt-cp-headlights"
static int g_night_told = -1;   /* what the iPhone was told on this event connection; -1 nothing yet */

/* 1 night, 0 day, -1 unknown (Automatic without the headlights' value: the iPhone keeps its own) */
static int night_wanted(const char** why)
{
    char b[96];
    int n = file_read(COLOR_SCHEME_FILE, b, sizeof(b) - 1);
    const char* p;
    if (n > 0) {
        b[n] = 0;
        if (!strncmp(b, "night", 5)) { *why = "Color scheme: Night"; return 1; }
        if (!strncmp(b, "day", 3)) { *why = "Color scheme: Day"; return 0; }
    }
    n = file_read(HEADLIGHTS_FILE, b, sizeof(b) - 1);
    if (n <= 0)
        return -1;
    b[n] = 0;
    p = strstr(b, "\"headlights\":");
    if (!p || p[13] < '0' || p[13] > '9')
        return -1;
    *why = "Automatic, the headlights";
    return atoi(p + 13) != 0;
}

void airplay_night_poll(void)
{
    static long long next;
    const char* why = "";
    struct bp* p;
    int n;
    if (ms_now() < next)
        return;
    next = ms_now() + 1000;
    if (!airplay_connected()) {
        g_night_told = -1;   /* a new event connection is told again */
        return;
    }
    n = night_wanted(&why);
    if (n < 0 || n == g_night_told)
        return;
    p = bp_dict();
    bp_set(p, "nightMode", bp_bool(n));
    send_simple("setNightMode", p);
    g_night_told = n;
    say("airplay: night mode %s (%s)", n ? "on" : "off", why);
}

/* the current session's event messages the iPhone has not answered yet (cp_input.c holds turns while it is behind) */
int airplay_event_backlog(void)
{
    int r = 0;
    pthread_mutex_lock(&g_m);
    if (g_cur && g_cur->ev_s >= 0)
        r = (int)(g_cur->ev_cseq - g_cur->ev_answered);
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_connected(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_cur && g_cur->ev_s >= 0;
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_sessions(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_sessions;
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_open(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_open;
    pthread_mutex_unlock(&g_m);
    return r;
}

int airplay_active(void)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_cur != 0;
    pthread_mutex_unlock(&g_m);
    return r;
}

void airplay_wireless(const struct iap2_carplay* cp)
{
    g_wireless = cp;
}

/* ---- the car's Bluetooth off for the iPhone (disableBluetooth) ---- */

#define BT_OFF_FLAG "/fs/ram3/nbt-cp-bt-off"   /* nbt_knob: the NBT's Bluetooth off for this address */
static int g_cmd_link;   /* iAP2 over iAPSendMessage commands runs (below; g_tun.m) */

static void bt_off(const char* id)
{
    char text[40];
    snprintf(text, sizeof(text), "%s\n", id);
    flag_set(BT_OFF_FLAG, text);
}

/* cp_iap2.c: the tunnel's iAP2 is authenticated (local wireless: iAP2 now runs over Wi-Fi) */
void airplay_tunnel_ready(void)
{
    say("airplay: iAP2 runs over AirPlay (%s)", g_cmd_link ? "iAPSendMessage commands" : "stream 130");
}

/* ---- wireless: the iAP2 tunnel (stream 130) ---- */

static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int listen_s, s, on, ended;
    struct cipher k;
    unsigned char raw[1 << 16], plain[1 << 17], q[1 << 17];
    unsigned rawn, plainn, qn;
    pthread_t t;
    int c_made;   /* c is made (on CLOCK_MONOTONIC) by the first tunnel_open, before anything waits on it */
} g_tun = {.m = PTHREAD_MUTEX_INITIALIZER, .listen_s = -1, .s = -1};

static int tunnel_write(void* ctx, const unsigned char* b, unsigned n)
{
    struct bp *c = bp_dict(), *p;
    (void)ctx;
    bp_set(c, "type", bp_str("iAPSendMessage"));
    p = bp_set(c, "params", bp_dict());
    bp_set(p, "data", bp_data(b, n));
    return event_send(c) ? -1 : 0;
}

static int tunnel_read(void* ctx, unsigned char* b, unsigned n, unsigned ms)
{
    struct timespec t;
    int r;
    (void)ctx;
    deadline_mono(&t, ms);   /* g_tun.c waits on CLOCK_MONOTONIC (tunnel_open) */
    pthread_mutex_lock(&g_tun.m);
    while (!g_tun.qn && !g_tun.ended && !g_stop)
        if (pthread_cond_timedwait(&g_tun.c, &g_tun.m, &t))
            break;
    if (g_tun.qn) {
        r = (int)(g_tun.qn < n ? g_tun.qn : n);
        memcpy(b, g_tun.q, (unsigned)r);
        memmove(g_tun.q, g_tun.q + r, g_tun.qn - (unsigned)r);
        g_tun.qn -= (unsigned)r;
    } else
        r = g_tun.ended ? -1 : 0;
    pthread_mutex_unlock(&g_tun.m);
    return r;
}

static const struct iap2_io TUNNEL_IO = {tunnel_write, tunnel_read, 0};

static void* tunnel_link(void* arg)
{
    (void)arg;
    say("airplay: iAP2 over the tunnel starts");
    iap2_run(&TUNNEL_IO, g_wireless, IAP2_TUNNEL);
    return 0;
}

/* iAP2 over AirPlay commands, without stream 130 (local wireless). An iPhone that can carry iAP2 in stream 130 says
 * so with iAPChannel in its SETUP features (OpenXPlay-DiPlay PR #8); this one does not (car 2026-12-15, build 21H221:
 * no stream 130, with Bluetooth kept or not). Factory head units with an older AirPlay (Honda Display Audio 320.17.4,
 * harbour-sailplay PR #1; Audi MH2p 320.17.1, MHI2-wirelessCarPlay issue #2) carry iAP2 as iAPSendMessage in both
 * directions: ours on the event connection (tunnel_write, as for stream 130), the iPhone's as POST /command
 * iAPSendMessage {data}, which goes into the same queue tunnel_read takes from. Started on disableBluetooth when the
 * iPhone did not offer iAPChannel, or by the iPhone's first iAPSendMessage. Not car-tested. */
static int g_iphone_iap_channel;  /* the iPhone offered iAPChannel in its first SETUP */

static void command_link_start(const char* why)
{
    pthread_t t;
    pthread_mutex_lock(&g_tun.m);
    if (g_cmd_link || g_tun.on) {
        pthread_mutex_unlock(&g_tun.m);
        return;
    }
    if (!g_tun.c_made) {
        cond_init_mono(&g_tun.c);
        g_tun.c_made = 1;
    }
    g_tun.qn = 0;
    g_tun.ended = 0;
    g_cmd_link = 1;
    pthread_mutex_unlock(&g_tun.m);
    say("airplay: iAP2 over iAPSendMessage commands (no stream 130): %s", why);
    if (pthread_create(&t, 0, tunnel_link, 0)) {
        say("airplay: iAP2 over commands: no thread");
        pthread_mutex_lock(&g_tun.m);
        g_cmd_link = 0;
        pthread_mutex_unlock(&g_tun.m);
    } else
        pthread_detach(t);
}

/* POST /command iAPSendMessage {data}: the iPhone's iAP2 bytes */
static void command_link_input(const struct bp* params)
{
    static unsigned logged;
    const struct bp* d = params ? bp_get(params, "data") : 0;
    if (!d || d->type != BP_DATA || !d->n)
        return;
    if (logged < 3) {
        ++logged;
        say("airplay: iAPSendMessage from the iPhone (%u bytes)", d->n);
    }
    if (!g_cmd_link && !g_tun.on) {
        if (!g_opt.wireless_local)
            return;
        command_link_start("the iPhone sent iAP2 first");
    }
    pthread_mutex_lock(&g_tun.m);
    if (g_tun.qn + d->n <= sizeof(g_tun.q)) {
        memcpy(g_tun.q + g_tun.qn, d->d, d->n);
        g_tun.qn += d->n;
    } else
        say("airplay: iAP2 over commands: queue full, %u bytes dropped", d->n);
    pthread_cond_signal(&g_tun.c);
    pthread_mutex_unlock(&g_tun.m);
}

/* the packages' "comm" bodies into the queue for tunnel_read; -1 = broken */
static int tunnel_packages(void)
{
    unsigned at = 0;
    while (g_tun.plainn - at >= 32) {
        const unsigned size = get32(g_tun.plain + at);
        if (size < 32 || size > sizeof(g_tun.plain))
            return -1;
        if (g_tun.plainn - at < size)
            break;
        if (get32(g_tun.plain + at + 16) == 0x636f6d6du) {   /* "comm" */
            pthread_mutex_lock(&g_tun.m);
            if (g_tun.qn + size - 32 <= sizeof(g_tun.q)) {
                memcpy(g_tun.q + g_tun.qn, g_tun.plain + at + 32, size - 32);
                g_tun.qn += size - 32;
            } else
                say("airplay: iAP2 tunnel: queue full, %u bytes dropped", size - 32);
            pthread_cond_signal(&g_tun.c);
            pthread_mutex_unlock(&g_tun.m);
        }
        at += size;
    }
    memmove(g_tun.plain, g_tun.plain + at, g_tun.plainn - at);
    g_tun.plainn -= at;
    return 0;
}

static void* tunnel_thread(void* arg)
{
    struct net_addr peer;
    pthread_t link;
    int c = -1, link_on = 0;
    long long until = ms_now() + 30000;
    (void)arg;
    while (!g_tun.ended && !g_stop && ms_now() < until) {
        c = net_accept(g_tun.listen_s, &peer, 1000);
        if (c >= 0 || c == -1)
            break;
    }
    if (c < 0) {
        say("airplay: the iPhone did not connect to the iAP2 tunnel");
        goto out;
    }
    g_tun.s = c;
    say("airplay: iAP2 tunnel connected");
    link_on = !pthread_create(&link, 0, tunnel_link, 0);
    while (!g_tun.ended && !g_stop) {
        const int r = net_recv(c, g_tun.raw + g_tun.rawn, (int)(sizeof(g_tun.raw) - g_tun.rawn), 1000);
        if (r == -2)
            continue;
        if (r <= 0) {
            say("airplay: the iPhone closed the iAP2 tunnel");
            break;
        }
        g_tun.rawn += (unsigned)r;
        if (open_frames(&g_tun.k, g_tun.raw, &g_tun.rawn, g_tun.plain, &g_tun.plainn, sizeof(g_tun.plain)) ||
            tunnel_packages()) {
            say("airplay: iAP2 tunnel: unreadable data");
            break;
        }
    }
out:
    pthread_mutex_lock(&g_tun.m);
    g_tun.ended = 1;
    pthread_cond_broadcast(&g_tun.c);
    pthread_mutex_unlock(&g_tun.m);
    if (link_on)
        pthread_join(link, 0);
    return 0;
}

static void tunnel_close(void)
{
    if (!g_tun.on)
        return;
    pthread_mutex_lock(&g_tun.m);
    g_tun.ended = 1;
    pthread_cond_broadcast(&g_tun.c);
    pthread_mutex_unlock(&g_tun.m);
    pthread_join(g_tun.t, 0);
    net_close(g_tun.s);
    net_close(g_tun.listen_s);
    g_tun.s = g_tun.listen_s = -1;
    g_tun.on = 0;
}

/* SETUP of stream 130: a port for the iPhone and the thread that reads it; 0 = the port in *port */
static int tunnel_open(const struct session* s, unsigned long long seed, unsigned short* port)
{
    char salt[64];
    tunnel_close();
    if (!g_tun.c_made) {
        cond_init_mono(&g_tun.c);
        g_tun.c_made = 1;
    }
    g_tun.listen_s = net_tcp_listen(0, port);
    if (g_tun.listen_s < 0)
        return -1;
    memset(&g_tun.k, 0, sizeof(g_tun.k));
    snprintf(salt, sizeof(salt), "DataStream-Salt%llu", seed);
    hkdf512(s->shared, 32, salt, "DataStream-Output-Encryption-Key", g_tun.k.key_read, 32);
    g_tun.rawn = g_tun.plainn = g_tun.qn = 0;
    g_tun.ended = 0;
    g_tun.s = -1;
    if (pthread_create(&g_tun.t, 0, tunnel_thread, 0)) {
        net_close(g_tun.listen_s);
        g_tun.listen_s = -1;
        return -1;
    }
    g_tun.on = 1;
    return 0;
}

/* ---- timing: 32-byte packets, 210 request / 211 answer, timestamps at 8 (origin), 16 (receive), 24 (transmit) ---- */

static pthread_mutex_t g_clock = PTHREAD_MUTEX_INITIALIZER;
static long long g_offset_ns;   /* the iPhone's clock minus ours */
static int g_synced;
static long long g_wall_ns;     /* the wall clock minus CLOCK_MONOTONIC, taken once */
static int g_wall_taken;

/* Our NTP time (timing answers, /feedback): CLOCK_MONOTONIC (2026-12-03; before, CLOCK_REALTIME: the car sets its wall
 * clock while running, and a jump shifted every timestamp until the offset caught up), started at the wall clock's
 * value the first time it is read, so it still reads as an NTP date and runs on without a jump. As the GPL fork of
 * this code ("Modified by OrpheeGT") did. Not car-tested. */
static unsigned long long ntp_now(void)
{
    struct timespec t;
    long long ns;
    clock_gettime(CLOCK_MONOTONIC, &t);
    pthread_mutex_lock(&g_clock);
    if (!g_wall_taken) {
        struct timespec w;
        clock_gettime(CLOCK_REALTIME, &w);
        g_wall_ns = ((long long)w.tv_sec - t.tv_sec) * 1000000000LL + (w.tv_nsec - t.tv_nsec);
        g_wall_taken = 1;
    }
    ns = (long long)t.tv_sec * 1000000000LL + t.tv_nsec + g_wall_ns + g_offset_ns;
    pthread_mutex_unlock(&g_clock);
    {
        const unsigned long long sec = (unsigned long long)(ns / 1000000000LL) + 2208988800ULL;
        const unsigned long long frac = ((unsigned long long)(ns % 1000000000LL) << 32) / 1000000000ULL;
        return sec << 32 | frac;
    }
}

static void put_ntp(unsigned char* p, unsigned long long v)
{
    put32(p, (unsigned)(v >> 32));
    put32(p + 4, (unsigned)v);
}

static unsigned long long get_ntp(const unsigned char* p)
{
    return (unsigned long long)get32(p) << 32 | get32(p + 4);
}

static double ntp_seconds(long long d)
{
    return (double)d / 4294967296.0;
}

static unsigned long long g_pending_t1;
static double g_best_rtt = 1e9, g_best_offset;
static int g_picks;

static void timing_answer(const unsigned char* m)
{
    const unsigned long long t4 = ntp_now(), t1 = get_ntp(m + 8), t2 = get_ntp(m + 16), t3 = get_ntp(m + 24);
    double offset, rtt;
    if (t1 != g_pending_t1)
        return;
    g_pending_t1 = 0;
    offset = (ntp_seconds((long long)(t2 - t1)) + ntp_seconds((long long)(t3 - t4))) / 2;
    rtt = ntp_seconds((long long)(t4 - t1)) - ntp_seconds((long long)(t3 - t2));
    if (rtt < 0)
        return;
    if (rtt < g_best_rtt) {
        g_best_rtt = rtt;
        g_best_offset = offset;
    }
    if (++g_picks < 2)
        return;
    g_picks = 0;
    pthread_mutex_lock(&g_clock);
    if (!g_synced || g_best_offset > 0.128 || g_best_offset < -0.128) {
        g_offset_ns += (long long)(g_best_offset * 1e9);
        if (!g_synced)
            say("airplay: clock synchronised (offset %.3f s, round trip %.1f ms)", g_best_offset, g_best_rtt * 1000);
        g_synced = 1;
    } else
        g_offset_ns += (long long)(g_best_offset * 1e9 / 8);
    pthread_mutex_unlock(&g_clock);
    g_best_rtt = 1e9;
}

static void* timing_rx(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char m[128], a[32];
    struct net_addr from;
    while (!s->closing && !g_stop) {
        const int n = net_recvfrom(s->ntp_s, m, sizeof(m), 1000, &from);
        if (n == -2)
            continue;
        if (n < 0)
            break;
        if (n < 32)
            continue;
        if (m[1] == 210) {   /* a request: answered */
            memset(a, 0, sizeof(a));
            a[0] = 0x80;
            a[1] = 211;
            put16(a + 2, 7);
            memcpy(a + 8, m + 24, 8);
            put_ntp(a + 16, ntp_now());
            put_ntp(a + 24, ntp_now());
            net_sendto(s->ntp_s, a, 32, &from);
        } else if (m[1] == 211)
            timing_answer(m);
    }
    return 0;
}

static void* timing_tx(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char m[32];
    struct net_addr to = s->peer;
    to.port = s->ntp_peer_port;
    while (!s->closing && !g_stop) {
        memset(m, 0, sizeof(m));
        m[0] = 0x80;
        m[1] = 210;
        put16(m + 2, 7);
        g_pending_t1 = ntp_now();
        put_ntp(m + 24, g_pending_t1);
        net_sendto(s->ntp_s, m, 32, &to);
        sleep_ms(1000);
    }
    return 0;
}

/* ---- SETUP ---- */

static int is_current(const struct session* s)
{
    int r;
    pthread_mutex_lock(&g_m);
    r = g_cur == s;
    pthread_mutex_unlock(&g_m);
    return r;
}

static void stream_key(const struct session* s, unsigned long long connection, const char* label, unsigned char key[32])
{
    char salt[64];
    snprintf(salt, sizeof(salt), "DataStream-Salt%llu", connection);
    hkdf512(s->shared, 32, salt, label, key, 32);
}

static void setup_session(struct session* s, const struct bp* d, struct response* a)
{
    struct bp *answer = bp_dict(), *features;
    const struct bp* asked = bp_get(d, "features");
    unsigned short ev_port = 0, ntp_port = 0;
    unsigned i;
    const char* name = bp_text(d, "name");
    const char* model = bp_text(d, "model");
    if (name || model)
        say("airplay: iPhone \"%s\" (%s, %s)", name ? name : "?", model ? model : "?",
            bp_text(d, "deviceID") ? bp_text(d, "deviceID") : "?");
    s->ntp_peer_port = (unsigned short)bp_num_or(d, "timingPort", 0);
    if (s->ev_listen < 0) {
        s->ev_listen = net_tcp_listen(0, &ev_port);
        if (s->ev_listen >= 0 && !pthread_create(&s->ev_thread, 0, event_thread, s))
            s->ev_thread_on = 1;
    }
    if (s->ntp_s < 0) {
        s->ntp_s = net_udp(0, &ntp_port);
        if (s->ntp_s >= 0 && !pthread_create(&s->ntp_rx, 0, timing_rx, s)) {
            s->ntp_on = 1;   /* answers the iPhone's requests */
            if (s->ntp_peer_port && !pthread_create(&s->ntp_tx, 0, timing_tx, s))
                s->ntp_on = 2;   /* and asks it every second */
        }
    }
    bp_set(answer, "timingPort", bp_int(ntp_port));
    bp_set(answer, "eventPort", bp_int(ev_port));
    if (bp_num_or(d, "keepAliveLowPower", 0) && s->keepalive_s < 0) {
        unsigned short kp = 0;
        s->keepalive_s = net_udp(0, &kp);   /* never read: what comes is dropped once its queue is full */
        bp_set(answer, "keepAlivePort", bp_int(kp));
    }
    features = bp_set(answer, "enabledFeatures", bp_array());
    /* local wireless: iAP2 moves into this session (stream 130) when we enable iAPChannel, which the iPhone does not
     * propose itself (car 2026-12-15: without it no stream 130 came, and iAP2 stayed on the car's Bluetooth); as
     * ChairPlay (GPL-3.0, read as the reference) does. The board keeps iAP2 on its own Bluetooth, as tested. */
    if (g_opt.wireless_local)
        bp_add(features, bp_str("iAPChannel"));
    {   /* the AltScreen: decided here, /info follows (ChairPlay enables it here too): with the Waze arrows on and the
         * iPhone offering it */
        int offered = 0;
        for (i = 0; asked && asked->type == BP_ARRAY && i < asked->n; ++i)
            offered |= asked->items[i]->type == BP_STR && !strcmp(asked->items[i]->s, "altScreen");
        s->alt_on = offered && alt_wanted();
        s->alt_decided = 1;
        g_alt = s->alt_on;
        if (g_alt)
            bp_add(features, bp_str("altScreen"));
        say("airplay: AltScreen %s", g_alt ? "enabled" : !offered ? "not offered by the iPhone" : "not wanted (Waze arrows off)");
    }
    if (asked && asked->type == BP_ARRAY)
        for (i = 0; i < asked->n; ++i) {
            if (asked->items[i]->type == BP_STR && !strcmp(asked->items[i]->s, "viewAreas"))
                bp_add(features, bp_str("viewAreas"));
            if (asked->items[i]->type == BP_STR && !strcmp(asked->items[i]->s, "iAPChannel"))
                g_iphone_iap_channel = 1;
        }
    if (g_opt.wireless_local)
        say("airplay: the iPhone %s iAPChannel (iAP2 in stream 130)%s", g_iphone_iap_channel ? "offers" : "does not offer",
            g_iphone_iap_channel ? "" : ": iAP2 over iAPSendMessage commands after disableBluetooth");
    log_plist("SETUP answer", answer);
    plist_answer(a, answer);
}

static void setup_streams(struct session* s, const struct bp* list, struct response* a)
{
    struct bp *answer, *streams;
    unsigned i;
    if (!is_current(s)) {   /* an older session would close the current one's screen and sound */
        say("airplay: SETUP of streams from a session that is not the current one: refused");
        a->status = 403;
        return;
    }
    answer = bp_dict();
    streams = bp_set(answer, "streams", bp_array());
    for (i = 0; i < list->n; ++i) {
        const struct bp* st = list->items[i];
        const long long type = bp_num_or(st, "type", -1);
        const struct bp* idv = bp_get(st, "streamConnectionID");
        const unsigned long long connection = idv && idv->type == BP_INT ? idv->u : 0;
        unsigned char key[32];
        if (!s->have_shared) {
            say("airplay: SETUP of a stream before pair-verify");
            break;
        }
        stream_key(s, connection, "DataStream-Output-Encryption-Key", key);
        if (type == 110) {
            unsigned short port = 0;
            if (screen_open(key, &port))
                continue;
            s->screen = 1;
            {
                struct bp* e = bp_add(streams, bp_dict());
                bp_set(e, "type", bp_int(110));
                bp_set(e, "dataPort", bp_int(port));
            }
            say("airplay: screen stream on port %u", port);
            if (g_opt.wireless)   /* wired: RECORD and its stage came first (cp.h) */
                cp_step(STEP_SCREEN, "CarPlay: setting up the screen");
        } else if (type == 111 && g_alt) {   /* the AltScreen: its turn card for the cluster (cp_alt.c) */
            unsigned short port = 0;
            if (alt_open(key, &port))
                continue;
            s->alt = 1;
            {
                struct bp* e = bp_add(streams, bp_dict());
                bp_set(e, "type", bp_int(111));
                bp_set(e, "dataPort", bp_int(port));
            }
            say("airplay: AltScreen stream on port %u", port);
        } else if (type >= 100 && type <= 102) {
            unsigned short dp = 0, cport = 0;
            const char* audio_type = bp_text(st, "audioType");
            const unsigned long long fmt = (unsigned long long)bp_num_or(st, "audioFormat", 0);
            if (!g_opt.audio ||
                audio_stream_open((int)type, audio_type ? audio_type : "default", fmt, connection, key, &dp, &cport))
                continue;
            audio_stream_control((int)type, (unsigned short)bp_num_or(st, "controlPort", 0));
            s->audio[type - 100] = 1;
            {
                struct bp* e = bp_add(streams, bp_dict());
                bp_set(e, "type", bp_int(type));
                bp_set(e, "dataPort", bp_int(dp));
                bp_set(e, "controlPort", bp_int(cport));
                bp_set(e, "streamConnectionID", bp_uint(connection));
            }
            /* the microphone: the iPhone gives its port in the main audio stream's SETUP */
            if (type == 100 && g_opt.mic && bp_num_or(st, "dataPort", 0) > 0) {
                int ch = 1, codec = 0, rate = 0;
                s->mic_to = s->peer;
                s->mic_to.port = (unsigned short)bp_num_or(st, "dataPort", 0);
                stream_key(s, connection, "DataStream-Input-Encryption-Key", s->mic_key);
                audio_format(fmt, &codec, &rate, &ch);
                s->mic_codec = codec;
                s->mic_rate = rate;
                s->mic_channels = ch;
                s->mic_frames = (int)bp_num_or(st, "framesPerPacket", 0);
                s->mic_call = audio_type && !strcmp(audio_type, "telephony");
                s->mic_pending = 1;
            }
        } else if (type == 130 && g_wireless && !g_cmd_link && bp_text(st, "clientTypeUUID") &&
                   !strcasecmp(bp_text(st, "clientTypeUUID"), IAP_STREAM_UUID)) {
            const struct bp* sv = bp_get(st, "seed");
            unsigned short port = 0;
            if (tunnel_open(s, sv && sv->type == BP_INT ? sv->u : 0, &port))
                continue;
            s->tunnel = 1;
            {
                struct bp* e = bp_add(streams, bp_dict());
                bp_set(e, "type", bp_int(130));
                bp_set(e, "streamID", bp_int(1));
                bp_set(e, "dataPort", bp_int(port));
                if (idv)
                    bp_set(e, "streamConnectionID", bp_uint(connection));
            }
            say("airplay: iAP2 tunnel on port %u", port);
        } else
            say("airplay: stream type %lld not offered", type);
    }
    log_plist("SETUP streams answer", answer);
    plist_answer(a, answer);
    if (s->screen)
        cp_reached(STOP_AIRPLAY);
}

static void teardown(struct session* s, const struct bp* d)
{
    const struct bp* list = bp_get(d, "streams");
    unsigned i;
    if (!is_current(s)) {
        say("airplay: TEARDOWN from a session that is not the current one: ignored");
        return;
    }
    if (!list || list->type != BP_ARRAY || !list->n) {
        say("airplay: TEARDOWN of everything");
        screen_close();
        alt_close();
        s->alt = 0;
        audio_stream_close(-1);
        mic_stop();
        if (s->tunnel)
            tunnel_close();
        s->screen = s->tunnel = 0;
        memset(s->audio, 0, sizeof(s->audio));
        return;
    }
    for (i = 0; i < list->n; ++i) {
        const long long type = bp_num_or(list->items[i], "type", -1);
        say("airplay: TEARDOWN of stream %lld", type);
        if (type == 110) {
            screen_close();
            s->screen = 0;
        } else if (type == 111) {
            alt_close();
            s->alt = 0;
        } else if (type == 130 && s->tunnel) {
            tunnel_close();
            s->tunnel = 0;
        } else if (type >= 100 && type <= 102) {
            if (type == 100)
                mic_stop();
            audio_stream_close((int)type);
            s->audio[type - 100] = 0;
        }
    }
}

/* modesChanged: who owns the screen and the sound; the speech state (Siri) for nbt_knob (nbt-cp-voice) */
static void handle_command(struct session* s, const struct bp* body)
{
    const char* type = bp_text(body, "type");
    const struct bp* params = bp_get(body, "params");
    (void)s;
    if (!type)
        return;
    if (!strcmp(type, "iAPSendMessage")) {   /* iAP2 bytes, not logged one by one */
        command_link_input(params);
        return;
    }
    log_plist("command", body);
    if (!strcmp(type, "modesChanged") && params) {
        const struct bp* states = bp_get(params, "appStates");
        const struct bp* resources = bp_get(params, "resources");
        unsigned i;
        if (states && states->type == BP_ARRAY)
            for (i = 0; i < states->n; ++i)
                if (bp_num_or(states->items[i], "appStateID", -1) == 1) {
                    const long long mode = bp_num_or(states->items[i], "speechMode", -1);
                    if (mode == 1 || mode == 2)
                        flag_set("/fs/ram3/nbt-cp-voice", 0);
                    else
                        flag_clear("/fs/ram3/nbt-cp-voice");
                }
        if (resources && resources->type == BP_ARRAY)
            for (i = 0; i < resources->n; ++i)
                if (bp_num_or(resources->items[i], "resourceID", -1) == 2 &&
                    bp_num_or(resources->items[i], "entity", -1) == 1)
                    audio_main_audio_active();
    } else if (!strcmp(type, "disableBluetooth") && params) {
        /* the iPhone's own Bluetooth address: nbt_knob turns the NBT's Bluetooth audio off for it while the file
         * exists (native_service removes it when the session ends), so after a call the music stays with CarPlay.
         * Local wireless: this also ends iAP2 over the car's Bluetooth (/dev/IAP1, car 2026-12-15: closed 0.4 s
         * after nbt_knob's selection 00), so iAP2 has to come back in the tunnel (iAPChannel in the SETUP answer).
         * Car 2026-12-15: with iAPChannel and Bluetooth kept, this iPhone opened no tunnel; DiPlay #1178 saw the
         * tunnel come after the Bluetooth link had closed, so Bluetooth goes at once here too. */
        const char* id = bp_text(params, "deviceID");
        if (id && strlen(id) == 17) {
            bt_off(id);
            if (g_opt.wireless_local) {
                say("airplay: disableBluetooth for %s: the car's Bluetooth off now; iAP2 has to come back over "
                    "AirPlay", id);
                if (!g_iphone_iap_channel)
                    command_link_start("the iPhone offered no iAPChannel");
            }
        }
    } else if (!strcmp(type, "requestUI")) {   /* the car's icon pressed (oem_icon): the car's action, nbt_knob */
        const char* url = params ? bp_text(params, "url") : 0;
        flag_set("/fs/ram3/nbt-cp-oem", "carplay\n");
        say("airplay: the iPhone asks for the car's own screen (requestUI%s%s): the car's icon", url ? " " : "",
            url ? url : "");
    } else if (!strcmp(type, "requestViewArea") && params) {
        struct bp* p = bp_dict();
        bp_set(p, "uuid", bp_str(MAIN_UUID));
        bp_set(p, "viewAreaIndex", bp_int(0));
        bp_set(p, "adjacentViewAreas", bp_array());
        bp_set(p, "animationDurationMillis", bp_int(0));
        send_simple("updateViewArea", p);
    }
}

/* ---- requests on the control connection ---- */

static void handle(struct session* s, const struct request* q, struct response* a)
{
    a->status = 200;
    if (!strcmp(q->method, "SETUP")) {
        struct bp* d = bp_decode(q->body, q->body_n);
        const struct bp* streams = bp_get(d, "streams");
        if (!d) {
            a->status = 400;
            return;
        }
        log_plist("SETUP", d);
        if (streams && streams->type == BP_ARRAY)
            setup_streams(s, streams, a);
        else
            setup_session(s, d, a);
        bp_free(d);
        return;
    }
    if (!strcmp(q->method, "RECORD")) {
        say("airplay: RECORD");
        cp_step(STEP_PICTURE, "CarPlay: waiting for the picture");   /* nbt_knob opens CarPlay at this text (resume.cpp) */
        return;
    }
    if (!strcmp(q->method, "TEARDOWN")) {
        struct bp* d = bp_decode(q->body, q->body_n);
        teardown(s, d);
        bp_free(d);
        return;
    }
    if (strstr(q->path, "/pair-setup")) {
        pair_setup(s, q, a);
        return;
    }
    if (strstr(q->path, "/pair-verify")) {
        pair_verify(s, q, a);
        return;
    }
    if (strstr(q->path, "/auth-setup")) {
        auth_setup(q, a);
        return;
    }
    if (strstr(q->path, "/info")) {
        struct bp* info = info_plist(s);
        say("airplay: /info (%ux%u, view %ux%u, %u fps, %s-hand drive)", g_opt.width, g_opt.height, g_opt.width,
            g_opt.view_height > 0 && g_opt.view_height <= g_opt.height ? g_opt.view_height : g_opt.height, g_opt.fps,
            g_opt.right_hand_drive ? "right" : "left");
        plist_answer(a, info);
        return;
    }
    if (!strcmp(q->method, "POST") && strstr(q->path, "/command")) {
        struct bp* d = bp_decode(q->body, q->body_n);
        handle_command(s, d);
        bp_free(d);
        return;
    }
    if (!strcmp(q->method, "POST") && strstr(q->path, "/feedback")) {
        struct bp *d = bp_dict(), *streams = bp_set(d, "streams", bp_array());
        audio_feedback(streams, ntp_now());
        if (streams->n)
            plist_answer(a, d);
        else
            bp_free(d);
        return;
    }
    say("airplay: %s %s (%u bytes): answered 200", q->method, q->path, q->body_n);
}

static int send_answer(struct session* s, const struct request* q, struct response* a)
{
    unsigned n, wn;
    unsigned char* wire = build_response(q, a, &n);
    int r = -1;
    free(a->body);
    if (!wire)
        return -1;
    if (s->encrypted) {
        unsigned char* sealed = seal_frames(&s->c, wire, n, &wn);
        if (sealed) {
            r = net_send(s->s, sealed, (int)wn);
            free(sealed);
        }
    } else
        r = net_send(s->s, wire, (int)n);
    free(wire);
    if (s->encrypt_next) {
        s->encrypt_next = 0;
        s->encrypted = 1;
    }
    return r;
}

static void session_end(struct session* s)
{
    int current;
    s->closing = 1;
    pthread_mutex_lock(&g_m);
    if (g_open > 0)
        --g_open;
    current = g_cur == s;
    if (current)
        g_cur = 0;
    pthread_mutex_unlock(&g_m);
    if (current) {   /* only the session they belong to ends them (see g_cur) */
        mic_stop();
        screen_close();
        alt_close();
        audio_stream_close(-1);
    }
    if (s->tunnel)
        tunnel_close();
    if (s->ev_thread_on)
        pthread_join(s->ev_thread, 0);
    net_close(s->ev_listen);
    if (s->ntp_on) {
        pthread_join(s->ntp_rx, 0);
        if (s->ntp_on == 2)
            pthread_join(s->ntp_tx, 0);
    }
    net_close(s->ntp_s);
    net_close(s->keepalive_s);
    net_close(s->s);
    flag_clear("/fs/ram3/nbt-cp-voice");
}

static void* session_thread(void* arg)
{
    struct session* s = (struct session*)arg;
    unsigned char* raw = s->raw;
    unsigned char* plain = s->plain;
    unsigned rn = 0, pn = 0;
    long long heard = ms_now();   /* the iPhone's last bytes on this connection */
    char peer[80];
    say("airplay: connection from %s", net_text(&s->peer, peer, sizeof(peer)));
    pthread_mutex_lock(&g_m);
    ++g_sessions;   /* g_cur: at pair-verify */
    ++g_open;
    pthread_mutex_unlock(&g_m);
    while (!g_stop) {
        struct request q;
        int used;
        const int r = net_recv(s->s, s->encrypted ? raw + rn : plain + pn,
                               (int)(s->encrypted ? sizeof(s->raw) - rn : sizeof(s->plain) - pn), 1000);
        if (r == -2)
            continue;
        if (r <= 0) {   /* who ended it, and was it waiting on us (car 2026-12-18: ends mid-picture, no reason seen) */
            const char* why = r ? strerror(errno) : "closed by it";
            pthread_mutex_lock(&g_m);
            say("airplay: the iPhone closed the connection (%s, %lld ms after its last message, %u event messages "
                "unanswered)", why, ms_now() - heard, s->ev_cseq - s->ev_answered);
            pthread_mutex_unlock(&g_m);
            break;
        }
        heard = ms_now();
        if (s->encrypted) {
            rn += (unsigned)r;
            if (open_frames(&s->c, raw, &rn, plain, &pn, sizeof(s->plain))) {
                say("airplay: control frame not authentic");
                break;
            }
        } else
            pn += (unsigned)r;
        while ((used = parse_request(plain, pn, &q)) > 0) {
            struct response a;
            memset(&a, 0, sizeof(a));
            if (!strstr(q.path, "/feedback"))
                say("airplay: <- %s %s (%u bytes)", q.method, q.path, q.body_n);
            handle(s, &q, &a);
            if (send_answer(s, &q, &a))
                break;
            if (s->mic_pending) {   /* after the SETUP answer, as xcertplay */
                s->mic_pending = 0;
                mic_start(&s->mic_to, s->mic_key, s->mic_codec, s->mic_rate, s->mic_channels, MIC_PAYLOAD_TYPE,
                          s->mic_frames, s->mic_call);
            }
            memmove(plain, plain + used, pn - (unsigned)used);
            pn -= (unsigned)used;
        }
        if (used < 0) {
            say("airplay: unreadable request");
            break;
        }
    }
    session_end(s);
    pthread_mutex_lock(&g_m);   /* an event_send still on this session (at most EV_SEND_MS) */
    while (s->ev_busy)
        pthread_cond_wait(&g_ev_idle, &g_m);
    pthread_mutex_unlock(&g_m);
    /* the secrets (SRP, K, the shared secret, the control / event / microphone keys) are wiped before the memory goes
     * back (2026-12-03, as the GPL fork of this code did); the buffers after them are not */
    mbedtls_platform_zeroize(s, offsetof(struct session, raw));
    free(s);
    say("airplay: session over");
    return 0;
}

static int g_listen = -1;

static void* listen_thread(void* arg)
{
    (void)arg;
    while (!g_stop) {
        struct net_addr peer;
        const int c = net_accept(g_listen, &peer, 1000);
        struct session* s;
        pthread_t t;
        if (c == -2)
            continue;
        if (c < 0) {
            sleep_ms(200);
            continue;
        }
        cp_reached(STOP_NET);   /* the network works: the iPhone reached us */
        if (g_opt.wireless)   /* wired: 0.1 s before the next stage (cp.h) */
            cp_step(STEP_NETWORK, "CarPlay: iPhone connected");
        s = (struct session*)calloc(1, sizeof(*s));
        if (!s) {
            net_close(c);
            continue;
        }
        s->s = c;
        s->peer = peer;
        s->ev_listen = s->ev_s = s->ntp_s = s->keepalive_s = -1;
        if (pthread_create(&t, 0, session_thread, s)) {
            net_close(c);
            free(s);
            continue;
        }
        pthread_detach(t);
    }
    return 0;
}

int airplay_start(unsigned short port)
{
    pthread_t t;
    unsigned short bound = 0;
    g_listen = net_tcp_listen(port, &bound);
    if (g_listen < 0) {
        say("airplay: port %u not available", port);
        return -1;
    }
    if (pthread_create(&t, 0, listen_thread, 0))
        return -1;
    pthread_detach(t);
    srp_ahead();
    say("airplay: listening on port %u", bound);
    return 0;
}

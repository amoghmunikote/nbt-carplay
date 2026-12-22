// What the cp_airplay*.c files share among themselves (cp.h is the interface for the rest of nbt_carplay).
#ifndef AIRPLAY_INTERNAL_H
#define AIRPLAY_INTERNAL_H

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
 */
#include "../../common/nbt_paths.h"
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
extern unsigned char g_seed[32], g_secret[64], g_public[32];
extern char g_pairing_id[40], g_public_hex[65];
int airplay_identity(void);
const char* airplay_pairing_id(void);
unsigned long long airplay_features(void);
const char* airplay_public_hex(void);

#define MAX_PAIRINGS 16
const unsigned char* pairing_key(const char* id);
void pairing_save(const char* id, const unsigned char key[32]);
int tlv_get(const unsigned char* b, unsigned n, unsigned type, unsigned char* out, unsigned size);
void tlv_put(unsigned char* b, unsigned* at, unsigned type, const unsigned char* v, unsigned n);
void tlv_byte(unsigned char* b, unsigned* at, unsigned type, unsigned v);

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
    pthread_t ev_thread;
    int ev_thread_on;
    /* timing */
    int ntp_s;
    unsigned short ntp_peer_port;
    pthread_t ntp_rx, ntp_tx;
    int ntp_on;
    /* streams */
    int screen, audio[3], mic_pending, mic_call;
    struct net_addr mic_to;
    unsigned char mic_key[32];
    int mic_rate, mic_channels, mic_frames, mic_codec;
    int keepalive_s;
    unsigned char raw[1 << 17], plain[1 << 18];         /* control connection: received, decrypted */
    unsigned char ev_raw[1 << 16], ev_plain[1 << 16];   /* event connection */
    volatile int closing;
};
extern pthread_mutex_t g_m;
extern struct session* g_cur;
extern int g_sessions;
extern int g_open;
unsigned char* seal_frames(struct cipher* c, const unsigned char* in, unsigned n, unsigned* out_n);
int open_frames(struct cipher* c, unsigned char* buf, unsigned* bufn, unsigned char* plain, unsigned* plainn, unsigned plain_size);

/* ---- RTSP messages ---- */

struct request {
    char method[16], path[128], protocol[16];
    unsigned cseq;
    int has_cseq;
    const unsigned char* body;
    unsigned body_n;
};
int parse_request(const unsigned char* buf, unsigned n, struct request* r);

struct response {
    int status;
    const char* type;
    unsigned char* body;   /* malloc'ed or 0 */
    unsigned body_n;
};
unsigned char* build_response(const struct request* q, const struct response* a, unsigned* n);
void plist_answer(struct response* a, struct bp* v);
void log_plist(const char* what, const struct bp* v);

/* LPCM format bits (xcertplay CarPlayAudioFormats, wired): bit 2+2i mono / 3+2i stereo for 8, 16, 24, 32, 44.1 kHz,
 * 14 / 15 for 48 kHz. Assistant mono 24-48 kHz, navigation / alerts mono or stereo 44.1 / 48 kHz, telephony mono
 * 8-24 kHz, media stereo 44.1 / 48 kHz, microphone mono 8 / 16 kHz. */
#define F_ASSISTANT 0x4540ULL
#define F_NAVIGATION 0xcc00ULL
#define F_PHONE 0x54ULL
#define F_MEDIA 0x8800ULL
#define F_MEDIA_44K 0x800ULL   /* media 44.1 kHz stereo only: see media_formats() */
#define F_MIC 0x14ULL
#define F_8K_MONO 0x04ULL    /* the CarPlay-only call mode: telephony at the NAD links' rate (cp_tel.c) */
#define F_16K_MONO 0x10ULL

/* "Prefer rounded corners" (Advanced, carplay.rounded; user 2026-12-03): unticked (the default) square corners, ticked
 * CarPlay's own rounded ones. The keys are those ChairPlay (GPL-3.0, its display.corners, square by default; car-proven
 * there) sends, written here again: square = cornerMasks true in the main display's description (the screen masks its
 * corners itself, so the iPhone draws none) and no safe area in the view area when none is set; rounded = neither, a
 * full-screen safe area drawn over, which is what this code sent before (the iPhone's rounded default). A guessed
 * cornerRadius key, sent for "rounded" until now, did nothing (car 2026-12-03: rounded either way) and is gone. */

/* The car's own icon in CarPlay (user 2026-12-03): oemIconVisible, oemIconLabel and oemIcons
 * (PNG data, its size, prerendered) in /info, the keys ChairPlay (GPL-3.0) sends, written here again. Pressing it, the
 * iPhone sends requestUI (enhancedRequestCarUI is declared): nbt_knob does the car's action (/fs/ram3/nbt-cp-oem; MENU,
 * or favourite 8 with "BMW to favourite 8"). The label: the package file carplay.oem-label, else "BMW". The picture,
 * the first there is: carplay.oem-icon.png in the package (a PNG of at most 192 x 192 and 200 KB); the car's own logo
 * (oem_icon_car: the NBT's iPod logo, read from the head unit at each start; no picture is shipped); a plain round
 * one drawn here. Not car-tested. */
#define OEM_DIR "/var/opt/hmi/data/rw/NbtAppleCarplayRT/"
struct bp* info_plist(void);
void pair_setup(struct session* s, const struct request* q, struct response* a);
void pair_verify(struct session* s, const struct request* q, struct response* a);
void auth_setup(const struct request* q, struct response* a);
void handle_command(struct session* s, const struct bp* body);
void* event_thread(void* arg);
void airplay_hid(unsigned uid, const unsigned char* report, unsigned n);
void send_simple(const char* type, struct bp* params);
void airplay_siri(void);
void airplay_key_frame(void);
void airplay_request_ui(const char* url);

/* Night mode (user 2026-12-06: "Color scheme" in Advanced, color-scheme in the package: "day" / "night"; none =
 * Automatic, by the headlights: the HMI plugin writes CDS controls.headlights to
 * /fs/ram3/nbt-cp-headlights as '{"headlights":N}', 0 = day). The iPhone is told with the command setNightMode
 * {params: {nightMode: bool}} on the event connection, once it is up and whenever the value changes (checked once a
 * second, airplay_night_poll from nbt_carplay's watch thread), as ChairPlay (GPL-3.0, upstream AirPlaySession
 * setNightMode: a pending value sent when the event channel is ready) does; /info declares the automatic UI and map
 * appearance it needs (the display's uiAppearance* / mapAppearance* keys). Not car-tested here. */
#define COLOR_SCHEME_FILE NBT_SET_COLOR_SCHEME
#define HEADLIGHTS_FILE NBT_RAM_HEADLIGHTS
void airplay_night_poll(void);
int airplay_connected(void);
int airplay_sessions(void);
int airplay_open(void);
int airplay_active(void);
unsigned long long ntp_now(void);
void* timing_rx(void* arg);
void* timing_tx(void* arg);
void setup_session(struct session* s, const struct bp* d, struct response* a);
void setup_streams(struct session* s, const struct bp* list, struct response* a);
void teardown(struct session* s, const struct bp* d);
void handle_command(struct session* s, const struct bp* body);
void* session_thread(void* arg);
int airplay_start(unsigned short port);
#endif

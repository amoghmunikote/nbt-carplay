/* nbt_carplay: wired CarPlay on the NBT. Common declarations of its parts (docs/CARPLAY.md).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 */
#ifndef NBT_CARPLAY_CP_H
#define NBT_CARPLAY_CP_H

#include <stddef.h>
#include "cp_location.h"

/* ---- cp_util.c: log, time, bytes, random, files ---- */

void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void hexdump(const char* what, const void* b, unsigned n);

/* The session's stage for the CarPlay / Android Auto page (2026-12-07): one line in /fs/ram3/nbt-cp-step (native_service
 * removes it when the session is over), "ready" once the first picture arrived (the page shows "Device connected").
 * Only forward: a step of a lower rank than the last one is not written (iAP2 runs again in the AirPlay tunnel).
 * The wired texts (2026-12-09) are worded for the driver and only name stages that last long enough to be read (car
 * logs of 2026-12-08: the link 0.1 s, the iPhone's connection 0.1 s; RECORD came before the screen stream in 4 of 4
 * sessions, so the screen's stage was never written); the wireless texts are as they were. */
enum { STEP_CHIP = 1, STEP_USB, STEP_USB_MODE, STEP_BOARD, STEP_BOARD_READY, STEP_WAIT_PHONE, STEP_PHONE_BT,
       STEP_PAIRING, STEP_TRUST, STEP_LINK, STEP_IDENTIFY, STEP_AUTH, STEP_START, STEP_WIFI, STEP_NETWORK,
       STEP_AIRPLAY_PAIR, STEP_SCREEN, STEP_PICTURE, STEP_READY };
void cp_step(int rank, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
long long ms_now(void);
void sleep_ms(unsigned ms);

void put16(unsigned char* p, unsigned v);
void put32(unsigned char* p, unsigned v);
unsigned get16(const unsigned char* p);
unsigned get32(const unsigned char* p);
void put16le(unsigned char* p, unsigned v);
void put32le(unsigned char* p, unsigned v);
void put64le(unsigned char* p, unsigned long long v);
unsigned get16le(const unsigned char* p);
unsigned get32le(const unsigned char* p);
void tohex(char* out, const unsigned char* b, unsigned n);   /* lower case, out: 2n+1 */

int cp_random_init(void);
void cp_random(void* out, size_t n);
int cp_rng(void* ctx, unsigned char* out, size_t n);   /* Mbed TLS f_rng */
unsigned cp_rand32(void);

/* whole small files; state_*: in the persistent state directory (--state, default below) */
int file_read(const char* path, void* buf, unsigned size);   /* bytes read, -1 */
int file_write(const char* path, const void* data, unsigned n);   /* through name.tmp + rename */
int state_read(const char* name, void* buf, unsigned size);
int state_write(const char* name, const void* data, unsigned n);
void flag_set(const char* path, const char* text);   /* a RAM flag file (text may be 0: empty) */
void airplay_request_ui(const char* url);            /* the iPhone shows that CarPlay app (cp_airplay.c) */
void flag_clear(const char* path);

/* ---- options (nbt_carplay.c) ---- */

enum { STOP_NONE, STOP_USB, STOP_IAP2, STOP_NET, STOP_AIRPLAY, STOP_VIDEO };

struct cp_options {
    int width, height, view_height, fps; /* the screen stream and visible view area offered to the iPhone */
    int width_mm, height_mm;
    int stop_after;                    /* STOP_*: debugging, step by step */
    int seconds;                       /* with stop_after: how long that step runs */
    const char* state_dir;
    const char* fifo;                  /* H.264 Annex B for nbt_decoder */
    const char* input;                 /* key lines from nbt_knob */
    const char* hold;                  /* --hold: after the USB part, wait for this file (nbt_carplay.c) */
    const char* pcap;                  /* NCM frames */
    const char* dump;                  /* H.264 copy */
    const char* audio_dump;            /* directory: one WAV per audio stream */
    int audio, mic;
    const char* media_out, *prompt_out;   /* A2I inputs: media, prompts (0 = none) */
    unsigned aux_source;               /* the car's main source of our media input (f6) */
    int knob_invert;
    int wireless;                      /* --wireless: the iPhone over the bridge board (docs/WIRELESS-BRIDGE.md) */
    int wireless_local;                /* --wireless-local: the USB Wi-Fi stick (nbt_wifi) and the car's Bluetooth
                                          (docs/WIRELESS-LOCAL-WIFI.md); wireless is set too */
    int pause_hidden;                  /* NBT_CP_BG_FOCUS=1: no frames to the decoder while the page is not on screen */
    char car_name[33];                 /* what the iPhone calls the car ("": "BMW NBT") */
    char device_id[18], bt_id[18];     /* AirPlay deviceID and bluetoothIDs (wireless: the board's Wi-Fi / BT) */
    int right_hand_drive;              /* /info rightHandDrive: NBT_DRIVE_SIDE=right (native_service, the car's side) */
    int rounded;                       /* "Prefer rounded corners" (carplay.rounded in the package): else square ones */
    int mini;                          /* "Enable MINI screen" (mini-screen): view area 1200 wide, 40 px in */
};
extern struct cp_options g_opt;
#define CAR_NAME (g_opt.car_name[0] ? g_opt.car_name : "BMW NBT")
extern volatile int g_stop;            /* the whole program ends */
void cp_reached(int step);             /* a --stop-after step is done */

/* ---- cp_acp.c: the car's Apple authentication chip ---- */

int acp_open(void);
int acp_cert(const unsigned char** cert, unsigned* n);
int acp_sign(const unsigned char* challenge, unsigned clen, unsigned char* sig, unsigned* slen);
int acp_major(void);   /* authentication protocol major version (2 = 2.0B/C: SHA-1 digests) */

/* ---- cp_net_*.c: sockets on the iPhone link (lwIP) or the host's (tests) ---- */

struct net_addr {
    unsigned char ip[16];   /* IPv6, or IPv4 in the first 4 bytes (v4 = 1) */
    int v4;
    unsigned short port;
};
int net_init(void);
int net_tcp_listen(unsigned short port, unsigned short* bound);
int net_accept(int s, struct net_addr* peer, int timeout_ms);       /* socket, -2 timeout, -1 error */
int net_recv(int s, void* b, int n, int timeout_ms);                /* bytes, 0 closed, -1 error, -2 timeout */
int net_recv_all(int s, void* b, int n, int timeout_ms);            /* 0, -1 */
int net_pending(int s);                                             /* 1 if bytes wait to be read */
int net_send(int s, const void* b, int n);                          /* 0, -1 */
void net_send_timeout(int s, int ms);                               /* a send gives up after ms (0: never) */
void net_shutdown(int s);                                           /* both ways: a recv on it returns 0 */
int net_udp(unsigned short port, unsigned short* bound);
int net_recvfrom(int s, void* b, int n, int timeout_ms, struct net_addr* from);
int net_sendto(int s, const void* b, int n, const struct net_addr* to);
int net_peer(int s, struct net_addr* a);
void net_close(int s);
const char* net_text(const struct net_addr* a, char* buf, unsigned size);
/* local wireless mode (cp_mdns.c): IPv4 addresses in a net_addr, the TTL of a socket's datagrams, a TCP connection */
void net_addr_v4(struct net_addr* a, const unsigned char ip[4], unsigned short port);
int net_addr_get_v4(const struct net_addr* a, unsigned char ip[4]);   /* 0 if a is an IPv4 (or IPv4-mapped) address */
void net_set_ttl(int s, int ttl);
int net_tcp_connect(const struct net_addr* to, int timeout_ms);       /* socket, -1 */

/* ---- cp_ncm.c: the CDC NCM link (NTB16) and its lwIP interface ---- */

typedef int (*ncm_send_fn)(void* ctx, const unsigned char* block, unsigned n);
int ncm_start(const unsigned char mac[6], ncm_send_fn send, void* ctx);
void ncm_input(const unsigned char* data, unsigned n);   /* bytes from the bulk IN pipe */
const char* ncm_address(void);                           /* our link-local IPv6 address as text */
void ncm_counts(unsigned long long* in, unsigned long long* out);   /* frames */
void ncm_pcap(const char* path);

/* ---- cp_iap2.c: iAP2 (wired: the carkit service; wireless: Bluetooth through the board, then the AirPlay tunnel) ---- */

struct iap2_carplay {
    const char* address;     /* our IPv6 address on the NCM link */
    unsigned port;           /* AirPlay */
    const char* mac;         /* "aa:bb:cc:dd:ee:ff": the device identifier in CarPlayStartSession */
    const char* public_key;  /* hex Ed25519 */
    const char* source_version;
    unsigned ncm_interface;  /* the NCM control interface (USB host transport component) */
    /* wireless */
    int wireless;
    unsigned char bt_mac[6];         /* the board's Bluetooth address (Bluetooth transport component) */
    const char *ssid, *passphrase;   /* the board's access point */
    unsigned channel, security;      /* security as in 5703: 2 = WPA/WPA2 */
    /* wired, with the USB Wi-Fi stick's access point up (docs/WIRELESS-LOCAL-WIFI.md, "set up over the cable"): the
     * identification also offers wireless CarPlay (and the car's Bluetooth when bt_known), 5702 is answered with the
     * stick's network (ssid, passphrase, channel, security above); the session itself stays wired */
    int wireless_offer;
    int bt_known;
};

/* the bytes of one link: write 0 / -1; read: bytes, 0 = nothing within ms, -1 = ended */
struct iap2_io {
    int (*write)(void* ctx, const unsigned char* b, unsigned n);
    int (*read)(void* ctx, unsigned char* b, unsigned n, unsigned ms);
    void* ctx;
};
enum { IAP2_WIRED, IAP2_BLUETOOTH, IAP2_TUNNEL };
int iap2_run(const struct iap2_io* io, const struct iap2_carplay* cp, int mode);   /* until the link ends;
                                                    0 = authenticated (and not a phone refused on the car's Bluetooth) */
/* local wireless, nbt_knob's files: */
#define BT_WAIT_FLAG "/fs/ram3/nbt-cp-bt-wait"   /* there: it asks the car to connect the last CarPlay phone, if ticked */
/* the Bluetooth address in one parameter of an iPhone's 4e0e, 6 bytes or text (pure, tested on host): 0 and the address
 * in a, -1 = none in it. Whether that phone may have our Wi-Fi: its tick, bt/<addr>.on (cp_iap2.c, bt_phone) */
int iap2_bt_addr(const unsigned char* v, unsigned n, unsigned char a[6]);
/* Bluetooth CarPlayStartSession retry / timeout decision (pure, tested on host): 0 = wait, 1 = send again, -1 = give up */
int iap2_bt_start_retry(long long now, long long first_sent, long long last_sent, long long lease_ms, int sent_count,
                        int airplay_up);
/* local wireless: CarPlayStartSession held back since held_at (the iPhone's 4300) until the iPhone is on our Wi-Fi: 1 = send
 * it now. heard_at: when its address was first heard after held_at (0: not yet); lease_at: its DHCP lease (0: none) */
int iap2_bt_start_now(long long now, long long held_at, long long heard_at, long long lease_at);
int usb_gone(void);                                              /* cp_usb.c: the iPhone was unplugged */

/* ---- cp_airplay.c ---- */

#define AIRPLAY_PORT 7000
#define SOURCE_VERSION "950.7.1"
int airplay_identity(void);             /* load or make the Ed25519 identity */
const char* airplay_public_hex(void);
int airplay_start(unsigned short port);
void airplay_hid(unsigned uid, const unsigned char* report, unsigned n);
void airplay_siri(void);
void airplay_night_poll(void);                       /* the iPhone's night mode, once a second (cp_airplay.c) */
void audio_gain_poll(void);                          /* "Audio gain", live RAM / flash poll (cp_audio.c) */
void airplay_key_frame(void);
int airplay_connected(void);            /* the event channel is up */
int airplay_event_backlog(void);        /* event messages sent and not answered by the iPhone yet (0 without a session) */
int airplay_sessions(void);             /* sessions (control connections) so far */
int airplay_open(void);                 /* control connections currently open */
void airplay_tunnel_ready(void);        /* iAP2 over AirPlay is authenticated (logged) */
int airplay_active(void);               /* a verified session is open */
const char* airplay_pairing_id(void);
unsigned long long airplay_features(void);
void airplay_wireless(const struct iap2_carplay* cp);   /* wireless: the iAP2 tunnel (stream 130) runs iAP2 with cp */

#define HID_KNOB 0x2a2a2a2bu
#define HID_MEDIA 0x2a2a2a2cu
#define HID_PHONE 0x2a2a2a2du

/* cp_iap2.c: Status of the latest CallStateUpdate (0 none / disconnected, 2 ringing, 4 active, ...) */
extern volatile int g_call_status;

/* ---- cp_screen.c ---- */

struct bp;
/* the iPhone's second screen (stream 111) with its turn card, read for the cluster (cp_alt.c) */
#define ALT_UUID "3c9e5d27-8a41-4f6b-b2d0-7e15a9c4f803"
void airplay_alt_key_frame(void);       /* forceKeyFrame for the AltScreen (cp_airplay.c) */
void airplay_alt_show(const char* url); /* showUI on the AltScreen */
int alt_wanted(void);                   /* declared in /info: built with it, and the Waze arrows on */
void alt_display(struct bp* displays);  /* its display in /info's displays */
int alt_open(const unsigned char key[32], unsigned short* port);
void alt_close(void);
int iap2_nav_active(void);              /* the iPhone's own route guidance is in nav.state (cp_iap2.c) */
int screen_open(const unsigned char key[32], unsigned short* port);
void screen_close(void);
long long screen_last_message(void);   /* ms_now() of the iPhone's last screen message (one comes every second), 0 =
                                          no screen connection */

/* ---- cp_audio.c / cp_mic.c ---- */

int audio_start(void);    /* the A2I outputs */
void audio_stop(void);
void audio_stream_control(int type, unsigned short port);   /* the iPhone's control port: lost packets are asked for there */
int audio_stream_open(int type, const char* audio_type, unsigned long long format, unsigned long long connection,
                      const unsigned char key[32], unsigned short* data_port, unsigned short* control_port);
void audio_stream_close(int type);   /* -1: all */
struct bp;
void audio_feedback(struct bp* streams, unsigned long long ntp);
/* cp_codec.c: format bits, decoders (AAC-LC, Opus), the Opus encoder for the microphone */
enum { CODEC_NONE, CODEC_LPCM, CODEC_AAC_LC, CODEC_OPUS };
int audio_format(unsigned long long format, int* codec, int* rate, int* channels);   /* 0 = taken */
const char* codec_name(int codec);
extern volatile int audio_playing;   /* the iPhone's playback state (iAP2 NowPlaying): 1 playing */
extern volatile long long audio_key_ms;   /* the last media key from nbt_knob (cp_input.c): play after a call stops */
void audio_set_playing(int playing); /* cp_iap2.c, from NowPlaying */
void audio_call_state(int on);        /* cp_iap2.c: the iPhone has a call (1) / none (0) */
void input_media_key(unsigned code);  /* cp_input.c: the media HID now (1 play, 2 pause) */
void audio_media_pause(void);        /* a pause key: queued media dropped, arriving media ignored until playing again */
void audio_media_resume(void);       /* a play key: media taken again at once */
void audio_main_audio_active(void);  /* cp_airplay.c: modesChanged gave MainAudio to the iPhone */
void audio_media_skip(void);         /* next / previous while playing: queued media dropped, arriving media ignored
                                        for the iPhone's audio lead (1 s, or /fs/ram3/nbt-cp-skip-ms) */
void audio_track_changed(void);      /* cp_iap2.c: NowPlaying reports another track */
struct decoder;
struct decoder* decoder_open(int codec, int rate, int channels);
int decoder_rate(const struct decoder* d);       /* of the output */
int decoder_channels(const struct decoder* d);
int decoder_run(struct decoder* d, const unsigned char* in, unsigned n, short* out, unsigned max_frames);   /* frames */
void decoder_close(struct decoder* d);
struct encoder;
struct encoder* encoder_open(int rate, int channels);
int encoder_run(struct encoder* e, const short* pcm, unsigned frames, unsigned char* out, unsigned max);   /* bytes */
void encoder_close(struct encoder* e);
void mic_start(const struct net_addr* to, const unsigned char key[32], int codec, int rate, int channels,
               int payload_type, int frames_per_packet, int call);   /* call: audioType telephony */
void mic_stop(void);
int mic_capture_open(void);   /* our own capture is open (cp_tel.c: the microphone is not down yet) */

/* ---- local wireless mode (--wireless-local, docs/WIRELESS-LOCAL-WIFI.md) ---- */

/* cp_wifi.c: the lwIP interface over nbt_wifi's socket (src/wifi/wifi_link.h) */
struct wl_up;
int wifi_link_start(void);
int wifi_link_wait(struct wl_up* up, int timeout_ms);   /* the access point is up: 0 (*up filled), -1 */
int wifi_link_is_up(void);
unsigned wifi_link_downs(void);                          /* times the access point went down so far */
const char* wifi_link_address(void);                     /* our IPv4 address, "192.168.105.1" */
int wifi_link_station(unsigned char mac[6]);             /* 1: the iPhone is on our Wi-Fi (WPA2 done) */
long long wifi_link_lease_ms(void);                      /* ms_now() of the latest DHCP ACK for the iPhone (0: none) */
long long wifi_link_heard_ms(void);                      /* ms_now() of the latest packet from the iPhone's address */
void wifi_link_ask(void);                                /* an ARP request for that address: it answers if it is there */
void wifi_link_hang_up(void);                            /* the end: the iPhone's TCP connections reset, and kept for ... */
void wifi_link_hang_up_old(void);                        /* ... the next run: reset again once the iPhone is heard */
void wifi_link_beacons(unsigned seconds);                /* nbt_wifi: beacons off that long (0: on) */
/* cp_bt.c: iAP2 over the car's own Bluetooth (/dev/IAP1) */
int bt_open(void);                                       /* 0 = open (a reader thread runs), -2 = EBUSY, -1 = other */
int bt_write(void* ctx, const unsigned char* b, unsigned n);
int bt_read(void* ctx, unsigned char* b, unsigned n, unsigned ms);
void bt_close(void);
int bt_ended(void);
int bt_head_unit_address(unsigned char m[6]);            /* BMW's bdaddr.txt (or NBT_BT_ADDRESS): 0, -1 */
#include "../wifi/bt_address.h"   /* hex12, BDADDR */

/* ---- cp_loc_feed.c: the car's position for the iPhone (NBT_CAR_GPS=1; docs/CARPLAY.md, "The car's GPS") ---- */

void location_start(void);                               /* reads the switch; off: every call below does nothing */
void location_end(void);
void location_poll(void);                                /* the car's files, every 200 ms at most */
int location_enabled(void);
int location_offers(void);                               /* LOC_PASCD | LOC_PAGCD: what the car gives right now */
void location_request(struct loc_link* k, unsigned kinds);
int location_wait(const struct loc_link* k, int max_ms); /* ms to this link's next sentence, at most max_ms */
unsigned location_due(const char* link, struct loc_link* k, char out[LOC_MAX][LOC_SENTENCE]);

/* ---- cp_input.c: nbt_knob's key lines ---- */

void input_start(void);

#endif

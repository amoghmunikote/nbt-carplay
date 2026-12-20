/* nbt_decoder.h: what the parts of nbt_decoder share (nbt_decoder.c, nbt_decoder_overlay.c, nbt_decoder_hw.c).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (GPL-3.0-only, with the additional permission under GPLv3 section 7 in README.md, "License"; text: LICENSE-GPL-3.0.txt)
 *
 * Not a library interface: one program in three files. How it works is described at the top of nbt_decoder.c. */
#ifndef NBT_DECODER_H
#define NBT_DECODER_H

#include <pthread.h>
#include <signal.h>
#include <stdint.h>

#include "libavcodec/avcodec.h"
#include "nbt_common.h"

#define RT_DIR NBT_PKG_DIR
#define HIDDEN_FILE NBT_RAM_HIDDEN
#define STATE_FILE NBT_RAM_STATE
#define LAYER_VIDEO 1052
#define STREAM_ID (-28)   /* -> layer 1024, EARLYVIDEO */
/* NBT project 2026-11-24 (F07, no camera): the first KD stream becomes the window server's "driving stream"
 * (slog: "NEW STREAM ... drivingStream <ours>, stream[0] <ours>, stream[1] 0") and its surfaces never come back:
 * VideoFrame failed 0x800f0053 from the 5th picture on, no picture at all. As manakievska-source described in
 * issue #8, a placeholder stream has to exist first. It is made by a second process (nbt_decoder --dummy, started
 * by the main one; valinet's second stream in the same process took over the window): a small stream on the
 * stock VIDEO layer (id 0 -> 1052), kept hidden and never fed.
 * Since 2026-12-20 only with the package file dummy.on: the placeholder filled the window server's second stream slot and
 * the reversing camera then overwrote our stream (car-docs PDC-CRASH.md). If the single stream loses its picture again,
 * dummy.on is the way back. */
#define DUMMY_STREAM_ID 0

/* ---- the car's interfaces ---- */

struct conf_video {   /* INvVideo::CConfVideo, 13 words */
    uint32_t width, height;
    float aspect, fps;
    uint32_t word4, decoder, word6, word7, word8, value_lo, value_hi, surfaces;
    int32_t stream_id;
};
struct rect {
    uint32_t left, top, right, bottom;
};

typedef int (*nv_init_fn)(void*);
typedef int (*nv_open_fn)(void*, void**, void*, void*, void*);
typedef int (*nv_configure_fn)(void*, void*, const struct conf_video*);
typedef int (*nv_frame_fn)(void*, void*, int, const uint8_t* const*, const uint32_t*, int64_t, int, void*);
typedef int (*nv_rect_fn)(void*, void*, const struct rect*);
typedef int (*nv_buffer_fn)(void*, void**, uint32_t, uint32_t, float, int);
typedef int (*nv_render_fn)(void*, void*, void*, uint8_t*);
typedef int (*nv_stream_fn)(void*, void*, void**, uint32_t);
typedef int (*nv_handle_fn)(void*, void*);   /* VideoClose(h), VideoBufferDestroy(b), VideoStreamDestroy(h) */
/* VideoDecode(h, CBitStreamList* ({data, size} pairs), count, pts, bool, nvh264bspPictureDecode*, reference table
 * (8 bytes per row, the surface first), rows, surface in/out: -1 = take a free one and keep it, else decode into it) */
typedef int (*nv_decode_fn)(void*, void*, const void*, uint32_t, int64_t, int, void*, void**, uint32_t, void**);
typedef void* (*wal_create_fn)(void);
typedef void (*wal_place_fn)(void*, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long);
typedef void (*wal_order_fn)(void*, const void*, unsigned long);
typedef void (*wal_visible_fn)(void*, unsigned long, int);

enum { NV_INIT = 0, NV_OPEN = 2, NV_CLOSE = 3, NV_CONFIGURE = 4, NV_FRAME = 5, NV_DECODE = 6, NV_SOURCE = 12,
       NV_DEST = 13, NV_BUFFER = 14, NV_BUFFER_DESTROY = 15, NV_RENDER = 16, NV_STREAM = 17, NV_STREAM_DESTROY = 20 };
enum { FORMAT_NV12 = 1, PICTURE_FRAME = 3, BUFFERS = 3, SURFACES = 4 };
/* hardware decoding: CConfVideo decoder type 3 = H.264 (NVVADecoderCreate with 16 reference frames), the library's
 * most surfaces (1-20); our handles 1..HW_HANDLES stand for them in FFmpeg's VDPAU frames */
enum { DECODER_H264 = 3, HW_HANDLES = 20, HW_GIVE_UP = 10 };


static __inline__ void* nv_method(void* obj, int index) { return (*(void***)obj)[index]; }

/* ---- state (defined in nbt_decoder.c) ---- */

struct decoder_opt {
    const char* input;
    const char* ready;
    int width, height, fps, bench;
    long stale_ms, repeat_ms;
    int rows;   /* 0 = the whole picture */
    int hw;     /* --hw */
    const char* self;
    int hwscale; /* --hw-scale: hardware decoding with --rows into stream buffers of the whole coded height (scaled twice) */
    int dummy;   /* --dummy: this process only holds the placeholder stream (see DUMMY_STREAM_ID) */
};
extern struct decoder_opt g_opt;

extern volatile sig_atomic_t g_quit;

struct car_state {
    void* lib;   /* libnmsdk.so */
    void* nv;
    void* stream;
    void* buffers[BUFFERS];
    int w, h, out_h, ready;
    void* wal;
    wal_place_fn place;
    wal_order_fn order;
    wal_visible_fn visible;
    unsigned long window;
};
extern struct car_state g_car;

/* three NV12 pictures: one being written, the newest finished one, one being shown; with --hw the decoded surface
 * instead (the frame is held so FFmpeg does not decode into its surface while it may still be shown) */
struct picture {
    uint8_t* y;
    uint8_t* uv;
    AVFrame* hw;
    void* surface;
    unsigned long number;
};
struct picture_box {
    struct picture pic[3];
    int writing, newest, showing, fresh;
    pthread_mutex_t lock;
    pthread_cond_t posted;
};
extern struct picture_box g_box;

struct window_state {
    volatile int shown;   /* -1 not set yet */
    long long refresh_at, hide_from, last_picture, state_read, stopped_since;
    int running, stale_said;
};
extern struct window_state g_win;

/* pictures shown since the start (repeats not counted), for the frame rate overlay (decoder.showfps); under g_box.lock */
extern unsigned long g_fps_shown;

/* ---- nbt_decoder.c ---- */

void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* rows of a decoded picture that are shown */
int shown_rows(int height);
int car_stream_with(int w, int h, uint32_t decoder, uint32_t surfaces, const struct rect* source,
                    const struct rect* destination, int out_h);
void car_close(void);

/* ---- nbt_decoder_overlay.c: the subpicture with the volume popup and the frame-rate counter ---- */

/* the subpicture is in the stream's mixer, and a VideoRenderFrame failed while it was */
extern volatile int g_sub_live, g_sub_failed;
void sub_mixer(int w, int h, int out_h);
void panel_open(void);
void vol_base(int muted, int type);
void panel_policy(void);
/* the stream was closed: panel_open and sub_mixer must run again for the next one */
void panel_reset(void);

/* ---- nbt_decoder_hw.c: the car's hardware decoder (--hw) ---- */

/* FFmpeg decodes through the car (hwaccel VDPAU): 0, or -1 if out of memory */
int hw_attach(AVCodecContext* dec);
/* the car's surface of a VDPAU frame's handle, 0 = none */
void* hw_surface(int handle);
/* the stream was closed: forget its surfaces */
void hw_reset(void);
/* the statistics line, while the car decodes */
void hw_stats(void);

#endif

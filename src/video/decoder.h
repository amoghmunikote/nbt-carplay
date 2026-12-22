// nbt_decoder's shared types, state and functions, as its .c files use them.
#ifndef DECODER_H
#define DECODER_H

/* nbt_decoder: the phone's picture through the car's own video path (2026-11-19).
 *
 * The phone's H.264 (Annex B, from native_service's FIFO) is decoded on the CPU with FFmpeg 2.8 (H.264 only, with its
 * SIMD assembly, scripts/ffmpeg_qnx.py) and handed to libnmsdk's INvVideo, which converts every picture into its own
 * NV24 surfaces and composites the stream into iDrive's EARLYVIDEO layer; libwal_nvidia places, raises and shows it.
 *
 *   nbt_decoder --input FIFO [--ready FILE] [--size WxH] [--fps 30|60]
 *   nbt_decoder --bench FILE         decode only, as fast as possible, and print the rate (no display needed)
 *
 *   --input  Annex B stream; one writer per CarPlay session, the program stays for the next one
 *   --ready  created whenever the program waits for a writer (native_service starts the session after it)
 *   --size   window size on the display (default 1280x480; split screen 800x480)
 *   --fps    stream rate given to the car (default 30): picture timestamps and how long the car holds each picture
 *   --rows   show only the top N rows of the phone's picture (1280x720 canvas with the interface in its top 480 rows:
 *            --rows 480 shows them 1:1 on the 1280x480 display)
 *   --hw     decode with the car's own hardware H.264 decoder (test, 2026-11-22): FFmpeg only parses (hwaccel
 *            h264_vdpau), libnmsdk's VideoDecode decodes into the car's surfaces, VideoRenderFrame shows them without
 *            any copy on the CPU (nbt_hwdec.h). If the car refuses the decoder at the start, the CPU path takes over;
 *            if hardware decoding keeps failing later, the program writes decoder.hwfail into the current folder and
 *            ends (native_service then starts the next session without --hw)
 * Files: decoder.stale in the current folder (ms without a new picture before the window is hidden, default 5000,
 *   0 = never); in /var/opt/hmi/data/rw/NbtAppleCarplayRT: decoder.timeout (NV_NMSDK_TASK_TIMEOUT_MS, default 3000),
 *   decoder.repeat (ms without a new picture before the last one is handed to the car again, default 50, 0 = never).
 *
 * Threads
 *   main, inside NvKdLaunch: reads the FIFO, cuts it into access units, decodes, writes the picture as NV12 into a
 *     three-picture mailbox (the newest picture replaces one not yet taken); runs the window policy every <= 20 ms
 *   display: takes the newest picture and, while the window is shown, uploads it (VideoFrame) and presents it
 *     (VideoRenderFrame); with nothing new for decoder.repeat ms, the last picture again (the car fades the window out
 *     when no picture comes for a short while: still screens such as YouTube Music flickered)
 * Window policy: shown while the CarPlay page is in front (no /fs/ram3/nbt-cp-hidden), the session runs
 *   (/fs/ram3/nbt-cp-state says state=running and is at most 5 s old; a stop counts after 1.5 s) and pictures keep
 *   coming (decoder.stale). Hiding waits 400 ms (short page changes do not blink); the window is set again every 2 s.
 *   Nothing is shown before the session's first picture.
 *
 * The car's interface, as libnmsdk.so (2014) exports it (CNvVideoBase with full C++ signatures):
 *   INvVideo::GetNvVideo() -> object; virtual methods 0 Init, 2 VideoOpen(void** h, ICallback*, INvAvSync*,
 *   CConfDecoder*), 4 VideoConfigure(h, const CConfVideo&), 5 VideoFrame(h, EVideoFormat, const uint8_t** planes,
 *   uint32_t* pitches, int64_t pts, EPictureFormat, void*), 12/13 SetVideoSource/SetVideoDestination(h, const CRect&),
 *   14 VideoBufferCreate(void** b, w, h, float, bool), 16 VideoRenderFrame(buffer, h, CVideoRenderFrameParams*),
 *   17 VideoStreamCreate(h, void** buffers, n); 3 VideoClose(h), 15 VideoBufferDestroy(b), 20 VideoStreamDestroy(h).
 *   All calls are queued to the library's worker thread and wait for it
 *   (NV_NMSDK_TASK_TIMEOUT_MS).
 *   - CConfVideo (OnVideoConfigure): width, height, two floats (the second the frame rate: below 32 each picture is
 *     held for two display refreshes, so 30 caps the stream at 30 pictures/s), decoder type in word 5 (0 none:
 *     pictures come with VideoFrame), a 64-bit value in words 9-10, surface count (1-20) in word 11, stream id in
 *     word 12 (stream property 0x1789 of kdCreateStreamNV)
 *   - VideoFrame: EVideoFormat 1 = NV12 (2/3 YV12, 4/5 packed 4:2:2); the library takes a free NV24 surface (it
 *     waits for one, and surfaces come back only once the window is composited) and converts into it on the CPU
 *   - VideoRenderFrame params: word 0 picture structure (3 = frame), surface 0 = the one VideoFrame just filled
 *   - window layers (libwal_nvidia LayerId): 1024 EARLYVIDEO, 1052 VIDEO; the stream with id -28 lands in EARLYVIDEO
 *     (1052 - 28), which iDrive leaves alone while CarPlay is in front (car 2026-11-19)
 * The program ends with _exit(): returning through NvKdLaunch crashed in the libraries' cleanup (car 2026-11-19).
 */
#include "../common/nbt_paths.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "libavcodec/avcodec.h"
#include "libavcodec/vdpau.h"
#include "libavutil/cpu.h"
#include "libavutil/pixdesc.h"
#include "nbt_hwdec.h"
#include "nbt_panel_font.h"
#include "nbt_picture_stale.h"

#define RT_DIR NBT_RT_DIR
#define HIDDEN_FILE NBT_RAM_HIDDEN
#define STATE_FILE NBT_RAM_STATE
/* written by the HMI plugin: gear (2 = reverse) and parking assistant (1 = on screen) */
#define GEAR_FILE NBT_RAM_GEAR
#define PDC_FILE NBT_RAM_PDC
#define GEAR_REVERSE 2
#define PDC_ON 1
#define LAYER_VIDEO 1052
#define STREAM_ID (-28)   /* -> layer 1024, EARLYVIDEO */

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
void* nv_method(void* obj, int index);
int callback_nothing(void);
extern void* g_callback_methods[32];
struct g_callback_t { void** methods; };
extern struct g_callback_t g_callback;

/* ---- state ---- */

struct g_opt_t {
    const char* input;
    const char* ready;
    int width, height, fps, bench;
    long stale_ms, repeat_ms;
    int rows;   /* 0 = the whole picture */
    int hw;     /* --hw */
    int hwscale; /* --hw-scale: hardware decoding with --rows into stream buffers of the whole coded height (scaled twice) */
};
extern struct g_opt_t g_opt;
int shown_rows(int height);
extern volatile sig_atomic_t g_quit;

struct g_car_t {
    void* lib;   /* libnmsdk.so */
    void* nv;
    void* stream;
    void* buffers[BUFFERS];
    int w, h, buf_w, out_h, ready;
    void* wal;
    wal_place_fn place;
    wal_order_fn order;
    wal_visible_fn visible;
    unsigned long window;
};
extern struct g_car_t g_car;

/* three NV12 pictures: one being written, the newest finished one, one being shown; with --hw the decoded surface
 * instead (the frame is held so FFmpeg does not decode into its surface while it may still be shown) */
struct picture {
    uint8_t* y;
    uint8_t* uv;
    AVFrame* hw;
    void* surface;
    unsigned long number;
};
struct g_box_t {
    struct picture pic[3];
    int writing, newest, showing, fresh;
    int pause_req, paused, clear_have;
    pthread_mutex_t lock;
    pthread_cond_t posted;
    pthread_cond_t state;
};
extern struct g_box_t g_box;
extern clockid_t g_wait_clock;

struct g_win_t {
    volatile int shown;   /* -1 not set yet */
    long long refresh_at, hide_from, last_picture, state_read, stopped_since;
    long long away_at;   /* the last moment our page was not on the screen (nbt_picture_stale.h) */
    int running, stale_said;
};
extern struct g_win_t g_win;

/* statistics per interval (the display thread's part under g_box.lock), logged every 5 s: received = access units
 * from the FIFO (pictures the phone sent), decoded = pictures the decoder returned (counted when the call, VideoDecode
 * with --hw included, has come back), shown = new pictures the car took (VideoFrame / VideoRenderFrame succeeded),
 * repeated = the last picture again, replaced = decoded but never shown (a newer one came first) */
struct g_stat_t {
    long long since;
    unsigned long received, decoded, errors, replaced, shown, hidden, repeated, present_errors;
    long long decode_us, decode_max, upload_us, upload_max;
    unsigned long total;
};
extern struct g_stat_t g_stat;
extern unsigned long g_fps_shown;
extern int g_fps_w, g_fps_h;
extern AVCodecContext* g_dec;
extern AVFrame* g_frame;

struct g_hw_t {
    int active;                       /* this stream is decoded by the car */
    int failed;                       /* not for this program any more: the CPU path */
    int reconf_first;                 /* log the first picture decoded after an in-place stream reconfigure */
    AVVDPAUContext* ctx;
    void* surf[HW_HANDLES + 1];       /* the car's surface for each handle, 0 = none yet */
    void* table[2 * (HW_HANDLES + 1)];/* reference table for VideoDecode: row = handle */
    int in_use[HW_HANDLES + 1];
    uint8_t token[HW_HANDLES + 1];
    uint8_t bsp[BSP_SIZE];
    unsigned long pictures, errors, in_a_row;
    int64_t pts;
};
extern struct g_hw_t g_hw;
long long now_us(void);
long long now_ms(void);
void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char* fmt, ...);
long read_number(const char* path, long fallback);
void on_signal(int sig);
int car_open(void);
void panel_open(void);
void panel_reset_for_reconfigure(void);
void sub_mixer(int w, int h, int buf_w, int out_h);
void vol_base(int muted, int type);
void display_pause(void);
void display_resume(void);
void car_release(int streamed);
int car_stream_with(int w, int h, uint32_t decoder, uint32_t surfaces, const struct rect* source, const struct rect* destination, int out_h);
int car_stream(int w, int h);
void window_set(int show);
void car_release(int streamed);
extern volatile int g_sub_live, g_sub_failed;
extern pthread_t g_display;
extern int g_display_started;
void car_close(void);
extern unsigned long g_turn;
void car_present_surface(const struct picture* p, int repeat);
void car_present(const struct picture* p, int repeat);

/* ---- trip computer box (2026-11-23; shown per "Show info overlay" in iDrive) ----
 * User: instead of iDrive's split screen, a box over CarPlay at x 880, y 100, 380 x 136 with the trip computer (20 px from the right edge, icons before the values).
 * Car 2026-11-23, a stream of its own for the box: (1) in this process it took over CarPlay's window (only its
 * top-left 280 x 100 was left, as the reference decoder's 64x64 stream created first was taken over by the real one);
 * (2) in a process of its own it never showed, with stream id -27 or 0 (slog: window 1052=VIDEO placed at 1000/120,
 * 280/100, visible, z 1, nothing on screen): a window shows the stream its owner accepts (kdAcceptClientStreamNV), and
 * 1052 belongs to another application (conn 151586_2).
 * Then a WAL sprite (2026-11-23 to 11-26, a process of its own, nbt_decoder --panel). Removed: the head unit went down
 * on 2026-11-26 19:40 with "NVRM: PUSHER RESERVED CMD ERROR", Fifo Parse Error on channel 1 (WalServer); in
 * WalServer's GPU command ring (NVshm_44) a later command batch had been written into the middle of our sprite's
 * pixel upload (the 2D engine's SIFC data, ~60 % of the ring each second): two writers in one ring.
 * Now libnmsdk's subpicture (2026-11-26): our own stream's video mixer blends it into every picture in
 * VideoRenderFrame, in our process's GPU channel; the WalServer only sees the finished buffers, as before. Traced in
 * libnmsdk.so (2014):
 *   - SubPictureConfigure (method 21, {width, height}): an NVVA output surface of that size for the stream
 *   - SubPicturePalette (22): 16 entries of Y, Cr, Cb bytes, converted to RGB with alpha 255
 *   - SubPictureFrame (23, h, format (unused), bits, start, end, 0): NVVAOutputSurfacePutBitsIndexed of the whole
 *     surface, one byte per pixel, alpha in the high 4 bits and the palette index in the low 4, pitch = width; sets
 *     the stream's subpicture flag. VideoRenderFrame adds the surface as a layer over the whole picture (no source or
 *     destination rectangle) while start <= the stream's time <= end (unsigned 64 bit; without a clock the start
 *     itself)
 *   - SubPictureAbort (24) clears the flag; SubPictureEnd / Display / RegisterSubPictureAsync only trace (unsupported)
 *   - but the stream's mixer is created without room for a layer: see sub_mixer, which replaces it
 * So the subpicture is as large as the stream's buffers (1280 x 480 for the full window, one byte per pixel, 600 KB
 * per upload) with the box in it and the rest transparent; uploaded only when the box's picture changed (at most once
 * a second; the video itself is 0.9 MB per picture on the CPU path). It shows and hides with the phone picture's window by
 * itself, and also with hardware decoding. No box if the buffers are not the window's size (it would be scaled).
 * Position in the window: decoder.panelx / decoder.panely (default 875 + 384 - the box's width / 96: the right edge;
 * with the phone's navigation bar on the right, the left edge; "Alternative overlay position": next to the bar, see
 * g_lay).
 * Data: /fs/ram3/nbt-cp-tripkombi (nbt_knob, from the cluster: trip start, duration, distance, averages) and
 * /fs/ram3/nbt-cp-trip (HMI plugin, CDS: range, tank, temperatures, instantaneous consumption, averages as fallback).
 *   12:04        44 min        30 km
 *   7.4 L/100km           42.1 km/h
 *   833 km        52 L        0.7 L/h (stationary) / 6.3 L/100km (moving)
 *   11.5°C    E 80°    O 73°    B 85%
 * White text on a translucent black background. Shown while the phone picture's window is shown full width and
 * /fs/ram3/nbt-cp-panel-off does not exist ("Show info overlay" in iDrive). */
#define PANEL_OFF_FILE NBT_RAM_PANEL_OFF
#define TRIP_KOMBI_FILE NBT_RAM_TRIPKOMBI
#define TRIP_CDS_FILE NBT_RAM_TRIP
/* user 2026-11-23: icons before the values, 22 px font, 4 px between lines (380 x 136, x 880, 20 px from the right edge, 12 px inner padding); at y 100, corners rounded like the phone picture's (radius 12), 20 px font
 * at full precision ("-12.5°C  E 105°  O 120°  B 100%" and "1036 km  57 L  112.5 L/100km" fit), inner padding 16 px
 * left / right and 8 px top / bottom: 356 x 112 */
enum { PANEL_PAD_X = 12, PANEL_PAD_Y = 8 };
enum { PANEL_LINE = PANEL_FONT_HEIGHT + 4 };   /* line pitch: 31 px at 22 px */
enum { PANEL_X = 875, PANEL_Y = 96, PANEL_W = 384, PANEL_H = 2 * 8 + 4 * PANEL_LINE + PANEL_FONT_HEIGHT, PANEL_BG = 24, PANEL_FG = 235, PANEL_RADIUS = 16 };
/* small box (user 2026-11-23): "Widget size" in iDrive's CarPlay page, decoder.panelsize in RT_DIR (read when
 * the session starts): "full" = the full box; none (the default) or "small" = a third narrower (256 px, the right edge where the full box's
 * is, so x 1003), two pages of a title and four lines ("Trip": start, duration, distance, average consumption, average
 * speed; "Vehicle", "Car" until 2026-12-03: range, tank, instantaneous consumption, temperatures, battery), as tall as the full box,
 * page 2 while /fs/ram3/nbt-cp-panel-page2 exists (long NAV in nbt_knob cycled them until 2026-11-28); "trip" / "car" =
 * the same box with only that page. At the end of the title: the short-term average speed while it runs,
 * else (two pages only) two dots for the page (as Android Auto, which this grew from, shows pages: top right, same size, the current one
 * white, the other grey). */
#define PANEL_PAGE2_FILE NBT_RAM_PANEL_PAGE2
enum { PANEL_PAGED_W = 256, PANEL_PAGED_H = PANEL_H, PANEL_H_MAX = PANEL_H };

struct g_panel_t {
    int ok, have;
    volatile int shown;
    int w, h, paged, pages, page;          /* size (PANEL_W x PANEL_H, or small), pages 1 or 2, page 1 or 2 */
    uint8_t draw[PANEL_W * PANEL_H_MAX];   /* coverage over PANEL_BG, rows of w */
    long long text_at;
};
extern struct g_panel_t g_panel;

/* our own icons (scripts/gen_panel_font.py), characters 1..12 in the strings */
#define I_CLOCK "\x01"
#define I_STOPWATCH "\x02"
#define I_ROAD "\x03"
#define I_PUMP "\x04"
#define I_GAUGE "\x05"
#define I_RANGE "\x06"
#define I_CAN "\x07"
#define I_DROP "\x08"
#define I_THERMO "\x09"
#define I_COOLANT "\x0a"
#define I_OIL "\x0b"
#define I_BATTERY "\x0c"
int panel_glyph(unsigned char c);
int panel_width(const char* t);
void panel_text_at(const char* t, int x, int top, int align);
int panel_read(const char* path, char* buf, size_t size);
int kombi_value(const char* text, const char* key, int* out);
int cds_value(const char* text, const char* name, const char* key, double* out);
void panel_dot(double cx, double cy, double r, int level);
void panel_pages(char v[12][40], const int top[4], int L, int R);
void panel_compose(void);
extern uint8_t g_corner[PANEL_W * PANEL_H_MAX], g_inner[PANEL_W * PANEL_H_MAX];
int shape_samples(int col, int row, double inset);
void corner_mask(void);

/* the box as libnmsdk's subpicture, composited by our own stream's video mixer (see the comment above) */
typedef int (*nv_sub_configure_fn)(void*, void*, const uint32_t*);   /* 21 SubPictureConfigure(h, {width, height}) */
typedef int (*nv_sub_palette_fn)(void*, void*, const uint8_t*);      /* 22 SubPicturePalette(h, 16 x {Y, Cr, Cb}) */
typedef int (*nv_sub_frame_fn)(void*, void*, int, const uint8_t*, uint64_t, uint64_t, void*);   /* 23 SubPictureFrame */
typedef int (*nv_sub_abort_fn)(void*, void*);                        /* 24 SubPictureAbort(h) */
enum { NV_SUB_CONFIGURE = 21, NV_SUB_PALETTE = 22, NV_SUB_FRAME = 23, NV_SUB_ABORT = 24 };
/* libnmsdk (2014) stream object: the subpicture's NVVA output surface (OnSubPictureConfigure) and the flag that puts
 * it into VideoRenderFrame's mixer (set by OnSubPictureFrame, cleared by OnSubPictureAbort); read for the log only */
enum { SUB_SURFACE_AT = 0x114, SUB_FLAG_AT = 0x1a8 };
extern unsigned g_bg_r, g_bg_g, g_bg_b, g_bg_a;

/* The subpicture's palette (16 entries, one for everything in it): 0 = black (transparent pixels are byte 0, alpha 0),
 * 1..9 = the trip box, from its background to its text colour (sub_box), 10..15 = the volume popup's own colours. */
enum { SUB_BOX_FIRST = 1, SUB_BOX_STEPS = 9 };
enum { VOL_DARK = 10, VOL_LIGHT, VOL_EDGE, VOL_TRACK, VOL_CREAM, VOL_PALE };
extern const unsigned char g_vol_rgb[6][3];

struct g_sub_t {
    void* stream;   /* the stream the subpicture belongs to */
    int fw, fh;     /* its size: the stream's buffers */
    int x, y, flip;
    uint8_t* frame;   /* fw x fh, one byte per pixel (alpha << 4 | index), 0 = transparent */
    uint8_t box[PANEL_W * PANEL_H_MAX], last[PANEL_W * PANEL_H_MAX];
    int dirty;    /* the box composed since it was last put into the frame */
    int box_in;   /* the box is in the frame */
    int vol_in;   /* the volume popup is in the frame */
    int fps_in;   /* the frame rate overlay is in the frame */
    int live;     /* the frame is in the mixer (uploaded, not aborted) */
    int upload;   /* the frame changed */
};
extern struct g_sub_t g_sub;

/* the volume popup's state (vol_policy) */
struct g_vol_t {
    long seq;          /* the last line's number; -1 = none read yet (the first is only the starting point) */
    int level, max, muted, type;
    int fade;          /* the fade-out step in the frame, 0 = not fading */
    long long until;   /* shown until (monotonic ms), then faded out */
    long long read_at; /* the file is read at most every VOL_POLL_MS */
    int off;           /* decoder.novolume */
    unsigned shown;    /* how many times, for the log */
};
extern struct g_vol_t g_vol;

/* the frame rate overlay's state (fps_policy) */
enum { FPS_W = 232, FPS_H = 34, FPS_X = 12, FPS_Y = 12, FPS_RADIUS = 8 };
struct g_fps_t {
    int on;               /* decoder.showfps */
    int value;            /* the number in the frame, -1 none */
    int w, h;             /* the resolution in the frame */
    unsigned long last;   /* g_fps_shown at the last second */
    long long at;
};
extern struct g_fps_t g_fps;

/* ---- where the overlays go (2026-12-03, not car-tested) ----
 * CarPlay's dock, the phone's navigation bar, runs down the driver's side of the picture
 * (/fs/ram3/nbt-cp-drive-side, written by native_service: "left" or "right"; none = left). Every overlay drawn into
 * the subpicture (the trip box, the volume popup, the frame rate box) stays clear of it:
 *   the volume popup centred as before, pushed past the bar only if it would reach it; the frame rate box in the top
 *     corner, past the bar's width when the bar is on its side
 *   the trip box (user 2026-12-06: "Trip / Vehicle overlay: Right / Left" in Advanced, decoder.altoverlay in the
 *     package, none = right; the side is the driver's choice, the steering wheel's side does not move it): at the right
 *     or left edge as always; when the bar runs down that side, next to it instead, ALT_TRIP_INTO_BAR px into the bar's
 *     assumed width and ALT_TRIP_DROP px below its default height (the user's place, seen in the car on 2026-12-03:
 *     33 px left of the bar's edge with CarPlay's 140). Until 2026-12-06 the default was the edge away from the bar
 *     and the setting ("Alternative overlay position") the place next to it
 * decoder.panelx / decoder.panely still place the trip box exactly when they exist.
 * CAR-INPUT(cp-navbar-width): the bar's width is provisional, a little wider than it looks to be, so the overlays
 * rather keep away too far; decoder.cpbar (pixels, in the package) overrides it while it is measured. All of it is
 * read once a second (settings_poll) and applies at once: what is in the picture moves. */
enum { CP_NAVBAR_W = 140, ALT_TRIP_DROP = 128, ALT_TRIP_INTO_BAR = 33 };
struct g_lay_t {
    int right;   /* the bar is on the right (right-hand drive) */
    int bar;     /* its width now (CarPlay's) */
    int left;    /* the trip box on the left (decoder.altoverlay), else on the right */
};
extern struct g_lay_t g_lay;
void sub_ycrcb(double r, double g, double b, uint8_t out[3]);
void sub_box(void);

/* The stream's video mixer, as libnmsdk's OnVideoConfigure creates it: NVVAVideoMixerCreate(device, 0, width,
 * height, 0, 0), the last argument the most layers over the video (min(n, 4), mixer byte 0x6c), and
 * NVVAVideoMixerRender fails when given more layers than that (car 2026-11-26: every picture failed with the
 * subpicture on, "ERROR: NVVAVideoMixerRender failed"). So right after VideoConfigure (nothing else is running in the
 * library then: the worker thread is idle, no buffers, no stream, no picture yet) the same mixer with 1 layer replaces
 * it: created with the same arguments, put where the stream keeps it (CVideo + 0x60, which VideoRenderFrame and
 * CVideo::Destroy use), the old one destroyed. Its per-layer arrays are sized at creation ((2 x layers + 3) entries),
 * so the old mixer's limit cannot simply be raised in place. Only when the box can be shown at all. */
enum { NV_DEVICE_AT = 0x1e0, CVIDEO_MIXER_AT = 0x60 };
typedef void* (*nvva_mixer_create_fn)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef void (*nvva_destroy_fn)(void*);
extern int g_sub_mixer;
int panel_possible(int w, int out_h);
void sub_mixer(int w, int h, int buf_w, int out_h);
extern char g_panel_size[16];
void panel_geometry(void);
void panel_reset_for_reconfigure(void);
void sub_palette_make(uint8_t palette[48]);
void panel_open(void);
void sub_put(int x, int y, int w, int h, const uint8_t* src);
void sub_commit(void);
void box_put(void);
void box_take(void);

/* ---- the volume popup (user 2026-11-27) ----
 * iDrive's own volume popup is behind CarPlay's picture, so ours is drawn into it: the stock look
 * (photo of the car's screen, the user's, 2026-11-27: a dark translucent panel with a light top edge, a speaker, a
 * dark bar with a light outline and a cream fill with a bright end, below it the audio's name: "Entertainment"
 * (user 2026-11-27) where the photo had "Navigation"). 540 x 84, centred, its middle at 2/3 of the height. Sizes
 * measured on that photo (a camera picture of the screen, so to a pixel or two), but 64 px narrower than its 604
 * (user 2026-12-03: it covered the trip box at its alternative place, 110..366 x 229..396 in a 1280 picture, and
 * erased part of it on the way out; 540 starts at 370, the bar is shorter). Kept clear of the phone's navigation bar
 * (vol_x, g_lay). The name in our font (DejaVu Sans
 * 22 px, made bold by drawing it twice, 1 px apart), at the bar's left edge as on the photo.
 * The level comes from /fs/ram3/nbt-cp-volume, one line "<number> <level> <maximum> <muted 0/1> <type>", written by
 * nbt_knob from the audio master's volume status (MOST 20/00 C08) on every step (the number counts up, so the same
 * level again, at the maximum, shows the popup too). Type 1 = "Entertainment", 2 = "Telephone call" (the keys during a call,
 * car 2026-12-01), others "Volume".
 * By hand: echo "1 12 40 0 1" > /fs/ram3/nbt-cp-volume
 * The first line read is only the starting point. Shown for VOL_SHOW_MS after the last change (the stock timing is
 * not measured), only while the phone picture's window is shown (otherwise iDrive's own popup is on screen).
 * decoder.novolume (file in the package): never shown. */
#define VOL_FILE NBT_RAM_VOLUME
enum { VOL_W = 540, VOL_H = 84, VOL_SHOW_MS = 3000, VOL_POLL_MS = 50 };
enum { VOL_ICON_X = 48, VOL_ICON_W = 22, VOL_ICON_H = 26 };
enum { VOL_BAR_X = 108, VOL_BAR_Y = 11, VOL_BAR_W = VOL_W - VOL_BAR_X - 50, VOL_BAR_H = 22, VOL_GLOW = 12 };
enum { VOL_TEXT_TOP = 40 };   /* the name's glyph box (its capitals from about 5 px lower) */
enum { VOL_RADIUS = PANEL_RADIUS, VOL_ALPHA = 12 };   /* corners as the box's; the panel's opacity (of 15) */
/* dismissed: faded out in VOL_FADE_STEPS uploads over VOL_FADE_MS (user 2026-11-27) */
enum { VOL_FADE_MS = 300, VOL_FADE_STEPS = 6 };
extern uint8_t g_vol_faded[VOL_W * VOL_H];
extern uint8_t g_vol_px[VOL_W * VOL_H];
extern uint8_t g_vol_text[VOL_W * VOL_H];
void vol_text(const char* t, int x, int top);
int vol_x(void);
int vol_y(void);
double seg_dist2(double px, double py, double ax, double ay, double bx, double by);
int vol_speaker(double x, double y, int muted);
int vol_cover(int col, int row, double inset);
extern uint8_t g_vol_base[VOL_W * VOL_H];
extern int g_vol_base_muted, g_vol_base_type;
void vol_base(int muted, int type);
void vol_draw(int level, int max, int muted, int type);
void vol_policy(long long now);
extern uint8_t g_fps_px[FPS_W * FPS_H];
int round_cover(int col, int row, int w, int h, double r0, double inset);
void fps_draw(int value, int w, int h);
int fps_x(void);
int fps_y(void);
void fps_policy(long long now);
int side_of(const char* path);
void layout_poll(void);
void settings_poll(long long now);
void panel_policy(void);
int camera_coming(long long now);
void display_pause(void);
void display_resume(void);
void* display_thread(void* arg);
void post_picture(int w, int h);
int session_running(long long now);
int debug_interaction(long long now);
int car_value(const char* path);
int camera_coming(long long now);
void window_policy_locked(void);
void window_policy(void);
void window_policy_locked(void);
void stats_maybe(void);
void hw_give_up(const char* why);
int hw_row(VdpVideoSurface handle);
VdpStatus hw_failed(VdpStatus status);
VdpStatus hw_render(VdpDecoder decoder, VdpVideoSurface target, VdpPictureInfo const* info, uint32_t count, VdpBitstreamBuffer const* buffers);
void hw_release(void* opaque, uint8_t* data);
int hw_get_buffer(AVCodecContext* avctx, AVFrame* frame, int flags);

/* Reconfigure the already-open hardware INvVideo stream in-place for a new coded resolution (e.g. CarPlay 1280x480
 * <-> CarPlay 1280x720) without touching the KD/WAL stream or its RGB output buffers.
 * Verified in libnmsdk.so (2014): CNvVideoKDWM::OnVideoConfigure calls CVideo::Destroy() when already configured,
 * cleanly freeing the old NVVADecoder, mixer, 20 NV24 surfaces and subpicture surface while leaving the KD stream
 * (CVideo + 0x130), buffer map (+0x140), m_streamCreated (+0x158) and output buffers intact. OnVideoConfigure resets
 * the 8-bit KD frame sequence counter at CVideo + 0x15c (used by OnVideoRenderFrame's _NVVAOffsetAcquireRelease), so
 * we preserve it around VideoConfigure to avoid "buffer increment mismatch" in nvkdserver. */
enum { CVIDEO_SEQ_AT = 0x15c };
int car_reconfigure_hw(int w, int h, int pic_w, int pic_h);
enum AVPixelFormat hw_get_format(AVCodecContext* avctx, const enum AVPixelFormat* formats);
int decoder_open(void);
void decoder_reset(void);
void to_nv12(const AVFrame* f, struct picture* p);
void picture_out(const AVFrame* f);
void decode(uint8_t* data, size_t size);
void picture_out(const AVFrame* f);

/* ---- Annex B -> access units ---- */

enum { INPUT_SIZE = 1 << 20, AU_SIZE = 1 << 20 };
extern uint8_t g_input[INPUT_SIZE];
extern uint8_t g_au[AU_SIZE + AV_INPUT_BUFFER_PADDING_SIZE];
extern size_t g_au_len;
extern int g_au_slices;
void nal_unit(const uint8_t* nal, size_t len);
int read_session(int fd);
int run(void);
int kd_main(int argc, const char* const* argv);
int usage(void);
#endif

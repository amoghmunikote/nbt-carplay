/* nbt_decoder: Android Auto's picture through the car's own video path (2026-11-19).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (GPL-3.0-only, with the additional permission under GPLv3 section 7 in README.md, "License"; text: LICENSE-GPL-3.0.txt)
 *
 * The phone's H.264 (Annex B, from native_service's FIFO) is decoded on the CPU with FFmpeg 2.8 (H.264 only, with its
 * SIMD assembly, scripts/build/ffmpeg_qnx.py) and handed to libnmsdk's INvVideo, which converts every picture into its own
 * NV24 surfaces and composites the stream into iDrive's EARLYVIDEO layer; libwal_nvidia places, raises and shows it.
 *
 *   nbt_decoder --input FIFO [--ready FILE] [--size WxH] [--fps 30|60]
 *   nbt_decoder --bench FILE         decode only, as fast as possible, and print the rate (no display needed)
 *
 *   --input  Annex B stream; one writer per Android Auto session, the program stays for the next one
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
 *   0 = never); in /var/opt/hmi/data/rw/NbtAndroidAutoRT: decoder.timeout (NV_NMSDK_TASK_TIMEOUT_MS, default 3000),
 *   decoder.repeat (ms without a new picture before the last one is handed to the car again, default 50, 0 = never).
 *
 * Threads
 *   main, inside NvKdLaunch: reads the FIFO, cuts it into access units, decodes, writes the picture as NV12 into a
 *     three-picture mailbox (the newest picture replaces one not yet taken); runs the window policy every <= 100 ms
 *   display: takes the newest picture and, while the window is shown, uploads it (VideoFrame) and presents it
 *     (VideoRenderFrame); with nothing new for decoder.repeat ms, the last picture again (the car fades the window out
 *     when no picture comes for a short while: still screens such as YouTube Music flickered)
 * Window policy: shown while the Android Auto page is in front (no /fs/ram3/nbt-aa-hidden), the session runs
 *   (/fs/ram3/nbt-aa-state says state=running and is at most 5 s old; a stop counts after 1.5 s) and pictures keep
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
 *     (1052 - 28), which iDrive leaves alone while Android Auto is in front (car 2026-11-19)
 * The program ends with _exit(): returning through NvKdLaunch crashed in the libraries' cleanup (car 2026-11-19).
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#ifdef __QNXNTO__
#include <spawn.h>   /* spawn(), struct inheritance */
#else
#include <spawn.h>   /* posix_spawn (host tests) */
#endif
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
#include "nbt_decoder.h"

static int g_stream_id = STREAM_ID;

/* ---- the car's interfaces (types in nbt_decoder.h) ---- */

/* ICallback for VideoOpen: nothing to report with decoder type 0, every method returns 0 */
static int callback_nothing(void) { return 0; }
static void* g_callback_methods[32];
static struct { void** methods; } g_callback = {g_callback_methods};

/* ---- state ---- */

struct decoder_opt g_opt = {0, 0, 1280, 480, 30, 0, 5000, 50, 0, 0, 0, 0, 0};

/* rows of a decoded picture that are shown */
int shown_rows(int height) { return g_opt.rows && height > g_opt.rows ? g_opt.rows : height; }

volatile sig_atomic_t g_quit;
extern char** environ;

struct car_state g_car;

struct picture_box g_box = {.writing = 0, .newest = 1, .showing = 2, .lock = PTHREAD_MUTEX_INITIALIZER,
                            .posted = PTHREAD_COND_INITIALIZER};

struct window_state g_win = {-1, 0, 0, 0, 0, 0, 1, 0};

/* statistics per interval (the display thread's part under g_box.lock), logged every 5 s: received = access units
 * from the FIFO (pictures the phone sent), decoded = pictures the decoder returned (counted when the call, VideoDecode
 * with --hw included, has come back), shown = new pictures the car took (VideoFrame / VideoRenderFrame succeeded),
 * repeated = the last picture again, replaced = decoded but never shown (a newer one came first) */
static struct {
    long long since;
    unsigned long received, decoded, errors, replaced, shown, hidden, repeated, present_errors;
    long long decode_us, decode_max, upload_us, upload_max;
    unsigned long total;
} g_stat;

unsigned long g_fps_shown;

static AVCodecContext* g_dec;
static AVFrame* g_frame;

/* ---- helpers ---- */


void say(const char* fmt, ...)
{
    char line[400];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof(line), fmt, a);
    va_end(a);
    const long long ms = nbt_now_ms();
    printf("%5lld.%03lld %s\n", ms / 1000 % 100000, ms % 1000, line);
    fflush(stdout);
}

static long read_number(const char* path, long fallback)
{
    long v = fallback;
    FILE* f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%ld", &v) != 1)
            v = fallback;
        fclose(f);
    }
    return v;
}

static void on_signal(int sig)
{
    (void)sig;
    g_quit = 1;
}

/* ---- car: video and window ---- */

static int car_open(void)
{
    void* lib = dlopen("libnmsdk.so", RTLD_NOW | RTLD_GLOBAL);
    void* (*get)(void) = lib ? (void* (*)(void))dlsym(lib, "_ZN8INvVideo10GetNvVideoEv") : 0;
    g_car.lib = lib;
    g_car.nv = get ? get() : 0;
    if (!g_car.nv) {
        say("video: libnmsdk.so not usable (%s)", lib ? "no INvVideo" : dlerror());
        return -1;
    }
    const int r = ((nv_init_fn)nv_method(g_car.nv, NV_INIT))(g_car.nv);
    if (r < 0) {
        say("video: Init failed 0x%08x", r);
        return -1;
    }

    void* wal = dlopen("/opt/sys/lib/libwal_nvidia.so", RTLD_NOW | RTLD_GLOBAL);
    if (!wal)
        wal = dlopen("libwal_nvidia.so", RTLD_NOW | RTLD_GLOBAL);
    wal_create_fn create = wal ? (wal_create_fn)dlsym(wal, "_ZN3wal15WalHmiInterface9createPtrEv") : 0;
    if (create) {
        g_car.place = (wal_place_fn)dlsym(wal, "_ZN3wal15WalHmiInterface24setWindowPositionAndSizeEmmmmm");
        g_car.order = (wal_order_fn)dlsym(wal, "_ZN3wal15WalHmiInterface9setZOrderEPKNS0_12OrderTypeDefEm");
        g_car.visible = (wal_visible_fn)dlsym(wal, "_ZN3wal15WalHmiInterface10setVisibleEmb");
        if (g_car.place && g_car.order && g_car.visible)
            g_car.wal = create();
    }
    if (!g_car.wal)
        say("window: libwal_nvidia.so not usable, the picture cannot be shown");
    g_car.window = (unsigned long)(LAYER_VIDEO + STREAM_ID);
    return 0;
}

/* the stream, sized like the first picture: decoder 0 = pictures from VideoFrame, DECODER_H264 = from VideoDecode;
 * source = the part of the picture shown, destination = where it goes in the stream's buffers (both 0 = the whole
 * picture); out_h = the height of those buffers (the window shows a whole buffer), h for the whole picture */
static void car_release(int streamed);

int car_stream_with(int w, int h, uint32_t decoder, uint32_t surfaces, const struct rect* source,
                    const struct rect* destination, int out_h)
{
    for (int i = 0; i < 32; ++i)
        g_callback_methods[i] = (void*)callback_nothing;
    static uint8_t decoder_conf[32];
    void* nv = g_car.nv;
    int r = ((nv_open_fn)nv_method(nv, NV_OPEN))(nv, &g_car.stream, &g_callback, 0, decoder_conf);
    if (r < 0 || !g_car.stream) {
        say("video: VideoOpen failed 0x%08x", r);
        return -1;
    }
    const struct conf_video conf = {(uint32_t)w, (uint32_t)h, 1.0f, (float)g_opt.fps, 0, decoder, 0, 0, 0, 50000000u, 0,
                                    surfaces, g_stream_id};
    r = ((nv_configure_fn)nv_method(nv, NV_CONFIGURE))(nv, g_car.stream, &conf);
    if (r < 0) {
        say("video: VideoConfigure failed 0x%08x", r);
        car_release(0);
        return -1;
    }
    sub_mixer(w, h, out_h);
    for (int i = 0; i < BUFFERS; ++i) {
        r = ((nv_buffer_fn)nv_method(nv, NV_BUFFER))(nv, &g_car.buffers[i], (uint32_t)w, (uint32_t)out_h, 0.0f, 0);
        if (r < 0) {
            say("video: VideoBufferCreate failed 0x%08x", r);
            car_release(0);
            return -1;
        }
    }
    r = ((nv_stream_fn)nv_method(nv, NV_STREAM))(nv, g_car.stream, g_car.buffers, BUFFERS);
    if (r < 0) {
        say("video: VideoStreamCreate failed 0x%08x", r);
        car_release(0);
        return -1;
    }
    const struct rect all = {0, 0, (uint32_t)w, (uint32_t)h};
    ((nv_rect_fn)nv_method(nv, NV_SOURCE))(nv, g_car.stream, source ? source : &all);
    ((nv_rect_fn)nv_method(nv, NV_DEST))(nv, g_car.stream, destination ? destination : &all);
    g_car.w = w;
    g_car.h = h;
    g_car.out_h = out_h;
    g_car.ready = 1;
    {   /* for native_service: a car stream was set up in this boot (another nbt_decoder would need a reboot) */
        const int fd = open("decoder.streamed", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0)
            close(fd);
    }
    if (!g_opt.dummy) {   /* for native_service: the stream for the phone's picture exists (its format is fixed now) */
        const int fd = open("decoder.picture", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0)
            close(fd);
    }
    say("video: stream %dx%d (buffers %dx%d) at %d fps, id %d, %s (window %lu, %dx%d on the display)", w, h, w, out_h,
        g_opt.fps, g_stream_id, decoder ? "decoded by the car" : "pictures from the CPU", g_car.window, g_opt.width,
        g_opt.height);
    panel_open();
    return 0;
}

static int car_stream(int w, int h) { return car_stream_with(w, h, 0, SURFACES, 0, 0, h); }

static void window_set(int show)
{
    if (!g_car.wal)
        return;
    if (show) {
        /* OrderTypeDef (libwal_nvidia setZOrder): window id, then the z value as 16 bits; sent to WalServer. z 64, not 0:
         * another NBT project (2026-11-26) found z 0 has side effects in WalServer and uses 64 */
        const struct { uint32_t id; uint16_t z, pad; } order = {(uint32_t)g_car.window, 64, 0};
        g_car.place(g_car.wal, g_car.window, 0, 0, (unsigned long)g_opt.width, (unsigned long)g_opt.height);
        g_car.order(g_car.wal, &order, 1);
    }
    g_car.visible(g_car.wal, g_car.window, show);
}

/* the stream, its buffers and the decoder handed back (2026-11-24). The stream lives in the window server
 * (kdCreateStreamNV, buffers in our memory) and, as it looks, does not end with the process: car, unplug the iPhone,
 * restart the service, plug it in: the next nbt_decoder's stream (same id) showed garbage and the head unit went
 * down. streamed: VideoStreamCreate worked. */
static void car_release(int streamed)
{
    void* nv = g_car.nv;
    int r1 = 0, r2 = 0, r3 = 0;
    if (streamed)
        r1 = ((nv_handle_fn)nv_method(nv, NV_STREAM_DESTROY))(nv, g_car.stream);
    for (int i = 0; i < BUFFERS; ++i)
        if (g_car.buffers[i]) {
            const int r = ((nv_handle_fn)nv_method(nv, NV_BUFFER_DESTROY))(nv, g_car.buffers[i]);
            if (r < 0)
                r2 = r;
            g_car.buffers[i] = 0;
        }
    if (g_car.stream)
        r3 = ((nv_handle_fn)nv_method(nv, NV_CLOSE))(nv, g_car.stream);
    g_car.stream = 0;
    g_car.ready = 0;
    say("video: stream closed (stream 0x%08x, buffers 0x%08x, close 0x%08x)", r1, r2, r3);
}

static pthread_t g_display;
static int g_display_started;
/* pdc-release: the display thread leaves the car stream alone while it is closed (under g_box.lock) */
static volatile int g_pause_req, g_display_parked;
/* 1 while the picture is hidden (parking assistant, camera, another page): no picture counts for the window until it is back, so the
 * window is shown again only after a fresh picture was posted (car 2026-12-04: shown with an old picture, the window server asserted
 * on window 1024 right after the camera: buf count 3, buf last 2, buf curr 0) */
static volatile int g_cam_hidden;
static int g_quiesce = -1;          /* package file bg-focus: -1 not read yet */
static int g_pdc_release = -1;      /* package file pdc-release (see pdc_policy) */
static int g_released;              /* our car stream is closed for the reversing camera */
static int g_rebuild_idr;           /* after the camera: no decoding until a key frame, no time limit */

/* before the program ends: the display thread stopped, the window hidden, the stream closed */
void car_close(void)
{
    g_quit = 1;
    if (g_display_started) {
        pthread_mutex_lock(&g_box.lock);
        pthread_cond_broadcast(&g_box.posted);
        pthread_mutex_unlock(&g_box.lock);
        pthread_join(g_display, 0);
        g_display_started = 0;
    }
    if (!g_car.ready)
        return;
    window_set(0);
    car_release(1);
}

static unsigned long g_turn;

/* --hw: show a surface the car decoded (no copy) */
static void car_present_surface(const struct picture* p, int repeat)
{
    uint8_t params[64];
    memset(params, 0, sizeof(params));
    params[0] = PICTURE_FRAME;
    memcpy(params + 0xc, &p->surface, sizeof(p->surface));   /* the surface to show (0 = the one VideoFrame filled) */
    params[0x14] = 1;
    const long long t0 = nbt_now_us();
    const int r = ((nv_render_fn)nv_method(g_car.nv, NV_RENDER))(g_car.nv, g_car.buffers[g_turn++ % BUFFERS], g_car.stream,
                                                                params);
    const long long dt = nbt_now_us() - t0;
    if (r < 0)
        say("video: VideoRenderFrame failed 0x%08x (picture %lu, surface %p)", r, p->number, p->surface);
    if (r < 0 && g_sub_live)
        g_sub_failed = 1;
    pthread_mutex_lock(&g_box.lock);
    if (r < 0)
        ++g_stat.present_errors;
    else if (repeat)
        ++g_stat.repeated;
    else {
        ++g_stat.shown;
        ++g_fps_shown;
    }
    g_stat.upload_us += dt;
    if (dt > g_stat.upload_max)
        g_stat.upload_max = dt;
    pthread_mutex_unlock(&g_box.lock);
}

/* upload and present one picture; the buffer turns over with every picture the car took */
static void car_present(const struct picture* p, int repeat)
{
    static unsigned long presented;
    if (p->surface) {
        car_present_surface(p, repeat);
        return;
    }
    const uint8_t* planes[3] = {p->y, p->uv, 0};
    const uint32_t pitches[3] = {(uint32_t)g_car.w, (uint32_t)g_car.w, 0};
    const int64_t pts = (int64_t)++presented * 1000000 / g_opt.fps;   /* every hand-over, repeats too */
    const long long t0 = nbt_now_us();
    int r = ((nv_frame_fn)nv_method(g_car.nv, NV_FRAME))(g_car.nv, g_car.stream, FORMAT_NV12, planes, pitches, pts,
                                                         PICTURE_FRAME, 0);
    const long long dt = nbt_now_us() - t0;
    if (r < 0) {
        say("video: VideoFrame failed 0x%08x after %lld ms (picture %lu)", r, dt / 1000, p->number);
        pthread_mutex_lock(&g_box.lock);
        ++g_stat.present_errors;
        pthread_mutex_unlock(&g_box.lock);
        return;
    }
    uint8_t params[64];
    memset(params, 0, sizeof(params));
    params[0] = PICTURE_FRAME;
    params[0x14] = 1;   /* set on the car since the first working picture; its meaning is not traced in the library */
    r = ((nv_render_fn)nv_method(g_car.nv, NV_RENDER))(g_car.nv, g_car.buffers[g_turn++ % BUFFERS], g_car.stream, params);
    if (r < 0)
        say("video: VideoRenderFrame failed 0x%08x (picture %lu)", r, p->number);
    if (r < 0 && g_sub_live)
        g_sub_failed = 1;
    pthread_mutex_lock(&g_box.lock);
    if (r < 0)
        ++g_stat.present_errors;
    else if (repeat)
        ++g_stat.repeated;
    else {
        ++g_stat.shown;
        ++g_fps_shown;
    }
    g_stat.upload_us += dt;
    if (dt > g_stat.upload_max)
        g_stat.upload_max = dt;
    pthread_mutex_unlock(&g_box.lock);
}


/* ---- display thread ---- */

/* the newest picture; with nothing new for repeat_ms while the window is shown, the last one again: the car fades the
 * window out when no picture comes for a short while (car 2026-11-19: YouTube Music, ~6 pictures/s, the picture and
 * iDrive's page alternating about twice a second; Waze at ~30/s was steady) */
static void* display_thread(void* arg)
{
    (void)arg;
    int have = 0;
    for (;;) {
        pthread_mutex_lock(&g_box.lock);
        int repeat = 0;
        while (!g_pause_req && !g_box.fresh && !g_quit && !repeat) {
            if (!have || g_win.shown != 1 || g_opt.repeat_ms <= 0) {
                pthread_cond_wait(&g_box.posted, &g_box.lock);
                continue;
            }
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += g_opt.repeat_ms % 1000 * 1000000;
            until.tv_sec += g_opt.repeat_ms / 1000 + until.tv_nsec / 1000000000;
            until.tv_nsec %= 1000000000;
            if (pthread_cond_timedwait(&g_box.posted, &g_box.lock, &until) == ETIMEDOUT && !g_box.fresh)
                repeat = 1;
        }
        if (g_quit) {
            pthread_mutex_unlock(&g_box.lock);
            return 0;
        }
        if (g_pause_req) {   /* the stream is being closed for the reversing camera: touch nothing, forget the last picture */
            have = 0;
            g_display_parked = 1;
            while (g_pause_req && !g_quit)
                pthread_cond_wait(&g_box.posted, &g_box.lock);
            g_display_parked = 0;
            pthread_mutex_unlock(&g_box.lock);
            continue;
        }
        if (!repeat) {
            const int take = g_box.newest;
            g_box.newest = g_box.showing;
            g_box.showing = take;
            g_box.fresh = 0;
            have = 1;
            if (g_win.shown != 1)
                ++g_stat.hidden;
        }
        const int show = g_box.showing;
        pthread_mutex_unlock(&g_box.lock);
        if (g_win.shown == 1)
            car_present(&g_box.pic[show], repeat);
    }
}

static void post_picture(void)
{
    static int started;
    pthread_mutex_lock(&g_box.lock);
    const int done = g_box.writing;
    g_box.writing = g_box.newest;
    g_box.newest = done;
    if (g_box.fresh)
        ++g_stat.replaced;
    g_box.fresh = 1;
    pthread_cond_signal(&g_box.posted);
    pthread_mutex_unlock(&g_box.lock);
    if (!started) {
        started = 1;
        if (pthread_create(&g_display, 0, display_thread, 0) != 0) {
            say("display thread could not start");
            g_quit = 1;
        } else
            g_display_started = 1;
    }
}

/* ---- window policy ---- */

static int session_running(long long now)
{
    if (now - g_win.state_read >= 500) {
        g_win.state_read = now;
        int running = 0;
        struct stat st;
        if (stat(STATE_FILE, &st) == 0 && time(0) - st.st_mtime <= 5) {
            char text[200] = "";
            const int fd = open(STATE_FILE, O_RDONLY);
            if (fd >= 0) {
                const ssize_t n = read(fd, text, sizeof(text) - 1);
                text[n > 0 ? n : 0] = 0;
                close(fd);
            }
            running = strstr(text, "state=running") != 0;
        }
        if (running) {
            g_win.stopped_since = 0;
            if (!g_win.running)
                say("session: running");
            g_win.running = 1;
        } else {
            if (!g_win.stopped_since)
                g_win.stopped_since = now;
            if (g_win.running && now - g_win.stopped_since >= 1500) {
                say("session: not running, window hidden");
                g_win.running = 0;
            }
        }
    }
    return g_win.running;
}

/* "Debug interaction" in iDrive's Advanced settings (user 2026-11-28): decoder.debuginteraction in the package keeps
 * the picture hidden (the session, sound and input go on), so what iDrive does on our pages can be seen. Looked at
 * once a second. */
static int debug_interaction(long long now)
{
    static long long at;
    static int on;
    if (now >= at) {
        at = now + 1000;
        const int v = access(RT_DIR "/decoder.debuginteraction", F_OK) == 0;
        if (v != on)
            say("debug interaction %s: picture %s", v ? "on" : "off", v ? "kept hidden" : "as usual");
        on = v;
    }
    return on;
}

/* 1 while the parking assistant is on (the plugin writes the car's PDCStatus into this file) */
static int pdc_on(void)
{
    char text[160] = "";
    const int fd = open(NBT_RAM_PDC, O_RDONLY);
    if (fd < 0)
        return 0;
    const ssize_t n = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[n > 0 ? n : 0] = 0;
    return strstr(text, "\"PDCStatus\":1") != 0;
}

/* 2: reverse just engaged (for 1 s), 1: parking assistant on, 0: neither. Our picture has to stop at once: the window server
 * needs about 0.25 s of silence from our stream before the camera's stream starts, otherwise it asserts when the camera closes and
 * the head unit resets. */
static int camera_coming(long long now)
{
    static long long read_at, reverse_until;
    static int gear = -1, pdc = -1;
    if (now >= read_at) {
        read_at = now + 20;
        const int g = nbt_read_int(NBT_RAM_GEAR), p = nbt_read_int(NBT_RAM_PDC);
        if (g >= 0) {
            if (g == 2 && gear != 2)
                reverse_until = now + 1000;
            gear = g;
        }
        if (p >= 0)
            pdc = p;
    }
    return now < reverse_until ? 2 : pdc == 1;
}

/* pdc-release (car 2026-11-30): the window server keeps two video streams only (stream[0] our placeholder, stream[1] ours); the
 * reversing camera makes a third, overwrites ours, and after the camera the window server asserts on our window 1024 and the head
 * unit resets (car-docs PDC-CRASH.md). So our stream is closed when the parking assistant comes up, before the camera can take its
 * slot, and built again by the first key frame after it (the way NBT-AAD does it on the EVO: close the decoder context, rebuild it,
 * wait for an IDR). Needs bg-focus behaviour of the phone (native_service sets NBT_AA_BG_FOCUS too): it pauses its video while the
 * picture is hidden and sends a key frame when the page is back. Main thread only (the decoding thread). */
static void stream_release_for_camera(void)
{
    say("pdc: closing our stream for the camera");
    if (g_display_started) {
        pthread_mutex_lock(&g_box.lock);
        g_pause_req = 1;
        pthread_cond_broadcast(&g_box.posted);
        pthread_mutex_unlock(&g_box.lock);
        for (int i = 0; i < 300 && !g_display_parked && !g_quit; ++i)
            usleep(10000);
        if (!g_display_parked)
            say("pdc: the display thread did not park in 3 s, going on");
    }
    if (g_car.ready) {
        window_set(0);
        g_win.shown = 0;
    }
    g_win.last_picture = 0;   /* hidden until a picture of the new stream */
    g_win.stale_said = 0;
    pthread_mutex_lock(&g_box.lock);
    g_box.fresh = 0;
    for (int i = 0; i < 3; ++i) {
        if (g_box.pic[i].hw)
            av_frame_unref(g_box.pic[i].hw);
        g_box.pic[i].surface = 0;
    }
    pthread_mutex_unlock(&g_box.lock);
    if (g_dec)
        avcodec_free_context(&g_dec);   /* the next key frame opens it again and FFmpeg asks for the format again */
    if (g_frame)
        av_frame_free(&g_frame);
    for (int i = 0; i < 3; ++i) {
        if (g_box.pic[i].hw)
            av_frame_free(&g_box.pic[i].hw);
        free(g_box.pic[i].y);
        free(g_box.pic[i].uv);
        g_box.pic[i].y = 0;
        g_box.pic[i].uv = 0;
    }
    hw_reset();
    if (g_car.ready)
        car_release(1);
    panel_reset();   /* panel_open must run again for the new stream */
    g_released = 1;
    g_rebuild_idr = 0;
    pthread_mutex_lock(&g_box.lock);
    g_pause_req = 0;   /* the display thread goes on; nothing to show until the new stream posts a picture */
    pthread_cond_broadcast(&g_box.posted);
    pthread_mutex_unlock(&g_box.lock);
    say("pdc: our stream is closed, the camera can have its slot");
}

static void pdc_policy(void)
{
    if (g_pdc_release < 0) {
        g_quiesce = access(RT_DIR "/bg-focus", F_OK) == 0;
        g_pdc_release = access(RT_DIR "/pdc-release", F_OK) == 0;
    }
    if (!g_pdc_release)
        return;
    static long long at;
    const long long now = nbt_now_ms();
    if (now < at)
        return;
    at = now + 100;
    const int on = pdc_on();
    if (on && !g_released)
        stream_release_for_camera();
    else if (!on && g_released) {
        g_released = 0;
        g_rebuild_idr = 1;
        say("pdc: over, waiting for a key frame to build the stream again");
    }
}

static void window_policy(void)
{
    pdc_policy();
    const long long now = nbt_now_ms();
    g_cam_hidden = access(HIDDEN_FILE, F_OK) == 0;
    if (g_cam_hidden)
        g_win.last_picture = 0;   /* shown again only after a picture that was posted once the picture is back */
    const int camera = camera_coming(now);   /* 2: reverse just engaged, 1: parking assistant on */
    /* a picture of this session first: the stream still holds the previous session's last one */
    int show = g_win.last_picture && access(HIDDEN_FILE, F_OK) != 0 && session_running(now) && !debug_interaction(now) &&
               camera != 2;
    if (show && g_opt.stale_ms && now - g_win.last_picture >= g_opt.stale_ms) {
        if (!g_win.stale_said)
            say("window: no picture for %ld ms, hidden", g_opt.stale_ms);
        g_win.stale_said = 1;
        show = 0;
    }
    if (show)
        g_win.hide_from = 0;
    else {
        if (!g_win.hide_from)
            g_win.hide_from = now + 400;
        if (g_win.shown == 1 && now < g_win.hide_from && !camera)
            show = 1;   /* not yet */
    }
    if (!g_car.ready || (show == g_win.shown && now < g_win.refresh_at)) {
        panel_policy();
        return;
    }
    if (show != g_win.shown)
        say("window: %s%s", show ? "shown" : "hidden",
                show || !camera ? "" : camera == 2 ? " at once (reverse)" : " at once (parking assistant)");
    window_set(show);
    g_win.shown = show;
    g_win.refresh_at = now + 2000;
    panel_policy();
}

/* ---- decoding ---- */

static void stats_maybe(void)
{
    const long long now = nbt_now_ms();
    if (!g_stat.since)
        g_stat.since = now;
    if (now - g_stat.since < 5000)
        return;
    pthread_mutex_lock(&g_box.lock);
    const double secs = (now - g_stat.since) / 1000.0;
    const unsigned long presents = g_stat.shown + g_stat.repeated + g_stat.present_errors;
    if (g_stat.received || g_stat.errors)
        say("stats %.1f s: received %lu (%.1f/s), decoded %lu (%.1f/s), shown %lu (%.1f/s) + %lu repeats, %lu replaced, "
            "%lu while hidden, %lu decode / %lu show errors; decode %.1f ms per call (max %.1f), show %.1f ms (max %.1f)",
            secs, g_stat.received, g_stat.received / secs, g_stat.decoded, g_stat.decoded / secs, g_stat.shown,
            g_stat.shown / secs, g_stat.repeated, g_stat.replaced, g_stat.hidden, g_stat.errors, g_stat.present_errors,
            g_stat.received ? g_stat.decode_us / 1000.0 / g_stat.received : 0.0, g_stat.decode_max / 1000.0,
            presents ? g_stat.upload_us / 1000.0 / presents : 0.0, g_stat.upload_max / 1000.0);
    hw_stats();
    const unsigned long total = g_stat.total;
    memset(&g_stat, 0, sizeof(g_stat));
    g_stat.total = total;
    g_stat.since = now;
    pthread_mutex_unlock(&g_box.lock);
}

static int decoder_open(void)
{
    avcodec_register_all();
    AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    g_dec = codec ? avcodec_alloc_context3(codec) : 0;
    g_frame = av_frame_alloc();
    if (!g_dec || !g_frame)
        return -1;
    g_dec->thread_count = 1;
    g_dec->flags |= AV_CODEC_FLAG_LOW_DELAY;   /* a picture out for every picture in */
    if (g_opt.hw) {
        if (hw_attach(g_dec) < 0)
            return -1;
        for (int i = 0; i < 3; ++i)
            if (!(g_box.pic[i].hw = av_frame_alloc()))
                return -1;
    }
    if (avcodec_open2(g_dec, codec, 0) < 0)
        return -1;
    const int cpu = av_get_cpu_flags();
    say("decoder: FFmpeg %s H.264, SIMD%s%s%s", av_version_info(), cpu & AV_CPU_FLAG_SSE2 ? " SSE2" : "",
        cpu & AV_CPU_FLAG_SSSE3 ? " SSSE3" : "", cpu & AV_CPU_FLAG_SSE4 ? " SSE4.1" : "");
    return 0;
}

/* I420 -> NV12 into the picture being written */
static void to_nv12(const AVFrame* f, struct picture* p)
{
    const int h = shown_rows(f->height);
    for (int row = 0; row < h; ++row)
        memcpy(p->y + (size_t)row * g_car.w, f->data[0] + (size_t)row * f->linesize[0], (size_t)f->width);
    for (int row = 0; row < h / 2; ++row) {
        const uint8_t* u = f->data[1] + (size_t)row * f->linesize[1];
        const uint8_t* v = f->data[2] + (size_t)row * f->linesize[2];
        uint8_t* out = p->uv + (size_t)row * g_car.w;
        for (int x = 0; x < f->width / 2; ++x) {
            out[0] = u[x];
            out[1] = v[x];
            out += 2;
        }
    }
}

static void picture_out(const AVFrame* f);

/* Package file bg-focus (see native_service): while the picture is hidden (/fs/ram3/nbt-aa-hidden: the parking assistant, the
 * reversing camera, another iDrive page) no access unit is decoded or shown, and after the hidden period decoding starts again at
 * the next key frame (the phone is told to pause the video and sends a fresh key frame when the page is back, NBT_AA_BG_FOCUS).
 * Why: the reversing camera makes its own video stream, and the window server keeps only two (stream[0], stream[1]): the
 * placeholder and our stream. The camera overwrites ours, and our decoder went on decoding into a stream the window server no
 * longer knows; after the camera the head unit reset (watchdog, "WAL_write ERROR: 9 = Bad file descriptor", car 2026-11-30). */
static int g_was_hidden;
static long long g_idr_wait_from;   /* 0, or when the wait for a key frame began */

static int au_has_idr(const uint8_t* d, size_t n)
{
    for (size_t i = 0; i + 4 <= n; ++i)
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1 && (d[i + 3] & 0x1f) == 5)
            return 1;
    return 0;
}

/* 1 = this access unit is not decoded */
static int quiesce_drops(const uint8_t* data, size_t size)
{
    if (g_quiesce < 0) {
        g_quiesce = access(RT_DIR "/bg-focus", F_OK) == 0;
        g_pdc_release = access(RT_DIR "/pdc-release", F_OK) == 0;
    }
    if (g_released)
        return 1;   /* the parking assistant / camera is up: our stream is closed, nothing to decode into */
    if (g_rebuild_idr) {   /* the stream is built again by the first key frame (hw_get_format / the first picture) */
        if (!au_has_idr(data, size))
            return 1;
        g_rebuild_idr = 0;
        say("decoder: key frame after the camera, building the stream again");
        return 0;
    }
    if (!g_quiesce)
        return 0;
    if (access(HIDDEN_FILE, F_OK) == 0) {
        g_was_hidden = 1;
        return 1;
    }
    if (g_was_hidden) {
        g_was_hidden = 0;
        g_idr_wait_from = nbt_now_ms();
        say("decoder: picture back, waiting for a key frame");
    }
    if (g_idr_wait_from) {
        if (!au_has_idr(data, size)) {
            if (nbt_now_ms() - g_idr_wait_from < 3000)
                return 1;
            say("decoder: no key frame in 3 s, decoding on");   /* the phone did not send one: a few damaged pictures, no freeze */
        } else
            say("decoder: key frame, decoding again after %lld ms", nbt_now_ms() - g_idr_wait_from);
        g_idr_wait_from = 0;
    }
    return 0;
}

static void decode(uint8_t* data, size_t size)
{
    if (quiesce_drops(data, size))
        return;
    if (!g_dec && decoder_open() < 0) {
        say("decoder: FFmpeg H.264 not available");
        g_quit = 1;
        return;
    }
    memset(data + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    AVPacket pkt;
    av_init_packet(&pkt);
    pkt.data = data;
    pkt.size = (int)size;
    int got = 0;
    ++g_stat.received;
    const long long t0 = nbt_now_us();
    const int r = avcodec_decode_video2(g_dec, g_frame, &got, &pkt);
    const long long dt = nbt_now_us() - t0;
    g_stat.decode_us += dt;
    if (dt > g_stat.decode_max)
        g_stat.decode_max = dt;
    if (r < 0) {
        ++g_stat.errors;
        return;
    }
    if (!got)
        return;
    ++g_stat.decoded;
    ++g_stat.total;
    picture_out(g_frame);
    if (g_dec->refcounted_frames)
        av_frame_unref(g_frame);
}

/* a decoded picture to the display thread */
static void picture_out(const AVFrame* f)
{
    if (g_opt.bench)
        return;
    if (f->format == AV_PIX_FMT_VDPAU) {
        const int handle = (int)(intptr_t)f->data[3];
        if (!hw_surface(handle)) {
            ++g_stat.errors;
            return;
        }
        const long long now = nbt_now_ms();
        if (g_win.last_picture && now - g_win.last_picture >= 1000)
            say("decoder: %lld ms without a picture%s", now - g_win.last_picture, g_win.stale_said ? ", shown again" : "");
        if (!g_cam_hidden)
            g_win.last_picture = now;
        g_win.stale_said = 0;
        struct picture* p = &g_box.pic[g_box.writing];
        av_frame_unref(p->hw);   /* its surface may be decoded into again */
        if (av_frame_ref(p->hw, f) < 0) {
            ++g_stat.errors;
            return;
        }
        p->surface = hw_surface(handle);
        p->number = g_stat.total;
        post_picture();
        return;
    }
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) {
        ++g_stat.errors;
        return;
    }
    if (!g_car.ready) {
        say("decoder: first picture %dx%d%s", f->width, f->height, shown_rows(f->height) < f->height ? ", top rows only" : "");
        if (car_stream(f->width & ~1, shown_rows(f->height) & ~1) != 0) {
            g_quit = 1;
            return;
        }
        for (int i = 0; i < 3; ++i) {
            g_box.pic[i].y = (uint8_t*)malloc((size_t)g_car.w * g_car.h);
            g_box.pic[i].uv = (uint8_t*)malloc((size_t)g_car.w * g_car.h / 2);
            if (!g_box.pic[i].y || !g_box.pic[i].uv) {
                say("out of memory");
                g_quit = 1;
                return;
            }
        }
    }
    if (f->width > g_car.w || shown_rows(f->height) > g_car.h) {
        ++g_stat.errors;   /* larger than the stream set up for the first picture */
        return;
    }
    const long long now = nbt_now_ms();
    if (g_win.last_picture && now - g_win.last_picture >= 1000)
        say("decoder: %lld ms without a picture%s", now - g_win.last_picture, g_win.stale_said ? ", shown again" : "");
    if (!g_cam_hidden)
        g_win.last_picture = now;
    g_win.stale_said = 0;
    struct picture* p = &g_box.pic[g_box.writing];
    to_nv12(f, p);
    p->number = g_stat.total;
    post_picture();
}

/* ---- Annex B -> access units ---- */

enum { INPUT_SIZE = 1 << 20, AU_SIZE = 1 << 20 };
static uint8_t g_input[INPUT_SIZE];
static uint8_t g_au[AU_SIZE + AV_INPUT_BUFFER_PADDING_SIZE];
static size_t g_au_len;
static int g_au_slices;

/* a NAL unit with its start code; a new access unit starts with AUD, SPS, PPS, SEI or types 14-18 after a slice, or
 * with a slice whose first_mb_in_slice is 0 (its first bit is 1) */
static void nal_unit(const uint8_t* nal, size_t len)
{
    const size_t head = nal[2] == 1 ? 3 : 4;
    if (len <= head)
        return;
    const int type = nal[head] & 0x1f;
    if (type == 12)
        return;   /* filler */
    const int slice = type == 1 || type == 5;
    if (g_au_slices && ((type >= 6 && type <= 9) || (type >= 14 && type <= 18) ||
                        (slice && len > head + 1 && (nal[head + 1] & 0x80)))) {
        decode(g_au, g_au_len);
        g_au_len = 0;
        g_au_slices = 0;
    }
    if (g_au_len + len > AU_SIZE) {
        say("input: access unit larger than %d bytes, dropped", AU_SIZE);
        g_au_len = 0;
        g_au_slices = 0;
        return;
    }
    memcpy(g_au + g_au_len, nal, len);
    g_au_len += len;
    g_au_slices += slice;
}

/* one writer, until it closes the FIFO (0) or the program is told to stop (-1) */
static int read_session(int fd)
{
    size_t fill = 0, scan = 0;
    long start = -1;   /* the NAL unit being read */
    g_au_len = 0;
    g_au_slices = 0;
    while (!g_quit) {
        if (!g_opt.bench) {
            window_policy();
            fd_set in;
            FD_ZERO(&in);
            FD_SET(fd, &in);
            struct timeval wait = {0, 20000};   /* 20 ms: reverse has to be seen quickly (camera_coming) */
            if (select(fd + 1, &in, 0, 0, &wait) <= 0)
                continue;
        }
        stats_maybe();
        if (fill == INPUT_SIZE) {
            say("input: no start code in %d bytes, starting over", INPUT_SIZE);
            fill = scan = 0;
            start = -1;
        }
        const ssize_t n = read(fd, g_input + fill, INPUT_SIZE - fill);
        if (n == 0) {
            if (start >= 0)
                nal_unit(g_input + start, fill - (size_t)start);
            if (g_au_slices)
                decode(g_au, g_au_len);
            return 0;
        }
        if (n < 0) {
            if (errno == EINTR)
                continue;
            say("input: %s", strerror(errno));
            return 0;
        }
        fill += (size_t)n;
        for (size_t i = scan; i + 3 <= fill; ++i) {
            if (g_input[i + 2] > 1) {
                i += 2;   /* no start code can end before i + 3 */
                continue;
            }
            if (g_input[i] || g_input[i + 1] || g_input[i + 2] != 1)
                continue;
            const size_t at = i && !g_input[i - 1] ? i - 1 : i;
            if (start >= 0 && at > (size_t)start)
                nal_unit(g_input + start, at - (size_t)start);
            start = (long)at;
            /* an access unit delimiter ends the picture before it: decode now, not when the next frame comes (the
             * writer puts one after each frame) */
            const size_t h = g_input[at + 2] == 1 ? at + 3 : at + 4;
            if (h < fill && (g_input[h] & 0x1f) == 9 && g_au_slices) {
                decode(g_au, g_au_len);
                g_au_len = 0;
                g_au_slices = 0;
            }
            i += 2;
        }
        if (start > 0) {
            memmove(g_input, g_input + start, fill - (size_t)start);
            fill -= (size_t)start;
            start = 0;
        }
        scan = fill > 3 ? fill - 3 : 1;
    }
    return -1;
}

/* --dummy: the placeholder stream, until the main process ends */
static int run_dummy(void)
{
    g_stream_id = DUMMY_STREAM_ID;
    g_car.window = (unsigned long)(LAYER_VIDEO + DUMMY_STREAM_ID);
    if (car_stream_with(320, 240, 0, 2, 0, 0, 240) != 0)
        return 2;
    if (g_car.wal)
        g_car.visible(g_car.wal, g_car.window, 0);
    say("dummy: placeholder stream on window %lu, hidden", g_car.window);
    const pid_t parent = getppid();
    while (!g_quit && getppid() == parent)
        usleep(500000);
    car_release(1);
    return 0;
}

/* main process: start the placeholder process and give it time to create its stream before ours exists */
static void dummy_start(void)
{
    char* const args[] = {(char*)g_opt.self, (char*)"--dummy", 0};
    pid_t pid;
#ifdef __QNXNTO__
    const int fds[3] = {0, 1, 2};
    struct inheritance inh;
    memset(&inh, 0, sizeof(inh));
    inh.flags = SPAWN_NOZOMBIE | SPAWN_SETSIGMASK;
    sigemptyset(&inh.sigmask);
    pid = spawn(g_opt.self, 3, fds, &inh, args, environ);
    const int r = pid == -1 ? errno : 0;
#else
    const int r = posix_spawn(&pid, g_opt.self, 0, 0, args, environ);
#endif
    if (r != 0) {
        say("dummy: %s --dummy could not start: %s", g_opt.self, strerror(r));
        return;
    }
    say("dummy: process %d started, 2 s for its stream", (int)pid);
    /* ponytail: a fixed 2 s instead of a sign from the placeholder process that its stream exists; that was
     * enough on the test car, a pipe back from the placeholder process would make it exact */
    usleep(2000000);
}

static int run(void)
{
    if (!g_opt.bench && car_open() != 0)
        return 2;
    if (g_opt.dummy)
        return run_dummy();
    /* One stream by default, as valinet's decoder always runs (2026-12-20): with the placeholder the window server's two
     * stream slots were both ours and the reversing camera overwrote our stream (car-docs PDC-CRASH.md); valinet's reverse
     * fix (camera_coming) was proven on a single stream only. The package file dummy.on brings the placeholder back for a
     * car where the first stream does not show (see DUMMY_STREAM_ID). dummy.off (the earlier opt-out) means nothing now. */
    if (!g_opt.bench && access(RT_DIR "/dummy.on", F_OK) == 0)
        dummy_start();
    else if (!g_opt.bench)
        say("single stream (no placeholder; package file dummy.on brings it back)");

    for (;;) {
        if (g_opt.ready) {
            const int r = open(g_opt.ready, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (r >= 0)
                close(r);
        }
        say("input: waiting for a writer on %s", g_opt.input);
        int fd;
        do
            fd = open(g_opt.input, O_RDONLY);
        while (fd < 0 && errno == EINTR && !g_quit);
        if (fd < 0) {
            if (!g_quit)
                say("input: %s: %s", g_opt.input, strerror(errno));
            break;
        }
        const long long t0 = nbt_now_ms();
        const int end = read_session(fd);
        close(fd);
        if (g_opt.bench) {
            const double secs = (nbt_now_ms() - t0) / 1000.0;
            say("bench: %lu pictures in %.2f s, %.1f pictures/s, %lu errors", g_stat.total, secs,
                secs > 0 ? g_stat.total / secs : 0.0, g_stat.errors);
            return 0;
        }
        if (end < 0)
            break;
        say("input: writer closed, %lu pictures so far; window hidden until the next session", g_stat.total);
        if (g_car.ready)
            window_set(0);
        g_win.shown = 0;
        g_win.last_picture = 0;
        g_win.stale_said = 0;
        if (g_dec)
            avcodec_flush_buffers(g_dec);
    }
    say("stopping: window hidden, stream closed");
    car_close();
    usleep(200000);
    return 0;
}

static int kd_main(int argc, const char* const* argv)
{
    (void)argc;
    (void)argv;
    _exit(run());
}

static int usage(void)
{
    fprintf(stderr, "usage: nbt_decoder --input FIFO [--ready FILE] [--size WxH] [--fps 30|60] [--rows N] [--hw] [--hw-scale]\n"
                    "       nbt_decoder --bench FILE\n");
    return 2;
}

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const char* value = i + 1 < argc ? argv[i + 1] : 0;
        if (!strcmp(a, "--input") && value)
            g_opt.input = argv[++i];
        else if (!strcmp(a, "--ready") && value)
            g_opt.ready = argv[++i];
        else if (!strcmp(a, "--bench") && value) {
            g_opt.input = argv[++i];
            g_opt.bench = 1;
        } else if (!strcmp(a, "--size") && value) {
            if (sscanf(argv[++i], "%dx%d", &g_opt.width, &g_opt.height) != 2 || g_opt.width <= 0 || g_opt.height <= 0)
                return usage();
        } else if (!strcmp(a, "--hw")) {
            g_opt.hw = 1;
        } else if (!strcmp(a, "--hw-scale")) {
            g_opt.hwscale = 1;
        } else if (!strcmp(a, "--dummy")) {
            g_opt.dummy = 1;
        } else if (!strcmp(a, "--rows") && value) {
            g_opt.rows = atoi(argv[++i]);
            if (g_opt.rows < 2)
                return usage();
        } else if (!strcmp(a, "--fps") && value) {
            g_opt.fps = atoi(argv[++i]);
            if (g_opt.fps != 30 && g_opt.fps != 60)
                return usage();
        } else
            return usage();
    }
    g_opt.self = argv[0];
    if (!g_opt.input && !g_opt.dummy)
        return usage();
    g_opt.stale_ms = read_number("decoder.stale", 5000);
    g_opt.repeat_ms = read_number(RT_DIR "/decoder.repeat", 50);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    char timeout[16];
    snprintf(timeout, sizeof(timeout), "%ld", read_number(RT_DIR "/decoder.timeout", 3000));
    setenv("NV_NMSDK_TASK_TIMEOUT_MS", timeout, 0);
    if (g_opt.dummy)
        say("nbt_decoder --dummy: the placeholder stream");
    else
        say("nbt_decoder: %s %s, window %dx%d, %d fps, stale %ld ms, repeat after %ld ms%s%s", g_opt.bench ? "bench" : "input",
        g_opt.input, g_opt.width, g_opt.height, g_opt.fps, g_opt.stale_ms, g_opt.repeat_ms,
        g_opt.rows ? ", top rows only" : "", g_opt.hw ? ", hardware decoding (test)" : "");
    if (g_opt.bench)   /* decoding only: no video calls, no NvKdLaunch */
        _exit(run());
    /* the video calls need libKD's thread setup: run inside NvKdLaunch */
    void* kd = dlopen("libKD.so", RTLD_NOW | RTLD_GLOBAL);
    int (*launch)(int (*)(int, const char* const*), int, char**) =
        kd ? (int (*)(int (*)(int, const char* const*), int, char**))dlsym(kd, "NvKdLaunch") : 0;
    if (!launch) {
        say("libKD.so: NvKdLaunch not found");
        _exit(2);
    }
    launch(kd_main, argc, argv);
    _exit(0);
}

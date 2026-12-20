/* nbt_decoder_overlay: the volume popup and the frame-rate counter over Android Auto's picture, as libnmsdk's
 * subpicture in our own stream's video mixer. Part of nbt_decoder (see nbt_decoder.c, shared state: nbt_decoder.h).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (GPL-3.0-only, with the additional permission under GPLv3 section 7 in README.md, "License"; text: LICENSE-GPL-3.0.txt) */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nbt_decoder.h"
#include "nbt_panel_font.h"

/* the subpicture (volume popup, counter) is in the stream's mixer, and a VideoRenderFrame failed while it was */
volatile int g_sub_live, g_sub_failed;

/* ---- the subpicture: volume popup and frame-rate counter (it first carried the trip computer box, 2026-11-23) ----
 * User: instead of iDrive's split screen, a box over Android Auto at x 880, y 100, 380 x 136 with the trip computer (20 px from the right edge, icons before the values).
 * Car 2026-11-23, a stream of its own for the box: (1) in this process it took over Android Auto's window (only its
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
 * a second; the video itself is 0.9 MB per picture on the CPU path). It shows and hides with Android Auto's window by
 * itself, and also with hardware decoding. No box if the buffers are not the window's size (it would be scaled).
 * (The trip computer box that shared this code was removed on 2026-12-02; the volume popup and the frame-rate counter stay.) */
/* the window's width the overlays need (the volume popup is centred, the counter sits at the left): not in iDrive's split screen */
enum { PANEL_X = 875, PANEL_W = 384, PANEL_RADIUS = 16 };

static struct {
    int ok;
    long long text_at;
} g_panel;

static int panel_glyph(unsigned char c)
{
    return c >= 32 && c <= 126 ? c - 32 : c == 0xb0 ? 95 : c >= 1 && c <= 12 ? 95 + c : '?' - 32;
}

/* the box as libnmsdk's subpicture, composited by our own stream's video mixer (see the comment above) */
typedef int (*nv_sub_configure_fn)(void*, void*, const uint32_t*);   /* 21 SubPictureConfigure(h, {width, height}) */
typedef int (*nv_sub_palette_fn)(void*, void*, const uint8_t*);      /* 22 SubPicturePalette(h, 16 x {Y, Cr, Cb}) */
typedef int (*nv_sub_frame_fn)(void*, void*, int, const uint8_t*, uint64_t, uint64_t, void*);   /* 23 SubPictureFrame */
typedef int (*nv_sub_abort_fn)(void*, void*);                        /* 24 SubPictureAbort(h) */
enum { NV_SUB_CONFIGURE = 21, NV_SUB_PALETTE = 22, NV_SUB_FRAME = 23, NV_SUB_ABORT = 24 };
/* libnmsdk (2014) stream object: the subpicture's NVVA output surface (OnSubPictureConfigure) and the flag that puts
 * it into VideoRenderFrame's mixer (set by OnSubPictureFrame, cleared by OnSubPictureAbort); read for the log only */
enum { SUB_SURFACE_AT = 0x114, SUB_FLAG_AT = 0x1a8 };

/* The subpicture's palette (16 entries, one for everything in it): 0 = transparent (its colour unused), 1..9 =
 * unused (black), 10..15 = the volume popup's own colours (vol_draw). */
enum { VOL_DARK = 10, VOL_LIGHT, VOL_EDGE, VOL_TRACK, VOL_CREAM, VOL_PALE };
static const unsigned char g_vol_rgb[6][3] = {
    {26, 29, 31},     /* VOL_DARK: the panel */
    {83, 86, 87},     /* VOL_LIGHT: the panel's 1 px outline, as the box's: a quarter of the way to white */
    {180, 190, 192},  /* VOL_EDGE: the bar's outline */
    {4, 8, 12},       /* VOL_TRACK: the bar's empty part */
    {250, 246, 196},  /* VOL_CREAM: the bar's fill */
    {252, 253, 246},  /* VOL_PALE: the fill's edges and bright end, the speaker */
};

static struct {
    void* stream;   /* the stream the subpicture belongs to */
    int fw, fh;     /* its size: the stream's buffers */
    uint8_t* frame;   /* fw x fh, one byte per pixel (alpha << 4 | index), 0 = transparent */
    int vol_in;   /* the volume popup is in the frame */
    int fps_in;   /* the frame rate overlay is in the frame */
    int live;     /* the frame is in the mixer (uploaded, not aborted) */
    int upload;   /* the frame changed */
} g_sub;

/* the volume popup's state (vol_policy) */
static struct {
    long seq;          /* the last line's number; -1 = none read yet (the first is only the starting point) */
    int level, max, muted, type;
    int fade;          /* the fade-out step in the frame, 0 = not fading */
    long long until;   /* shown until (monotonic ms), then faded out */
    long long read_at; /* the file is read at most every VOL_POLL_MS */
    int off;           /* decoder.novolume */
    unsigned shown;    /* how many times, for the log */
} g_vol = {-1, 0, 0, 0, 0, 0, 0, 0, 0, 0};

/* the frame rate overlay's state (fps_policy) */
enum { FPS_W = 104, FPS_H = 34, FPS_X = 12, FPS_Y = 12, FPS_RADIUS = 8 };
static struct {
    int on;               /* decoder.showfps */
    int value;            /* the number in the frame, -1 none */
    unsigned long last;   /* g_fps_shown at the last second */
    long long at;
} g_fps = {0, -1, 0, 0};

/* a palette entry as OnSubPicturePalette reads it: Y, Cr, Cb (BT.601 video range), each colour channel truncated and
 * stored as a byte without clamping (outside 0-255 it wraps): the nearest entry that stays inside */
static void sub_ycrcb(double r, double g, double b, uint8_t out[3])
{
    const double k = 1 + 0.391 / 2.018 + 0.813 / 1.596;
    const double l = (g + 0.391 * b / 2.018 + 0.813 * r / 1.596) / k;
    const int y0 = (int)(l / 1.164 + 16.5), v0 = (int)((r - l) / 1.596 + 128.5), u0 = (int)((b - l) / 2.018 + 128.5);
    double best = 1e30;
    out[0] = 16;
    out[1] = out[2] = 128;
    for (int y = y0 - 2; y <= y0 + 2; ++y)
        for (int v = v0 - 2; v <= v0 + 2; ++v)
            for (int u = u0 - 2; u <= u0 + 2; ++u) {
                if (y < 0 || y > 255 || v < 0 || v > 255 || u < 0 || u > 255)
                    continue;
                const double ly = 1.164 * (y - 16), R = 1.596 * (v - 128) + ly,
                             G = -0.391 * (u - 128) + ly + -0.813 * (v - 128), B = 2.018 * (u - 128) + ly;
                if (R < 0 || R >= 256 || G < 0 || G >= 256 || B < 0 || B >= 256)
                    continue;
                const double e = ((int)R - r) * ((int)R - r) + ((int)G - g) * ((int)G - g) + ((int)B - b) * ((int)B - b);
                if (e < best) {
                    best = e;
                    out[0] = (uint8_t)y;
                    out[1] = (uint8_t)v;
                    out[2] = (uint8_t)u;
                }
            }
}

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
static int g_sub_mixer;   /* the stream has our mixer with a layer */

static int panel_possible(int w, int out_h)
{
    return g_opt.width >= PANEL_X + PANEL_W && w == g_opt.width && out_h == g_opt.height;
}

void sub_mixer(int w, int h, int out_h)
{
    g_sub_mixer = 0;
    if (!panel_possible(w, out_h))
        return;
    nvva_mixer_create_fn create = (nvva_mixer_create_fn)dlsym(g_car.lib, "NVVAVideoMixerCreate");
    nvva_destroy_fn destroy = (nvva_destroy_fn)dlsym(g_car.lib, "NVVADeviceObjectDestroy");
    void* const device = *(void* const*)((const uint8_t*)g_car.nv + NV_DEVICE_AT);
    void** const slot = (void**)((uint8_t*)g_car.stream + CVIDEO_MIXER_AT);
    void* const old = *slot;
    if (!create || !destroy || !device || !old) {
        say("panel: no mixer with a layer (%s), no box", !create || !destroy ? "symbols" : "no device or mixer");
        return;
    }
    void* const mixer = create(device, 0, (uint32_t)w, (uint32_t)h, 0, 1);
    if (!mixer) {
        say("panel: NVVAVideoMixerCreate with 1 layer failed, no box");
        return;
    }
    *slot = mixer;
    destroy(old);
    g_sub_mixer = 1;
    say("panel: the stream's mixer %p replaced by %p (1 layer, %dx%d)", old, mixer, w, h);
}

/* after a stream is set up: the subpicture as large as its buffers, the palette */
void panel_open(void)
{
    if (g_sub.stream == g_car.stream)
        return;
    g_sub.stream = g_car.stream;
    g_panel.ok = 0;
    g_sub_live = g_sub_failed = 0;
    g_sub.vol_in = g_sub.fps_in = g_sub.live = g_sub.upload = 0;
    g_fps.on = 0;
    g_fps.value = -1;
    g_vol.seq = -1;
    if (g_opt.width < PANEL_X + PANEL_W) {
        say("panel: window only %d wide (split screen), no overlays", g_opt.width);
        return;
    }
    if (!panel_possible(g_car.w, g_car.out_h)) {   /* the box would be scaled with the picture */
        say("panel: stream buffers %dx%d, window %dx%d: no box", g_car.w, g_car.out_h, g_opt.width, g_opt.height);
        return;
    }
    if (!g_sub_mixer)
        return;
    free(g_sub.frame);
    g_sub.fw = g_car.w;
    g_sub.fh = g_car.out_h;
    g_sub.frame = (uint8_t*)calloc((size_t)g_sub.fw * g_sub.fh, 1);
    if (!g_sub.frame) {
        say("panel: out of memory");
        return;
    }
    /* palette: see g_vol_rgb */
    uint8_t palette[48] = {0};   /* entry 0 and the unused ones: black */
    for (int k = 0; k < 6; ++k)
        sub_ycrcb(g_vol_rgb[k][0], g_vol_rgb[k][1], g_vol_rgb[k][2], palette + 3 * (VOL_DARK + k));
    void* nv = g_car.nv;
    const uint32_t conf[2] = {(uint32_t)g_sub.fw, (uint32_t)g_sub.fh};
    const int r1 = ((nv_sub_configure_fn)nv_method(nv, NV_SUB_CONFIGURE))(nv, g_car.stream, conf);
    const int r2 = ((nv_sub_palette_fn)nv_method(nv, NV_SUB_PALETTE))(nv, g_car.stream, palette);
    void* const surface = *(void* const*)((const uint8_t*)g_car.stream + SUB_SURFACE_AT);
    say("panel: subpicture %dx%d (configure 0x%08x, palette 0x%08x, surface %p)", g_sub.fw, g_sub.fh, r1, r2, surface);
    if (r1 < 0 || r2 < 0 || !surface)
        return;
    g_panel.ok = 1;
    g_panel.text_at = 0;
    g_vol.off = access(RT_DIR "/decoder.novolume", F_OK) == 0;
    if (!g_vol.off)
        vol_base(0, 1);   /* ready before the first step */
}

/* a w x h block of the frame at x, y: from src (rows of w), or cleared (src 0); clipped to the frame */
static void sub_put(int x, int y, int w, int h, const uint8_t* src)
{
    for (int row = 0; row < h; ++row) {
        const int fy = y + row;
        if (fy < 0 || fy >= g_sub.fh)
            continue;
        for (int col = 0; col < w; ++col) {
            const int fx = x + col;
            if (fx >= 0 && fx < g_sub.fw)
                g_sub.frame[(size_t)fy * g_sub.fw + fx] = src ? src[row * w + col] : 0;
        }
    }
    g_sub.upload = 1;
}

/* the frame into the mixer: uploaded while anything is in it (the first upload after an abort also puts it back into
 * the mixer), taken out of the mixer (SubPictureAbort) when nothing is */
static void sub_commit(void)
{
    if (!g_sub.upload)
        return;
    g_sub.upload = 0;
    if (!g_sub.vol_in && !g_sub.fps_in) {
        if (g_sub.live) {
            g_sub.live = g_sub_live = 0;
            const int r = ((nv_sub_abort_fn)nv_method(g_car.nv, NV_SUB_ABORT))(g_car.nv, g_car.stream);
            say("panel: nothing to show, out of the picture (SubPictureAbort 0x%08x)", r);
        }
        return;
    }
    const long long t0 = nbt_now_ms();
    /* shown from time 0 to the end of time: VideoRenderFrame blends it while start <= now <= end */
    const int r = ((nv_sub_frame_fn)nv_method(g_car.nv, NV_SUB_FRAME))(g_car.nv, g_car.stream, 0, g_sub.frame, 0,
                                                                       UINT64_MAX, 0);
    const long long dt = nbt_now_ms() - t0;
    if (r < 0 || dt > 200)
        say("panel: SubPictureFrame 0x%08x after %lld ms", r, dt);
    if (r < 0)
        return;
    if (!g_sub.live)
        say("panel: in the picture (subpicture flag %d)", *((const uint8_t*)g_car.stream + SUB_FLAG_AT));
    g_sub.live = g_sub_live = 1;
}

/* ---- the volume popup (user 2026-11-27) ----
 * iDrive's own volume popup is behind Android Auto's picture, so ours is drawn into it: the stock look
 * (photo of the car's screen, the user's, 2026-11-27: a dark translucent panel with a light top edge, a speaker, a
 * dark bar with a light outline and a cream fill with a bright end, below it the audio's name: "Entertainment"
 * (user 2026-11-27) where the photo had "Navigation"). 604 x 84, centred, its middle at 2/3 of the height. Sizes
 * measured on that photo (a camera picture of the screen, so to a pixel or two); the name in our font (DejaVu Sans
 * 22 px, made bold by drawing it twice, 1 px apart), at the bar's left edge as on the photo.
 * The level comes from /fs/ram3/nbt-aa-volume, one line "<number> <level> <maximum> <muted 0/1> <type>", written by
 * nbt_knob from the audio master's volume status (MOST 20/00 C08) on every step (the number counts up, so the same
 * level again, at the maximum, shows the popup too). Type 1 = "Entertainment", 2 = "Telephone call" (the keys during a call, valinet car 2026-12-01), others "Volume".
 * By hand: echo "1 12 40 0 1" > /fs/ram3/nbt-aa-volume
 * The first line read is only the starting point. Shown for VOL_SHOW_MS after the last change (the stock timing is
 * not measured), only while Android Auto's window is shown (otherwise iDrive's own popup is on screen).
 * decoder.novolume (file in the package): never shown. */
#define VOL_FILE NBT_RAM_VOLUME
enum { VOL_W = 604, VOL_H = 84, VOL_SHOW_MS = 3000, VOL_POLL_MS = 50 };
enum { VOL_ICON_X = 48, VOL_ICON_W = 22, VOL_ICON_H = 26 };
enum { VOL_BAR_X = 108, VOL_BAR_Y = 11, VOL_BAR_W = VOL_W - VOL_BAR_X - 50, VOL_BAR_H = 22, VOL_GLOW = 12 };
enum { VOL_TEXT_TOP = 40 };   /* the name's glyph box (its capitals from about 5 px lower) */
enum { VOL_RADIUS = PANEL_RADIUS, VOL_ALPHA = 12 };   /* corners as the box's; the panel's opacity (of 15) */
/* dismissed: faded out in VOL_FADE_STEPS uploads over VOL_FADE_MS (user 2026-11-27) */
enum { VOL_FADE_MS = 300, VOL_FADE_STEPS = 6 };
static uint8_t g_vol_faded[VOL_W * VOL_H];
static uint8_t g_vol_px[VOL_W * VOL_H];
static uint8_t g_vol_text[VOL_W * VOL_H];   /* the name's coverage */

/* the name into g_vol_text: bold = each glyph twice, the second 1 px to the right */
static void vol_text(const char* t, int x, int top)
{
    memset(g_vol_text, 0, sizeof(g_vol_text));
    for (; *t; ++t) {
        const int g = panel_glyph((unsigned char)*t);
        const unsigned char* bits = panel_bits + panel_glyphs[g].offset;
        const int gw = panel_glyphs[g].width;
        for (int pass = 0; pass < 2; ++pass) {
            const int gx = x + panel_glyphs[g].left + pass;
            for (int row = 0; row < PANEL_FONT_HEIGHT; ++row)
                for (int col = 0; col < gw; ++col) {
                    const int px = gx + col, py = top + row;
                    if (px < 0 || px >= VOL_W || py < 0 || py >= VOL_H)
                        continue;
                    uint8_t* d = &g_vol_text[py * VOL_W + px];
                    if (bits[row * gw + col] > *d)
                        *d = bits[row * gw + col];
                }
        }
        x += panel_glyphs[g].advance;
    }
}

static int vol_x(void)
{
    return (g_sub.fw - VOL_W) / 2;
}

static int vol_y(void)
{
    return g_sub.fh * 2 / 3 - VOL_H / 2;
}

/* squared distance of the point from the segment a-b */
static double seg_dist2(double px, double py, double ax, double ay, double bx, double by)
{
    const double dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy;
    double t = l > 0 ? ((px - ax) * dx + (py - ay) * dy) / l : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const double ex = ax + t * dx - px, ey = ay + t * dy - py;
    return ex * ex + ey * ey;
}

/* the speaker: a magnet (a small box) and a cone, 2 px outlines, as the stock icon; muted: a slash across */
static int vol_speaker(double x, double y, int muted)
{
    static const double pts[][2] = {{1.5, 8.5}, {7.5, 8.5}, {19.5, 1.5}, {19.5, 24.5}, {7.5, 17.5}, {1.5, 17.5}};
    const int n = (int)(sizeof(pts) / sizeof(pts[0]));
    for (int i = 0; i < n; ++i) {
        const double* a = pts[i];
        const double* b = pts[(i + 1) % n];
        if (seg_dist2(x, y, a[0], a[1], b[0], b[1]) <= 1.0)
            return 1;
    }
    if (seg_dist2(x, y, 7.5, 8.5, 7.5, 17.5) <= 1.0)   /* where the magnet meets the cone */
        return 1;
    return muted && seg_dist2(x, y, -1, 26, 22, 0) <= 1.21;
}

/* rounded corners, as the box's (shape_samples): coverage of the pixel (of 16, 4 x 4 samples) by the shape, or by
 * the same shape inset px inside it */
static int vol_cover(int col, int row, double inset)
{
    int in = 0;
    const double r = VOL_RADIUS - inset;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx) {
            const double x = col + (sx + 0.5) / 4, y = row + (sy + 0.5) / 4;
            if (x < inset || y < inset || x > VOL_W - inset || y > VOL_H - inset)
                continue;
            const double cx = x < VOL_RADIUS ? VOL_RADIUS : x > VOL_W - VOL_RADIUS ? VOL_W - VOL_RADIUS : x;
            const double cy = y < VOL_RADIUS ? VOL_RADIUS : y > VOL_H - VOL_RADIUS ? VOL_H - VOL_RADIUS : y;
            in += (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
        }
    return in;
}

/* the popup without its fill (alpha << 4 | index): only when the speaker or the name changes; the corners, outline,
 * speaker and name take some 20 ms on the car's processor, too long for every step (user 2026-11-27: laggy) */
static uint8_t g_vol_base[VOL_W * VOL_H];
static int g_vol_base_muted = -1, g_vol_base_type = -1;
void vol_base(int muted, int type)
{
    const int by = VOL_BAR_Y, iy = VOL_BAR_Y + (VOL_BAR_H - VOL_ICON_H) / 2;
    vol_text(type == 1 ? "Entertainment" : type == 2 ? "Telephone call" : "Volume", VOL_BAR_X, VOL_TEXT_TOP);
    for (int row = 0; row < VOL_H; ++row)
        for (int col = 0; col < VOL_W; ++col) {
            const int cover = vol_cover(col, row, 0), inner = vol_cover(col, row, 1);
            int index, alpha;
            {   /* the panel and its 1 px outline over it, as the box's (sub_box): the outline at least as opaque as
                 * the panel, half way to opaque, a quarter of the way to white (VOL_LIGHT) */
                const double a = VOL_ALPHA / 15.0, ola = (1 + a) / 2;
                const double w = cover > 0 && cover > inner ? (double)(cover - inner) / cover : 0;
                const double oa = ola * w, na = oa + a * (1 - oa);
                index = na > 0 && oa / na >= 0.5 ? VOL_LIGHT : VOL_DARK;
                alpha = (int)(na * 15 + 0.5);
            }
            const int bx = col - VOL_BAR_X, bry = row - by;
            if (bx >= 0 && bx < VOL_BAR_W && bry >= 0 && bry < VOL_BAR_H) {   /* the bar */
                alpha = 15;
                if (bx == 0 || bx == VOL_BAR_W - 1 || bry == 0 || bry == VOL_BAR_H - 1)
                    index = VOL_EDGE;
                else
                    index = VOL_TRACK;
            }
            const int ix = col - VOL_ICON_X, iry = row - iy;
            if (ix >= -2 && ix < VOL_ICON_W + 2 && iry >= -2 && iry < VOL_ICON_H + 2 && vol_speaker(ix + 0.5, iry + 0.5, muted)) {
                index = VOL_PALE;
                alpha = 15;
            }
            /* the name: its coverage in the popup's own colours, darkest to lightest (no colour in between) */
            const unsigned tc = g_vol_text[row * VOL_W + col];
            if (tc >= 40) {
                index = tc < 110 ? VOL_LIGHT : tc < 190 ? VOL_EDGE : VOL_PALE;
                alpha = 15;
            }
            alpha = alpha * cover / 16;
            g_vol_base[row * VOL_W + col] = alpha ? (uint8_t)(alpha << 4 | index) : 0;
        }
    g_vol_base_muted = muted;
    g_vol_base_type = type;
}

/* the popup for level / max into g_vol_px: the base, then the fill (cream, its top and bottom rows and its end
 * paler; the end fades in, dithered) */
static void vol_draw(int level, int max, int muted, int type)
{
    static const unsigned char bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    if (muted != g_vol_base_muted || type != g_vol_base_type)
        vol_base(muted, type);
    memcpy(g_vol_px, g_vol_base, sizeof(g_vol_px));
    const int inner = VOL_BAR_W - 4;   /* outline and a 1 px gap on each side */
    const int fill = max > 0 ? (int)((double)inner * (level < 0 ? 0 : level > max ? max : level) / max + 0.5) : 0;
    for (int bry = 2; bry < VOL_BAR_H - 2; ++bry) {
        const int row = VOL_BAR_Y + bry;
        for (int bx = 2; bx < 2 + fill; ++bx) {
            const int col = VOL_BAR_X + bx, end = 2 + fill - bx;   /* 1 = the last column */
            const int glow = end <= VOL_GLOW && bayer[row & 3][col & 3] * VOL_GLOW >= (end - 1) * 16;
            const int index = bry == 2 || bry == VOL_BAR_H - 3 || end <= 2 || glow ? VOL_PALE : VOL_CREAM;
            g_vol_px[row * VOL_W + col] = (uint8_t)(15 << 4 | index);
        }
    }
}

/* every window policy round: a new line in VOL_FILE shows the popup, VOL_SHOW_MS after the last one it goes */
static void vol_policy(long long now)
{
    if (g_vol.off)
        return;
    if (now >= g_vol.read_at) {
        g_vol.read_at = now + VOL_POLL_MS;
        char line[64] = "";
        long seq;
        int level, max, muted = 0, type = 1;
        FILE* f = fopen(VOL_FILE, "r");
        if (f) {
            if (!fgets(line, sizeof(line), f))
                line[0] = 0;
            fclose(f);
        }
        if (sscanf(line, "%ld %d %d %d %d", &seq, &level, &max, &muted, &type) >= 3 && seq != g_vol.seq) {
            const int first = g_vol.seq == -1;
            g_vol.seq = seq;
            if (!first && g_win.shown == 1) {
                if (g_vol.shown++ < 20)
                    say("volume: %d of %d%s", level, max, muted ? ", muted" : "");
                if (!g_sub.vol_in || g_vol.fade || level != g_vol.level || max != g_vol.max ||
                    muted != g_vol.muted || type != g_vol.type) {
                    vol_draw(level, max, muted, type);
                    sub_put(vol_x(), vol_y(), VOL_W, VOL_H, g_vol_px);
                }
                g_vol.level = level;
                g_vol.max = max;
                g_vol.muted = muted;
                g_vol.type = type;
                g_vol.until = now + VOL_SHOW_MS;
                g_vol.fade = 0;
                g_sub.vol_in = 1;
            }
        }
    }
    if (g_sub.vol_in && now >= g_vol.until + VOL_FADE_MS) {
        sub_put(vol_x(), vol_y(), VOL_W, VOL_H, 0);
        g_sub.vol_in = 0;
        g_vol.fade = 0;
    } else if (g_sub.vol_in && now >= g_vol.until) {   /* fading: each step its alpha scaled down */
        const int step = 1 + (int)((now - g_vol.until) * VOL_FADE_STEPS / VOL_FADE_MS);   /* 1 .. VOL_FADE_STEPS */
        if (step != g_vol.fade && step < VOL_FADE_STEPS) {
            g_vol.fade = step;
            const int keep = VOL_FADE_STEPS - step;
            for (int i = 0; i < VOL_W * VOL_H; ++i) {
                const int a = (g_vol_px[i] >> 4) * keep / VOL_FADE_STEPS;
                g_vol_faded[i] = a ? (uint8_t)(a << 4 | (g_vol_px[i] & 15)) : 0;
            }
            sub_put(vol_x(), vol_y(), VOL_W, VOL_H, g_vol_faded);
        }
    }
}

/* ---- the frame rate overlay (user 2026-11-27, "Show frame rate" in iDrive's Advanced settings) ----
 * decoder.showfps in the package: a small box in the top left corner with the pictures shown in the last second
 * (repeats of the last picture not counted), updated every second. Off: nothing is drawn or uploaded, only the flag is
 * looked at once a second (settings_poll). Same subpicture as the box (full width only): opaque black (user 2026-11-27: readable over any picture), the
 * volume popup's outline and text colours. */
static uint8_t g_fps_px[FPS_W * FPS_H];

/* coverage (of 16, 4 x 4 samples) of a w x h rectangle with corners of radius r, inset px inside it */
static int round_cover(int col, int row, int w, int h, double r0, double inset)
{
    int in = 0;
    const double r = r0 - inset;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx) {
            const double x = col + (sx + 0.5) / 4, y = row + (sy + 0.5) / 4;
            if (x < inset || y < inset || x > w - inset || y > h - inset)
                continue;
            const double cx = x < r0 ? r0 : x > w - r0 ? w - r0 : x;
            const double cy = y < r0 ? r0 : y > h - r0 ? h - r0 : y;
            in += (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
        }
    return in;
}

static void fps_draw(int value)
{
    char text[16];
    snprintf(text, sizeof(text), "%d fps", value);
    static uint8_t cov[FPS_W * FPS_H];
    memset(cov, 0, sizeof(cov));
    int x = 0;
    for (const char* t = text; *t; ++t)
        x += panel_glyphs[panel_glyph((unsigned char)*t)].advance;
    x = (FPS_W - x) / 2;
    const int top = (FPS_H - PANEL_FONT_HEIGHT) / 2;
    for (const char* t = text; *t; ++t) {
        const int g = panel_glyph((unsigned char)*t);
        const unsigned char* bits = panel_bits + panel_glyphs[g].offset;
        const int gw = panel_glyphs[g].width, gx = x + panel_glyphs[g].left;
        for (int row = 0; row < PANEL_FONT_HEIGHT; ++row)
            for (int col = 0; col < gw; ++col) {
                const int px = gx + col, py = top + row;
                if (px >= 0 && px < FPS_W && py >= 0 && py < FPS_H && bits[row * gw + col] > cov[py * FPS_W + px])
                    cov[py * FPS_W + px] = bits[row * gw + col];
            }
        x += panel_glyphs[g].advance;
    }
    for (int row = 0; row < FPS_H; ++row)
        for (int col = 0; col < FPS_W; ++col) {
            const int cover = round_cover(col, row, FPS_W, FPS_H, FPS_RADIUS, 0);
            const int inner = round_cover(col, row, FPS_W, FPS_H, FPS_RADIUS, 1);
            int index = cover > inner ? VOL_LIGHT : 0, alpha = 15;   /* opaque black (palette 0), the light outline */
            const unsigned tc = cov[row * FPS_W + col];
            if (tc >= 40) {
                index = tc < 110 ? VOL_LIGHT : tc < 190 ? VOL_EDGE : VOL_PALE;
                alpha = 15;
            }
            alpha = alpha * cover / 16;
            g_fps_px[row * FPS_W + col] = alpha ? (uint8_t)(alpha << 4 | index) : 0;
        }
}

/* once a second: the frame rate into the overlay while it is on and the window is shown */
static void fps_policy(long long now)
{
    pthread_mutex_lock(&g_box.lock);
    const unsigned long shown = g_fps_shown;
    pthread_mutex_unlock(&g_box.lock);
    const long long dt = g_fps.at ? now - g_fps.at : 0;
    const int value = dt > 0 ? (int)((shown - g_fps.last) * 1000 / dt) : -1;
    g_fps.last = shown;
    g_fps.at = now;
    const int want = g_fps.on && g_win.shown == 1 && value >= 0;
    if (!want) {
        if (g_sub.fps_in) {
            sub_put(FPS_X, FPS_Y, FPS_W, FPS_H, 0);
            g_sub.fps_in = 0;
            g_fps.value = -1;
        }
        return;
    }
    if (g_sub.fps_in && value == g_fps.value)
        return;
    fps_draw(value);
    sub_put(FPS_X, FPS_Y, FPS_W, FPS_H, g_fps_px);
    g_sub.fps_in = 1;
    g_fps.value = value;
}

/* once a second: the settings iDrive's menu changes while we run (aa_entry_plugin): the volume popup,
 * the frame rate overlay; a few access() / one small read, nothing else */
static void settings_poll(long long now)
{
    const int vol_off = access(RT_DIR "/decoder.novolume", F_OK) == 0;
    if (vol_off != g_vol.off) {
        g_vol.off = vol_off;
        say("volume popup %s", vol_off ? "off" : "on");
        if (vol_off && g_sub.vol_in) {
            sub_put(vol_x(), vol_y(), VOL_W, VOL_H, 0);
            g_sub.vol_in = 0;
            g_vol.fade = 0;
        }
        if (!vol_off) {
            g_vol.seq = -1;   /* the next line is only the starting point again */
            vol_base(0, 1);
        }
    }
    const int fps_on = access(RT_DIR "/decoder.showfps", F_OK) == 0;
    if (fps_on != g_fps.on) {
        g_fps.on = fps_on;
        say("frame rate overlay %s", fps_on ? "on" : "off");
    }
    if (g_fps.on || g_sub.fps_in)
        fps_policy(now);
    else
        g_fps.at = 0;
}

/* every window policy round (main thread): the settings once a second, then the volume popup and the frame-rate counter
 * (vol_policy, fps_policy), one upload for both. They hide and show with Android Auto's window by themselves (they are
 * part of the window's picture). */
void panel_policy(void)
{
    if (!g_panel.ok)
        return;
    if (g_sub_failed) {   /* the picture first: nothing more in it for the rest of this program */
        say("panel: VideoRenderFrame failed with the subpicture in the picture, volume and counter off");
        g_sub.vol_in = g_sub.fps_in = 0;
        g_sub.upload = 1;
        sub_commit();
        g_panel.ok = 0;
        return;
    }
    const long long now = nbt_now_ms();
    if (now >= g_panel.text_at) {
        g_panel.text_at = now + 1000;
        settings_poll(now);
    }
    vol_policy(now);
    sub_commit();
}

void panel_reset(void)
{
    g_sub.stream = 0;
    g_panel.ok = 0;
    g_sub_mixer = 0;
    g_sub_live = g_sub_failed = 0;
}

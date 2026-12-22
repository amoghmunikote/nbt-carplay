/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * nbt_notice.h - the stability notice (user 2026-12-11): its state and its picture, shared by nbt_decoder (the car,
 * nbt_decoder.c "the stability notice": into the subpicture and our window) and scripts/emulator/notice_emu.c (the
 * emulator's overlay; nbt_decoder itself, FFmpeg included, made the emulator's boot image too large to boot).
 *
 * While a newly installed version proves itself (the plugin's first 2 minutes with it, aa_entry_plugin.cpp
 * provenThread), the driver is asked not to cut the check short:
 *   Checking new version for stability (1:59)...
 *   Please do not turn off or reboot the system, lock the
 *   vehicle, or turn off the engine, if running!
 * in red, counting down; once it passed, for 10 s in green:
 *   Successfully validated. This message will not
 *   display again for this version.
 *   The message will auto dismiss in 0:10.
 * NOTICE_FILE (the plugin): "checking <end>" or "validated <end>", end in CLOCK_MONOTONIC seconds (the same clock in
 * every process); no file: nothing. A check 15 s past its end is left over (iDrive went down without ending it): not
 * shown. The lines centred in a box centred NOTICE_BOTTOM px above the bottom edge, as the volume popup looks (its dark
 * panel and 1 px outline), in two looks:
 *   0 over the phone's picture: translucent (NOTICE_ALPHA of 15, the volume popup's is 12), rounded corners;
 *   1 alone over iDrive: every pixel opaque, the text's edges too (in the car our window shows our stream's
 *     picture there, not iDrive's: what showed through was the phone's last picture), with the same rounded outline; outside it the corners are near-black
 *     (NOTICE_CORNER), as the NBT project's main-menu badge did, so on iDrive's dark screens it reads rounded.
 * Pixels as the subpicture takes them: alpha << 4 | palette index, alpha 0-15; the text in NOTICE_TEXT (red or
 * green, g_notice_rgb), the panel in NOTICE_BG, its outline in NOTICE_EDGE and look 1's corners in NOTICE_CORNER, which
 * the includer defines (the car: the volume popup's entries, whose colours g_notice_panel_rgb repeats).
 *
 * The font (DejaVu Sans Bold 32 px, 8-bit coverage, ASCII 32..126; scripts/gen_notice_font.py) is not in the program:
 * it is the file NOTICE_FONT_FILE next to it in the slot (user 2026-12-11: only read when a check runs), loaded with
 * notice_font_load, which also allocates the box's buffers; notice_free gives all of it back. Format, little-endian:
 * "NBTF", version 1, height, ascent, glyph count (bytes); per glyph advance (s8), left (s8), width (u8), 0, offset of
 * its width x height bytes (u32); the number of bytes (u32), the bytes.
 *
 * Drawing (notice_draw) is cheap enough for the notice thread's lock (car 2026-12-11: the CarPlay
 * picture stuttered while the notice was up: every second the rounded panel was sampled 32 times per pixel, about
 * 4 million samples, with the main thread waiting): the panel's coverage is worked out once per box width and only
 * near the corners (elsewhere it is full, its outline the outermost pixel); each second only the text changes.
 *
 * The includer defines before it: NOTICE_BG, NOTICE_EDGE, NOTICE_CORNER (palette indexes), say(fmt, ...), now_ms(), and
 * NOTICE_TO_FILE for notice_to_file (the emulator); and includes
 * <stdio.h>, <stdint.h>, <stdlib.h>, <string.h>, <fcntl.h>, <unistd.h>.
 */
#ifndef NBT_NOTICE_H
#define NBT_NOTICE_H

#define NOTICE_FILE "/fs/ram3/nbt-aa-notice"
#define NOTICE_FONT_FILE "nbt_notice.font"
enum { NOTICE_NONE, NOTICE_CHECKING, NOTICE_VALIDATED };
enum { NOTICE_TEXT = 0 };   /* palette entry of the text */
enum { NOTICE_PAD_X = 32, NOTICE_PAD_Y = 14, NOTICE_GAP = 4, NOTICE_RADIUS = 16, NOTICE_BOTTOM = 20,
       NOTICE_W_MAX = 1240, NOTICE_ALPHA = 13, NOTICE_GLYPHS = 95, NOTICE_FONT_MAX = 1 << 20 };
/* the text's colour: none (black), the check (red), passed (green) */
static const unsigned char g_notice_rgb[3][3] = {{0, 0, 0}, {255, 64, 64}, {80, 224, 104}};
/* the panel, its outline and look 1's corners: the volume popup's VOL_DARK, VOL_LIGHT and VOL_TRACK (nbt_decoder.c
 * g_vol_rgb) */
static const unsigned char g_notice_panel_rgb[3][3] = {{26, 29, 31}, {83, 86, 87}, {4, 8, 12}};

struct notice_glyph {
    int advance, left, width;
    unsigned offset;
};

static struct {
    int state;           /* NOTICE_*, as the file says */
    long end;            /* until (monotonic s) */
    long long read_at;   /* the file is read every 250 ms */
    int secs;            /* the number in the box */
    int x, y, w, h;      /* the box in the frame (and on the display) as last drawn */
    int drawn_state, drawn_secs, drawn_look;   /* nbt_decoder: what is in the subpicture */
    int vol_in;          /* nbt_decoder: the volume popup's state when the box was last put (it overlaps the box) */
    int on;              /* nbt_decoder: our window is placed for the box alone */
    const char* why;     /* nbt_decoder: why it is not shown, logged once */
    /* notice_font_load: */
    int font_h, box_h;   /* the font's height; the box's (three lines, padding) */
    struct notice_glyph glyph[NOTICE_GLYPHS];
    uint8_t* bits;       /* the glyphs' coverage */
    uint8_t* ink;        /* the text's coverage, rows of w; NOTICE_W_MAX x box_h */
    uint8_t* px;         /* alpha << 4 | index, rows of w; NOTICE_W_MAX x box_h */
    uint8_t* cover;      /* look 0: the rounded panel's coverage (of 16), rows of panel_w */
    uint8_t* inner;      /* look 0: the same 1 px inside (cover - inner = the outline) */
    int panel_w;         /* cover / inner are for this width; 0: not yet */
} g_notice = {.drawn_state = -1};

static void notice_free(void)
{
    free(g_notice.bits);
    free(g_notice.ink);
    free(g_notice.px);
    free(g_notice.cover);
    free(g_notice.inner);
    g_notice.bits = g_notice.ink = g_notice.px = g_notice.cover = g_notice.inner = 0;
    g_notice.font_h = g_notice.box_h = g_notice.panel_w = 0;
}

/* the font file into g_notice and the box's buffers; 0 = ready */
static int notice_font_load(const char* path)
{
    if (g_notice.font_h)
        return 0;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) {
        say("notice: no font (%s), no notice", path);
        return -1;
    }
    uint8_t* data = (uint8_t*)malloc(NOTICE_FONT_MAX);
    size_t n = 0;
    ssize_t r;
    while (data && n < NOTICE_FONT_MAX && (r = read(fd, data + n, NOTICE_FONT_MAX - n)) > 0)
        n += (size_t)r;
    close(fd);
    const size_t head = 8 + 8 * NOTICE_GLYPHS + 4;
    const unsigned bytes = n >= head ? (unsigned)data[head - 4] | (unsigned)data[head - 3] << 8 |
                                           (unsigned)data[head - 2] << 16 | (unsigned)data[head - 1] << 24
                                     : 0;
    if (!data || n < head || memcmp(data, "NBTF", 4) != 0 || data[4] != 1 || data[7] != NOTICE_GLYPHS || !data[5] ||
        bytes != n - head) {
        say("notice: font %s not usable (%u bytes), no notice", path, (unsigned)n);
        free(data);
        return -1;
    }
    const int height = data[5];
    for (int k = 0; k < NOTICE_GLYPHS; ++k) {
        const uint8_t* g = data + 8 + 8 * k;
        struct notice_glyph* const out = &g_notice.glyph[k];
        out->advance = (signed char)g[0];
        out->left = (signed char)g[1];
        out->width = g[2];
        out->offset = (unsigned)g[4] | (unsigned)g[5] << 8 | (unsigned)g[6] << 16 | (unsigned)g[7] << 24;
        if ((size_t)out->offset + (size_t)out->width * height > bytes) {
            say("notice: font %s: glyph %d outside its bytes, no notice", path, k + 32);
            free(data);
            return -1;
        }
    }
    const int box_h = 2 * NOTICE_PAD_Y + 3 * height + 2 * NOTICE_GAP;
    const size_t box = (size_t)NOTICE_W_MAX * box_h;
    g_notice.bits = (uint8_t*)malloc(bytes ? bytes : 1);
    g_notice.ink = (uint8_t*)malloc(box);
    g_notice.px = (uint8_t*)malloc(box);
    g_notice.cover = (uint8_t*)malloc(box);
    g_notice.inner = (uint8_t*)malloc(box);
    if (!g_notice.bits || !g_notice.ink || !g_notice.px || !g_notice.cover || !g_notice.inner) {
        say("notice: out of memory, no notice");
        free(data);
        notice_free();
        return -1;
    }
    memcpy(g_notice.bits, data + head, bytes);
    free(data);
    g_notice.font_h = height;
    g_notice.box_h = box_h;
    g_notice.panel_w = 0;
    say("notice: font %s, %d px high, %u bytes", path, height, bytes);
    return 0;
}

static void notice_read(long long now)
{
    if (now < g_notice.read_at)
        return;
    g_notice.read_at = now + 250;
    char text[64];
    int state = NOTICE_NONE;
    long end = 0;
    const int fd = open(NOTICE_FILE, O_RDONLY);
    if (fd >= 0) {
        const ssize_t n = read(fd, text, sizeof(text) - 1);
        close(fd);
        text[n > 0 ? n : 0] = 0;
        if (sscanf(text, "checking %ld", &end) == 1)
            state = NOTICE_CHECKING;
        else if (sscanf(text, "validated %ld", &end) == 1)
            state = NOTICE_VALIDATED;
    }
    const long s = (long)(now / 1000);
    if ((state == NOTICE_CHECKING && s > end + 15) || (state == NOTICE_VALIDATED && s >= end))
        state = NOTICE_NONE;
    if (state != g_notice.state)
        say("notice: %s (%ld s left)",
            state == NOTICE_CHECKING ? "checking" : state == NOTICE_VALIDATED ? "validated" : "none",
            state == NOTICE_NONE ? 0L : end - s);
    g_notice.state = state;
    g_notice.end = end;
}

/* the seconds left, rounded up */
static int notice_secs(long long now)
{
    const long long left = (long long)g_notice.end * 1000 - now;
    return left <= 0 ? 0 : (int)((left + 999) / 1000);
}

static int notice_width(const char* t)
{
    int w = 0;
    for (; *t; ++t)
        if (*t >= 32 && *t <= 126)
            w += g_notice.glyph[*t - 32].advance;
    return w;
}

/* a line centred on cx, its top at top, into g_notice.ink (w wide) */
static void notice_text_at(const char* t, int cx, int top, int w)
{
    int x = cx - notice_width(t) / 2;
    for (; *t; ++t) {
        if (*t < 32 || *t > 126)
            continue;
        const struct notice_glyph* const g = &g_notice.glyph[*t - 32];
        const unsigned char* bits = g_notice.bits + g->offset;
        const int gx = x + g->left;
        for (int row = 0; row < g_notice.font_h; ++row) {
            const int y = top + row;
            if (y < 0 || y >= g_notice.box_h)
                continue;
            for (int col = 0; col < g->width; ++col) {
                const int px = gx + col;
                const unsigned a = bits[row * g->width + col];
                if (px >= 0 && px < w && a > g_notice.ink[y * w + px])
                    g_notice.ink[y * w + px] = (uint8_t)a;
            }
        }
        x += g->advance;
    }
}

/* coverage (of 16, 4 x 4 samples) of a w x h rectangle with corners of radius r0, inset px inside it */
static int notice_round_cover(int col, int row, int w, int h, double r0, double inset)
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

/* look 0: the rounded panel's coverage and the same 1 px inside, for a w x h box. Away from the corners (a pixel more
 * than the radius from both a side and the top or bottom) the panel covers the whole pixel and its 1 px inset all
 * but the outermost pixels: the same numbers notice_round_cover gives there, without the samples */
static void notice_panel(int w, int h)
{
    if (g_notice.panel_w == w)
        return;
    const int reach = NOTICE_RADIUS + 1;
    for (int row = 0; row < h; ++row)
        for (int col = 0; col < w; ++col) {
            const int i = row * w + col;
            if ((col < reach || col >= w - reach) && (row < reach || row >= h - reach)) {
                g_notice.cover[i] = (uint8_t)notice_round_cover(col, row, w, h, NOTICE_RADIUS, 0);
                g_notice.inner[i] = (uint8_t)notice_round_cover(col, row, w, h, NOTICE_RADIUS, 1);
            } else {
                g_notice.cover[i] = 16;
                g_notice.inner[i] = row == 0 || col == 0 || row == h - 1 || col == w - 1 ? 0 : 16;
            }
        }
    g_notice.panel_w = w;
}

/* one pixel of look 0: text coverage c (0..1) over the panel (its coverage and inset's, of 16) */
static uint8_t notice_pixel0(double c, int cover, int inner, double bga)
{
    const double ola = (1 + bga) / 2;
    const double ow = cover > 0 && cover > inner ? (double)(cover - inner) / cover : 0;
    const double oa = ola * ow, na = oa + bga * (1 - oa);
    const double a = c + na * (1 - c);
    const int index = a > 0 && c / a >= 0.5 ? NOTICE_TEXT : na > 0 && oa / na >= 0.5 ? NOTICE_EDGE : NOTICE_BG;
    const int alpha = (int)(a * 15 + 0.5) * cover / 16;
    return alpha ? (uint8_t)(alpha << 4 | index) : 0;
}

/* the box for g_notice.state and .secs into g_notice.px and its place in a fw x fh frame; look 0 over the phone's
 * picture, 1 alone over iDrive. -1 without the font (notice_font_load). */
static int notice_draw(int look, int fw, int fh)
{
    if (!g_notice.font_h)
        return -1;
    char lines[3][64];
    const int m = g_notice.secs / 60, s = g_notice.secs % 60;
    if (g_notice.state == NOTICE_CHECKING) {
        snprintf(lines[0], sizeof(lines[0]), "Checking new version for stability (%d:%02d)...", m, s);
        snprintf(lines[1], sizeof(lines[1]), "Please do not turn off or reboot the system, lock the");
        snprintf(lines[2], sizeof(lines[2]), "vehicle, or turn off the engine, if running!");
    } else {
        snprintf(lines[0], sizeof(lines[0]), "Success. It is now safe to turn vehicle off or reboot.");
        snprintf(lines[1], sizeof(lines[1]), "This notice won't be displayed again for this version");
        snprintf(lines[2], sizeof(lines[2]), "and will automatically dismiss in %d:%02d.", m, s);
    }
    int tw = 0;
    for (int k = 0; k < 3; ++k) {
        const int lw = notice_width(lines[k]);
        tw = lw > tw ? lw : tw;
    }
    int w = (tw + 2 * NOTICE_PAD_X + 1) & ~1;
    w = w > (NOTICE_W_MAX & ~1) ? (NOTICE_W_MAX & ~1) : w;
    w = w > (fw & ~1) ? (fw & ~1) : w;
    const int h = g_notice.box_h;
    g_notice.w = w;
    g_notice.h = h;
    g_notice.x = ((fw - w) / 2) & ~1;
    g_notice.y = (fh - NOTICE_BOTTOM - h > 0 ? fh - NOTICE_BOTTOM - h : 0) & ~1;
    memset(g_notice.ink, 0, (size_t)w * h);
    for (int k = 0; k < 3; ++k)
        notice_text_at(lines[k], w / 2, NOTICE_PAD_Y + k * (g_notice.font_h + NOTICE_GAP), w);
    const int n = w * h;
    notice_panel(w, h);
    if (look) {   /* every pixel opaque: the rounded panel and outline, near-black corners, the text where it covers at
                   * least half a pixel. Nothing may blend with the picture under it: over iDrive that is our stream's
                   * last picture, after a phone CarPlay's or Android Auto's (car 2026-12-11: the text's edges showed
                   * the phone's white through), not iDrive's */
        for (int i = 0; i < n; ++i) {
            const int c = g_notice.ink[i], cover = g_notice.cover[i], inner = g_notice.inner[i];
            if (c >= 128 && cover == 16)
                g_notice.px[i] = (uint8_t)(15 << 4 | NOTICE_TEXT);
            else {   /* the panel as over the phone's picture but opaque; less than half of it: a corner */
                const uint8_t p = notice_pixel0(0, cover, inner, 1.0);
                g_notice.px[i] = (uint8_t)(15 << 4 | ((p >> 4) >= 8 ? (p & 15) : NOTICE_CORNER));
            }
        }
        return 0;
    }
    /* as the volume popup: its panel and outline, rounded; the text over them */
    const double bga = NOTICE_ALPHA / 15.0;
    const uint8_t plain = notice_pixel0(0, 16, 16, bga);   /* the panel inside, no text */
    for (int i = 0; i < n; ++i) {
        const int c = g_notice.ink[i], cover = g_notice.cover[i], inner = g_notice.inner[i];
        g_notice.px[i] = !c && cover == 16 && inner == 16 ? plain : notice_pixel0(c / 255.0, cover, inner, bga);
    }
    return 0;
}

#ifdef NOTICE_TO_FILE
/* the emulator: the box as the car shows it, whenever it changed, as an RGBA picture in the emulator overlay's format
 * (scripts/emulator/overlay_guest.c): a 32-byte header (u32 magic "NBTO", sequence, visible, x, y, w, h, 0), then
 * w x h RGBA rows top-down, straight alpha; replaced with rename(); no notice: no file. Until the program is ended. */
static int notice_to_file(const char* path, int look, int fw, int fh, volatile int* quit)
{
    uint8_t* const rgba = (uint8_t*)malloc((size_t)NOTICE_W_MAX * g_notice.box_h * 4);
    if (!rgba)
        return 1;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    say("notice: into %s for the emulator's overlay, as %s", path, look ? "alone over iDrive" : "over the phone's picture");
    uint32_t seq = 0;
    int written = 0, last_state = -1, last_secs = -1;
    while (!*quit) {
        const long long now = now_ms();
        notice_read(now);
        if (g_notice.state == NOTICE_NONE) {
            if (written) {
                unlink(path);
                say("notice: none, %s removed", path);
            }
            written = 0;
            last_state = -1;
        } else {
            const int secs = notice_secs(now);
            if (g_notice.state != last_state || secs != last_secs) {
                g_notice.secs = secs;
                notice_draw(look, fw, fh);
                uint8_t rgb[16][3];
                memset(rgb, 0, sizeof(rgb));
                memcpy(rgb[NOTICE_TEXT], g_notice_rgb[g_notice.state == NOTICE_CHECKING ? 1 : 2], 3);
                memcpy(rgb[NOTICE_BG], g_notice_panel_rgb[0], 3);
                memcpy(rgb[NOTICE_EDGE], g_notice_panel_rgb[1], 3);
                memcpy(rgb[NOTICE_CORNER], g_notice_panel_rgb[2], 3);
                const int n = g_notice.w * g_notice.h;
                for (int i = 0; i < n; ++i) {   /* alone over iDrive: over black, as the car's window shows our */
                    const uint8_t b = g_notice.px[i];   /* boot picture under the box (the text's edges blend with it) */
                    const unsigned a = (b >> 4) * 17u;
                    for (int k = 0; k < 3; ++k)
                        rgba[4 * i + k] = (uint8_t)(look ? rgb[b & 15][k] * a / 255 : rgb[b & 15][k]);
                    rgba[4 * i + 3] = (uint8_t)(look ? 255 : a);
                }
                const uint32_t hdr[8] = {0x4f54424eu, ++seq, 1, (uint32_t)g_notice.x, (uint32_t)g_notice.y,
                                         (uint32_t)g_notice.w, (uint32_t)g_notice.h, 0};
                FILE* f = fopen(tmp, "wb");
                const int ok = f && fwrite(hdr, sizeof hdr, 1, f) == 1 && fwrite(rgba, 4, (size_t)n, f) == (size_t)n;
                if (f && fclose(f) == 0 && ok && rename(tmp, path) == 0) {
                    if (g_notice.state != last_state)
                        say("notice: %s, %dx%d at %d,%d", g_notice.state == NOTICE_CHECKING ? "checking" : "validated",
                            g_notice.w, g_notice.h, g_notice.x, g_notice.y);
                    written = 1;
                    last_state = g_notice.state;
                    last_secs = secs;
                } else
                    unlink(tmp);
            }
        }
        usleep(100000);
    }
    free(rgba);
    return 0;
}
#endif
#endif

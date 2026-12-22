// nbt_decoder: the volume popup
#include "decoder.h"

static uint8_t g_vol_faded[VOL_W * VOL_H];

uint8_t g_vol_px[VOL_W * VOL_H];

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

/* centred, its middle at 2/3 of the height; clear of the navigation bar (g_lay). "Alternative overlay position"
 * leaves it alone (only the trip box moves). */
int vol_x(void)
{
    const int x = (g_sub.fw - VOL_W) / 2;
    if (!g_lay.right && x < g_lay.bar)
        return g_lay.bar;
    if (g_lay.right && x + VOL_W > g_sub.fw - g_lay.bar)
        return g_sub.fw - g_lay.bar - VOL_W;
    return x;
}

int vol_y(void)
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
void vol_policy(long long now)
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
        } else if (g_vol.seq == -1) {
            /* No volume file yet at startup: the first user volume change (seq 1) should show the popup. */
            g_vol.seq = 0;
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

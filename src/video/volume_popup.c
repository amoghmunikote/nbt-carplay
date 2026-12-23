// nbt_decoder: the volume bar (the compact pill by RobertStaceyCodes, valinet/nbt-aacp PR 148)
#include "decoder.h"

static uint8_t g_vol_faded[PILL_W * PILL_H];

uint8_t g_vol_px[PILL_W * PILL_H];

/* the bar without its fill (alpha << 4 | index): only when the icon changes */
static uint8_t g_vol_base[PILL_W * PILL_H];
static int g_vol_base_muted = -1, g_vol_base_type = -1, g_vol_base_wave = -1;

static int pill_text_width(const char* t)
{
    int w = 0;
    for (; *t; ++t)
        w += panel_glyphs[panel_glyph((unsigned char)*t)].advance;
    return w;
}

/* centred across the picture, at the top; pushed past CarPlay's bar only if it would reach it */
int vol_x(void)
{
    const int left = g_lay.right ? 0 : g_lay.bar;
    const int right = g_sub.fw - (g_lay.right ? g_lay.bar : 0);
    int x = (g_sub.fw - PILL_W) / 2;
    if (x < left)
        x = left;
    if (x + PILL_W > right)
        x = right - PILL_W;
    return x < 0 ? 0 : x;
}

int vol_y(void)
{
    return PILL_Y_TARGET;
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

/* 24x24 vector icon for pill mode: speaker (+ waves / mute X), tilted telephone handset, or prompt microphone. */
static int pill_icon(double x, double y, int muted, int type, int wave_tier)
{
    if (type == 2 && !muted) {
        const double ux = (x - 12.0) * 0.7071 + (y - 12.0) * 0.7071;
        const double uy = -(x - 12.0) * 0.7071 + (y - 12.0) * 0.7071;
        if (ux >= -7.0 && ux <= 7.0) {
            const double bend = -2.0 + 0.045 * ux * ux;
            if (fabs(uy - bend) <= 2.1)
                return 1;
        }
        if ((ux + 6.4) * (ux + 6.4) / 6.2 + (uy - 1.6) * (uy - 1.6) / 10.5 <= 1.0)
            return 1;
        if ((ux - 6.4) * (ux - 6.4) / 6.2 + (uy - 1.6) * (uy - 1.6) / 10.5 <= 1.0)
            return 1;
        return 0;
    }
    if (type != 1 && type != 2 && !muted) {
        if (x >= 9.0 && x <= 15.0 && y >= 5.0 && y <= 12.5)
            return 1;
        if ((x - 12.0) * (x - 12.0) + (y - 5.0) * (y - 5.0) <= 9.0)
            return 1;
        if ((x - 12.0) * (x - 12.0) + (y - 12.5) * (y - 12.5) <= 9.0)
            return 1;
        const double dx = x - 12.0, dy = y - 11.5;
        const double r = sqrt(dx * dx + dy * dy);
        if (dy >= 0.0 && fabs(r - 6.0) <= 1.15)
            return 1;
        if (seg_dist2(x, y, 12.0, 17.5, 12.0, 21.0) <= 1.2)
            return 1;
        if (seg_dist2(x, y, 8.5, 21.0, 15.5, 21.0) <= 1.2)
            return 1;
        return 0;
    }
    if (x >= 2.0 && x <= 6.5 && y >= 8.5 && y <= 15.5)
        return 1;
    if (x >= 6.5 && x <= 12.5) {
        const double half = 3.5 + 5.0 * (x - 6.5) / 6.0;
        if (fabs(y - 12.0) <= half)
            return 1;
    }
    if (muted || wave_tier == 0) {
        return seg_dist2(x, y, 15.0, 8.0, 22.0, 16.0) <= 1.35 ||
               seg_dist2(x, y, 22.0, 8.0, 15.0, 16.0) <= 1.35;
    }
    const double dx = x - 12.0, dy = y - 12.0;
    if (dx > 1.5 && fabs(dy) <= dx * 0.95) {
        const double r = sqrt(dx * dx + dy * dy);
        if (fabs(r - 4.8) <= 1.05)
            return 1;
        if (wave_tier >= 2 && fabs(r - 8.6) <= 1.05)
            return 1;
    }
    return 0;
}

static int pill_cover(double col, double row, double w, double h, double rad, double inset)
{
    int in = 0;
    const double r = rad - inset;
    const double eff_r = r > 0 ? r : 0;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx) {
            const double x = col + (sx + 0.5) / 4.0, y = row + (sy + 0.5) / 4.0;
            if (x < inset || y < inset || x > w - inset || y > h - inset)
                continue;
            const double cx = x < rad ? rad : x > w - rad ? w - rad : x;
            const double cy = y < rad ? rad : y > h - rad ? h - rad : y;
            in += (x - cx) * (x - cx) + (y - cy) * (y - cy) <= eff_r * eff_r;
        }
    return in;
}

static void pill_base(int muted, int type, int wave_tier)
{
    const int iy = (PILL_H - PILL_ICON_H) / 2;
    for (int row = 0; row < PILL_H; ++row)
        for (int col = 0; col < PILL_W; ++col) {
            const int cover = pill_cover(col, row, PILL_W, PILL_H, PILL_RADIUS, 0.0);
            if (!cover) {
                g_vol_base[row * PILL_W + col] = 0;
                continue;
            }
            const int inner = pill_cover(col, row, PILL_W, PILL_H, PILL_RADIUS, 1.15);
            const double a = PILL_ALPHA / 15.0, ola = (1.0 + a) / 2.0;
            const double w = cover > inner ? (double)(cover - inner) / cover : 0.0;
            const double oa = ola * w, na = oa + a * (1.0 - oa);
            int index = na > 0 && oa / na >= 0.45 ? VOL_LIGHT : VOL_DARK;
            int alpha = (int)(na * 15.0 + 0.5);

            const int bx = col - PILL_BAR_X, bry = row - PILL_BAR_Y;
            if (bx >= 0 && bx < PILL_BAR_W && bry >= 0 && bry < PILL_BAR_H &&
                pill_cover(bx, bry, PILL_BAR_W, PILL_BAR_H, PILL_BAR_R, 0.0) >= 8) {
                index = VOL_TRACK;
                alpha = 15;
            }

            const int ix = col - PILL_ICON_X, iry = row - iy;
            if (ix >= 0 && ix < PILL_ICON_W && iry >= 0 && iry < PILL_ICON_H &&
                pill_icon(ix + 0.5, iry + 0.5, muted, type, wave_tier)) {
                index = muted ? VOL_LIGHT : VOL_PALE;
                alpha = 15;
            }

            alpha = (alpha * cover + 8) / 16;
            g_vol_base[row * PILL_W + col] = alpha ? (uint8_t)(alpha << 4 | index) : 0;
        }
    g_vol_base_muted = muted;
    g_vol_base_type = type;
    g_vol_base_wave = wave_tier;
}

/* ready before the first step */
void vol_prepare(void)
{
    pill_base(0, 1, 2);
}

static int vol_pct(int level, int max)
{
    if (max <= 0 || level <= 0)
        return 0;
    if (level >= max)
        return 100;
    return (level * 100 + max / 2) / max;
}

static void pill_draw(int fill_px, int pct, int muted, int type)
{
    const int wave_tier = (muted || pct <= 0) ? 0 : (pct > 35 ? 2 : 1);
    if (muted != g_vol_base_muted || type != g_vol_base_type || wave_tier != g_vol_base_wave)
        pill_base(muted, type, wave_tier);
    memcpy(g_vol_px, g_vol_base, PILL_W * PILL_H);

    if (!muted && fill_px > 0) {
        if (fill_px > PILL_BAR_W)
            fill_px = PILL_BAR_W;
        const double fr = fill_px < PILL_BAR_H ? fill_px * 0.5 : (double)PILL_BAR_R;
        for (int bry = 0; bry < PILL_BAR_H; ++bry) {
            const int row = PILL_BAR_Y + bry;
            for (int bx = 0; bx < fill_px; ++bx) {
                if (pill_cover(bx, bry, fill_px, PILL_BAR_H, fr, 0.0) >= 8) {
                    const int idx = (bry == 1 || bx >= fill_px - 2) ? VOL_PALE : VOL_CREAM;
                    g_vol_px[row * PILL_W + PILL_BAR_X + bx] = (uint8_t)(15 << 4 | idx);
                }
            }
        }
    }

    char label[12];
    if (muted)
        snprintf(label, sizeof(label), "MUTE");
    else
        snprintf(label, sizeof(label), "%d%%", pct < 0 ? 0 : pct > 100 ? 100 : pct);
    int x = PILL_TEXT_RIGHT - pill_text_width(label);
    const int hi = muted ? VOL_EDGE : VOL_PALE;
    const int mid = muted ? VOL_LIGHT : VOL_EDGE;
    for (const char* t = label; *t; ++t) {
        const int g = panel_glyph((unsigned char)*t);
        const unsigned char* bits = panel_bits + panel_glyphs[g].offset;
        const int gw = panel_glyphs[g].width;
        const int gx = x + panel_glyphs[g].left;
        for (int row = 0; row < PANEL_FONT_HEIGHT; ++row) {
            const int py = PILL_TEXT_TOP + row;
            if (py < 0 || py >= PILL_H)
                continue;
            for (int col = 0; col < gw; ++col) {
                const int px = gx + col;
                if (px < PILL_BAR_X + PILL_BAR_W + 4 || px >= PILL_W - 6)
                    continue;
                const unsigned cov = bits[row * gw + col];
                if (cov >= 56) {
                    const int idx = cov >= 175 ? hi : (cov >= 105 ? mid : VOL_LIGHT);
                    g_vol_px[py * PILL_W + px] = (uint8_t)(15 << 4 | idx);
                }
            }
        }
        x += panel_glyphs[g].advance;
    }
}

void vol_clear(void)
{
    if (g_sub.vol_in) {
        sub_put(g_vol.drawn_x, g_vol.drawn_y, g_vol.drawn_w, g_vol.drawn_h, 0);
        g_sub.vol_in = 0;
    }
    g_vol.fade = 0;
    g_vol.last_alpha = 0;
}

static void vol_put_rect(int x, int y, int w, int h, const uint8_t* src, int alpha15)
{
    if (g_sub.vol_in)
        sub_put(g_vol.drawn_x, g_vol.drawn_y, g_vol.drawn_w, g_vol.drawn_h, 0);
    if (alpha15 <= 0) {
        g_sub.vol_in = 0;
        g_vol.last_alpha = 0;
        return;
    }
    const uint8_t* ptr = src;
    if (alpha15 < 15) {
        const int n = w * h;
        for (int i = 0; i < n; ++i) {
            const int a = ((src[i] >> 4) * alpha15 + 7) / 15;
            g_vol_faded[i] = a ? (uint8_t)(a << 4 | (src[i] & 15)) : 0;
        }
        ptr = g_vol_faded;
    }
    sub_put(x, y, w, h, ptr);
    g_vol.drawn_x = x;
    g_vol.drawn_y = y;
    g_vol.drawn_w = w;
    g_vol.drawn_h = h;
    g_vol.last_alpha = alpha15;
    g_sub.vol_in = 1;
}

/* every window policy round: a new line in VOL_FILE slides the bar in; it leaves PILL_SHOW_MS after the last one */
void vol_policy(long long now)
{
    if (g_vol.off)
        return;
    int dirty = 0;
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
                const int pct = muted ? 0 : vol_pct(level, max);
                const int target_fill = (pct * PILL_BAR_W + 50) / 100;
                if (g_vol.fade == 0) {
                    g_vol.disp_fill = target_fill * 16;
                    g_vol.fade = 1;
                    g_vol.until = now;
                } else if (g_vol.fade == 3) {
                    double out_t = (double)(now - g_vol.until) / PILL_OUT_MS;
                    if (out_t < 0.0) out_t = 0.0;
                    if (out_t > 1.0) out_t = 1.0;
                    g_vol.fade = 1;
                    g_vol.until = now - (long long)((1.0 - out_t) * PILL_IN_MS);
                } else if (g_vol.fade == 2) {
                    g_vol.until = now;
                }
                g_vol.level = level;
                g_vol.max = max;
                g_vol.muted = muted;
                g_vol.type = type;
                pill_draw(g_vol.disp_fill >> 4, pct, muted, type);
                dirty = 1;
            }
        }
    }
    if (g_vol.fade == 0)
        return;
    const int pct = g_vol.muted ? 0 : vol_pct(g_vol.level, g_vol.max);
    const int target16 = ((pct * PILL_BAR_W + 50) / 100) * 16;
    if (g_vol.disp_fill != target16) {
        const int diff = target16 - g_vol.disp_fill;
        int step = (diff * 3) / 8;
        if (step == 0)
            step = diff > 0 ? 1 : -1;
        const int prev_px = g_vol.disp_fill >> 4;
        g_vol.disp_fill += step;
        if (abs(target16 - g_vol.disp_fill) <= 4)
            g_vol.disp_fill = target16;
        if ((g_vol.disp_fill >> 4) != prev_px) {
            pill_draw(g_vol.disp_fill >> 4, pct, g_vol.muted, g_vol.type);
            dirty = 1;
        }
    }
    int y = PILL_Y_TARGET, alpha15 = 15;
    if (g_vol.fade == 1) {
        const long long dt = now - g_vol.until;
        if (dt >= PILL_IN_MS) {
            g_vol.fade = 2;
            g_vol.until = now;
        } else {
            const double t = dt <= 0 ? 0.0 : (double)dt / PILL_IN_MS;
            const double u = 1.0 - t;
            const double e = 1.0 - u * u * u;
            y = PILL_Y_START + (int)((PILL_Y_TARGET - PILL_Y_START) * e + 0.5);
            alpha15 = (int)(e * 15.0 + 0.5);
            if (alpha15 < 1)
                alpha15 = 1;
        }
    } else if (g_vol.fade == 2) {
        if (now - g_vol.until >= PILL_SHOW_MS) {
            g_vol.fade = 3;
            g_vol.until = now;
        }
    }
    if (g_vol.fade == 3) {
        const long long dt = now - g_vol.until;
        if (dt >= PILL_OUT_MS) {
            vol_clear();
            return;
        }
        const double t = dt <= 0 ? 0.0 : (double)dt / PILL_OUT_MS;
        const double e = t * t * t;
        y = PILL_Y_TARGET + (int)((PILL_Y_END - PILL_Y_TARGET) * e + 0.5);
        alpha15 = (int)((1.0 - e) * 15.0 + 0.5);
        if (alpha15 <= 0) {
            vol_clear();
            return;
        }
    }
    if (dirty || !g_sub.vol_in || y != g_vol.drawn_y || vol_x() != g_vol.drawn_x || alpha15 != g_vol.last_alpha)
        vol_put_rect(vol_x(), y, PILL_W, PILL_H, g_vol_px, alpha15);
}

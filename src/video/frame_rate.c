// nbt_decoder: the frame rate overlay
#include "decoder.h"

/* ---- the frame rate overlay (user 2026-11-27, "Show frame rate" in iDrive's Advanced settings) ----
 * decoder.showfps in the package: a small box in the top corner away from the phone's navigation bar, or past it
 * (fps_x, g_lay), with the pictures shown in the last second
 * (repeats of the last picture not counted), updated every second. Off: nothing is drawn or uploaded, only the flag is
 * looked at once a second (settings_poll). Same subpicture as the box (full width only): opaque black (user 2026-11-27: readable over any picture), the
 * volume popup's outline and text colours. */
uint8_t g_fps_px[FPS_W * FPS_H];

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

static void fps_draw(int value, int w, int h)
{
    char text[32];
    if (w > 0 && h > 0)
        snprintf(text, sizeof(text), "%dx%d  %d fps", w, h, value);
    else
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
    const int corner = 0;   /* its corners opaque black (palette 0) */
    for (int row = 0; row < FPS_H; ++row)
        for (int col = 0; col < FPS_W; ++col) {
            const int cover = round_cover(col, row, FPS_W, FPS_H, FPS_RADIUS, 0);
            const int inner = round_cover(col, row, FPS_W, FPS_H, FPS_RADIUS, 1);
            int index = cover > inner ? VOL_LIGHT : corner, alpha = 15;   /* the light outline, the corners */
            const unsigned tc = cov[row * FPS_W + col];
            if (tc >= 40) {
                index = tc < 110 ? VOL_LIGHT : tc < 190 ? VOL_EDGE : VOL_PALE;
                alpha = 15;
            }
            alpha = alpha * cover / 16;
            g_fps_px[row * FPS_W + col] = alpha ? (uint8_t)(alpha << 4 | index) : 0;
        }
}

/* the frame rate box's place: the top corner, past the navigation bar on its side (g_lay); not moved by "Alternative
 * overlay position" */
int fps_x(void)
{
    return g_lay.right ? FPS_X : g_lay.bar + FPS_X;
}

int fps_y(void)
{
    return FPS_Y;
}

/* once a second: the resolution and frame rate into the overlay while it is on and the window is shown */
void fps_policy(long long now)
{
    pthread_mutex_lock(&g_box.lock);
    const unsigned long shown = g_fps_shown;
    const int w = g_fps_w, h = g_fps_h;
    pthread_mutex_unlock(&g_box.lock);
    const long long dt = g_fps.at ? now - g_fps.at : 0;
    const int value = dt > 0 ? (int)((shown - g_fps.last) * 1000 / dt) : -1;
    g_fps.last = shown;
    g_fps.at = now;
    const int want = g_fps.on && g_win.shown == 1 && value >= 0;
    if (!want) {
        if (g_sub.fps_in) {
            sub_put(fps_x(), fps_y(), FPS_W, FPS_H, 0);
            g_sub.fps_in = 0;
            g_fps.value = -1;
            g_fps.w = g_fps.h = 0;
        }
        return;
    }
    if (g_sub.fps_in && value == g_fps.value && w == g_fps.w && h == g_fps.h)
        return;
    fps_draw(value, w, h);
    sub_put(fps_x(), fps_y(), FPS_W, FPS_H, g_fps_px);
    g_sub.fps_in = 1;
    g_fps.value = value;
    g_fps.w = w;
    g_fps.h = h;
}

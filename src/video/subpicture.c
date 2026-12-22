// nbt_decoder: where the overlays go and how they get into the picture
#include "decoder.h"

struct g_lay_t g_lay = {0, CP_NAVBAR_W};

/* the overlays' colours (palette 10..15, see VOL_DARK) */
const unsigned char g_vol_rgb[6][3] = {
    {16, 18, 22},     /* VOL_DARK: obsidian glass pill (also notice bg) */
    {96, 102, 112},   /* VOL_LIGHT: crisp 1 px pill outline + muted text */
    {170, 178, 188},  /* VOL_EDGE: mid-tone anti-alias */
    {42, 48, 56},     /* VOL_TRACK: slim rounded empty track */
    {245, 247, 250},  /* VOL_CREAM: crisp CarPlay white bar fill */
    {255, 255, 255},  /* VOL_PALE: pure white icon, highlight & % text */
};

struct g_sub_t g_sub;

struct g_vol_t g_vol = {-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

struct g_fps_t g_fps = {0, -1, 0, 0, 0, 0};

/* the overlay font's glyph of a character (nbt_panel_font) */
int panel_glyph(unsigned char c)
{
    return c >= 32 && c <= 126 ? c - 32 : c == 0xb0 ? 95 : c >= 1 && c <= 12 ? 95 + c : '?' - 32;
}

/* a palette entry as OnSubPicturePalette reads it: Y, Cr, Cb (BT.601 video range), each colour channel truncated and
 * stored as a byte without clamping (outside 0-255 it wraps): the nearest entry that stays inside. OnSubPicturePalette
 * writes [R, G, B, 0xff] into memory, while NVVAOutputSurfacePutBitsIndexed reads each 32-bit entry as 0xAARRGGBB
 * ([B, G, R, A] in little-endian), so these colours appear with red and blue swapped: the near-greys alike, the volume
 * bar's cream (VOL_CREAM) as a pale blue. Left so (what the driver knows). */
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

static int g_sub_mixer;   /* the stream has our mixer with a layer */

/* overlays only in a full-width window: at least this wide */
enum { SUB_MIN_W = 1259 };

static int panel_possible(int w, int out_h)
{
    return g_opt.width >= SUB_MIN_W && w == g_opt.width && out_h == g_opt.height;
}

void sub_mixer(int w, int h, int buf_w, int out_h)
{
    g_sub_mixer = 0;
    if (!panel_possible(buf_w, out_h))
        return;
    nvva_mixer_create_fn create = (nvva_mixer_create_fn)dlsym(g_car.lib, "NVVAVideoMixerCreate");
    nvva_destroy_fn destroy = (nvva_destroy_fn)dlsym(g_car.lib, "NVVADeviceObjectDestroy");
    void* const device = *(void* const*)((const uint8_t*)g_car.nv + NV_DEVICE_AT);
    void** const slot = (void**)((uint8_t*)g_car.stream + CVIDEO_MIXER_AT);
    void* const old = *slot;
    if (!create || !destroy || !device || !old) {
        say("panel: no mixer with a layer (%s), no overlays", !create || !destroy ? "symbols" : "no device or mixer");
        return;
    }
    void* const mixer = create(device, 0, (uint32_t)w, (uint32_t)h, 0, 1);
    if (!mixer) {
        say("panel: NVVAVideoMixerCreate with 1 layer failed, no overlays");
        return;
    }
    *slot = mixer;
    destroy(old);
    g_sub_mixer = 1;
    say("panel: the stream's mixer %p replaced by %p (1 layer, %dx%d)", old, mixer, w, h);
}

void panel_reset_for_reconfigure(void)
{
    if (g_sub.live) {
        const int r = ((nv_sub_abort_fn)nv_method(g_car.nv, NV_SUB_ABORT))(g_car.nv, g_car.stream);
        say("panel: aborting subpicture for reconfigure (0x%08x)", r);
    }
    g_sub.stream = 0;
    g_sub.live = 0;
    g_sub_live = 0;
    g_sub.ok = 0;
}

/* the whole palette: g_vol_rgb, the rest black */
static void sub_palette_make(uint8_t palette[48])
{
    for (int k = 0; k < 16; ++k)
        sub_ycrcb(0, 0, 0, palette + 3 * k);
    for (int k = 0; k < 6; ++k)
        sub_ycrcb(g_vol_rgb[k][0], g_vol_rgb[k][1], g_vol_rgb[k][2], palette + 3 * (VOL_DARK + k));
}

/* after a stream is set up: the subpicture as large as its buffers, the palette */
void panel_open(void)
{
    if (g_sub.stream == g_car.stream)
        return;
    g_sub.stream = g_car.stream;
    g_sub.ok = 0;
    g_sub_live = g_sub_failed = 0;
    g_sub.vol_in = g_sub.fps_in = g_sub.live = g_sub.upload = 0;
    g_fps.on = 0;
    g_fps.at = 0;
    g_fps.value = -1;
    g_fps.w = g_fps.h = 0;
    g_vol.seq = -1;
    if (g_opt.width < SUB_MIN_W) {
        say("panel: window only %d wide (split screen), no overlays", g_opt.width);
        return;
    }
    if (!panel_possible(g_car.buf_w, g_car.out_h)) {   /* they would be scaled with the picture */
        say("panel: stream buffers %dx%d, window %dx%d: no overlays", g_car.buf_w, g_car.out_h, g_opt.width, g_opt.height);
        return;
    }
    if (!g_sub_mixer)
        return;
    free(g_sub.frame);
    g_sub.fw = g_car.buf_w;
    g_sub.fh = g_car.out_h;
    g_sub.frame = (uint8_t*)calloc((size_t)g_sub.fw * g_sub.fh, 1);
    if (!g_sub.frame) {
        say("panel: out of memory");
        return;
    }
    uint8_t palette[48];
    sub_palette_make(palette);
    void* nv = g_car.nv;
    const uint32_t conf[2] = {(uint32_t)g_sub.fw, (uint32_t)g_sub.fh};
    const int r1 = ((nv_sub_configure_fn)nv_method(nv, NV_SUB_CONFIGURE))(nv, g_car.stream, conf);
    const int r2 = ((nv_sub_palette_fn)nv_method(nv, NV_SUB_PALETTE))(nv, g_car.stream, palette);
    void* const surface = *(void* const*)((const uint8_t*)g_car.stream + SUB_SURFACE_AT);
    say("panel: subpicture %dx%d (configure 0x%08x, palette 0x%08x, surface %p)", g_sub.fw, g_sub.fh, r1, r2, surface);
    if (r1 < 0 || r2 < 0 || !surface)
        return;
    g_sub.ok = 1;
    g_sub.poll_at = 0;
    g_vol.off = access(RT_DIR "/decoder.novolume", F_OK) == 0;
    if (!g_vol.off)
        vol_prepare();
}

/* a w x h block of the frame at x, y: from src (rows of w), or cleared (src 0); clipped to the frame */
void sub_put(int x, int y, int w, int h, const uint8_t* src)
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
void sub_commit(void)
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
    const long long t0 = now_ms();
    /* shown from time 0 to the end of time: VideoRenderFrame blends it while start <= now <= end */
    const int r = ((nv_sub_frame_fn)nv_method(g_car.nv, NV_SUB_FRAME))(g_car.nv, g_car.stream, 0, g_sub.frame, 0,
                                                                       UINT64_MAX, 0);
    const long long dt = now_ms() - t0;
    if (r < 0 || dt > 200)
        say("panel: SubPictureFrame 0x%08x after %lld ms", r, dt);
    if (r < 0)
        return;
    if (!g_sub.live)
        say("panel: in the picture (subpicture flag %d)", *((const uint8_t*)g_car.stream + SUB_FLAG_AT));
    g_sub.live = g_sub_live = 1;
}

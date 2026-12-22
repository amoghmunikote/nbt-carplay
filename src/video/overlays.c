// nbt_decoder: which overlays are up, and where (settings, driving side)
#include "decoder.h"

/* the first word of a small file: "left" / "right" -> 0 / 1; -1 neither or no file */
static int side_of(const char* path)
{
    char b[16] = "";
    const int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        const ssize_t n = read(fd, b, sizeof(b) - 1);
        b[n > 0 ? n : 0] = 0;
        close(fd);
    }
    return !strncmp(b, "right", 5) ? 1 : !strncmp(b, "left", 4) ? 0 : -1;
}

/* once a second (settings_poll): the overlays' layout (g_lay) from the driving side and
 * the width of CarPlay's bar; on a change, what is in the picture moves at once */
static void layout_poll(void)
{
    const int side = side_of(NBT_RAM_DRIVE_SIDE);
    const int right = side == 1;
    const long wanted = read_number(RT_DIR "/decoder.cpbar", CP_NAVBAR_W);
    const int bar = wanted < 0 ? 0 : wanted > g_sub.fw / 2 ? g_sub.fw / 2 : (int)wanted;
    if (right == g_lay.right && bar == g_lay.bar)
        return;
    /* out of the picture at the old places, back in at the new ones */
    const int vol_in = g_sub.vol_in && g_vol.fade == 2, fps_in = g_sub.fps_in;
    if (g_sub.vol_in)
        vol_clear();
    if (fps_in)
        sub_put(fps_x(), fps_y(), FPS_W, FPS_H, 0);
    g_lay.right = right;
    g_lay.bar = bar;
    if (vol_in) {
        sub_put(vol_x(), vol_y(), PILL_W, PILL_H, g_vol_px);
        g_sub.vol_in = 1;
        g_vol.fade = 2;
        g_vol.drawn_x = vol_x();
        g_vol.drawn_y = vol_y();
    }
    if (fps_in)
        sub_put(fps_x(), fps_y(), FPS_W, FPS_H, g_fps_px);
    say("overlays: the navigation bar on the %s, %d px (volume at %d,%d, frame rate at %d,%d)",
        right ? "right" : "left", g_lay.bar, vol_x(), vol_y(), fps_x(), fps_y());
}

/* once a second: the settings iDrive's menu changes while we run (cp_entry_plugin): the volume popup,
 * the frame rate overlay, the overlays' places; a few access() / small reads, nothing else */
static void settings_poll(long long now)
{
    layout_poll();
    const int vol_off = access(RT_DIR "/decoder.novolume", F_OK) == 0;
    if (vol_off != g_vol.off) {
        g_vol.off = vol_off;
        say("volume bar %s", vol_off ? "off" : "on");
        if (vol_off && g_sub.vol_in)
            vol_clear();
        if (!vol_off) {
            g_vol.seq = -1;   /* the next line is only the starting point again */
            vol_prepare();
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

/* every window policy round (main thread): the settings once a second, the volume popup (vol_policy). One upload
 * for all of it. */
void panel_policy(void)
{
    if (!g_sub.ok)
        return;
    if (g_sub_failed) {   /* the picture first: nothing more in it for the rest of this program */
        say("panel: VideoRenderFrame failed with the subpicture in the picture, overlays off");
        g_sub.vol_in = g_sub.fps_in = 0;
        g_sub.upload = 1;
        sub_commit();
        g_sub.ok = 0;
        return;
    }
    const long long now = now_ms();
    if (now >= g_sub.poll_at) {
        g_sub.poll_at = now + 1000;
        settings_poll(now);
    }
    vol_policy(now);
    sub_commit();
}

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
 * "Alternative overlay position"; on a change, what is in the picture moves at once */
static void layout_poll(void)
{
    const int side = side_of(NBT_RAM_DRIVE_SIDE);
    const int right = side == 1;
    const long wanted = read_number(RT_DIR "/decoder.cpbar", CP_NAVBAR_W);
    const int bar = wanted < 0 ? 0 : wanted > g_sub.fw / 2 ? g_sub.fw / 2 : (int)wanted;
    const int left = access(RT_DIR "/decoder.altoverlay", F_OK) == 0;
    if (right == g_lay.right && bar == g_lay.bar && left == g_lay.left)
        return;
    /* out of the picture at the old places, back in at the new ones */
    const int vol_in = g_sub.vol_in && !g_vol.fade, fps_in = g_sub.fps_in;
    if (g_sub.vol_in) {
        sub_put(vol_x(), vol_y(), VOL_W, VOL_H, 0);
        g_sub.vol_in = 0;
        g_vol.fade = 0;
    }
    if (fps_in)
        sub_put(fps_x(), fps_y(), FPS_W, FPS_H, 0);
    box_take();
    g_lay.right = right;
    g_lay.bar = bar;
    g_lay.left = left;
    panel_geometry();
    g_sub.dirty = 1;   /* the box back at its new place (panel_policy) */
    if (vol_in) {
        sub_put(vol_x(), vol_y(), VOL_W, VOL_H, g_vol_px);
        g_sub.vol_in = 1;
    }
    if (fps_in)
        sub_put(fps_x(), fps_y(), FPS_W, FPS_H, g_fps_px);
    say("overlays: the navigation bar on the %s, %d px; trip box on the %s%s (box at %d,%d, volume at %d,%d, frame "
        "rate at %d,%d)", right ? "right" : "left", g_lay.bar,
        left ? "left" : "right", left != right ? ", next to the bar" : "", g_sub.x, g_sub.y, vol_x(), vol_y(), fps_x(),
        fps_y());
}

/* once a second: the settings iDrive's menu changes while we run (cp_entry_plugin): the box's size, the volume popup,
 * the frame rate overlay, the overlays' places; a few access() / small reads, nothing else */
static void settings_poll(long long now)
{
    layout_poll();
    char size[16] = "";
    panel_read(RT_DIR "/decoder.panelsize", size, sizeof(size));
    if (strcmp(size, g_panel_size) != 0) {
        box_take();
        panel_geometry();
        g_panel.text_at = 0;
        say("panel: size now %s", g_panel.paged ? "small" : "full");
    }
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

/* every window policy round (main thread). The box: drawn every second (the short-term average speed integrates
 * there); put into the picture only while the phone picture's window is shown, it hides and shows with that window by
 * itself (it is part of the window's picture); /fs/ram3/nbt-cp-panel-off ("Show info overlay") hides it. The volume popup:
 * vol_policy. One upload for both. */
void panel_policy(void)
{
    if (!g_panel.ok)
        return;
    if (g_sub_failed) {   /* the picture first: nothing more in it for the rest of this program */
        say("panel: VideoRenderFrame failed with the subpicture in the picture, box and volume off");
        g_sub.box_in = g_sub.vol_in = g_sub.fps_in = 0;
        g_sub.upload = 1;
        sub_commit();
        g_panel.ok = 0;
        return;
    }
    const long long now = now_ms();
    const int want = access(PANEL_OFF_FILE, F_OK) != 0;
    if (g_panel.pages == 2) {   /* another page (page 2 file): drawn and uploaded at once */
        const int page = access(PANEL_PAGE2_FILE, F_OK) == 0 ? 2 : 1;
        if (page != g_panel.page) {
            g_panel.page = page;
            g_panel.text_at = 0;
            say("panel: page %d", page);
        }
    }
    if (now >= g_panel.text_at) {
        g_panel.text_at = now + 1000;
        settings_poll(now);
        panel_compose();
        g_sub.dirty = 1;
    }
    if (!want) {
        if (g_sub.box_in)
            box_take();
    } else if (g_win.shown == 1 && g_panel.have && g_sub.dirty) {
        g_sub.dirty = 0;
        box_put();
    }
    vol_policy(now);
    sub_commit();
}

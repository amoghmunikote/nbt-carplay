// nbt_decoder: when the picture is shown
#include "decoder.h"

static void window_policy_locked(void);

static int camera_coming(long long now);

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

/* "Debug interaction" in iDrive's Advanced settings: decoder.debuginteraction in the package keeps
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

/* first number in the file ('{"gear":2}'), -1 if none */
static int car_value(const char* path)
{
    char text[64];
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    const ssize_t n = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[n > 0 ? n : 0] = 0;
    const char* d = text;
    while (*d && (*d < '0' || *d > '9'))
        ++d;
    return *d ? atoi(d) : -1;
}

/* 2: reverse just engaged (for 1 s), 1: parking assistant on, 0: neither.
 * Our picture has to stop at once: the window server needs about 0.25 s of silence from our stream before the
 * camera's stream starts, otherwise it asserts when the camera closes and the head unit resets (DECODER.md). */
static int camera_coming(long long now)
{
    static long long read_at, reverse_until;
    static int gear = -1, pdc = -1;
    if (now >= read_at) {
        read_at = now + 20;
        /* the plugin empties the file before writing: no number keeps the last value */
        const int g = car_value(GEAR_FILE), p = car_value(PDC_FILE);
        if (g >= 0) {
            if (g == GEAR_REVERSE && gear != GEAR_REVERSE)
                reverse_until = now + 1000;
            gear = g;
        }
        if (p >= 0)
            pdc = p;
    }
    return now < reverse_until ? 2 : pdc == PDC_ON;
}

void window_policy(void)
{
    window_policy_locked();
}

static void window_policy_locked(void)
{
    const long long now = now_ms();
    const int camera = camera_coming(now);   /* 2: reverse just engaged, 1: parking assistant on */
    /* a picture of this session first: the stream still holds the previous session's last one */
    const int page = access(HIDDEN_FILE, F_OK) != 0;
    int show = g_win.last_picture && page && session_running(now) && !debug_interaction(now) && camera != 2;
    if (!page)
        g_win.away_at = now;
    if (show && picture_stale(now, g_win.last_picture > g_win.alive_at ? g_win.last_picture : g_win.alive_at, g_win.away_at, g_opt.stale_ms)) {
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

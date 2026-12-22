/* nbt_carplay: the car's position for the iPhone: the files, the switch, the log (cp_location.c has the rest).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * Only with NBT_CAR_GPS=1 (boot.sh: Features "Use the car's GPS in CarPlay / Android Auto", car-gps-on, the same switch
 * as Android Auto's); without it location_start() does nothing and every other call here answers "no".
 *   in    /fs/ram3/nbt-cp-gps       the plugin's line at each change of the car's GPS (read as Android Auto does)
 *         /fs/ram3/nbt-cp-vehicle   the plugin's latest speeds, the gear, when the GPS line was written
 *         /fs/ram3/nbt-cp-motion    nbt_knob's latest wheel counters and yaw rate from the MOST bus, while our status
 *                                   file exists
 *   out   /fs/ram3/nbt-cp-location-status   what was found and what is sent, every 10 s (never a position)
 *         /fs/ram3/nbt-cp-dr   dead reckoning's learning, for iDrive's page (key=value, below), when it changes
 *   keep  wheel-scale in the state directory: what dead reckoning learned, for the next drive. Its first line is the
 *         whole file of the first version (metres per tick, the yaw's sign), then learned= and changed= (UTC seconds,
 *         0 not known) and updates=. Written when learned, when it changed (dr_save_due) and never just for a date: the
 *         last confirmation is only in RAM, so it lasts until the head unit restarts (user 2026-12-15)
 *   /fs/ram3/nbt-cp-dr-reset (iDrive's page, "Reset dead reckoning learning"): everything learned is forgotten
 * Debugging only: NBT_LOCATION_TRACE=1 writes every sentence (positions!) to /fs/ram3/nbt-cp-location-sent.log (2 MB at
 * most). To see whether the iPhone uses our position: "echo 300 > /fs/ram3/nbt-cp-location-offset" sends it 300 m north of
 * the car, at once, only while the car stands (1..5000); removed with the file or a reboot.
 * "echo > /fs/ram3/nbt-cp-location-nogps": the car's GPS is ignored, as in a tunnel, to see what dead reckoning does and
 * whether the iPhone follows it; with "rm" (or by itself after 5 minutes) the log says how far off it was.
 * "echo off > /fs/ram3/nbt-cp-location-yaw": no yaw rate for the iPhone, "echo flip >" the other way round (both at once,
 * to see whether the direction on its map gets better).
 * A drive played back (scripts/fake_drive.py, user 2026-12-18, car tested that the iPhone takes our position): while
 * /fs/ram3/nbt-cp-location-replay is there, its points go to the iPhone instead of the car's position, in real time
 * from when the file appeared (or changed), GGA and RMC only; at its end the last point, standing. Lines
 * "<s from the start> <lat> <lon> <m/s> <course, degrees clockwise> [<the road's limit, km/h; 0 not known>]", "#" a
 * comment. Only while the car stands: should it move, the playback stops. The log has its progress and the road's
 * limit at each change (to set against the speed sign read off Waze's picture), never a position.
 * The web page's Route Simulation (nbt_remote) writes the same file, and REPLAY_FACTOR, read at every poll: the drive
 * goes on that many times faster from then on (its speeds too). REPLAY_STATUS has, each second while a drive is there,
 * "state=playing|end|stopped", "t=", "total=", "lat=", "lon=", "kmh=", "factor=", "why=" for the page's map: a position,
 * so in RAM only and never in the log.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "cp.h"

#ifndef LOC_RAM
#define LOC_RAM "/fs/ram3"
#endif
#define GPS_FILE LOC_RAM "/nbt-cp-gps"
#define VEHICLE_FILE LOC_RAM "/nbt-cp-vehicle"
#define MOTION_FILE LOC_RAM "/nbt-cp-motion"
#define STATUS_FILE LOC_RAM "/nbt-cp-location-status"
#define TRACE_FILE LOC_RAM "/nbt-cp-location-sent.log"
#define YAW_FILE LOC_RAM "/nbt-cp-location-yaw"
#define NOGPS_FILE LOC_RAM "/nbt-cp-location-nogps"
#define OFFSET_FILE LOC_RAM "/nbt-cp-location-offset"
#define REPLAY_FILE LOC_RAM "/nbt-cp-location-replay"
#define REPLAY_FACTOR LOC_RAM "/nbt-cp-location-replay-factor"   /* how fast it plays: 0.1 .. 20, 1 when absent */
#define REPLAY_STATUS LOC_RAM "/nbt-cp-location-replay-status"   /* where it is, for the web page (RAM only) */
#define SCALE_NAME "wheel-scale"
#define DR_FILE LOC_RAM "/nbt-cp-dr"
#define DR_RESET LOC_RAM "/nbt-cp-dr-reset"

enum { NOGPS_MS = 300000 };   /* the test without GPS ends by itself */
enum { POLL_MS = 200, STATUS_MS = 10000, LOG_MS = 60000 };

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;   /* the links' threads and watch() */
static struct loc g_loc;
static int g_on, g_trace;
static long long g_polled, g_status_at, g_logged_at;
static long long g_nogps;      /* the test without GPS: since then, 0 = no test */
static int g_stamped;         /* the plugin says when it wrote the GPS line ("p") */
static char g_line[128];      /* without that: the line as last seen, and its file's time */
static time_t g_mtime;
static enum loc_state g_said;
static struct {
    long long learned, changed, confirmed;   /* UTC seconds, 0 not known */
    unsigned updates, measured, gone;
    char written[1000];                      /* DR_FILE as it is */
} g_cal;

int location_enabled(void)
{
    return g_on;
}

static int text_read(const char* path, char* b, unsigned size)
{
    const int n = file_read(path, b, size - 1);
    b[n > 0 ? n : 0] = 0;
    return n;
}

/* ---- what dead reckoning learned: kept on the car's storage, shown on iDrive's page ---- */

static long long wall(void)   /* UTC seconds, 0 while the unit's clock is not set */
{
    const time_t t = time(0);
    return t < 1704067200 ? 0 : (long long)t;
}

static long long value(const char* text, const char* key)   /* of "key=" at a line's start, 0 = none */
{
    const size_t n = strlen(key);
    const char* p = text;
    while (p) {
        if (!strncmp(p, key, n) && p[n] == '=')
            return atoll(p + n + 1);
        if ((p = strchr(p, '\n')) != 0)
            ++p;
    }
    return 0;
}

static void scale_path(char* out, unsigned size)
{
    snprintf(out, size, "%s/%s", g_opt.state_dir ? g_opt.state_dir : ".", SCALE_NAME);
}

static void scale_load(void)
{
    char b[1000], path[300];
    struct stat st;
    double scale;
    int sign, n = state_read(SCALE_NAME, b, sizeof(b) - 1);
    b[n > 0 ? n : 0] = 0;
    memset(&g_cal, 0, sizeof(g_cal));
    if (sscanf(b, "%lf %d", &scale, &sign) != 2)
        return;
    dr_restore(&g_loc.dr, scale, sign);
    if (!(g_loc.dr.scale > 0))
        return;
    g_cal.learned = value(b, "learned");
    g_cal.changed = value(b, "changed");
    g_cal.updates = (unsigned)value(b, "updates");
    g_loc.dr.saved_updates = g_cal.updates;
    scale_path(path, sizeof(path));
    if (!g_cal.learned && !stat(path, &st))   /* the first version's file has no dates: its own */
        g_cal.learned = (long long)st.st_mtime;
    if (text_read(DR_FILE, b, sizeof(b)) > 0)   /* an earlier session since the head unit's start */
    {
        struct dr* d = &g_loc.dr;
        const char* p = strstr(b, "\noffs=");
        const char* s = strstr(b, "\nscale=");
        g_cal.confirmed = value(b, "confirmed");
        d->off_scale = s ? atof(s + 7) : 0;
        p = p && d->off_scale > 0 && fabs(d->off_scale - d->scale) <= 0.01 * d->scale ? p + 6 : "";
        while (d->off_n < DR_CHECKS && sscanf(p, "%lf", &d->off[d->off_n]) == 1) {
            ++d->off_n;
            p += strcspn(p, ",\n");
            p += *p == ',';
        }
        if (d->off_n == DR_CHECKS && value(b, "checks") > DR_CHECKS)
            d->off_n = (unsigned)(value(b, "checks") / DR_CHECKS * DR_CHECKS);   /* about as many, the oldest goes next */
        d->gone_m = (double)value(b, "gone_m");
        d->gone_off = (double)value(b, "gone_off");
        g_cal.gone = d->gone_n = d->gone_m > 0;
    }
    say("location: wheel scale %.7f m per tick, yaw sign %+d from an earlier drive, changed %u time(s)", scale, sign,
        g_cal.updates);
}

static void scale_save(void)
{
    char b[256];
    const int first = !(g_loc.dr.saved_scale > 0);
    int n;
    if (first) {
        g_cal.learned = wall();
        g_cal.changed = g_cal.updates = 0;
    } else {
        g_cal.changed = wall();
        ++g_cal.updates;
    }
    n = snprintf(b, sizeof(b), "%.7f %d\nlearned=%lld\nchanged=%lld\nupdates=%u\n", g_loc.dr.scale, g_loc.dr.sign,
                 g_cal.learned, g_cal.changed, g_cal.updates);
    say("location: wheel scale %.7f m per tick, yaw sign %+d %s: %s", g_loc.dr.scale, g_loc.dr.sign,
        first ? "learned" : "changed", state_write(SCALE_NAME, b, (unsigned)n) ? "can't be kept" : "kept");
    dr_saved(&g_loc.dr);   /* also when it could not: not again at every poll */
}

static void learning(long long now)
{
    char b[1000], path[300];
    const char* why = "";
    const struct dr* d = &g_loc.dr;
    /* a heading or a fix comes with the first metres driven: only a missing input is worth telling */
    const int missing = !dr_ready(d, now, &why) && (!strcmp(why, "no wheel ticks") || !strcmp(why, "no yaw rate"));
    int n;
    if (!access(DR_RESET, F_OK)) {
        unlink(DR_RESET);
        dr_forget(&g_loc.dr);
        scale_path(path, sizeof(path));
        unlink(path);
        memset(&g_cal, 0, sizeof(g_cal));
        say("location: dead reckoning starts learning again (reset on iDrive's page)");
        return;
    }
    if (dr_save_due(d))
        scale_save();
    if (d->measured != g_cal.measured) {
        g_cal.measured = d->measured;
        if (d->sign && fabs(d->scale - d->saved_scale) <= 0.01 * d->saved_scale)
            g_cal.confirmed = wall();   /* measured again, and still the same */
    }
    n = snprintf(b, sizeof(b), "state=%s\nwhy=%s\npaths=%d\npaths_need=%d\nturns=%d\nturns_need=%d\nscale=%.7f\n"
                 "learned=%lld\nchanged=%lld\nupdates=%u\nconfirmed=%lld\n",
                 dr_percent(d) < 100 ? "learning" : g_loc.state == LOC_DR ? "active" : missing ? "waiting" : "ready",
                 missing ? why : "", dr_paths(d), d->cfg.min_ratios, dr_turns(d), DR_TURNS, d->scale, g_cal.learned,
                 g_cal.changed, g_cal.updates, g_cal.confirmed);
    if (d->off_n && n > 0 && n < (int)sizeof(b)) {
        unsigned i, k = d->off_n < DR_CHECKS ? d->off_n : DR_CHECKS;
        n += snprintf(b + n, sizeof(b) - (unsigned)n, "off=%.1f\noff_after=%.0f\nchecks=%u\noffs=", dr_off(d),
                      d->cfg.check_m, d->off_n);
        for (i = 0; i < k && n < (int)sizeof(b); ++i)   /* the oldest first */
            n += snprintf(b + n, sizeof(b) - (unsigned)n, "%.1f%c", d->off[(d->off_n - k + i) % DR_CHECKS], i + 1 < k ? ',' : '\n');
    }
    if (d->gone_n && n > 0 && n < (int)sizeof(b))
        n += snprintf(b + n, sizeof(b) - (unsigned)n, "gone_off=%.0f\ngone_m=%.0f\n", d->gone_off, d->gone_m);
    if (d->gone_n != g_cal.gone) {
        g_cal.gone = d->gone_n;
        say("location: the GPS is back: dead reckoning was %.0f m off after %.0f m without it", d->gone_off, d->gone_m);
    }
    if (n <= 0 || n >= (int)sizeof(b) || !strcmp(b, g_cal.written))
        return;
    strcpy(g_cal.written, b);
    file_write(DR_FILE, b, (unsigned)n);
    chmod(DR_FILE, 0644);
}

static void status(long long now)
{
    char b[1600], *p, *e;
    int n = loc_report(&g_loc, b, sizeof(b), now);
    if (g_nogps)
        n += snprintf(b + n, sizeof(b) - (unsigned)n, "TEST: the car's GPS is ignored for %lld s\n", (now - g_nogps) / 1000);
    file_write(STATUS_FILE, b, (unsigned)n);
    chmod(STATUS_FILE, 0644);
    g_status_at = now;
    if (g_logged_at && now - g_logged_at < LOG_MS)
        return;
    g_logged_at = now;
    for (p = b; (e = strchr(p, '\n')) != 0; p = e + 1)
        say("location: %.*s", (int)(e - p), p);
}

void location_start(void)
{
    const char* v = getenv("NBT_CAR_GPS");
    const char* t = getenv("NBT_LOCATION_TRACE");
    if (g_on || !v || strcmp(v, "1"))
        return;
    pthread_mutex_lock(&g_mx);
    loc_init(&g_loc, 0);
    g_on = 1;
    g_trace = t && !strcmp(t, "1");
    say("location: the car's GPS for the iPhone is on%s", g_trace ? ", every sentence traced" : "");
    scale_load();
    file_write(STATUS_FILE, "starting\n", 9);   /* nbt_knob writes the motion file while this one is there */
    chmod(STATUS_FILE, 0644);
    g_status_at = ms_now() - STATUS_MS + 3000;
    g_loc.win_at = ms_now();
    pthread_mutex_unlock(&g_mx);
}

void location_end(void)
{
    if (g_on)
        unlink(STATUS_FILE);
}

/* the plugin's line: new when the vehicle file says so (stamp: when), else when the file changed */
static int no_gps(long long now)
{
    const int on = access(NOGPS_FILE, F_OK) == 0;
    if (on && !g_nogps) {
        g_nogps = now;
        say("location: TEST: the car's GPS is ignored from now on (" NOGPS_FILE "), 5 minutes at most");
    } else if (on && now - g_nogps > NOGPS_MS)
        unlink(NOGPS_FILE);
    else if (!on && g_nogps) {
        g_nogps = 0;
        say("location: TEST over: the car's GPS is used again");
    }
    return g_nogps != 0;
}

static void gps(long long now, long long stamp)
{
    char b[128];
    struct stat st;
    struct loc_fix f;
    long long at = stamp;
    if (stamp)
        g_stamped = 1;
    else if (g_stamped || stat(GPS_FILE, &st))
        return;
    if (text_read(GPS_FILE, b, sizeof(b)) <= 0)
        return;
    if (!stamp) {
        if (st.st_mtime == g_mtime && !strcmp(b, g_line))
            return;
        /* the first look at it: an old file is an old position (time_t is unsigned here: a clock set back is old too) */
        at = g_line[0] || time(0) - st.st_mtime <= 5 ? now : now - 60000;
        g_mtime = st.st_mtime;
        strcpy(g_line, b);
    }
    if (!no_gps(now) && !loc_parse_fix(b, &f))
        loc_gps(&g_loc, at, &f);
}

static void say_heading(void)
{
    static int said = LOC_H_256;
    if (g_loc.heading == said)
        return;
    said = g_loc.heading;
    say("location: the car's heading counts another way than taken before: see \"heading\" in the status");
}

static void say_state(void)
{
    static const char* const text[] = {
        "no position yet",
        "the car's position is valid",
        "no new position, the car hardly moved: the last one stays valid",
        "no new position from the GPS: dead reckoning",
        "no new position from the GPS: the last valid one goes out once a second, marked not valid",
    };
    if (g_loc.state == g_said || (g_loc.state == LOC_FIX && g_said == LOC_HELD) ||
        (g_loc.state == LOC_HELD && g_said == LOC_FIX))   /* at every red light: not worth a line */
        return;
    g_said = g_loc.state;
    say("location: %s", text[g_said]);
}

static void test_offset(void)
{
    char b[32];
    int m = text_read(YAW_FILE, b, sizeof(b)) <= 0 ? 1 : !strncmp(b, "off", 3) ? 0 : !strncmp(b, "flip", 4) ? -1 : 1;
    if (m != g_loc.gyro_sign)
        say("location: TEST: the yaw rate for the iPhone: %s", !m ? "off" : m < 0 ? "flipped" : "as the car gives it again");
    g_loc.gyro_sign = m;
    m = text_read(OFFSET_FILE, b, sizeof(b)) > 0 ? atoi(b) : 0;
    if (m < 1 || m > 5000)
        m = 0;
    if (m == g_loc.test_north_m)
        return;
    g_loc.test_north_m = m;
    if (m)
        say("location: TEST: positions go out %d m north of the car while it stands (" OFFSET_FILE ")", m);
    else
        say("location: TEST over: the car's own position again");
}

/* ---- a drive played back (REPLAY_FILE) ---- */

enum { REPLAY_MAX = 20000 };   /* points: five and a half hours at one a second */
struct rp_point { double t, lat, lon, v, c; int lim; };
static struct rp_point* g_rp;
static unsigned g_rpn, g_rpi;     /* the points, the one before now */
static long long g_rp_start;      /* when the playback began (monotonic ms); 0: none plays */
static time_t g_rp_mtime;
static off_t g_rp_size;
static int g_rp_lim, g_rp_end;
static long long g_rp_said, g_rp_at, g_rp_written;   /* the last poll that moved it on, the status last written */
static double g_rp_t, g_rp_factor = 1;                /* where in the drive (its seconds), how fast it goes */
static const char* g_rp_why = "";                      /* why it stopped, for the status */

static unsigned replay_load(void)
{
    char line[256];
    FILE* f = fopen(REPLAY_FILE, "r");
    unsigned n = 0;
    if (!f)
        return 0;
    if (!g_rp)
        g_rp = (struct rp_point*)malloc(REPLAY_MAX * sizeof(*g_rp));
    while (g_rp && n < REPLAY_MAX && fgets(line, sizeof(line), f)) {
        struct rp_point p;
        p.lim = 0;
        if (line[0] == '#' || sscanf(line, "%lf %lf %lf %lf %lf %d", &p.t, &p.lat, &p.lon, &p.v, &p.c, &p.lim) < 5)
            continue;
        if (fabs(p.lat) > 89 || fabs(p.lon) > 180 || p.v < 0 || (n && p.t <= g_rp[n - 1].t))
            continue;
        g_rp[n++] = p;
    }
    fclose(f);
    return n;
}

/* REPLAY_STATUS, at most once a second (and at once with force): the drive's state and where it is */
static void replay_status(long long now, int force, const char* state, double lat, double lon, double kmh)
{
    char b[300];
    int n;
    if (!force && now - g_rp_written < 1000)
        return;
    g_rp_written = now;
    n = snprintf(b, sizeof(b), "state=%s\nt=%.1f\ntotal=%.1f\nlat=%.7f\nlon=%.7f\nkmh=%.1f\nfactor=%.2f\nwhy=%s\n", state, g_rp_t,
                 g_rpn ? g_rp[g_rpn - 1].t : 0.0, lat, lon, kmh, g_rp_factor, g_rp_why);
    file_write(REPLAY_STATUS ".tmp", b, (unsigned)n);
    rename(REPLAY_STATUS ".tmp", REPLAY_STATUS);
}

static void replay_stop(const char* why)
{
    if (g_rp_start) {
        say("location: REPLAY over (%s): the car's own position again", why);
        g_rp_why = why;
        replay_status(ms_now(), 1, "stopped", g_loc.replay_fix.lat_e7 / 1e7, g_loc.replay_fix.lon_e7 / 1e7, 0);
    }
    g_rp_start = 0;
    g_loc.replay = 0;
}

static void replay(long long now)
{
    struct stat st;
    double t, w;
    struct rp_point a, b;
    if (stat(REPLAY_FILE, &st) != 0) {
        replay_stop("its file was removed");
        g_rp_mtime = 0;
        g_rp_size = 0;
        return;
    }
    if (st.st_mtime != g_rp_mtime || st.st_size != g_rp_size) {   /* a new drive: from its start */
        g_rp_mtime = st.st_mtime;
        g_rp_size = st.st_size;
        g_rpn = replay_load();
        g_rpi = 0;
        g_rp_lim = -1;
        g_rp_end = 0;
        if (!g_rpn) {
            say("location: REPLAY: no points in " REPLAY_FILE);
            replay_stop("no points");
            return;
        }
        if (loc_has_speed(&g_loc, now) && !g_loc.stopped_at) {
            say("location: REPLAY refused: the car moves");
            return;
        }
        g_rp_start = g_rp_at = now;
        g_rp_said = now;
        g_rp_t = g_rp[0].t;
        g_rp_why = "";
        say("location: REPLAY: a drive of %u points, %.0f s, to the iPhone instead of the car's position (TEST)", g_rpn,
            g_rp[g_rpn - 1].t);
    }
    if (!g_rp_start)
        return;
    if (loc_has_speed(&g_loc, now) && !g_loc.stopped_at) {   /* never while really driving */
        replay_stop("the car moves");
        return;
    }
    {   /* the factor, live: the drive moves on that much faster from now on */
        char fb[32];
        double f = text_read(REPLAY_FACTOR, fb, sizeof(fb)) > 0 ? atof(fb) : 1;
        if (f < 0.1 || f > 20)
            f = 1;
        if (f != g_rp_factor)
            say("location: REPLAY: %.2g times as fast from %.0f s", f, g_rp_t);
        g_rp_factor = f;
    }
    g_rp_t += (double)(now - g_rp_at) / 1000.0 * g_rp_factor;
    g_rp_at = now;
    t = g_rp_t;
    while (g_rpi + 1 < g_rpn && g_rp[g_rpi + 1].t <= t)
        ++g_rpi;
    a = g_rp[g_rpi];
    if (g_rpi + 1 >= g_rpn || t < a.t) {   /* the end (or before the first point): standing there */
        b = a;
        w = 0;
        if (g_rpi + 1 >= g_rpn) {
            a.v = 0;
            if (!g_rp_end)
                say("location: REPLAY: the end of the drive, standing there until its file is removed");
            g_rp_end = 1;
        }
    } else {
        b = g_rp[g_rpi + 1];
        w = (t - a.t) / (b.t - a.t);
    }
    g_loc.replay_fix.lat_e7 = (int)floor((a.lat + (b.lat - a.lat) * w) * 1e7 + 0.5);
    g_loc.replay_fix.lon_e7 = (int)floor((a.lon + (b.lon - a.lon) * w) * 1e7 + 0.5);
    g_loc.replay_fix.speed = a.v * g_rp_factor;
    g_loc.replay_fix.course = a.c;
    g_loc.replay_fix.alt = 0;
    g_loc.replay_fix.has_alt = 0;
    g_loc.replay = 1;
    if (a.lim != g_rp_lim) {
        g_rp_lim = a.lim;
        if (a.lim > 0)
            say("location: REPLAY at %.0f s: the road's limit is %d km/h (OpenStreetMap)", t, a.lim);
        else
            say("location: REPLAY at %.0f s: the road's limit is not known", t);
    }
    if (now - g_rp_said >= 30000 && !g_rp_end) {
        g_rp_said = now;
        say("location: REPLAY %.0f of %.0f s, %.0f km/h", t, g_rp[g_rpn - 1].t, a.v * g_rp_factor * 3.6);
    }
    replay_status(now, 0, g_rp_end ? "end" : "playing", g_loc.replay_fix.lat_e7 / 1e7, g_loc.replay_fix.lon_e7 / 1e7,
                  g_loc.replay_fix.speed * 3.6);
}

static void poll_locked(long long now)
{
    static char b[16384];
    long long stamp = 0;
    if (now - g_polled < POLL_MS)
        return;
    g_polled = now;
    if (text_read(MOTION_FILE, b, sizeof(b)) > 0)
        loc_records(&g_loc, b);
    if (text_read(VEHICLE_FILE, b, sizeof(b)) > 0)
        stamp = loc_records(&g_loc, b);
    no_gps(now);
    gps(now, stamp);
    test_offset();
    replay(now);
    loc_update(&g_loc, now);
    say_state();
    say_heading();
    learning(now);
    if (now - g_status_at >= STATUS_MS)
        status(now);
}

void location_poll(void)
{
    if (!g_on)
        return;
    pthread_mutex_lock(&g_mx);
    poll_locked(ms_now());
    pthread_mutex_unlock(&g_mx);
}

int location_offers(void)
{
    const long long now = ms_now();
    int r = 0;
    if (!g_on)
        return 0;
    pthread_mutex_lock(&g_mx);
    g_polled = 0;
    poll_locked(now);
    if (loc_has_speed(&g_loc, now))
        r = LOC_PASCD | (loc_has_yaw(&g_loc, now) ? LOC_PAGCD : 0);
    pthread_mutex_unlock(&g_mx);
    return r;
}

void location_request(struct loc_link* k, unsigned kinds)
{
    if (!g_on)
        return;
    pthread_mutex_lock(&g_mx);
    loc_start(&g_loc, k, kinds, ms_now());
    pthread_mutex_unlock(&g_mx);
}

int location_wait(const struct loc_link* k, int max_ms)
{
    int w;
    if (!g_on || !k->on)
        return max_ms;
    pthread_mutex_lock(&g_mx);
    w = loc_wait(&g_loc, k, ms_now());
    pthread_mutex_unlock(&g_mx);
    return w < 0 || w > max_ms ? max_ms : w < 10 ? 10 : w;
}

unsigned location_due(const char* link, struct loc_link* k, char out[LOC_MAX][LOC_SENTENCE])
{
    static const char* const names[] = {"GGA", "RMC", "PASCD", "PAGCD"};
    unsigned kind[LOC_MAX], n, i;
    struct timespec t;
    if (!g_on || !k->on)
        return 0;
    pthread_mutex_lock(&g_mx);
    poll_locked(ms_now());
    clock_gettime(CLOCK_REALTIME, &t);
    n = loc_due(&g_loc, k, ms_now(), (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000, out, kind);
    for (i = 0; i < n; ++i) {
        const unsigned j = kind[i] == LOC_GGA ? 0 : kind[i] == LOC_RMC ? 1 : kind[i] == LOC_PASCD ? 2 : 3;
        if (k->sent[j] == 1)
            say("%s: location: the first %s goes to the iPhone%s", link, names[j],
                t.tv_sec < 1704067200 ? " (the unit's clock is not set: its time is wrong)" : "");
    }
    if (n && g_trace) {
        FILE* f = fopen(TRACE_FILE, "a");
        if (f) {
            fseek(f, 0, SEEK_END);
            for (i = 0; i < n && ftell(f) < 2000000; ++i)
                fprintf(f, "%lld %s %s", ms_now(), link, out[i]);
            fclose(f);
        }
    }
    pthread_mutex_unlock(&g_mx);
    return n;
}

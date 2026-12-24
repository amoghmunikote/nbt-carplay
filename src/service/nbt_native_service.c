/* native_service: the supervisor of CarPlay on the NBT (installed as NbtAppleCarplayRT/native_service).
 *
 * Started by boot.sh in /fs/ram3/nbt-cp-native (RAM). It owns only its own child processes and RAM files; the stock
 * media service and the HMI are never signalled.
 *
 * What it does, in a loop for as long as it runs:
 *   1. wait for the USB Wi-Fi stick (TP-Link TL-WN725N); without it there is no CarPlay
 *   2. make sure nbt_decoder runs: it decodes and shows the picture, and is kept across sessions
 *   3. keep the wireless programs up: nbt_iapgate, nbt_btlink (the car's Bluetooth), nbt_wifi (the stick)
 *   4. run one nbt_carplay session, until the iPhone goes, the stick is unplugged, the head unit sleeps or the session
 *      fails
 * nbt_wifi is started with the head unit and stays up, between sessions and while the head unit sleeps (car off, display
 * off); then the iPhone is let go: no session, nbt_btlink stopped, the network on hold (NBT_RAM_WIFI_HOLD).
 * nbt_knob (iDrive controller) runs for the whole service life. A cable only charges the iPhone
 * (accessory_window keeps iDrive's own iPod driver off it).
 *
 * Behaviour switches are files in the runtime directory (written by boot.sh / the HMI plugin):
 *   decoder.mode  nbt_decoder is installed (boot.sh); CarPlay needs it
 *   decoder.720   full screen 1280x480 (the default); without it, or with split800, CarPlay gets 800x480
 *   split800      the picture at the left edge, iDrive's split screen on the right
 *   decoder.60fps 60 frames a second (boot.sh: unless decoder.30fps)
 *   gate.mode     only touch the phone after the HMI page was opened
 *
 * Status for the HMI: status.txt (private) and /fs/ram3/nbt-cp-state (world readable), see report().
 * Exit status: 2 = wrong arguments, not root, runtime directory missing or service already running; otherwise 0.
 */
#include "../common/nbt_paths.h"
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dirent.h>

#define RUNTIME_DIR NBT_RAM_NATIVE
#define HMI_STATE_FILE NBT_RAM_STATE
#define HMI_STEP_FILE NBT_RAM_STEP
#define HMI_REQUEST_FILE NBT_RAM_REQUEST
/* "Connect automatically" unticked in iDrive's menu (cp_entry_plugin): the package's gate-on, looked at
 * before every connection, so the setting applies without a restart */
#define GATE_FILE NBT_SET_GATE_ON
#define SYSTEM_LIBRARY_PATH "/opt/sys/lib:/lib:/usr/lib"
#define DECODER_LIBRARY_PATH "/proc/boot:/lib:/usr/lib:/opt/sys/lib"

static volatile sig_atomic_t stopping;

static void stopped(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static long long ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- child processes ------------------------------------------------------------------------------------------- */

typedef struct {
    pid_t pid; /* 0 = not running */
    int status;
    int adopted; /* not our child: nbt_decoder kept from the previous service run (keep_decoder) */
} Child;

/* 1 while the child runs; reaps it (pid = 0) once it has ended */
static int alive(Child* c)
{
    int s;
    pid_t r;
    if (!c->pid)
        return 0;
    if (c->adopted) {
        if (kill(c->pid, 0) == 0)
            return 1;
        c->pid = 0;
        c->adopted = 0;
        return 0;
    }
    r = waitpid(c->pid, &s, WNOHANG);
    if (r == c->pid) {
        c->pid = 0;
        c->status = s;
        return 0;
    }
    return r == 0;
}

/* stop a child and its whole process group: SIGTERM, up to 5 s grace, then SIGKILL */
static void end(Child* c)
{
    long long until;
    if (!alive(c))
        return;
    kill(-c->pid, SIGTERM);
    until = ms() + 5000;
    while (alive(c) && ms() < until)
        usleep(20000);
    if (alive(c)) {
        kill(-c->pid, SIGKILL);
        while (!c->adopted && waitpid(c->pid, &c->status, 0) < 0 && errno == EINTR) {
        }
        c->pid = 0;
        c->adopted = 0;
    }
}

/* ---- the programs' logs ------------------------------------------------------------------------------------------
 * Each log starts with one line saying what wrote it ("so we know what we are debugging"): the log's
 * name, the date, the package version and slot (NBT_CP_VERSION / NBT_CP_SLOT, from boot.sh) and the command line.
 * Persistent logging (Advanced > Logging, off by default; boot.sh sets NBT_CP_LOG_DIR to the package's
 * logs folder when it is on): the session programs' logs (LOG_KINDS) go there instead of RAM, written as they happen,
 * so they survive a crash or a sudden restart of the head unit (car: a graphics driver crash, and the
 * session's logs were gone with the RAM). That folder and the one of the start before (logs.prev, boot.sh) are kept
 * under LOG_LIMIT: before each session log is opened, the oldest session logs go first (never the newest of a kind,
 * which may still be written). About 4 KB a minute per CarPlay session (seen in the car), so the limit is rarely met. */
#define LOG_LIMIT (20LL * 1024 * 1024)
static const char* const LOG_KINDS[] = {"carplay-", "nbt_decoder-"};
#define LOG_KIND_COUNT ((int)(sizeof(LOG_KINDS) / sizeof(LOG_KINDS[0])))
static const char* g_log_dir;                 /* NBT_CP_LOG_DIR, or 0: every log in RAM (the runtime directory) */
static char g_log_newest[LOG_KIND_COUNT][48]; /* the newest log of each kind, kept by log_trim */

static int log_kind(const char* name)
{
    int k;
    for (k = 0; name && k < LOG_KIND_COUNT; ++k)
        if (!strncmp(name, LOG_KINDS[k], strlen(LOG_KINDS[k])) && strstr(name, ".log"))
            return k;
    return -1;
}

/* the size of the regular files in a folder, and its oldest session log that may go (name into oldest, its time) */
static long long log_scan(const char* dir, int prev, char* oldest, size_t size, time_t* when)
{
    long long total = 0;
    DIR* d = opendir(dir);
    struct dirent* e;
    char path[320];
    struct stat st;
    while (d && (e = readdir(d))) {
        int k = log_kind(e->d_name);
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (stat(path, &st) || !S_ISREG(st.st_mode))
            continue;
        total += st.st_size;
        if (k < 0 || (!prev && !strcmp(e->d_name, g_log_newest[k])))
            continue;
        if (!oldest[0] || st.st_mtime < *when) {
            snprintf(oldest, size, "%s", path);
            *when = st.st_mtime;
        }
    }
    if (d)
        closedir(d);
    return total;
}

static void log_trim(void)
{
    char prev[200];
    snprintf(prev, sizeof(prev), "%s.prev", g_log_dir);
    for (;;) {
        char oldest[320] = "";
        time_t when = 0;
        long long total = log_scan(prev, 1, oldest, sizeof(oldest), &when);
        if (!oldest[0])   /* the folder before goes first */
            total += log_scan(g_log_dir, 0, oldest, sizeof(oldest), &when);
        else {
            char unused[320] = "";
            time_t t = 0;
            total += log_scan(g_log_dir, 0, unused, sizeof(unused), &t);
        }
        if (total <= LOG_LIMIT)
            return;
        if (!oldest[0]) {
            printf("[native] logs: %lld bytes, over the limit, but only the newest session logs are left\n", total);
            return;
        }
        printf("[native] logs: %lld bytes, over the limit: %s removed\n", total, oldest);
        if (unlink(oldest))
            return;
    }
}

/* where log goes (RAM, or the persistent folder for a session log) and the line it starts with */
static const char* log_place(char* const args[], const char* log, char* path, size_t size, char* head, size_t hsize)
{
    const int k = log_kind(log);
    const char* version = getenv("NBT_CP_VERSION");
    const char* slot = getenv("NBT_CP_SLOT");
    time_t now = time(0);
    char date[32] = "";
    size_t n;
    int i;
    snprintf(path, size, "%s", log);
    if (g_log_dir && k >= 0) {
        snprintf(g_log_newest[k], sizeof(g_log_newest[k]), "%s", log);
        log_trim();
        snprintf(path, size, "%s/%s", g_log_dir, log);
    }
    strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", gmtime(&now));
    n = (size_t)snprintf(head, hsize, "=== %s %s UTC, version %s (%s)%s:", log, date, version ? version : "unknown",
                         slot ? slot : "no slot", g_log_dir && k >= 0 ? ", persistent" : "");
    for (i = 0; args[i] && n < hsize; ++i)
        n += (size_t)snprintf(head + n, hsize - n, " %s", args[i]);
    if (n < hsize)
        snprintf(head + n, hsize - n, "\n");
    else
        head[hsize - 2] = '\n';
    return path;
}

/* start args[0] in its own process group, stdin from input (or /dev/null), stdout+stderr to log (or /dev/null);
 * the log begins with log_place's line */
static Child spawn(char* const args[], const char* input, const char* log)
{
    Child c = {0, 0, 0};
    char path[200], head[400];
    if (log)
        log = log_place(args, log, path, sizeof(path), head, sizeof(head));
    c.pid = fork();
    if (!c.pid) {
        int fd;
        if (setpgid(0, 0))
            _exit(125);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        fd = open(input ? input : "/dev/null", O_RDONLY);
        if (fd < 0)
            _exit(126);
        dup2(fd, 0);
        if (fd > 2)
            close(fd);
        fd = open(log ? log : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0)
            _exit(126);
        if (log && write(fd, head, strlen(head)) < 0) {
        }
        dup2(fd, 1);
        dup2(fd, 2);
        if (fd > 2)
            close(fd);
        execv(args[0], args);
        _exit(127);
    }
    if (c.pid < 0)
        c.pid = 0;
    else
        setpgid(c.pid, c.pid);
    return c;
}

/* ---- status for the HMI page ------------------------------------------------------------------------------------ */

/* The private status.txt plus a world-readable copy /fs/ram3/nbt-cp-state ("state=..", "phone=0|1") for the HMI plugin
 * (cp_entry_plugin). Rewritten at least every 2 s while the service runs, so a stale file means "service down".
 * States: waiting_for_phone, waiting_for_hmi, connecting, running, draining,
 *         stopped. */
static int g_phone_present;   /* the iPhone is there (its session is up): phone=1, kind=carplay */
static int g_reboot; /* reboot.required: the picture comes back only after a reboot (decoder_ready) */
static long long g_last_report;
static char g_last_state[32];

static void report(const char* state, unsigned session)
{
    FILE* f = fopen("status.tmp", "w");
    if (f) {
        fprintf(f, "pid=%d\nstate=%s\nsession=%u\nphone=%d\nreboot=%d\n", (int)getpid(), state, session,
                g_phone_present, g_reboot);
        fclose(f);
        rename("status.tmp", "status.txt");
    }
    f = fopen(HMI_STATE_FILE ".tmp", "w");
    if (f) {
        fprintf(f, "state=%s\nphone=%d\nsession=%u\nreboot=%d\nkind=%s\n", state, g_phone_present, session, g_reboot,
                g_phone_present ? "carplay" : "none");
        fclose(f);
        chmod(HMI_STATE_FILE ".tmp", 0644);
        rename(HMI_STATE_FILE ".tmp", HMI_STATE_FILE);
    }
    snprintf(g_last_state, sizeof(g_last_state), "%s", state);
    g_last_report = ms();
    /* the session's stage (step below) belongs to a session: gone when there is none */
    if (strcmp(state, "connecting") && strcmp(state, "running"))
        unlink(HMI_STEP_FILE);
}

static void keep_reported(unsigned session)
{
    if (ms() - g_last_report >= 2000)
        report(g_last_state, session);
}

/* ---- small helpers ------------------------------------------------------------------------------------------------ */

/* split a line into at most max-1 space separated tokens in place (for decoder.args) */
static int split_words(char* s, char** v, int max)
{
    int n = 0;
    char* p = s;
    while (*p && n < max - 1) {
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        v[n++] = p;
        while (*p && *p != ' ')
            p++;
        if (*p)
            *p++ = 0;
    }
    v[n] = 0;
    return n;
}

/* nbt_decoder outlives the service: its car stream can be set up once per boot only. A second
 * nbt_decoder after a service restart got no picture: the window server kept the first stream's window (slog
 * "window 1024 ... already allocated", "buffer increment mismatch"), the car's decoder ran out of surfaces after 41
 * pictures (VideoDecode 0x80110053); without closing the stream first the head unit went down (car, unplug iPhone,
 * restart service, plug in). So the service leaves it running when it stops and the next one takes it over when its
 * arguments are the same: decoder.pid and decoder.argv in the runtime directory. */
static void argv_text(char* const* argv, const char* skip, char* out, size_t size)
{
    size_t n = 0;
    out[0] = 0;
    for (; *argv; ++argv) {
        int w;
        if (skip && !strcmp(*argv, skip))
            continue;
        w = snprintf(out + n, size - n, "%s%s", n ? " " : "", *argv);
        if (w < 0 || (size_t)w >= size - n)
            break;
        n += (size_t)w;
    }
}

/* pid is a running nbt_decoder: its command line from "pidin -p <pid> arg" (/proc/<pid>/exefile is not there on the car) */
static int is_decoder(pid_t pid)
{
    char cmd[48], line[256];
    int found = 0;
    FILE* p;
    if (pid <= 0 || kill(pid, 0) != 0)
        return 0;
    snprintf(cmd, sizeof(cmd), "pidin -p %d arg 2>/dev/null", (int)pid);
    p = popen(cmd, "r");
    if (!p)
        return 0;
    while (fgets(line, sizeof(line), p))
        if (atoi(line) == (int)pid && strstr(line, "nbt_decoder"))
            found = 1;
    pclose(p);
    return found;
}

/* at the start: the previous run's nbt_decoder taken over (same arguments) or ended (other arguments, no decoder mode) */
static void keep_decoder(Child* ndec, char** ndargv, int dmode)
{
    char want[400], want_cpu[400], had[400];
    int pid = 0;
    FILE* f = fopen("decoder.pid", "r");
    if (f) {
        if (fscanf(f, "%d", &pid) != 1)
            pid = 0;
        fclose(f);
    }
    had[0] = 0;
    f = fopen("decoder.argv", "r");
    if (f) {
        if (!fgets(had, sizeof(had), f))
            had[0] = 0;
        fclose(f);
        had[strcspn(had, "\n")] = 0;
    }
    if (is_decoder((pid_t)pid)) {
        ndec->pid = (pid_t)pid;
        ndec->adopted = 1;
        if (dmode) {   /* ndargv is set only in decoder mode */
            argv_text(ndargv, 0, want, sizeof(want));
            argv_text(ndargv, "--hw", want_cpu, sizeof(want_cpu));   /* it gave up on --hw (decoder.hwfail) */
            if (!strcmp(want, had) || !strcmp(want_cpu, had)) {
                printf("[native] nbt_decoder %d kept from the previous run\n", pid);
                return;
            }
        }
        printf("[native] nbt_decoder %d ended (%s): the picture may need a reboot\n", pid,
               dmode ? "other arguments" : "no decoder mode");
        end(ndec);
    }
    unlink("decoder.pid");
    unlink("decoder.argv");
}

/* decoder mode: nbt_decoder (started once, kept across sessions; again only if it ended), then up to 10 s until it
 * waits for a writer (http.ready). 1 = ready. */
static int decoder_ready(Child* ndec, char** ndargv, unsigned session)
{
    if (!alive(ndec)) {
        char ndecname[40];
        unlink("http.ready");
        if (access("decoder.hwfail", F_OK) == 0) {   /* nbt_decoder gave up on the hardware decoder */
            int k = 0, j = 0;
            for (; ndargv[k]; ++k)
                if (strcmp(ndargv[k], "--hw") != 0)
                    ndargv[j++] = ndargv[k];
            if (j != k)
                printf("[native] decoder.hwfail: nbt_decoder again without --hw\n");
            ndargv[j] = 0;
        }
        /* decoder.streamed (written by nbt_decoder with its car stream): one already had the stream in this boot, so
         * this one gets no picture until a reboot (iDrive's page asks for it: reboot=1 in the state file) */
        if (access("decoder.streamed", F_OK) == 0 && !g_reboot) {
            int fd = open("reboot.required", O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0)
                close(fd);
            g_reboot = 1;
            printf("[native] nbt_decoder started again: the picture needs a reboot\n");
        }
        snprintf(ndecname, sizeof(ndecname), "nbt_decoder-%u.log", session);
        setenv("LD_LIBRARY_PATH", DECODER_LIBRARY_PATH, 1);
        *ndec = spawn(ndargv, 0, ndecname);
        setenv("LD_LIBRARY_PATH", SYSTEM_LIBRARY_PATH, 1);
        if (ndec->pid) {
            char text[400];
            FILE* f = fopen("decoder.pid", "w");
            if (f) {
                fprintf(f, "%d\n", (int)ndec->pid);
                fclose(f);
            }
            f = fopen("decoder.argv", "w");
            if (f) {
                argv_text(ndargv, 0, text, sizeof(text));
                fprintf(f, "%s\n", text);
                fclose(f);
            }
        }
    }
    {
        long long limit = ms() + 10000;
        while (!stopping && access("http.ready", F_OK) && alive(ndec) && ms() < limit)
            usleep(100000);
    }
    return !access("http.ready", F_OK) && alive(ndec);
}

/* ---- the car's driving side (not car-tested) --------------------------------------------------------- */

/* CarPlay's dock is on the driver's side. Decided before every session; the first one found
 * wins:
 *   NBT_DRIVE_SIDE=left|right in native_service's own environment (by hand), the package file drive-side ("left" /
 *   "right", a lasting override), DRIVE_SIDE_CAR ("left" / "right", written by whatever reads it from the car), else
 *   left with a log line.
 * CAR-INPUT(drive-side-source): where the car keeps its driving side is not known yet (vehicle order, coding, a MOST
 * or DSI property), so nothing writes DRIVE_SIDE_CAR yet. The result goes to nbt_carplay as
 * NBT_DRIVE_SIDE (/info rightHandDrive); and to DRIVE_SIDE_FILE ("left" or "right", then "from=..."), where
 * nbt_decoder places its overlays clear of the dock. */
#define DRIVE_SIDE_FILE NBT_RAM_DRIVE_SIDE
#define DRIVE_SIDE_CAR NBT_RAM_DRIVE_SIDE_CAR
#define DRIVE_SIDE_PKG NBT_SET_DRIVE_SIDE
static int g_side_env = -1;   /* NBT_DRIVE_SIDE as native_service was started with it (read once: we set it after) */

/* 0 left, 1 right, -1 neither */
static int side_word(const char* t)
{
    if (!t)
        return -1;
    while (*t == ' ' || *t == '\t')
        ++t;
    if (!strncmp(t, "left", 4))
        return 0;
    if (!strncmp(t, "right", 5))
        return 1;
    return -1;
}

static int side_file(const char* path)
{
    char b[32];
    int side = -1;
    FILE* f = fopen(path, "r");
    if (f) {
        if (fgets(b, sizeof(b), f))
            side = side_word(b);
        fclose(f);
    }
    return side;
}

static void drive_side(void)
{
    static int last = -1;
    static const char* last_from = "";
    int side;
    const char* from;
    if (g_side_env >= 0) {
        side = g_side_env;
        from = "NBT_DRIVE_SIDE";
    } else if ((side = side_file(DRIVE_SIDE_PKG)) >= 0)
        from = "package file drive-side";
    else if ((side = side_file(DRIVE_SIDE_CAR)) >= 0)
        from = "the car";
    else {
        side = 0;
        from = "default (not known from the car)";
    }
    setenv("NBT_DRIVE_SIDE", side ? "right" : "left", 1);
    if (side != last || strcmp(from, last_from)) {
        FILE* f = fopen(DRIVE_SIDE_FILE ".tmp", "w");
        if (f) {
            fprintf(f, "%s\nfrom=%s\n", side ? "right" : "left", from);
            fclose(f);
            chmod(DRIVE_SIDE_FILE ".tmp", 0644);
            rename(DRIVE_SIDE_FILE ".tmp", DRIVE_SIDE_FILE);
        }
        printf("[native] driving side: %s-hand drive (%s)\n", side ? "right" : "left", from);
        last = side;
        last_from = from;
    }
}

/* ---- wireless CarPlay ----------------------------------------------------------------------------------------------- */

/* The USB Wi-Fi stick (nbt_wifi.c, WUSB_IDS). BMW's media launcher (vdev-medialaunch) resets a USB device it does not know
 * 2 to 3 s after it appears (upstream nbt-aacp, in a car): the stick is left alone till then, so the reset does not fall
 * into the loading of its firmware. */
#define STICK_VENDOR 0x0bda
#define STICK_PRODUCT 0x8179
#define STICK_SETTLE_MS 6000
/* plugged in when we first look: the head unit started with it, and the launcher is through with it by then (car 2026-12-23:
 * seen 14 s and reset 16 s after the start, our first look at some 17 s) */
#define STICK_SETTLE_BOOT_MS 3000
static long long g_stick_since;   /* when it was first seen, 0 = not plugged in */
static long long g_stick_settle = STICK_SETTLE_MS;

/* asks the QNX "usb" tool; 1: the stick is plugged in and has settled */
static int stick_ready(void)
{
    FILE* f = popen("LD_LIBRARY_PATH=/lib:/usr/lib:/opt/sys/lib usb", "r");
    char line[256];
    unsigned vendor = 0, x;
    static int looked, missed;
    int there = 0;
    if (!f)
        return g_stick_since && ms() - g_stick_since >= g_stick_settle;   /* not known: as it was */
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "Device Address : %u", &x) == 1)
            vendor = 0;
        else if (sscanf(line, "Vendor : 0x%x", &x) == 1)
            vendor = x;
        else if (sscanf(line, "Product : 0x%x", &x) == 1 && vendor == STICK_VENDOR && x == STICK_PRODUCT)
            there = 1;
    }
    pclose(f);
    missed = there ? 0 : missed + 1;
    if (!there && g_stick_since && missed < 3)
        there = 1;   /* one odd answer does not take the stick down (nbt_wifi sees it unplugged by itself) */
    if (there && !g_stick_since) {
        g_stick_settle = looked ? STICK_SETTLE_MS : STICK_SETTLE_BOOT_MS;
        printf("[native] the Wi-Fi stick is plugged in\n");
    }
    looked = 1;
    g_stick_since = !there ? 0 : g_stick_since ? g_stick_since : ms();
    return there && ms() - g_stick_since >= g_stick_settle;
}

/* The programs that run while the stick is plugged in: nbt_iapgate (keeps iDrive's iPod driver off the iPhone's Bluetooth
 * channel /dev/IAP1; first, so that driver never gets it), nbt_btlink (opens that channel), nbt_wifi (the access point,
 * which outlives the sessions). A program that ended is started again after 10 s. */
static Child g_iapgate, g_btlink, g_wifi;
enum { W_IAPGATE, W_BTLINK, W_WIFI };

static void wireless_start(int i)
{
    static const char* const prog[3][2] = {{"./nbt_iapgate", "iapgate.log"}, {"./nbt_btlink", "btlink.log"},
                                           {"./nbt_wifi", "wifi.log"}};
    static long long next[3];
    Child* c[3] = {&g_iapgate, &g_btlink, &g_wifi};
    char* args[2] = {0, 0};
    if (alive(c[i]) || ms() < next[i])
        return;
    if (c[i] == &g_wifi) {
        unlink(NBT_RAM_WIFI_SOCKET);   /* a stale one of a run that crashed */
        rename("wifi.log", "wifi.log.1");   /* what the run before said */
    }
    args[0] = (char*)prog[i][0];
    *c[i] = spawn(args, 0, prog[i][1]);
    printf("[native] wireless: %s started\n", prog[i][0] + 2);
    next[i] = ms() + 10000;
}

static void wireless_up(void)
{
    int i;
    for (i = 0; i < 3; ++i)
        wireless_start(i);
}

/* nbt_wifi lets no phone in, or does again. On hold only once the session has ended: its hang-up still goes over the air */
static void wifi_hold(int on)
{
    static int is;
    if (on == is)
        return;
    is = on;
    if (on) {
        const int fd = open(NBT_RAM_WIFI_HOLD, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0)
            close(fd);
    } else
        unlink(NBT_RAM_WIFI_HOLD);
}

/* the head unit sleeps: the iPhone's Bluetooth channel closed; the stick stays on */
static void phone_let_go(void)
{
    if (!alive(&g_btlink))
        return;
    printf("[native] wireless: the iPhone let go, the Wi-Fi stick stays on\n");
    end(&g_btlink);
    unlink(NBT_RAM_BT_WAIT);
}

static void wireless_down(const char* why)
{
    if (!alive(&g_iapgate) && !alive(&g_btlink) && !alive(&g_wifi))
        return;
    printf("[native] wireless: stopped (%s)\n", why);
    end(&g_btlink);   /* closes the phone's channel first; the gate last, it keeps BMW's iPod driver out until then */
    end(&g_wifi);
    end(&g_iapgate);
    unlink(NBT_RAM_WIFI_SOCKET);
    unlink(NBT_RAM_BT_WAIT);
}

/* ---- the head unit asleep ------------------------------------------------------------------------------------------- */

/* The HMI plugin keeps CDS driving.keyPosition in this file: {"keyPosition":{"running":1,"starting":0,"accessory":1}}.
 * accessory 0 = iDrive shuts its display down (car 2026-12-22: "ReadyForShutdown" in its log at the same moment); the
 * programs here run on for a while. ASLEEP_MS: not for a short drop. Unknown or unreadable (it is rewritten in place) =
 * as before, at first awake. */
#define ASLEEP_MS 3000

static int asleep(void)
{
    static int off, said;
    static long long since;
    char text[160];
    const char* p;
    int now_asleep;
    FILE* f = fopen(NBT_RAM_KEYPOSITION, "r");
    if (f) {
        const size_t n = fread(text, 1, sizeof(text) - 1, f);
        fclose(f);
        text[n] = 0;
        p = strstr(text, "\"accessory\":");
        if (p && (p[12] == '0' || p[12] == '1')) {
            if (p[12] == '0' && !off)
                since = ms();
            off = p[12] == '0';
        }
    }
    now_asleep = off && ms() - since >= ASLEEP_MS;
    if (now_asleep != said)
        printf("[native] the head unit %s\n", now_asleep ? "sleeps: CarPlay disconnected until it wakes" : "is awake again");
    said = now_asleep;
    return now_asleep;
}

/* ---- a CarPlay session's program ------------------------------------------------------------------------------------ */

static int gated(int gate)   /* the HMI gate: the phone only after the CarPlay page was opened */
{
    return (gate || access(GATE_FILE, F_OK) == 0) && access(HMI_REQUEST_FILE, F_OK);
}

static Child carplay_start(unsigned session, int sharp, int want60)
{
    char* args[8];
    char name[40];
    int n = 0, fd;
    snprintf(name, sizeof(name), "carplay-%u.log", session);
    args[n++] = "./nbt_carplay";
    if (!sharp) {   /* split800 / decoder.800 */
        args[n++] = "--size";
        args[n++] = "800x480";
    }
    if (!want60) {
        args[n++] = "--fps";
        args[n++] = "30";
    }
    args[n] = 0;
    unlink(NBT_RAM_MEDIA);
    /* there from the start, so that "gone" always means that an iPhone has come: nbt_carplay's own may be gone again before
     * anyone looks when the iPhone is there already */
    fd = open(NBT_RAM_BT_WAIT, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0)
        close(fd);
    drive_side();
    return spawn(args, 0, name);
}

static void carplay_end(Child* carplay)
{
    end(carplay);
    unlink(NBT_RAM_BT_OFF);   /* nbt_knob: the NBT's Bluetooth audio for this iPhone back on */
    unlink(NBT_RAM_BT_WAIT);
    unlink(NBT_RAM_PHONECALL);
}

/* ---- iDrive's start ------------------------------------------------------------------------------------------------- */

/* "MARKER HMIReady" in the system log. A program of its own looks (car 2026-12-24: the marker at 36.0 s was seen here at
 * 37.7 s, as each look reads the whole log and the "usb" tool came in between). 1 there, 0 not yet */
static pid_t g_marker;   /* it, 0 = not started, -1 = the marker is there */

static int hmi_marker(void)
{
    int status;
    if (g_marker < 0)
        return 1;
    if (!g_marker) {
        const pid_t p = fork();
        if (!p) {
            setpgid(0, 0);
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            while (system("sloginfo 2>/dev/null | grep -q 'MARKER HMIReady'") != 0)
                usleep(300000);
            _exit(0);
        }
        if (p < 0)   /* no program: looked here */
            return system("sloginfo 2>/dev/null | grep -q 'MARKER HMIReady'") == 0;
        setpgid(p, p);
        g_marker = p;
        return 0;
    }
    if (waitpid(g_marker, &status, WNOHANG) != g_marker)
        return 0;
    if (WIFEXITED(status) && !WEXITSTATUS(status)) {
        g_marker = -1;
        return 1;
    }
    g_marker = 0;   /* killed: another one */
    return 0;
}

static void hmi_marker_end(void)
{
    if (g_marker > 0) {
        kill(-g_marker, SIGKILL);
        waitpid(g_marker, 0, 0);
        g_marker = 0;
    }
}

/* ---- main ------------------------------------------------------------------------------------------------------------ */

int main(int argc, char** argv)
{
    Child knob = {0, 0, 0};    /* nbt_knob: iDrive controller -> input.fifo */
    Child ndec = {0, 0, 0};    /* decoder mode: nbt_decoder, started once and kept across sessions */
    Child carplay = {0, 0, 0}; /* nbt_carplay, one per iPhone session */
    int kept = 0; /* nbt_decoder left running for the next service run */
    (void)argv;
    int lock = -1, able;
    Child lease = {0, 0, 0};
    int gate = 0, dmode = 0, split = 0; /* mode switches */
    int dmode_sharp = 1, dmode_want60 = 1; /* decoder mode display shape and frame rate */
    unsigned session = 0;
    char ndecargs[160], *ndargv[24];

    if (argc != 1 || geteuid() != 0 || chdir(RUNTIME_DIR))
        return 2;
    setvbuf(stdout, 0, _IOLBF, 0);   /* native.log (boot.sh): each line as it happens */
    g_log_dir = getenv("NBT_CP_LOG_DIR");
    if (g_log_dir && !g_log_dir[0])
        g_log_dir = 0;
    {
        const char* version = getenv("NBT_CP_VERSION");
        const char* slot = getenv("NBT_CP_SLOT");
        time_t now = time(0);
        char date[32] = "";
        strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", gmtime(&now));
        printf("=== native.log %s UTC, version %s (%s)\n[native] session logs: %s%s\n", date,
               version ? version : "unknown", slot ? slot : "no slot", g_log_dir ? g_log_dir : "in RAM",
               g_log_dir ? " (persistent logging)" : "");
    }
    signal(SIGTERM, stopped);
    signal(SIGINT, stopped);
    signal(SIGPIPE, SIG_IGN);
    /* one instance only. The lock holds our pid: it is removed only at the end below, so a native_service that is killed
     * or crashes leaves it, and boot.sh tells such a lock from a running service by the pid */
    lock = open("service.lock", O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (lock < 0)
        return 2;
    {
        char pid[16];
        const int n = snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
        if (n > 0 && write(lock, pid, (size_t)n) < 0) {
        }
    }
    close(lock);
    /* annexb.fifo stays while a kept nbt_decoder waits on it */
    if (mkfifo("annexb.fifo", 0600) && errno != EEXIST)
        goto done;
    setenv("LD_LIBRARY_PATH", SYSTEM_LIBRARY_PATH, 1);
    g_side_env = side_word(getenv("NBT_DRIVE_SIDE"));
    drive_side();
    {
        /* The phone's sound plays as F3, iDrive's Online Entertainment (io-amp input input_multich_0), for nbt_carplay
         * and nbt_knob. nbt_knob treats that source as CarPlay's (play / NAV switch to it, leaving it pauses the phone).
         * Variables set by the caller win. */
        setenv("NBT_CP_MEDIA_OUT", "input_multich_0", 0);
        /* prompts while another source plays: input_stereo_3 over connection b8 (nbt_knob builds it); file prompts-off
         * = only on CarPlay's own source */
        if (access("prompts-off", F_OK) != 0) setenv("NBT_CP_PROMPT_OUT", "input_stereo_3", 0);
        else { unsetenv("NBT_CP_PROMPT_OUT"); setenv("NBT_PROMPT_CONN", "0", 1); }
        setenv("NBT_AUX_SOURCE", "f3", 0);
        setenv("NBT_AUX_OPENS_AA", "1", 0);
        printf("[native] audio source F3: %s\n", getenv("NBT_CP_MEDIA_OUT"));
    }

    /* ---- mode switches (files in the runtime directory) ---- */
    gate = access("gate.mode", F_OK) == 0;
    /* decoder mode: the picture is decoded and shown by nbt_decoder (src/video: the car's hardware
     * H.264 decoder or FFmpeg on the CPU, shown through the car's INvVideo in iDrive's EARLYVIDEO window); the window
     * hides itself while /fs/ram3/nbt-cp-hidden exists. decoder.args: extra arguments for nbt_decoder (one line, after
     * ours). */
    dmode = access("decoder.mode", F_OK) == 0 && access("nbt_decoder", X_OK) == 0;
    split = access("split800", F_OK) == 0;
    /* NBT_CP_BG_FOCUS=1: while the page is not on screen no video is decoded: nbt_carplay drops the
     * frames (cp_screen.c) and asks for a key frame when back. decoder.bgvideo = keep decoding. */
    if (dmode && access("decoder.bgvideo", F_OK) != 0)
        setenv("NBT_CP_BG_FOCUS", "1", 1);
    else
        unsetenv("NBT_CP_BG_FOCUS");
    if (dmode) {
        int n = 0;
        /* decoder.720 (full screen, default: boot.sh writes it unless $P/decoder.800): a 1280x720 canvas with the
         * interface in the top 480 rows, shown 1:1 */
        dmode_sharp = !split && access("decoder.720", F_OK) == 0;
        dmode_want60 = access("decoder.60fps", F_OK) == 0;
        ndargv[n++] = "./nbt_decoder";
        ndargv[n++] = "--input";
        ndargv[n++] = "annexb.fifo";
        ndargv[n++] = "--ready";
        ndargv[n++] = "http.ready";
        if (split) {
            ndargv[n++] = "--size";
            ndargv[n++] = "800x480";
        }
        if (dmode_sharp) {
            ndargv[n++] = "--rows";
            ndargv[n++] = "480";
        }
        /* decoder.hw: the car's own hardware H.264 decoder; decoder.hwfail (written by nbt_decoder when it gave up on
         * it) turns it off until the next boot */
        if (access("decoder.hw", F_OK) == 0) {
            if (access("decoder.hwfail", F_OK) == 0)
                printf("[native] decoder.hw: off until the next boot (decoder.hwfail)\n");
            else
                ndargv[n++] = "--hw";
        }
        if (dmode_want60) {
            ndargv[n++] = "--fps";
            ndargv[n++] = "60";
        }
        ndargv[n] = 0;
        {
            FILE* f = fopen("decoder.args", "r");
            if (f) {
                if (fgets(ndecargs, sizeof(ndecargs), f)) {
                    size_t k = strlen(ndecargs);
                    while (k && (ndecargs[k - 1] == '\n' || ndecargs[k - 1] == '\r'))
                        ndecargs[--k] = 0;
                    split_words(ndecargs, ndargv + n, 24 - n);
                }
                fclose(f);
            }
        }
    } else
        printf("[native] no nbt_decoder: no CarPlay\n");

    keep_decoder(&ndec, ndargv, dmode);
    g_reboot = access("reboot.required", F_OK) == 0;   /* RAM: until the next boot */

    able = dmode && access("nbt_carplay", X_OK) == 0 && access("nbt_wifi", X_OK) == 0 &&
           access("nbt_iapgate", X_OK) == 0 && access("nbt_btlink", X_OK) == 0;
    printf("[native] %s\n", able ? "CarPlay: wireless, with the TP-Link TL-WN725N plugged in"
                                 : "no CarPlay: carplay.off is set or a program is missing");

    /* ---- processes that run for the whole service life ---- */
    if (access("accessory_window", X_OK) == 0) {   /* an iPhone that only charges on the USB port: iDrive's iPod driver
         * must not take it, and with it the car's authentication chip, which the wireless session needs */
        char* args[] = {"./accessory_window", "--owned-window", 0};
        lease = spawn(args, 0, "window.log");
        usleep(500000);
        if (!alive(&lease))
            printf("[native] accessory_window ended: a charging iPhone may start iDrive's iPod mode\n");
    }
    /* Optional iDrive controller (nbt_knob present): observe-only MOST client, writes key lines into input.fifo, which the
     * CarPlay session reads. Runs for the whole service life, independent of sessions.
     * nbt_knob needs /opt/sys/lib (libsys_dsi_colibry.so.3 and its dependencies; car test: "Library cannot be found"
     * with the Cinemo library path), so it gets its own library path for the fork. */
    unlink(NBT_RAM_BT_OFF);   /* no CarPlay session yet (see nbt_knob's Bluetooth audio) */
    unlink(NBT_RAM_PHONECALL);   /* no call on the iPhone yet (cp_iap2.c, nbt_knob) */
    unlink(NBT_RAM_WIFI_HOLD);   /* wifi_hold() makes it */
    unlink(NBT_RAM_BT_UP);   /* nbt_knob makes it */
    if (!access("nbt_knob", X_OK) && (!mkfifo("input.fifo", 0600) || errno == EEXIST)) {
        char* args[] = {"./nbt_knob", 0};
        setenv("LD_LIBRARY_PATH", SYSTEM_LIBRARY_PATH, 1);
        knob = spawn(args, 0, "knob.log");
    }

    /* decoder mode at boot (seen in the car): with the phone already plugged in, nbt_decoder started ~19 s after boot
     * (our plugin starts the service as soon as iDrive loads it) showed its first pictures from 23 s on, and from
     * ~26 s every upload waited 3 s (VideoFrame 0x800f0053) for good. At 26 s iDrive logs "MARKER HMIReady" and its
     * navigation guidance viewer attaches its views; started after that (phone plugged in later) it works. So right
     * after boot nbt_decoder is not started until "MARKER HMIReady" is in the system log, plus decoder.delay seconds
     * (default 3: the marker is seen some 1.5 s sooner than when it was 2, and no picture comes that early). Later starts
     * (mode change, service restart) do not wait: after 90 s of uptime the check is skipped, and the wait ends at 60 s of
     * uptime at the latest. */
    if (dmode && ms() < 90000) {
        long grace = 3;
        long long next_stick = 0, until = 0;   /* until: the marker's time and the delay, 0 = no marker yet */
        int stick = 0, up = 0;
        FILE* f = fopen("decoder.delay", "r");
        if (f) {
            long v;
            if (fscanf(f, "%ld", &v) == 1 && v >= 0 && v <= 60)
                grace = v;
            fclose(f);
        }
        for (;;) {
            const int marker = hmi_marker() || ms() >= 60000;
            if (marker && !until) {
                until = ms() + grace * 1000;
                printf("[native] iDrive is ready at %lld ms\n", ms());
            }
            if (stopping || (until && ms() >= until))
                break;
            /* the Wi-Fi stick does not wait for iDrive, nor for the ignition: it shows no picture. The gate with it, so
             * that iDrive's iPod driver never gets the iPhone's channel */
            wifi_hold(asleep());
            if (able && ms() >= next_stick) {
                stick = stick_ready();
                next_stick = ms() + (stick ? 2000 : 500);
                if (stick) {
                    wireless_start(W_IAPGATE);
                    wireless_start(W_WIFI);
                }
            }
            /* nbt_carplay and the Bluetooth side as soon as the car's Bluetooth is there (nbt_knob hears its unit; with
             * the marker at the latest): the car connects the iPhone from this moment on, and only nbt_decoder has to
             * wait. The iPhone needs longer than that to its first picture; should it be faster, cp_screen.c drops frames
             * till the decoder reads and then asks for a key frame */
            if (!up && able && stick && !asleep() && !gated(gate) && (marker || access(NBT_RAM_BT_UP, F_OK) == 0)) {
                up = 1;
                printf("[native] the car's Bluetooth is there at %lld ms\n", ms());
                wireless_up();
                carplay = carplay_start(++session, dmode_sharp, dmode_want60);
            }
            if (!up && ms() - g_last_report >= 500)
                report("waiting_for_hmi", session);
            usleep(100000);
        }
        hmi_marker_end();
    }

    /* ---- one CarPlay session per loop pass ---- */
    while (!stopping) {
        long long next_look;
        int up = 0, was_up = 0;
        g_phone_present = 0;
        if (!able) {
            report("waiting_for_phone", session);
            sleep(1);
            continue;
        }
        if (asleep()) {
            carplay_end(&carplay);
            wifi_hold(1);
            phone_let_go();
            if (!alive(&g_wifi) && stick_ready())
                wireless_start(W_WIFI);
            report("waiting_for_phone", session);
            sleep(1);
            continue;
        }
        wifi_hold(0);
        if (!stick_ready()) {
            if (!g_stick_since) {
                carplay_end(&carplay);
                wireless_down("no Wi-Fi stick");
            }
            report("waiting_for_phone", session);
            sleep(1);
            continue;
        }
        wireless_up();
        /* Optional HMI gate (file gate.mode in the runtime directory): the phone is only taken after the CarPlay
         * page in the HMI was opened, which creates /fs/ram3/nbt-cp-request (see src/hmi/cp_entry_plugin.cpp). */
        if (gated(gate)) {
            carplay_end(&carplay);
            report("waiting_for_hmi", session);
            sleep(1);
            continue;
        }
        if (!alive(&carplay))   /* else started above, before the decoder */
            ++session;
        if (!decoder_ready(&ndec, ndargv, session)) {
            report("connecting", session);
            sleep(2);
            continue;
        }
        if (!alive(&carplay))
            carplay = carplay_start(session, dmode_sharp, dmode_want60);
        /* "running" (the other programs then treat CarPlay as active) only once an iPhone has come: nbt_carplay has its
         * BT_WAIT file there while it waits for one */
        report("connecting", session);
        next_look = ms() + 2000;
        while (!stopping && alive(&carplay) && alive(&ndec) && !asleep()) {
            if ((access(NBT_RAM_BT_WAIT, F_OK) != 0) != up) {
                up = !up;
                was_up |= up;
                g_phone_present = up;
                report(up ? "running" : "connecting", session);
            }
            keep_reported(session);
            if (ms() >= next_look) {
                if (!stick_ready())
                    break;   /* unplugged */
                next_look = ms() + 2000;
            }
            wireless_up();
            usleep(200000);
        }
        report("draining", session);
        carplay_end(&carplay);
        /* manual connection: the press on "Use ..." was for that session; the next one waits for another */
        if (was_up && access(GATE_FILE, F_OK) == 0 && unlink(HMI_REQUEST_FILE) == 0)
            printf("[native] session over: the HMI request is used up\n");
        if (!stopping) {   /* after a session at once ready for the next; a start that failed: not again and again */
            if (was_up)
                usleep(500000);
            else
                sleep(3);
        }
    }

done:
    end(&carplay);
    wireless_down("the service stops");
    /* nbt_decoder stays for the next service run (keep_decoder) */
    if (dmode && alive(&ndec))
        kept = 1;
    else
        end(&ndec);
    end(&knob);
    end(&lease);
    unlink("input.fifo");
    unlink(NBT_RAM_WIFI_HOLD);
    if (!kept && access("decoder.pid", F_OK) != 0) {   /* decoder.pid: not taken over yet (an early end) */
        unlink("annexb.fifo");
        unlink("http.ready");
    }
    unlink("service.lock");
    report("stopped", session);
    unlink(HMI_STATE_FILE);
    return 0;
}

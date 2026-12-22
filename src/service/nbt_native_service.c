/* native_service: the supervisor of CarPlay on the NBT (installed as NbtAppleCarplayRT/native_service).
 *
 * Started by boot.sh in /fs/ram3/nbt-cp-native (RAM). It owns only its own child processes and RAM files; the stock
 * media service and the HMI are never signalled.
 *
 * What it does, in a loop for as long as it runs:
 *   1. find exactly one iPhone on USB (find_phone)
 *   2. make sure nbt_decoder runs: it decodes and shows the picture, and is kept across sessions
 *   3. run one nbt_carplay session, until the iPhone is unplugged or the session fails
 * nbt_knob (iDrive controller) and accessory_window (keeps the stock USB stack away from the phone) run for the whole
 * service life.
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
 * States: waiting_for_phone, several_devices, waiting_for_hmi, connecting, starting_decoder, running, draining,
 *         stopped. */
static int g_phone_present;
static int g_phone_one;  /* exactly one: the HMI page names CarPlay */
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
                g_phone_one ? "carplay" : "none");
        fclose(f);
        chmod(HMI_STATE_FILE ".tmp", 0644);
        rename(HMI_STATE_FILE ".tmp", HMI_STATE_FILE);
    }
    snprintf(g_last_state, sizeof(g_last_state), "%s", state);
    g_last_report = ms();
    /* the session's stage (step below) belongs to a session: gone when there is none */
    if (strcmp(state, "connecting") && strcmp(state, "starting_decoder") && strcmp(state, "running"))
        unlink(HMI_STEP_FILE);
}

/* The session's stage for the HMI page: one line in /fs/ram3/nbt-cp-step, replaced at each stage; the
 * session program (nbt_carplay) goes on writing it, "ready" once the first picture arrived (the page then
 * shows "Device connected"). Removed when native_service's state leaves the session (report). */
static void step(const char* what)
{
    FILE* f = fopen(HMI_STEP_FILE ".tmp", "w");
    printf("[native] step: %s\n", what);
    if (!f)
        return;
    fprintf(f, "%s\n", what);
    fclose(f);
    chmod(HMI_STEP_FILE ".tmp", 0644);
    rename(HMI_STEP_FILE ".tmp", HMI_STEP_FILE);
}

static void keep_reported(unsigned session)
{
    if (ms() - g_last_report >= 2000)
        report(g_last_state, session);
}

/* ---- phone detection --------------------------------------------------------------------------------------------- */

/* Phone detection: an Apple device. Everything else on USB is left alone. Exactly one is required. */
#define USB_VENDOR_APPLE 0x05ac
#define PHONE_NONE 0
#define PHONE_CARPLAY 1   /* an iPhone, CarPlay mode on: nbt_carplay takes it */

/* CarPlay mode: with nbt_carplay in the runtime directory, decoder mode and no
 * carplay.off; otherwise every device is left alone */
static int g_carplay;

typedef struct {
    int bus, addr;
    unsigned v, p; /* USB vendor and product id */
} UsbDev;

static UsbDev g_ignored[8];
static int g_ignored_n;

static int ignored(const UsbDev* u)
{
    int i;
    for (i = 0; i < g_ignored_n; ++i)
        if (g_ignored[i].bus == u->bus && g_ignored[i].addr == u->addr && g_ignored[i].v == u->v &&
            g_ignored[i].p == u->p)
            return 1;
    return 0;
}

static void ignore_dev(int bus, int addr, unsigned v, unsigned p)
{
    if (g_ignored_n < 8) {
        UsbDev u = {bus, addr, v, p};
        g_ignored[g_ignored_n++] = u;
    }
}

static unsigned found_v, found_p; /* vendor/product of the last candidate */

/* Wireless CarPlay: the USB Wi-Fi stick (TP-Link TL-WN725N, nbt_wifi's WUSB_IDS) */
#define STICK_VENDOR 0x0bda
#define STICK_PRODUCT 0x8179
/* BMW's media launcher (vdev-medialaunch) resets a USB device it does not know 2 to 3 s after it appears (upstream
 * nbt-aacp, in a car): the stick is left alone till then, so the reset does not fall into the loading of its firmware */
#define STICK_SETTLE_MS 6000
static int g_stick_present;     /* find_phone saw the stick */
static long long g_stick_since; /* when it was first seen, 0 = not there */

/* Parses the output of the QNX "usb" tool. Returns PHONE_CARPLAY / PHONE_BRIDGE with *bus / *device set when exactly
 * one candidate is present, else PHONE_NONE. Also updates g_phone_present (any candidate seen). */
static int find_phone(int* bus, int* device)
{
    FILE* f = popen("LD_LIBRARY_PATH=/lib:/usr/lib:/opt/sys/lib usb", "r");
    char line[256];
    int b = -1, result = 0, matches = 0, n = 0, i, j;
    UsbDev dev[16];
    unsigned cls[16];
    int have_cls[16];
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        int d;
        unsigned x;
        if (sscanf(line, "USB %d", &b) == 1)
            continue;
        if (sscanf(line, "Device Address : %d", &d) == 1) {
            if (n < 16 && b >= 0 && d > 0) {
                dev[n].bus = b;
                dev[n].addr = d;
                dev[n].v = dev[n].p = 0;
                cls[n] = 0;
                have_cls[n] = 0;
                ++n;
            }
            continue;
        }
        if (!n)
            continue;
        if (sscanf(line, "Vendor : 0x%x", &x) == 1)
            dev[n - 1].v = x;
        else if (sscanf(line, "Product : 0x%x", &x) == 1)
            dev[n - 1].p = x;
        else if (!have_cls[n - 1] && sscanf(line, "Class : 0x%x", &x) == 1) {
            cls[n - 1] = x; /* the first Class line is the device class */
            have_cls[n - 1] = 1;
        }
    }
    pclose(f);

    /* forget ignored devices that are gone */
    for (i = 0; i < g_ignored_n;) {
        int seen = 0;
        for (j = 0; j < n; ++j)
            if (dev[j].bus == g_ignored[i].bus && dev[j].addr == g_ignored[i].addr && dev[j].v == g_ignored[i].v &&
                dev[j].p == g_ignored[i].p)
                seen = 1;
        if (seen)
            ++i;
        else
            g_ignored[i] = g_ignored[--g_ignored_n];
    }

    g_stick_present = 0;
    for (i = 0; i < n; ++i)
        if (dev[i].v == STICK_VENDOR && dev[i].p == STICK_PRODUCT)
            g_stick_present = 1;
    g_stick_since = !g_stick_present ? 0 : g_stick_since ? g_stick_since : ms();
    g_phone_present = 0;
    for (i = 0; i < n; ++i) {
        UsbDev* u = &dev[i];
        int type = PHONE_NONE;
        unsigned c = cls[i];
        if (!g_carplay || !u->v || !u->p)
            continue;
        if (u->v == USB_VENDOR_APPLE) {
            /* not an iPhone's audio, communication, HID, mass storage, hub or video device */
            if (c == 0x01 || c == 0x02 || c == 0x03 || c == 0x08 || c == 0x09 || c == 0x0e)
                continue;
            if (!ignored(u))
                type = PHONE_CARPLAY;
        }
        if (!type)
            continue;
        g_phone_present = 1;
        ++matches;
        *bus = u->bus;
        *device = u->addr;
        result = type;
        found_v = u->v;
        found_p = u->p;
    }
    g_phone_one = matches == 1;
    return matches == 1 ? result : 0;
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

/* The programs that run as long as the stick is what is plugged in: nbt_iapgate (keeps iDrive's iPod driver off the
 * iPhone's Bluetooth channel /dev/IAP1; first, so that driver never gets it), nbt_btlink (opens that channel), nbt_wifi
 * (the access point, which outlives the sessions). A program that ended is started again after 10 s. */
static Child g_iapgate, g_btlink, g_wifi;

static void wireless_up(void)
{
    static const char* const prog[3][2] = {{"./nbt_iapgate", "iapgate.log"}, {"./nbt_btlink", "btlink.log"},
                                           {"./nbt_wifi", "wifi.log"}};
    static long long next[3];
    Child* c[3] = {&g_iapgate, &g_btlink, &g_wifi};
    int i;
    for (i = 0; i < 3; ++i) {
        char* args[2] = {0, 0};
        if (alive(c[i]) || ms() < next[i])
            continue;
        if (c[i] == &g_wifi)
            unlink(NBT_RAM_WIFI_SOCKET);   /* a stale one of a run that crashed */
        args[0] = (char*)prog[i][0];
        *c[i] = spawn(args, 0, prog[i][1]);
        printf("[native] wireless: %s started\n", prog[i][0] + 2);
        next[i] = ms() + 10000;
    }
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

/* ---- main ------------------------------------------------------------------------------------------------------------ */

int main(int argc, char** argv)
{
    Child lease = {0, 0, 0};   /* accessory_window: keeps the stock USB stack from claiming the phone */
    Child knob = {0, 0, 0};    /* nbt_knob: iDrive controller -> input.fifo */
    Child ndec = {0, 0, 0};    /* decoder mode: nbt_decoder, started once and kept across sessions */
    Child carplay = {0, 0, 0}; /* CarPlay mode: nbt_carplay, one per iPhone session */
    int carplay_failures = 0;
    int wireless = 0;
    int kept = 0; /* nbt_decoder left running for the next service run */
    (void)argv;
    int lock = -1, bus, device, type;
    long long absent_since = 0;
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

    g_carplay = dmode && access("nbt_carplay", X_OK) == 0 && access("carplay.off", F_OK) != 0;
    if (g_carplay)
        printf("[native] CarPlay mode: an iPhone starts nbt_carplay\n");
    wireless = g_carplay && access("nbt_carplay_wl", X_OK) == 0 && access("nbt_wifi", X_OK) == 0 &&
               access("nbt_iapgate", X_OK) == 0 && access("nbt_btlink", X_OK) == 0;
    if (wireless)
        printf("[native] wireless CarPlay: with the Wi-Fi stick plugged in\n");

    /* ---- processes that run for the whole service life ---- */
    {
        char* args[] = {"./accessory_window", "--owned-window", 0};
        lease = spawn(args, 0, "window.log");
    }
    usleep(500000);
    if (!alive(&lease))
        goto done;
    /* Optional iDrive controller (nbt_knob present): observe-only MOST client, writes key lines into input.fifo, which the
     * CarPlay session reads. Runs for the whole service life, independent of sessions.
     * nbt_knob needs /opt/sys/lib (libsys_dsi_colibry.so.3 and its dependencies; car test: "Library cannot be found"
     * with the Cinemo library path), so it gets its own library path for the fork. */
    unlink(NBT_RAM_BT_OFF);   /* no CarPlay session yet (see nbt_knob's Bluetooth audio) */
    unlink(NBT_RAM_PHONECALL);   /* no call on the iPhone yet (cp_iap2.c, nbt_knob) */
    if (!access("nbt_knob", X_OK) && (!mkfifo("input.fifo", 0600) || errno == EEXIST)) {
        char* args[] = {"./nbt_knob", 0};
        setenv("LD_LIBRARY_PATH", SYSTEM_LIBRARY_PATH, 1);
        knob = spawn(args, 0, "knob.log");
    }

    /* decoder mode at boot (seen in the car): with the phone already plugged in, nbt_decoder started ~19 s after boot
     * (our plugin starts the service as soon as iDrive loads it) showed its first pictures from 23 s on, and from
     * ~26 s every upload waited 3 s (VideoFrame 0x800f0053) for good. At 26 s iDrive logs "MARKER HMIReady" and its
     * navigation guidance viewer attaches its views; started after that (phone plugged in later) it works. So right
     * after boot the phone is not touched until "MARKER HMIReady" is in the system log, plus decoder.delay seconds
     * (default 2). Later starts (mode change, service restart) do not wait: after 90 s of uptime the check is
     * skipped, and the wait ends at 60 s of uptime at the latest. */
    if (dmode && ms() < 90000) {
        long grace = 2;
        FILE* f = fopen("decoder.delay", "r");
        if (f) {
            long v;
            if (fscanf(f, "%ld", &v) == 1 && v >= 0 && v <= 60)
                grace = v;
            fclose(f);
        }
        while (!stopping && ms() < 60000 && system("sloginfo 2>/dev/null | grep -q 'MARKER HMIReady'") != 0) {
            report("waiting_for_hmi", session);
            usleep(500000);
        }
        {
            long long until = ms() + grace * 1000;
            while (!stopping && ms() < until)
                usleep(100000);
        }
    }

    /* ---- one CarPlay session per loop pass ---- */
    while (!stopping && alive(&lease)) {
        /* Optional HMI gate (file gate.mode in the runtime directory): the phone is only touched after the CarPlay
         * page in the HMI was opened, which creates /fs/ram3/nbt-cp-request (see src/hmi/cp_entry_plugin.cpp). */
        if ((gate || access(GATE_FILE, F_OK) == 0) && access(HMI_REQUEST_FILE, F_OK)) {
            find_phone(&bus, &device);
            report("waiting_for_hmi", session);
            sleep(1);
            continue;
        }
        type = find_phone(&bus, &device);
        /* wireless CarPlay: the stick plugged in and no iPhone on a cable (a cable always goes first) */
        if (wireless && !type && !g_phone_present && g_stick_present) {
            char* args[8];
            int na = 0, waited = 0, up = 0;
            char cpname[40];
            long long next_look = 0;
            absent_since = 0;
            if (ms() - g_stick_since < STICK_SETTLE_MS) {
                report("waiting_for_phone", session);
                sleep(1);
                continue;
            }
            wireless_up();
            ++session;
            if (!decoder_ready(&ndec, ndargv, session)) {
                sleep(2);
                continue;
            }
            snprintf(cpname, sizeof(cpname), "carplay-%u.log", session);
            args[na++] = "./nbt_carplay_wl";
            args[na++] = "--wireless-local";
            if (!dmode_sharp) {
                args[na++] = "--size";
                args[na++] = "800x480";
            }
            if (!dmode_want60) {
                args[na++] = "--fps";
                args[na++] = "30";
            }
            args[na] = 0;
            unlink(NBT_RAM_MEDIA);
            unlink(NBT_RAM_BT_WAIT);
            drive_side();
            carplay = spawn(args, 0, cpname);
            /* "running" (the other programs then treat CarPlay as active) only once a phone has come: nbt_carplay_wl
             * has its BT_WAIT file there while it waits for one */
            report("connecting", session);
            while (!stopping && alive(&carplay) && alive(&ndec)) {
                usleep(200000);
                keep_reported(session);
                if (ms() < next_look)
                    continue;
                next_look = ms() + 2000;
                type = find_phone(&bus, &device);
                if (type || g_phone_present || !g_stick_present)
                    break;
                /* find_phone sees no iPhone on USB and cleared these: the wireless one is still there. Without them the
                 * state says kind=none, and the voice and RADIO buttons are iDrive's (car 2026-12-22) */
                g_phone_present = g_phone_one = up;
                wireless_up();   /* one that ended: again */
                {
                    const int waits = access(NBT_RAM_BT_WAIT, F_OK) == 0;
                    const int now_up = waited && !waits;
                    waited |= waits;
                    if (now_up != up) {
                        up = now_up;
                        g_phone_present = g_phone_one = up;
                        report(up ? "running" : "connecting", session);
                    }
                }
            }
            report("draining", session);
            end(&carplay);
            unlink(NBT_RAM_BT_OFF);
            unlink(NBT_RAM_BT_WAIT);
            unlink(NBT_RAM_PHONECALL);
            if (!stopping)
                sleep(3);
            continue;
        }
        if (type || g_phone_present || !g_stick_present)
            wireless_down(type || g_phone_present ? "a phone on a cable" : "no Wi-Fi stick");
        if (!type) {
            /* gone for more than 10 s: really unplugged (not a re-connect of CarPlay's own) */
            if (!absent_since)
                absent_since = ms();
            if (ms() - absent_since > 10000) {
                /* manual connection: the press on "Use ..." was for that phone; the next one waits for another */
                if (access(GATE_FILE, F_OK) == 0 && unlink(HMI_REQUEST_FILE) == 0)
                    printf("[native] phone gone: the HMI request is used up\n");
            }
            report(g_phone_present ? "several_devices" : "waiting_for_phone", session);
            sleep(1);
            continue;
        }
        absent_since = 0;
        /* nbt_carplay does everything itself (USB configuration, pairing, iAP2, AirPlay) and writes the picture into
         * annexb.fifo for nbt_decoder; it ends when the iPhone is unplugged or the session fails. Three short runs in a
         * row: the iPhone is left alone until it is unplugged. */
        char* args[8];
        int na = 0;
        char cpname[40];
        long long began;
        ++session;
        report("starting_decoder", session);
        step("iPhone found: starting the picture decoder");
        if (!decoder_ready(&ndec, ndargv, session)) {
            report("connecting", session);
            sleep(2);
            continue;
        }
        snprintf(cpname, sizeof(cpname), "carplay-%u.log", session);
        args[na++] = "./nbt_carplay";
        if (!dmode_sharp) {   /* split800 / decoder.800 */
            args[na++] = "--size";
            args[na++] = "800x480";
        }
        if (!dmode_want60) {
            args[na++] = "--fps";
            args[na++] = "30";
        }
        args[na] = 0;
        unlink(NBT_RAM_MEDIA);
        drive_side();
        step("CarPlay: starting");   /* nbt_carplay goes on */
        carplay = spawn(args, 0, cpname);
        report("running", session);
        began = ms();
        while (!stopping && alive(&carplay) && alive(&ndec)) {
            usleep(200000);
            keep_reported(session);
        }
        report("draining", session);
        end(&carplay);
        unlink(NBT_RAM_BT_OFF);   /* nbt_knob: the NBT's Bluetooth audio for this iPhone back on */
        unlink(NBT_RAM_PHONECALL);
        if (ms() - began >= 60000)
            carplay_failures = 0;
        else if (++carplay_failures >= 3) {
            printf("[native] nbt_carplay ended early 3 times: the iPhone is left alone until it is unplugged\n");
            if (find_phone(&bus, &device) == PHONE_CARPLAY)   /* its address after the CarPlay re-connect */
                ignore_dev(bus, device, found_v, found_p);
            carplay_failures = 0;
        }
        if (!stopping)
            sleep(2);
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
    if (!kept && access("decoder.pid", F_OK) != 0) {   /* decoder.pid: not taken over yet (an early end) */
        unlink("annexb.fifo");
        unlink("http.ready");
    }
    unlink("service.lock");
    report("stopped", session);
    unlink(HMI_STATE_FILE);
    return 0;
}

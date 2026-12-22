/* native_service: the supervisor of CarPlay on the NBT (installed as NbtAppleCarplayRT/native_service).
 *
 * Started by boot.sh in /fs/ram3/nbt-cp-native (RAM). It owns only its own child processes and RAM files; the stock
 * media service and the HMI are never signalled.
 *
 * What it does, in a loop for as long as it runs:
 *   1. wait until the car is on or its key is inside (car_guard.h)
 *   2. make sure nbt_decoder runs: it decodes and shows the picture, and is kept across sessions
 *   3. keep the wireless programs up: nbt_iapgate, nbt_btlink (the car's Bluetooth), nbt_wifi (the car's Wi-Fi module)
 *   4. run one nbt_carplay session, until the iPhone goes, the car is switched off or the session fails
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
#include "car_guard.h"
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

/* nbt_iapgate (keeps iDrive's iPod driver off the iPhone's Bluetooth channel /dev/IAP1; first, so that driver never gets
 * it) and nbt_btlink (opens that channel) run for the whole service life; nbt_wifi (the access point, which outlives the
 * sessions) while CarPlay is allowed. A program that ended is started again after 10 s. */
static Child g_iapgate, g_btlink, g_wifi;

static void wireless_up(int wifi)
{
    static const char* const prog[3][2] = {{"./nbt_iapgate", "iapgate.log"}, {"./nbt_btlink", "btlink.log"},
                                           {"./nbt_wifi", "wifi.log"}};
    static long long next[3];
    Child* c[3] = {&g_iapgate, &g_btlink, &g_wifi};
    int i;
    for (i = 0; i < (wifi ? 3 : 2); ++i) {
        char* args[2] = {0, 0};
        if (alive(c[i]) || ms() < next[i])
            continue;
        if (c[i] == &g_wifi) {
            unlink(NBT_RAM_WIFI_SOCKET);   /* a stale one of a run that crashed */
            rename("wifi.log", "wifi.log.1");   /* what the run before said: the access point goes off and on with the car */
        }
        args[0] = (char*)prog[i][0];
        *c[i] = spawn(args, 0, prog[i][1]);
        printf("[native] wireless: %s started\n", prog[i][0] + 2);
        next[i] = ms() + 10000;
    }
}

static void wifi_down(const char* why)
{
    if (!alive(&g_wifi))
        return;
    printf("[native] wireless: the access point off (%s)\n", why);
    end(&g_wifi);
    unlink(NBT_RAM_WIFI_SOCKET);
}

/* ---- CarPlay only with the key in the car or the car on (car_guard.h) ------------------------------------------------ */

#define KEY_INSIDE_FILE "key.inside"   /* the key search values that mean "inside"; in the runtime directory */

static struct car_guard g_guard;

static const char* text_of(const char* path, char* b, size_t size)
{
    size_t n = 0;
    FILE* f = fopen(path, "r");
    if (f) {
        n = fread(b, 1, size - 1, f);
        fclose(f);
    }
    b[n] = 0;
    return b;
}

/* 1 = CarPlay may run. Looks at the car once a second */
static int allowed(void)
{
    static int may = 1, said = -1;
    static long long looked;
    char ignition[160], key[80], patterns[512];
    int now_may, state;
    if (looked && ms() - looked < 1000)
        return may;
    looked = ms();
    text_of(NBT_RAM_KEYPOSITION, ignition, sizeof(ignition));
    text_of(NBT_RAM_KEY_SEARCH, key, sizeof(key));
    text_of(KEY_INSIDE_FILE, patterns, sizeof(patterns));
    now_may = guard_allows(&g_guard, ms(), ignition, key, patterns);
    state = now_may | guard_car_on(ignition) << 1 | guard_key_inside(key, patterns) << 2 |
            (guard_number(ignition, "running") >= 0) << 3 | (key[0] != 0) << 4 | (patterns[0] != 0) << 5;
    if (state != said) {
        key[strcspn(key, "\n")] = 0;
        printf("[native] CarPlay %s: the car is %s%s, the key %s (%s)\n", now_may ? "allowed" : "not allowed",
               state & 2 ? "on" : "off", state & 8 ? "" : " (not known, taken as on)",
               state & 4 ? "is inside" : !(state & 16) ? "is not reported" : !(state & 32) ? "has no " KEY_INSIDE_FILE
                                                                                          : "is not inside",
               key[0] ? key : "-");
        said = state;
    }
    may = now_may;
    return may;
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
    printf("[native] %s\n", able ? "CarPlay: wireless, over the car's own Wi-Fi and Bluetooth"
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
    while (!stopping) {
        char* args[8];
        int na = 0, waited = 0, up = 0, was_up = 0;
        char cpname[40];
        g_phone_present = 0;
        if (!able) {
            report("waiting_for_phone", session);
            sleep(1);
            continue;
        }
        wireless_up(allowed());
        if (!allowed()) {
            wifi_down("neither the key inside nor the car on");
            report("waiting_for_phone", session);
            sleep(1);
            continue;
        }
        /* Optional HMI gate (file gate.mode in the runtime directory): the phone is only taken after the CarPlay
         * page in the HMI was opened, which creates /fs/ram3/nbt-cp-request (see src/hmi/cp_entry_plugin.cpp). */
        if ((gate || access(GATE_FILE, F_OK) == 0) && access(HMI_REQUEST_FILE, F_OK)) {
            report("waiting_for_hmi", session);
            sleep(1);
            continue;
        }
        ++session;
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
        unlink(NBT_RAM_BT_WAIT);
        drive_side();
        carplay = spawn(args, 0, cpname);
        /* "running" (the other programs then treat CarPlay as active) only once an iPhone has come: nbt_carplay has its
         * BT_WAIT file there while it waits for one */
        report("connecting", session);
        while (!stopping && alive(&carplay) && alive(&ndec)) {
            const int waits = access(NBT_RAM_BT_WAIT, F_OK) == 0;
            waited |= waits;
            if ((waited && !waits) != up) {
                up = !up;
                was_up |= up;
                g_phone_present = up;
                report(up ? "running" : "connecting", session);
            }
            keep_reported(session);
            if (!allowed())
                break;
            wireless_up(1);
            usleep(200000);
        }
        report("draining", session);
        end(&carplay);
        unlink(NBT_RAM_BT_OFF);   /* nbt_knob: the NBT's Bluetooth audio for this iPhone back on */
        unlink(NBT_RAM_BT_WAIT);
        unlink(NBT_RAM_PHONECALL);
        /* manual connection: the press on "Use ..." was for that session; the next one waits for another */
        if (was_up && access(GATE_FILE, F_OK) == 0 && unlink(HMI_REQUEST_FILE) == 0)
            printf("[native] session over: the HMI request is used up\n");
        if (!stopping && allowed())
            sleep(3);
    }

done:
    end(&carplay);
    end(&g_btlink);   /* closes the phone's channel first; the gate last, it keeps BMW's iPod driver out until then */
    wifi_down("the service stops");
    end(&g_iapgate);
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

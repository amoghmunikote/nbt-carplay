/* nbt_iapgate: keeps BMW's iPod driver away from the iPhone's Bluetooth iAP channel /dev/IAP1 while nbt_carplay
 * runs wireless CarPlay over it (local wireless mode, docs/WIRELESS-LOCAL-WIFI.md).
 * SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 * (license and the section 7 permission for the head unit's libraries: NOTICE.md, "GPLv3 parts")
 *
 * A resource manager registered in front of /dev/IAP1 (_RESMGR_FLAG_BEFORE: QNX asks it first, before the car's
 * server of the device). Every open of /dev/IAP1 comes here first:
 *   - from nbt_carplay (or a name given with --allow): ENOENT, so the open goes on to the next server for that path,
 *     the real device;
 *   - from a process whose name cannot be read: the same (never refused);
 *   - from anyone else (BMW's iPod driver, io-fs-media -dipod with the serial transport): EACCES, for opens that read
 *     or write; a stat / ls / access check (no access asked for) always goes on.
 * The client's name comes from /proc/<pid>/as (DCMD_PROC_MAPDEBUG_BASE). It never holds an open of its own. On SIGTERM
 * it detaches, and /dev/IAP1 is BMW's alone again. Started by native_service in local wireless mode before nbt_carplay
 * (an iPod handler that opened the channel before the gate keeps it until the iPhone reconnects).
 *
 * usage: nbt_iapgate [--allow NAME]...   (nbt_carplay and nbt_carplay_probe are always allowed)
 * Car 2026-12-15: io-fs-media opened /dev/IAP1 every few seconds and was refused each time, nbt_carplay was passed on
 * and ran wireless CarPlay; the car's phone and Bluetooth audio were not checked for side effects.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/procfs.h>
#include <time.h>
#include <unistd.h>
#include <devctl.h>

#define PATH "/dev/IAP1"

static const char* g_allow[16] = {"nbt_carplay_wl"};
static unsigned g_nallow = 1;
static volatile int g_stop;
static unsigned long g_refused, g_passed, g_unnamed;

static void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void say(const char* fmt, ...)
{
    struct timespec ts;
    va_list ap;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    printf("%5ld.%03ld ", (long)ts.tv_sec % 100000, ts.tv_nsec / 1000000);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

/* the program name of pid (its path's last part): 0, -1 */
static int proc_name(pid_t pid, char* out, size_t size)
{
    struct {
        procfs_debuginfo info;
        char buff[PATH_MAX];
    } name;
    char path[64];
    const char* slash;
    int fd;
    snprintf(path, sizeof(path), "/proc/%d/as", (int)pid);
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    memset(&name, 0, sizeof(name));
    if (devctl(fd, DCMD_PROC_MAPDEBUG_BASE, &name, sizeof(name), 0) != EOK) {
        close(fd);
        return -1;
    }
    close(fd);
    name.buff[sizeof(name.buff) - 1] = 0;
    slash = strrchr(name.info.path, '/');
    snprintf(out, size, "%s", slash ? slash + 1 : name.info.path);
    return out[0] ? 0 : -1;
}

static int io_open(resmgr_context_t* ctp, io_open_t* msg, RESMGR_HANDLE_T* handle, void* extra)
{
    char name[128];
    const pid_t pid = ctp->info.pid;
    unsigned i;
    (void)handle;
    (void)extra;
    /* a stat, ls or access check (no read / write access asked for): always on to BMW's device (car 2026-12-14: an
     * "ls -l /dev/IAP1" was refused) */
    if (!(msg->connect.ioflag & (_IO_FLAG_RD | _IO_FLAG_WR)))
        return ENOENT;
    if (proc_name(pid, name, sizeof(name))) {
        ++g_unnamed;
        say("passed on %s for pid %d (name not readable); so far %lu refused, %lu passed, %lu unnamed", PATH,
            (int)pid, g_refused, g_passed, g_unnamed);
        return ENOENT;
    }
    for (i = 0; i < g_nallow; ++i)
        if (!strcmp(name, g_allow[i])) {
            ++g_passed;
            say("passed on %s for pid %d (%s); so far %lu refused, %lu passed, %lu unnamed", PATH, (int)pid, name,
                g_refused, g_passed, g_unnamed);
            return ENOENT;   /* the next server for the path: the real device */
        }
    ++g_refused;
    say("refused %s for pid %d (%s); so far %lu refused, %lu passed, %lu unnamed", PATH, (int)pid, name, g_refused,
        g_passed, g_unnamed);
    return EACCES;
}

static void stopped(int s)
{
    (void)s;
    g_stop = 1;
}

int main(int argc, char** argv)
{
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;
    resmgr_attr_t rattr;
    dispatch_t* dpp;
    dispatch_context_t* ctp;
    struct sigaction sa;
    int id, i;
    setvbuf(stdout, 0, _IOLBF, 0);
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--allow") && i + 1 < argc && g_nallow < 16)
            g_allow[g_nallow++] = argv[++i];
        else {
            fprintf(stderr, "usage: nbt_iapgate [--allow NAME]...\n");
            return 2;
        }
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = stopped;   /* no SA_RESTART: dispatch_block() returns, the loop sees g_stop */
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    dpp = dispatch_create();
    if (!dpp) {
        say("dispatch_create failed: %s", strerror(errno));
        return 1;
    }
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    connect_funcs.open = io_open;
    iofunc_attr_init(&attr, S_IFCHR | 0666, 0, 0);
    id = resmgr_attach(dpp, &rattr, PATH, _FTYPE_ANY, _RESMGR_FLAG_BEFORE, &connect_funcs, &io_funcs, &attr);
    if (id < 0) {
        say("could not register in front of %s: %s", PATH, strerror(errno));
        return 1;
    }
    say("in front of %s: passing it to %s only, pid %d", PATH, g_allow[0], (int)getpid());
    ctp = dispatch_context_alloc(dpp);
    while (!g_stop && ctp) {
        dispatch_context_t* got = dispatch_block(ctp);
        if (!got) {
            if (errno != EINTR)
                say("dispatch_block failed: %s", strerror(errno));
            continue;
        }
        ctp = got;
        dispatch_handler(ctp);
    }
    resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
    say("registration taken away: %lu refused, %lu passed, %lu unnamed", g_refused, g_passed, g_unnamed);
    return 0;
}

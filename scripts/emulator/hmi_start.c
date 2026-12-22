/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Valentin Radu
 *
 * hmi_start.c - emulator only (nbt_hmi_start in the image): gives iDrive's start the CPU the emulator takes from it.
 * scripts/emulator.py builds it with the QNX toolchain and starts it at priority 30 right before HmiMain3D.
 *
 * In the emulator HmiMain3D's thread tHMI_Platform (priority 11) waits on its queue with a timeout read from data
 * item 0x1000006 (field +0x1c; the base constructor at 0x8afe930 of the emulator's HmiMain3D stores it, the wait is
 * TimerTimeout + pthread_cond_wait). In the emulator nothing provides that item: it is created with 0, every wait
 * times out at once and the thread spins. At priority 11 it then starves the start thread (priority 10), which
 * got 4 ms of CPU in its first 90 s (emulator 2026-12-07): the plugin was created about 94 s after HmiMain3D started.
 *
 * This lowers tHMI_Platform to priority 9 until the plugin is created (the loader writes DONE then, near the end of
 * the start), and then puts its own priority back: left at 9, the threads at 10 starve it later (main-menu entries
 * stayed grey, the controller did nothing). Emulator 2026-12-07: the plugin created about 10 s after HmiMain3D
 * started; the main menu all white, the controller moved it.
 *
 * The thread by its name; in some starts its name is never set (emulator 2026-12-07: thread 15 at priority 11 without
 * a name), then 5 s after HmiMain3D was seen the thread at priority 11 that spins. A HmiMain3D that went away is
 * looked for again. Without a result after FIND_STEPS: the process's threads (tid, priority, name) to the log.
 * It polls in 50 ms steps, bounded (FIND_STEPS to see the thread, DONE_STEPS for the file); what it does goes to
 * stdout (the emulator's serial log) as NBT_HMI_START lines.
 */
#include <devctl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <time.h>
#include <unistd.h>

#define PROCESS "HmiMain3D"
#define THREAD "tHMI_Platform"
#define LOWER 9
#define SPIN_PRIO 11
#define STR_(x) #x
#define STR(x) STR_(x)
#define DONE "/fs/ram3/nbt-cp-slot-info"
#define STEP_US 50000
#define FIND_STEPS 1200   /* 60 s */
#define DONE_STEPS 3600   /* 180 s */

static void say(const char *what, int value)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    printf("NBT_HMI_START %ld.%03ld %s %d\n", (long)t.tv_sec, t.tv_nsec / 1000000, what, value);
    fflush(stdout);
}

/* HmiMain3D's /proc/<pid>/as, open; -1 while it is not running */
static int process(pid_t *pid)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char path[64];
        int fd;
        struct { procfs_debuginfo info; char path[256]; } map;
        if (atoi(e->d_name) <= 0) continue;
        snprintf(path, sizeof path, "/proc/%s/as", e->d_name);
        if ((fd = open(path, O_RDONLY)) < 0) continue;
        memset(&map, 0, sizeof map);
        if (devctl(fd, DCMD_PROC_MAPDEBUG_BASE, &map, sizeof map, 0) == EOK && strstr(map.info.path, PROCESS)) {
            closedir(d);
            *pid = atoi(e->d_name);
            return fd;
        }
        close(fd);
    }
    if (d) closedir(d);
    return -1;
}

/* the thread named THREAD: its tid and priority; 0 while it has not been named yet, -1 when the process is gone.
 * list: print every thread (the end of a search that found nothing) */
static int thread(int fd, int *priority, int list)
{
    procfs_status s;
    int tid = 1;
    for (;;) {
        procfs_threadctl ctl;
        /* ctl.data: struct _thread_name, its name after the two ints */
        int lengths[2] = { -1, (int)(sizeof ctl.data - sizeof lengths) };   /* -1: read the name, don't set it */
        memset(&s, 0, sizeof s);
        s.tid = tid;
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &s, sizeof s, 0) != EOK) return tid == 1 ? -1 : 0;
        if ((int)s.tid < tid) return 0;
        memset(&ctl, 0, sizeof ctl);
        ctl.tid = s.tid;
        ctl.cmd = _NTO_TCTL_NAME;
        memcpy(ctl.data, lengths, sizeof lengths);
        if (devctl(fd, DCMD_PROC_THREADCTL, &ctl, sizeof ctl, 0) != EOK) ctl.data[offsetof(struct _thread_name, name_buf)] = 0;
        if (list) {
            printf("NBT_HMI_START thread %d prio %d name \"%s\"\n", (int)s.tid, (int)s.priority,
                   ctl.data + offsetof(struct _thread_name, name_buf));
            fflush(stdout);
        }
        if (!strcmp(ctl.data + offsetof(struct _thread_name, name_buf), THREAD)) {
            *priority = s.priority;
            return s.tid;
        }
        tid = s.tid + 1;
    }
}

/* without a name (emulator 2026-12-07: in some starts tHMI_Platform's name is never set; it is still thread 15 at
 * priority 11, spinning): the thread at SPIN_PRIO whose CPU time grew by more than half of a 500 ms look; 0 if none */
static int spinning(int fd, int *priority)
{
    procfs_status s;
    _Uint64t before[64];
    int tid, best = 0;
    _Uint64t most = 250000000ULL;   /* ns */
    for (tid = 1; tid < 64; ++tid) {
        memset(&s, 0, sizeof s);
        s.tid = tid;
        before[tid] = devctl(fd, DCMD_PROC_TIDSTATUS, &s, sizeof s, 0) == EOK && (int)s.tid == tid &&
                      s.priority == SPIN_PRIO ? s.sutime : 0;
    }
    usleep(500000);
    for (tid = 1; tid < 64; ++tid) {
        if (!before[tid]) continue;
        memset(&s, 0, sizeof s);
        s.tid = tid;
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &s, sizeof s, 0) == EOK && (int)s.tid == tid &&
            s.sutime - before[tid] > most) {
            most = s.sutime - before[tid];
            best = tid;
            *priority = s.priority;
        }
    }
    return best;
}

static int set(pid_t pid, int tid, int priority)
{
    struct sched_param p;
    memset(&p, 0, sizeof p);
    p.sched_priority = priority;
    return SchedSet(pid, tid, SCHED_NOCHANGE, &p) == -1 ? errno : 0;
}

int main(void)
{
    pid_t pid = 0;
    int fd = -1, tid = 0, priority = 0, i, found_at = 0;
    for (i = 0; i < FIND_STEPS && tid <= 0; ++i) {
        if (fd < 0 && (fd = process(&pid)) >= 0) found_at = i;
        if (fd >= 0 && (tid = thread(fd, &priority, 0)) < 0) {   /* that process is gone: look for the new one */
            say(PROCESS " gone, pid", pid);
            close(fd);
            fd = -1;
        } else if (fd >= 0 && !tid && i - found_at >= 100 && i % 20 == 0 && (tid = spinning(fd, &priority)) > 0)
            say(THREAD " has no name: the spinning thread at priority " STR(SPIN_PRIO) ", tid", tid);
        if (tid <= 0) usleep(STEP_US);
    }
    if (tid <= 0) {
        say(fd < 0 ? PROCESS " not found" : THREAD " not found, pid", pid);
        if (fd >= 0) thread(fd, &priority, 1);
        return 1;
    }
    say(THREAD " tid", tid);
    say("its priority", priority);
    if (priority <= LOWER) return 0;
    say("lowered to " STR(LOWER) ", error", set(pid, tid, LOWER));
    for (i = 0; i < DONE_STEPS && access(DONE, F_OK); ++i) usleep(STEP_US);
    say(access(DONE, F_OK) ? "no plugin; priority back, error" : "plugin created; priority back, error",
        set(pid, tid, priority));
    return 0;
}

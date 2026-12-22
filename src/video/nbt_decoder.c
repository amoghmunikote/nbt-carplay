// nbt_decoder: options, the input loop and start-up (the header comment is in decoder.h)
#include "decoder.h"

static int run(void)
{
    if (!g_opt.bench && car_open() != 0)
        return 2;
    for (;;) {
        if (g_opt.ready) {
            const int r = open(g_opt.ready, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (r >= 0)
                close(r);
        }
        say("input: waiting for a writer on %s", g_opt.input);
        int fd;
        do
            fd = open(g_opt.input, O_RDONLY);
        while (fd < 0 && errno == EINTR && !g_quit);
        if (fd < 0) {
            if (!g_quit)
                say("input: %s: %s", g_opt.input, strerror(errno));
            break;
        }
        /* the trip computer box at the start of a session (user 2026-11-23): shown only with "Show info overlay" in
         * iDrive's Settings (panel-at-start in the package, default off); ticking it also shows / hides it at once */
        if (!g_opt.bench) {
            /* the paged box starts on its first page, on its second with decoder.panelpage2 (the cluster's overlay menu
             * keeps "Vehicle" so, nbt_knob 2026-12-03) */
            if (access(RT_DIR "/decoder.panelpage2", F_OK) == 0) {
                const int p2 = open(PANEL_PAGE2_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (p2 >= 0)
                    close(p2);
            } else
                unlink(PANEL_PAGE2_FILE);
            if (access(RT_DIR "/panel-at-start", F_OK) == 0)
                unlink(PANEL_OFF_FILE);
            else {
                const int off = open(PANEL_OFF_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (off >= 0)
                    close(off);
            }
        }
        const long long t0 = now_ms();
        const int end = read_session(fd);
        close(fd);
        if (g_opt.bench) {
            const double secs = (now_ms() - t0) / 1000.0;
            say("bench: %lu pictures in %.2f s, %.1f pictures/s, %lu errors", g_stat.total, secs,
                secs > 0 ? g_stat.total / secs : 0.0, g_stat.errors);
            return 0;
        }
        if (end < 0)
            break;
        say("input: writer closed, %lu pictures so far; window hidden until the next session", g_stat.total);
        g_win.shown = 0;
        g_win.last_picture = 0;
        g_win.stale_said = 0;
        if (g_car.ready)
            window_set(0);
        decoder_reset();
    }
    say("stopping: window hidden, stream closed");
    car_close();
    usleep(200000);
    return 0;
}

static int kd_main(int argc, const char* const* argv)
{
    (void)argc;
    (void)argv;
    _exit(run());
}

static int usage(void)
{
    fprintf(stderr, "usage: nbt_decoder --input FIFO [--ready FILE] [--size WxH] [--fps 30|60] [--rows N] [--hw] [--hw-scale]\n"
                    "       nbt_decoder --bench FILE\n");
    return 2;
}


int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const char* value = i + 1 < argc ? argv[i + 1] : 0;
        if (!strcmp(a, "--input") && value)
            g_opt.input = argv[++i];
        else if (!strcmp(a, "--ready") && value)
            g_opt.ready = argv[++i];
        else if (!strcmp(a, "--bench") && value) {
            g_opt.input = argv[++i];
            g_opt.bench = 1;
        } else if (!strcmp(a, "--size") && value) {
            if (sscanf(argv[++i], "%dx%d", &g_opt.width, &g_opt.height) != 2 || g_opt.width <= 0 || g_opt.height <= 0)
                return usage();
        } else if (!strcmp(a, "--hw")) {
            g_opt.hw = 1;
        } else if (!strcmp(a, "--hw-scale")) {
            g_opt.hwscale = 1;
        } else if (!strcmp(a, "--rows") && value) {
            g_opt.rows = atoi(argv[++i]);
            if (g_opt.rows < 2)
                return usage();
        } else if (!strcmp(a, "--fps") && value) {
            g_opt.fps = atoi(argv[++i]);
            if (g_opt.fps != 30 && g_opt.fps != 60)
                return usage();
        } else
            return usage();
    }
    if (!g_opt.input)
        return usage();
    {   /* as nbt_carplay's cond_init_mono() (cp_clock.h), which runs on the same head unit */
        pthread_condattr_t a;
        int made = 0;
        if (pthread_condattr_init(&a) == 0) {
            if (pthread_condattr_setclock(&a, CLOCK_MONOTONIC) == 0)
                made = pthread_cond_init(&g_box.posted, &a) == 0;
            pthread_condattr_destroy(&a);
        }
        if (!made) {   /* as it was before: the calendar clock, for the wait and for its end alike */
            g_wait_clock = CLOCK_REALTIME;
            say("nbt_decoder: no condition variable on CLOCK_MONOTONIC: the repeat timer counts on the calendar clock");
            if (pthread_cond_init(&g_box.posted, 0) != 0) {
                say("nbt_decoder: no condition variable");
                return 2;
            }
        }
    }
    g_opt.stale_ms = read_number("decoder.stale", 5000);
    g_opt.repeat_ms = read_number(RT_DIR "/decoder.repeat", 50);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    char timeout[16];
    snprintf(timeout, sizeof(timeout), "%ld", read_number(RT_DIR "/decoder.timeout", 3000));
    setenv("NV_NMSDK_TASK_TIMEOUT_MS", timeout, 0);
    say("nbt_decoder: %s %s, window %dx%d, %d fps, stale %ld ms, repeat after %ld ms%s%s", g_opt.bench ? "bench" : "input",
        g_opt.input, g_opt.width, g_opt.height, g_opt.fps, g_opt.stale_ms, g_opt.repeat_ms,
        g_opt.rows ? ", top rows only" : "", g_opt.hw ? ", hardware decoding (test)" : "");
    if (g_opt.bench)
        _exit(run());
    /* the video calls need libKD's thread setup: run inside NvKdLaunch */
    void* kd = dlopen("libKD.so", RTLD_NOW | RTLD_GLOBAL);
    int (*launch)(int (*)(int, const char* const*), int, char**) =
        kd ? (int (*)(int (*)(int, const char* const*), int, char**))dlsym(kd, "NvKdLaunch") : 0;
    if (!launch) {
        say("libKD.so: NvKdLaunch not found");
        _exit(2);
    }
    launch(kd_main, argc, argv);
    _exit(0);
}

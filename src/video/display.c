// nbt_decoder: the display thread
#include "decoder.h"

/* ---- display thread ---- */

/* the newest picture; with nothing new for repeat_ms while the window is shown, the last one again: the car fades the
 * window out when no picture comes for a short while (car 2026-11-19: YouTube Music, ~6 pictures/s, the picture and
 * iDrive's page alternating about twice a second; Waze at ~30/s was steady) */
void display_pause(void)
{
    if (!g_display_started)
        return;
    pthread_mutex_lock(&g_box.lock);
    g_box.pause_req = 1;
    g_box.clear_have = 1;
    g_box.fresh = 0;
    pthread_cond_broadcast(&g_box.posted);
    while (!g_box.paused && !g_quit)
        pthread_cond_wait(&g_box.state, &g_box.lock);
    pthread_mutex_unlock(&g_box.lock);
}

void display_resume(void)
{
    if (!g_display_started)
        return;
    pthread_mutex_lock(&g_box.lock);
    g_box.pause_req = 0;
    pthread_cond_broadcast(&g_box.posted);
    pthread_mutex_unlock(&g_box.lock);
}

static void* display_thread(void* arg)
{
    (void)arg;
    int have = 0;
    for (;;) {
        pthread_mutex_lock(&g_box.lock);
        int repeat = 0;
        for (;;) {
            if (g_quit) {
                pthread_cond_broadcast(&g_box.state);
                pthread_mutex_unlock(&g_box.lock);
                return 0;
            }
            if (g_box.clear_have) {
                have = 0;
                g_box.clear_have = 0;
            }
            if (g_box.pause_req) {
                g_box.paused = 1;
                pthread_cond_broadcast(&g_box.state);
                pthread_cond_wait(&g_box.posted, &g_box.lock);
                continue;
            }
            g_box.paused = 0;
            if (g_box.fresh || repeat)
                break;
            if (!have || g_win.shown != 1 || g_opt.repeat_ms <= 0) {
                pthread_cond_wait(&g_box.posted, &g_box.lock);
                continue;
            }
            /* on the clock g_box.posted waits on (main()): the car sets its calendar clock while it runs, and a
             * wait against that one ends far too early or, after a step back, that much too late: no repeats then,
             * and the car fades a window that gets no picture */
            const long wait_ms = g_opt.repeat_ms;
            struct timespec until;
            clock_gettime(g_wait_clock, &until);
            until.tv_nsec += wait_ms % 1000 * 1000000;
            until.tv_sec += wait_ms / 1000 + until.tv_nsec / 1000000000;
            until.tv_nsec %= 1000000000;
            if (pthread_cond_timedwait(&g_box.posted, &g_box.lock, &until) == ETIMEDOUT && !g_box.fresh &&
                !g_box.pause_req)
                repeat = 1;
        }
        if (!repeat) {
            const int take = g_box.newest;
            g_box.newest = g_box.showing;
            g_box.showing = take;
            g_box.fresh = 0;
            have = 1;
            if (g_win.shown != 1)
                ++g_stat.hidden;
        }
        const int show = g_box.showing;
        pthread_mutex_unlock(&g_box.lock);
        if (g_win.shown == 1)   /* a picture while the window is hidden: nothing to present */
            car_present(&g_box.pic[show], repeat);
    }
}

void post_picture(int w, int h)
{
    static int started;
    pthread_mutex_lock(&g_box.lock);
    const int done = g_box.writing;
    g_box.writing = g_box.newest;
    g_box.newest = done;
    if (g_box.fresh)
        ++g_stat.replaced;
    g_box.fresh = 1;
    if (w > 0 && h > 0) {
        g_fps_w = w;
        g_fps_h = h;
    }
    pthread_cond_signal(&g_box.posted);
    pthread_mutex_unlock(&g_box.lock);
    if (!started) {
        started = 1;
        if (pthread_create(&g_display, 0, display_thread, 0) != 0) {
            say("display thread could not start");
            g_quit = 1;
        } else
            g_display_started = 1;
    }
}

// nbt_knob: the car's wheel counters and yaw rate for CarPlay's location (NBT_CAR_GPS=1 only: Advanced "Use the car's
// GPS in CarPlay"; motion_feed.hpp). Only listened to, through the message tap (it sees every message without a route of
// its own; the --trace copy uses it otherwise). The DSI thread only notes them; the main loop writes NBT_RAM_MOTION five
// times a second while nbt_carplay's status file is there and fresh (it writes it every 10 s).
// From valinet/nbt-aacp, branch next.
#include "knob.hpp"
#include <pthread.h>

namespace knob {

static bool g_motionOn = false;
static pthread_mutex_t g_motionMx = PTHREAD_MUTEX_INITIALIZER;
static motion::Feed g_motion;
static unsigned g_motionNew = 0;   // kinds heard for the first time, for the main loop's log

static void onMotionTap(const nbt::most::View& m, nbt::most::MsgClass c, void*) {
    if (m.fblock != 0x05 || m.inst != 0x00 || m.op != nbt::most::kOpStatus ||
        (c != nbt::most::kNormal && c != nbt::most::kNoInfo)) return;
    pthread_mutex_lock(&g_motionMx);
    if (motion::take(g_motion, m.fkt, m.src, m.dst, m.data, m.len, nowMs())) g_motionNew |= 1u << motion::kindOf(m.fkt);
    pthread_mutex_unlock(&g_motionMx);
}

void motionIfNeeded() {
    static long long next = 0, start = 0, reportAt = 0, from = 0;
    static char b[16384];
    const long long now = nowMs();
    if (!g_motionOn || now < next) return;
    next = now + 200;
    if (!start) { start = from = now; reportAt = now + 30000; }
    pthread_mutex_lock(&g_motionMx);
    const unsigned fresh = g_motionNew;
    g_motionNew = 0;
    pthread_mutex_unlock(&g_motionMx);
    for (int k = 0; k < motion::kKinds; ++k)
        if (fresh & (1u << k)) printf("[Motion] MOST 05/00: %s is there\n", motion::name(k));
    if (now >= reportAt) {   // after 30 s, then every 10 min
        char t[500];
        pthread_mutex_lock(&g_motionMx);
        motion::report(g_motion, t, sizeof(t), now - from);
        pthread_mutex_unlock(&g_motionMx);
        printf("[Motion] MOST 05/00: %s\n", t);
        from = now;
        reportAt = now + 600000;
    }
    struct stat st;
    if (stat(NBT_RAM_LOCATION_STATUS, &st) != 0 || time(0) - st.st_mtime > 30) return;
    pthread_mutex_lock(&g_motionMx);
    const size_t n = motion::text(g_motion, b, sizeof(b), now);
    pthread_mutex_unlock(&g_motionMx);
    if (!n) return;
    const int fd = open(NBT_RAM_MOTION_NEW, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    const bool ok = write(fd, b, n) == (ssize_t)n;
    close(fd);
    if (ok) rename(NBT_RAM_MOTION_NEW, NBT_RAM_MOTION);
}

void motionStart(nbt::most::Client& most) {
    const char* v = getenv("NBT_CAR_GPS");
    if (!v || strcmp(v, "1")) return;
    g_motionOn = most.setTap(&onMotionTap, NULL);
    if (!g_motionOn) printf("[Motion] no message tap: no wheel counters or yaw rate for CarPlay\n");
}

}  // namespace knob

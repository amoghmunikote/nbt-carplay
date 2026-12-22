// nbt_knob: where the car's key is, for native_service (car_guard.h: CarPlay with the car off only with the key inside).
// MOST FBlock 05 (the vehicle) at the gateway 3002, functions as BMW's own HMI library decodes them (CPxyVehicle in
// HmiMain3D; its numbers for the wheel counters and the yaw rate are the ones seen in cars, motion_feed.hpp):
//   CDE KeySearchState, Status: 7 bytes, the first 0..15, six more 0..255. What they mean is not in the HMI: it never
//       asks for them. So every change is logged as it is, and written to NBT_RAM_KEY_SEARCH in hex
//   C82 ZVStatus (central locking, 1 byte), C81 RemoteControlSignals: only logged, to tell the moments apart
// Only the notification and a Get are sent. KeySearchRequest (CDD), which would have the car search, is not.
#include "knob.hpp"
#include <pthread.h>
#include <string.h>
#include <time.h>

namespace knob {

// also in a small file of its own, with the clock and the ignition: boot.sh keeps it on flash (logs/key.log), as the RAM
// is gone once the locked car's head unit went off
static void keyLog(const char* line) {
    static int lines = 0;
    if (++lines > 1000) return;
    char at[32] = "", ign[120] = "";
    const time_t t = time(0);
    struct tm tm;
    if (localtime_r(&t, &tm)) strftime(at, sizeof(at), "%Y-%m-%d %H:%M:%S", &tm);
    if (FILE* k = fopen(NBT_RAM_KEYPOSITION, "r")) {
        if (!fgets(ign, sizeof(ign), k)) ign[0] = 0;
        fclose(k);
        ign[strcspn(ign, "\r\n")] = 0;
    }
    if (FILE* f = fopen(NBT_RAM_KEY_LOG, "a")) { fprintf(f, "%s %s %s\n", at, line, ign); fclose(f); }
}

static const uint16_t kKeyFkt[] = {0xCDE, 0xC82, 0xC81};
enum { kKeyKinds = 3 };
static const char* const kKeyName[kKeyKinds] = {"key search", "central locking", "remote control"};
struct KeyNote { uint8_t op, n, d[16]; bool fresh; };
static KeyNote g_key[kKeyKinds];
static pthread_mutex_t g_keyMx = PTHREAD_MUTEX_INITIALIZER;

static void onVehicle(const nbt::most::View& m, void*) {
    if (m.op != nbt::most::kOpStatus && m.op != 0xF) return;   // F: the vehicle refuses the function
    for (int k = 0; k < kKeyKinds; ++k) {
        if (m.fkt != kKeyFkt[k]) continue;
        KeyNote q;
        memset(&q, 0, sizeof(q));
        q.op = (uint8_t)m.op;
        q.n = (uint8_t)(m.len < sizeof(q.d) ? m.len : sizeof(q.d));
        if (q.n) memcpy(q.d, m.data, q.n);
        pthread_mutex_lock(&g_keyMx);
        KeyNote& old = g_key[k];
        if (old.op != q.op || old.n != q.n || memcmp(old.d, q.d, sizeof(q.d))) { q.fresh = true; old = q; }
        pthread_mutex_unlock(&g_keyMx);
    }
}

void keySearchStart(nbt::most::Client& most) {
    unlink(NBT_RAM_KEY_SEARCH);
    for (int k = 0; k < kKeyKinds; ++k)
        if (!most.addRoute(0x05, nbt::most::kAny, kKeyFkt[k], nbt::most::kAny, &onVehicle, NULL))
            printf("[Key] no room for %s (05/%03X)\n", kKeyName[k], kKeyFkt[k]);
}

static bool keySend(nbt::most::Client& most, uint16_t fkt, uint8_t op, const uint8_t* d, size_t n) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
    m.dst = 0x3002; m.src = (uint16_t)most.deviceId(); m.fblock = 0x05; m.inst = 0x00; m.fkt = fkt; m.opType = op;
    if (n) m.data.assign(d, d + n);
    return most.send(m);
}

// main thread, every loop: asked for at the start and, as long as nothing came, again; the changes logged and written
void keySearchIfNeeded(nbt::most::Client& most) {
    static long long next = 0;
    static int asks = 0;
    const long long now = nowMs();
    if (most.state() != nbt::most::kUp) { asks = 0; next = now + 2000; return; }
    pthread_mutex_lock(&g_keyMx);
    KeyNote q[kKeyKinds];
    memcpy(q, g_key, sizeof(q));
    for (int k = 0; k < kKeyKinds; ++k) g_key[k].fresh = false;
    pthread_mutex_unlock(&g_keyMx);
    if (asks < 5 && now >= next && (!asks || !q[0].op)) {
        const uint16_t me = (uint16_t)most.deviceId();
        uint8_t d[3 + 2 * kKeyKinds] = {0x01, (uint8_t)(me >> 8), (uint8_t)me};
        for (int k = 0; k < kKeyKinds; ++k) { d[3 + 2 * k] = (uint8_t)(kKeyFkt[k] >> 8); d[4 + 2 * k] = (uint8_t)kKeyFkt[k]; }
        const bool ok = keySend(most, 0x001, 0x0, d, sizeof(d)) && keySend(most, 0xCDE, nbt::most::kOpGet, 0, 0);
        printf("[Key] key search, central locking, remote control asked for at 3002: %s\n", ok ? "sent" : "FAILED");
        keyLog(ok ? "asked" : "asking FAILED");
        ++asks;
        next = now + 15000;
    }
    for (int k = 0; k < kKeyKinds; ++k) {
        if (!q[k].fresh) continue;
        char hex[3 * sizeof(q[k].d) + 1] = "";
        for (unsigned i = 0; i < q[k].n; ++i) snprintf(hex + 3 * i, 4, i + 1 < q[k].n ? "%02x " : "%02x", q[k].d[i]);
        char line[160];
        snprintf(line, sizeof(line), "%s (05/%03X) %s: %s", kKeyName[k], kKeyFkt[k], q[k].op == 0xF ? "ERROR" : "is", hex);
        printf("[Key] t=%lld ms %s\n", now, line);
        keyLog(line);
        if (k) continue;
        if (q[k].op == 0xF) { unlink(NBT_RAM_KEY_SEARCH); continue; }
        if (FILE* f = fopen(NBT_RAM_KEY_SEARCH ".tmp", "w")) {
            fprintf(f, "%s\n", hex);
            if (fclose(f) == 0) rename(NBT_RAM_KEY_SEARCH ".tmp", NBT_RAM_KEY_SEARCH);
        }
    }
}

}  // namespace knob

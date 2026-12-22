// nbt_knob: --probe and --trace
#include "knob.hpp"

namespace knob {

// --trace: observe-only log of EVERY MOST message this client receives (header + first 48 payload bytes), to learn what the
// HMI sends to VideoApp's VideoConnectionMaster / VideoSink when a stock video page opens. Nothing is ever sent.
unsigned g_traced = 0;

int g_filter[8], g_filter_n = 0;          // --filter D7,D8: only these FBlocks (plus everything to/from our device)

// --notify CA (2026-12-03, the cluster's lists): a --trace copy subscribes to all properties of these FBlocks (instance
// 00) at 2020..202F, the head unit's devices (which one hosts an FBlock changes between boots), and unsubscribes at
// its end. The host then sends us what it sends its other subscribers, e.g. iDrive's HMI the cluster's list (FBlock CA,
// KombiMiscFkts: KIListInfo / KIListContent / KIListPosition in HmiMain3D), which is otherwise only sent away from the
// head unit, out of a tap's sight. A device without the FBlock answers with an error, nothing else.
int g_notify[4], g_notify_n = 0;

void notifyAll(nbt::most::Client& most, bool set) {
    const uint16_t me = (uint16_t)most.deviceId();
    for (int f = 0; f < g_notify_n; ++f)
        for (unsigned dev = 0x2020; dev <= 0x202F; ++dev) {
            nbt::most::Msg m;
            m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
            m.dst = (uint16_t)dev; m.src = me; m.fblock = (uint8_t)g_notify[f]; m.inst = 0x00; m.fkt = 0x001;
            m.opType = 0x0;   // Set: control 00 SetAll / 02 ClearAll, then the device to notify
            const uint8_t d[3] = { (uint8_t)(set ? 0x00 : 0x02), (uint8_t)(me >> 8), (uint8_t)me };
            m.data.assign(d, d + 3);
            most.send(m);
            usleep(20000);
        }
    printf("nbt_knob: notification %s for %04X: FBlock(s)", set ? "set" : "cleared", me);
    for (int f = 0; f < g_notify_n; ++f) printf(" %02X", g_notify[f]);
    printf(" at 2020..202F\n");
}

unsigned g_mydev = 0;

void onTap(const nbt::most::View& m, nbt::most::MsgClass, void*) {
    char line[2048]; int n;   // 600 payload bytes (the cluster's list contents, --notify CA)
    if (g_filter_n) {
        bool hit = g_mydev && (m.dst == g_mydev || m.src == g_mydev);
        for (int i = 0; i < g_filter_n && !hit; ++i) hit = m.fblock == g_filter[i];
        if (!hit) return;
    }
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    n = snprintf(line, sizeof(line), "%ld.%03ld %04X->%04X %02X/%02X fkt=%03X op=%X tx=%u var=%u/%u tag=%u len=%u:", (long)t.tv_sec,
                 t.tv_nsec / 1000000, m.src, m.dst, m.fblock, m.inst, m.fkt, m.op, m.txType, m.varTag, m.varVal, m.hdrTag,
                 (unsigned)m.len);
    for (size_t i = 0; i < m.len && i < 600 && n < (int)sizeof(line) - 4; ++i) n += snprintf(line + n, sizeof(line) - n, " %02x", m.data[i]);
    printf("%s\n", line);
    ++g_traced;
}

int probe() {
    const char* lib = getenv("NBT_DSI_LIB");
    if (!lib || !*lib) lib = "/opt/sys/lib/libsys_dsi_colibry.so.3";
    void* h = dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
    printf("dlopen(%s) -> %s\n", lib, h ? "OK" : dlerror());
    if (!h) return 3;
    // each line: one symbol, or "a|b" = either the Evo name or the original-NBT name
    static const char* const syms[] = {
        "_ZN14CDSIConnectionC1Ev", "_ZN14CDSIConnection3addER10CDSIClient", "_ZN14CDSIConnection5startEv",
        "_ZN10CDSIClientC1EPKcS1_ii", "_ZN10CDSIClient15setNotificationEj",
        "_ZN11CDSIOStreamC1ER11CDSIChannelP13CDSITCPSocketiN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i|"
        "_ZN11CDSIOStreamC1ER11CDSIChannelR13CDSITCPSocketN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i",
        "_ZN11CDSIOStream5writeEPKvj|_ZN11CDSIOStream5writeIiEEvRKT_",
        "_ZN11CDSIOStream4sendEi", "_ZN11CDSIOStreamD1Ev", "_ZTV10CDSIClient", 0
    };
    int missing = 0;
    for (int i = 0; syms[i]; ++i) {
        char name[200]; snprintf(name, sizeof(name), "%s", syms[i]);
        char* alt = strchr(name, '|'); if (alt) *alt++ = 0;
        void* p = dlsym(h, name);
        const char* used = name;
        if (!p && alt) { p = dlsym(h, alt); used = alt; }
        printf("  %-100s %s\n", used, p ? "ok" : "MISSING");
        if (!p) ++missing;
    }
    printf(missing ? "NBT_KNOB_PROBE_MISSING %d\n" : "NBT_KNOB_PROBE_OK\n", missing);
    return missing ? 4 : 0;
}

}  // namespace knob

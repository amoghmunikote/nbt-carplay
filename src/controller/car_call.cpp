// nbt_knob: calls through the car's own ring and call connections
#include "knob.hpp"

namespace knob {

static bool amSend(uint32_t req, const TelFocus& f, bool withReg, const char* what);

// --- the CarPlay-only call mode: the car's own ring / call connections (2026-12-03, not car-tested) ---
// "Maintain Bluetooth" unticked (g_telMode): nbt_carplay plays the iPhone's calls the car's own way,
// after the knowledge base shared with us (its sections 3, 4 and 7, car-proven there). nbt_carplay opens the streams;
// the audio manager's focus (and, for the call, natp's scenario) is ours to ask for, over DSI:
//   DMMAudioManagement / AudioManagement 1.0; every request's payload the pair {u32 source, u32 sink} (little endian):
//   ring (0x80, 0x01) -> connection 093, call (0x15, 0x01) -> 090. Up: the info ids 0x80000000..0x80000007 registered
//   with a fresh registration id, request 5 RegisterResponses, 2 RequestFocus, wait info 0x80000003 StartAudio (3 s),
//   4 MakeAudible, wait 0x80000004 SetAudible (3 s); 0x80000007 ErrorAudio = failed. Down: 3 ReleaseFocus, wait
//   0x80000006 StopAudio (1.5 s, logged only), 8 UnregisterResponses.
// CAR-INPUT(am-registration): how the registration id goes with a message is not in the knowledge base. Taken here
// as the DSI stream's last argument (DsiClient::sendStream; 0 everywhere else); NBT_AM_REG=payload appends it to the
// pair instead, NBT_AM_REG=none leaves it out (plain setNotification, pair only). Every answer is logged (the client
// is not quiet).
// nbt_carplay -> us: kTelWant, one line "<ring | scenario | call> <counter>", rewritten every second while it wants it
// (the counter not moving for 3 s = nbt_carplay is gone: released as for no line). Us -> nbt_carplay: kTelHave, one
// line "<what> <waiting | ok | failed> <the want's counter>" or "none <counter>". After a failure nothing is asked
// again until the line changes.
// Our own 093 / 090 (from our focus request until the connection leaves the table after our release) are no call of
// the car's own: not in callState (/fs/ram3/nbt-cp-car-call), not "interrupting".
static const char* const kTelWant = NBT_RAM_TEL_WANT;

nbt::DsiClient g_am;

static pthread_mutex_t g_amMx = PTHREAD_MUTEX_INITIALIZER;

int g_amReg = AM_REG_HEADER;

static uint32_t g_amRegNext = 0x4e42;          // registration ids, each up a fresh one

TelFocus g_telRing = { "ring", 0x80, 0x01, 0, 0, 0, false, false, 0, 0, 0, 0, 0, 0 };

TelFocus g_telCall = { "call", 0x15, 0x01, 0, 0, 0, false, false, 0, 0, 0, 0, 0, 0 };

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// Safety (the knowledge base's section 7, each rule from a car session there; 2026-12-03, not car-tested here):
// - a client that dies keeps its focus (the radio stays muted until something releases it): before every focus /
//   scenario request kTelHeld lists what is held or asked for ("focus 0x80", "focus 0x15", "scenario
//   AmxHandsfree_NAD"); at the next start whatever it lists is released / removed (any client may release a focus), then
//   the file goes. RAM: a reboot takes everything down anyway.
// - the foreign guard: a telephone connection of someone else in 100E's table (the list of isBmwMicConnection, our own
//   093 / 090 excepted: see TelFocus::ours) = everything down at once, nothing up while it lasts; kTelForeign holds its
//   id for nbt_carplay (its plan goes down too), kTelHave says "blocked".
// - the kill switch NBT_CP_TEL=0 (main: g_telMode).
static const char* const kTelHeld = NBT_RAM_TEL_HELD;

volatile unsigned g_telForeign = 0;     // MOST thread: the first foreign telephone connection in the table (0 none)

void onAmAttached(nbt::DsiClient*, void*) { printf("[Tel] audio manager (DMMAudioManagement) attached\n"); }

void onAmData(nbt::DsiClient*, uint32_t type, uint32_t id, uint32_t seq, const uint8_t* p, uint32_t len, void*) {
    if (id < 0x80000000u || id > 0x80000007u) return;
    const bool pair = p && len >= 4;
    const uint32_t src = pair ? le32(p) : 0;
    TelFocus* f = src == g_telRing.source ? &g_telRing : src == g_telCall.source ? &g_telCall : 0;
    if (!pair) f = g_telRing.step == 1 || g_telRing.step == 2 || g_telRing.step == 4 ? &g_telRing
                 : g_telCall.step == 1 || g_telCall.step == 2 || g_telCall.step == 4 ? &g_telCall : 0;
    const char* const what = id == 0x80000003u ? "StartAudio" : id == 0x80000004u ? "SetAudible"
                           : id == 0x80000006u ? "StopAudio" : id == 0x80000007u ? "ErrorAudio" : "info";
    printf("[Tel] %s (0x%08x, type 0x%x, seq %u) for %s%s\n", what, id, type, seq, f ? f->name : "nothing of ours",
           pair ? "" : " (no pair in it: taken for the one waiting)");
    if (!f) return;
    if (id == 0x80000003u) f->startAudio = 1;
    else if (id == 0x80000004u) f->setAudible = 1;
    else if (id == 0x80000006u) f->stopAudio = 1;
    else if (id == 0x80000007u) f->error = 1;
}

// one AudioManagement request with the pair (main thread, as the Siri requests; every send under g_amMx)
static bool amSend(uint32_t req, const TelFocus& f, bool withReg, const char* what) {
    std::vector<uint8_t> p;
    nbt::DsiClient::putU32(p, f.source);
    nbt::DsiClient::putU32(p, f.sink);
    if (withReg && g_amReg == AM_REG_PAYLOAD) nbt::DsiClient::putU32(p, f.regId);
    pthread_mutex_lock(&g_amMx);
    const bool ok = g_am.attached() &&
                    g_am.sendStream(0x100u, req, p, withReg && g_amReg == AM_REG_HEADER ? f.regId : 0);
    pthread_mutex_unlock(&g_amMx);
    printf("[Tel] %s %s (%02X, %02X)%s: %s\n", what, f.name, f.source, f.sink,
           withReg && g_amReg != AM_REG_NONE ? " with the registration id" : "", ok ? "sent" : "FAILED");
    return ok;
}

static bool g_nadHeld = false;                 // natp's call scenario: added, or asked and not answered (removed on the way down)

// main thread: a ring / call path is asked for or held (telIfNeeded), and when that was last so
bool g_telBusy = false;

long long g_telBusyMs = 0;

static void telHeldWrite() {
    const bool ring = g_telRing.step != 0, call = g_telCall.step != 0;
    if (!ring && !call && !g_nadHeld) { unlink(kTelHeld); return; }
    if (FILE* f = fopen(kTelHeld, "w")) {
        if (ring) fputs("focus 0x80\n", f);
        if (call) fputs("focus 0x15\n", f);
        if (g_nadHeld) fputs("scenario AmxHandsfree_NAD\n", f);
        fclose(f);
    }
}

// at the start: what a nbt_knob before us left held (kTelHeld), released once the DSI clients are attached
static int g_telCleanup = 0;                   // 1 focus 0x80, 2 focus 0x15, 4 scenario

static long long g_telCleanupSince = 0;

void telCleanupLoad() {
    char line[64];
    FILE* f = fopen(kTelHeld, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "focus 0x80", 10)) g_telCleanup |= 1;
        else if (!strncmp(line, "focus 0x15", 10)) g_telCleanup |= 2;
        else if (!strncmp(line, "scenario", 8)) g_telCleanup |= 4;
    }
    fclose(f);
    g_telCleanupSince = nowMs();
    printf("[Tel] left held by an earlier run: %s%s%s\n", g_telCleanup & 1 ? "ring focus " : "",
           g_telCleanup & 2 ? "call focus " : "", g_telCleanup & 4 ? "AmxHandsfree_NAD" : "");
}

// true while it is still to be done (nothing new is asked meanwhile)
static bool telCleanupStep() {
    if (!g_telCleanup) return false;
    if (g_telCleanup & 3 && g_am.attached()) {
        if (g_telCleanup & 1) amSend(3, g_telRing, false, "ReleaseFocus (left over)");
        if (g_telCleanup & 2) amSend(3, g_telCall, false, "ReleaseFocus (left over)");
        g_telCleanup &= ~3;
    }
    if (g_telCleanup & 4 && g_hf.attached()) {
        hfSendScenario(4, "AmxHandsfree_NAD", true, "left over");
        g_telCleanup &= ~4;
    }
    if (g_telCleanup && nowMs() - g_telCleanupSince > 30000) {
        printf("[Tel] left-over release: the DSI clients not attached in 30 s, given up\n");
        g_telCleanup = 0;
    }
    if (!g_telCleanup) unlink(kTelHeld);
    return g_telCleanup != 0;
}

// the answer carries the counter of the want it answers (g_telWantN), so nbt_carplay never takes an answer left over
// from an earlier request (a "call ok" of the last call) for one to its new request
static unsigned long g_telWantN = 0;

static void telHave(const char* line) {
    static char last[32] = "";
    static unsigned long lastN = ~0ul;
    if (!strcmp(last, line) && lastN == g_telWantN) return;
    if (strcmp(last, line)) printf("[Tel] -> nbt_carplay: %s\n", line);
    snprintf(last, sizeof(last), "%s", line);
    lastN = g_telWantN;
    if (FILE* f = fopen(kTelHave, "w")) { fprintf(f, "%s %lu\n", line, g_telWantN); fclose(f); }
}

// up: registrations, RegisterResponses, RequestFocus (the rest in telFocusStep). False: not even sent.
static bool telFocusUp(TelFocus& f) {
    f.regId = ++g_amRegNext;
    f.startAudio = f.setAudible = f.stopAudio = f.error = 0;
    f.goneMs = 0;
    pthread_mutex_lock(&g_amMx);
    bool ok = g_am.attached();
    for (uint32_t k = 0; ok && k < 8; ++k) {
        std::vector<uint8_t> none;
        ok = g_amReg == AM_REG_HEADER ? g_am.sendStream(0x101u, 0x80000000u + k, none, f.regId)
                                      : g_am.setNotification(0x80000000u + k);
    }
    pthread_mutex_unlock(&g_amMx);
    printf("[Tel] %s: info ids 0x80000000..7 registered (id %u): %s\n", f.name, f.regId, ok ? "sent" : "FAILED");
    if (!ok) return false;
    f.step = 1;                          // held from here on (kTelHeld before the requests)
    telHeldWrite();
    if (!amSend(5, f, true, "RegisterResponses")) { f.step = 0; telHeldWrite(); return false; }
    f.ours = true;
    if (!amSend(2, f, false, "RequestFocus")) {
        amSend(8, f, true, "UnregisterResponses");
        f.step = 0;
        telHeldWrite();
        return false;
    }
    f.at = nowMs();
    return true;
}

static void telFocusDown(TelFocus& f, const char* why) {
    if (f.step == 0 || f.step == 4) return;
    printf("[Tel] %s down (%s)\n", f.name, why);
    amSend(3, f, false, "ReleaseFocus");
    f.step = 4;
    f.at = f.releasedMs = nowMs();
}

// main thread: one focus's progress; returns 1 when it came up now, -1 when it failed now, 0 otherwise
static int telFocusStep(TelFocus& f) {
    const long long now = nowMs();
    if (f.step == 4) {   // releasing: StopAudio or 1.5 s (logged only), then UnregisterResponses
        if (f.stopAudio || now - f.at >= 1500) {
            printf("[Tel] %s released (%s)\n", f.name, f.stopAudio ? "StopAudio" : "no StopAudio in 1.5 s");
            amSend(8, f, true, "UnregisterResponses");
            f.step = 0;
            telHeldWrite();
        }
        return 0;
    }
    if (f.step == 0) {
        if (f.ours && !f.inTable) { f.ours = false; f.goneMs = now; }   // our connection has left the table
        return 0;
    }
    if (f.error) { telFocusDown(f, "ErrorAudio"); return -1; }
    if (f.step == 1) {
        if (f.startAudio) {
            if (!amSend(4, f, false, "MakeAudible")) { telFocusDown(f, "MakeAudible not sent"); return -1; }
            f.step = 2;
            f.at = now;
        } else if (now - f.at >= 3000) { telFocusDown(f, "no StartAudio in 3 s"); return -1; }
    } else if (f.step == 2) {
        if (f.setAudible) {
            f.step = 3;
            printf("[Tel] %s up (connection %03X)\n", f.name, f.source == 0x80 ? 0x093 : 0x090);
            return 1;
        }
        if (now - f.at >= 3000) { telFocusDown(f, "no SetAudible in 3 s"); return -1; }
    }
    return 0;
}

// what nbt_carplay wants now: "ring", "scenario", "call" or "" (none, or it stopped refreshing it)
static std::string telWant() {
    static std::string last;
    static unsigned long counter = ~0ul;
    static long long movedMs = 0;
    static long long emptyMs = 0;       // since when the file reads as nothing after a want
    static bool emptySaid = false;
    char b[48] = "", what[16] = "";
    unsigned long n = 0;
    if (FILE* f = fopen(kTelWant, "r")) {
        if (!fgets(b, sizeof(b), f)) b[0] = 0;
        fclose(f);
    }
    if (sscanf(b, "%15s %lu", what, &n) != 2) what[0] = 0;
    const long long now = nowMs();
    // "nothing" only once it lasts 500 ms (car 2026-12-12): an nbt_carplay that rewrites the file in place could be
    // read between its truncate and its write, and that empty read took the call connection down mid-call (the far
    // end unheard; once the connection did not come back). nbt_carplay now renames a whole file over it; this guards
    // older ones and anything else that reads empty for a moment.
    if (!what[0] && !last.empty()) {
        if (!emptyMs) emptyMs = now;
        if (now - emptyMs < 500) { snprintf(what, sizeof(what), "%s", last.c_str()); n = counter; }
        else if (!emptySaid) { emptySaid = true; printf("[Tel] %s: the want file reads as nothing for 500 ms: as none\n", last.c_str()); }
    } else { emptyMs = 0; emptySaid = false; }
    if (n != counter || what != last) { counter = n; last = what; movedMs = now; }
    if (what[0]) g_telWantN = n;
    if (what[0] && now - movedMs >= 3000) {
        static bool told = false;
        if (!told) { told = true; printf("[Tel] %s: nbt_carplay stopped asking (3 s): as none\n", what); }
        return std::string();
    }
    return what;
}

static bool g_telFailed = false;               // the last want failed: nothing again until it changes

static std::string g_telLast;

// natp's call scenario (the knowledge base's section 4): AddAmxAudioScenario("AmxHandsfree_NAD"), answered 0 within
// 5 s = added; not AmxHandsfreeRefCh_NAD (its echo reference is the external amplifier's return, flat without that
// connection: no echo cancelling). Removed after the call focus is down, only if the add was answered 0 or never
// answered (then it may be set).
static bool g_nadOk = false;                   // answered 0

static long long g_nadAskedMs = 0;

static void nadRemove(const char* why) {
    if (!g_nadHeld) return;
    hfSendScenario(4, kNadScenario, true, why);
    g_nadHeld = g_nadOk = false;
    g_nadAdd = -2;
    telHeldWrite();
}

// main thread, every loop (only in the CarPlay-only call mode)
void telIfNeeded() {
    static unsigned foreignShown = 0;
    const unsigned foreign = g_telForeign;
    if (foreign != foreignShown) {   // kTelForeign for nbt_carplay
        foreignShown = foreign;
        if (foreign) {
            if (FILE* f = fopen(kTelForeign, "w")) { fprintf(f, "%03x\n", foreign); fclose(f); }
            printf("[Tel] foreign telephone connection %03X: everything down, nothing up while it lasts\n", foreign);
        } else {
            unlink(kTelForeign);
            printf("[Tel] the foreign telephone connection is gone\n");
        }
    }
    const bool cleaning = telCleanupStep();
    const std::string want = foreign || cleaning ? std::string() : telWant();
    g_telBusy = !want.empty() || g_telRing.step || g_telCall.step || g_nadHeld;   // callSourceIfNeeded
    if (g_telBusy) g_telBusyMs = nowMs();
    const bool wantCall = want == "call", wantScenario = wantCall || want == "scenario";
    if (want != g_telLast) { g_telLast = want; g_telFailed = false; }
    if (want != "ring") telFocusDown(g_telRing, want.empty() ? "nbt_carplay wants nothing" : "the call instead");
    if (!wantCall) telFocusDown(g_telCall, want.empty() ? "nbt_carplay wants nothing" : "the call is not wanted");
    if (telFocusStep(g_telRing) < 0) g_telFailed = true;
    if (telFocusStep(g_telCall) < 0) g_telFailed = true;
    // the order down: the call focus released and unregistered first, then the scenario
    if (!wantScenario && g_telCall.step == 0) nadRemove("the call path is down");
    if (want == "ring") {
        if (g_telRing.step == 0 && !g_telFailed) {
            if (!telFocusUp(g_telRing)) { printf("[Tel] ring: the audio manager is not there\n"); g_telFailed = true; }
        }
        telHave(g_telFailed ? "ring failed" : g_telRing.step == 3 ? "ring ok" : "ring waiting");
        return;
    }
    if (wantScenario) {
        const long long now = nowMs();
        // after a ring: its focus released and its connection 093 out of the car's table first, or natp's call path
        // stays silent for the whole call (call_after_ring.hpp)
        const bool ringGone = callring::mayStart(g_telRing.step, g_telRing.ours, g_telRing.releasedMs,
                                                 g_telRing.goneMs, now);
        static bool ringWaitSaid = false;
        if (!g_nadHeld && !g_telFailed && g_telRing.step == 0 && !ringGone && !ringWaitSaid) {
            ringWaitSaid = true;
            printf("[Tel] call: the ring's connection 093 is still in the table: natp's call path waits for it\n");
        }
        if (!g_nadHeld && !g_telFailed && ringGone) {
            if (ringWaitSaid)
                printf("[Tel] call: natp's call path asked %lld ms after the ring's release (%s)\n",
                       now - g_telRing.releasedMs, g_telRing.ours ? "093 still in the table: given up" : "093 gone");
            ringWaitSaid = false;
            g_nadHeld = true;            // kTelHeld before the request
            telHeldWrite();
            if (!hfSendScenario(3, kNadScenario, true, "the call path")) {
                printf("[Tel] call: handsfreed is not there\n");
                g_nadHeld = false;
                telHeldWrite();
                g_telFailed = true;
            } else {
                g_nadOk = false;
                g_nadAdd = -1;
                g_nadAskedMs = now;
            }
        }
        if (g_nadHeld && !g_nadOk) {
            const int r = g_nadAdd;
            if (r == 0) {
                g_nadOk = true;
                printf("[Tel] %s added after %lld ms\n", kNadScenario, now - g_nadAskedMs);
            } else if (r > 0 || r < -1) {
                printf("[Tel] %s refused (%d)\n", kNadScenario, r);
                g_nadHeld = false;
                g_telFailed = true;
            } else if (now - g_nadAskedMs >= 5000) {
                printf("[Tel] %s: no answer in 5 s (it may be set: removed on the way down)\n", kNadScenario);
                g_telFailed = true;
            }
        }
        if (wantCall && g_nadOk && g_telCall.step == 0 && !g_telFailed) {
            if (!telFocusUp(g_telCall)) { printf("[Tel] call: the audio manager is not there\n"); g_telFailed = true; }
        }
        if (!wantCall)
            telHave(g_telFailed ? "scenario failed" : g_nadOk ? "scenario ok" : "scenario waiting");
        else
            telHave(g_telFailed ? "call failed" : g_telCall.step == 3 ? "call ok" : "call waiting");
        return;
    }
    if (foreign) {
        char b[24];
        snprintf(b, sizeof(b), "blocked %03x", foreign);   // its counter does not matter: taken as it is
        telHave(b);
    } else if (g_telRing.step == 0 && g_telCall.step == 0 && !g_nadHeld) telHave("none");
}

}  // namespace knob

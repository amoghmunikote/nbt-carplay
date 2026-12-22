// nbt_knob: the car's telephone, and a call that is only on the iPhone
#include "knob.hpp"

namespace knob {

// --- the car's telephone: is a phone connected to it? (2026-12-01) ---
// User 2026-12-01: "no 093 / 090 yet" was no test for "only over CarPlay": a call made from CarPlay by an iPhone that is
// also the car's Bluetooth telephone has none for its first seconds either, and got the CarPlay-only handling. The car's
// telephone itself says whether a phone is connected: HmiMain3D's CPxyTelephone, FBlock 50 (base constructor 0x50,
// inst), at 204E (car 2026-12-01, nbt_key: 50/02 answered from 204E, iDrive gets its statuses there), function 700
// PhoneConnectionStatus, one byte (01 with the iPhone connected over Bluetooth, car 2026-12-01; 00 taken as none, not
// checked). When the iPhone reports a call, nbt_knob asks (Get) instances 01 and 02: any non-zero = a phone is the car's
// telephone (its own call path, iDrive's call screen); all zero or no such instance (error) = the call is only over
// CarPlay; no answer within 1.5 s = not known, nothing done. Another phone as the car's telephone while the iPhone is
// only on CarPlay counts as "a phone" too: then nothing is done for the iPhone's call (not handled).
static volatile int g_telConn[3] = { -1, -1, -1 };   // per instance 1, 2: -1 no answer yet, -2 error (no such instance), else

static long long g_telAskMs = 0;

static bool g_telNotifyAsk = true;

static unsigned g_telNotifyUnit = 0;

// a phone is the car's telephone: any instance non-zero; *known once both instances have answered (or erred)
bool carPhoneConnected(bool* known) {
    *known = g_telConn[1] != -1 && g_telConn[2] != -1;
    return g_telConn[1] > 0 || g_telConn[2] > 0;
}

// the telephone unit's address, learned as the Bluetooth unit's (g_btUnit): 204E until a server message on 50/xx
static volatile unsigned g_telUnit = 0x204E;

void onTelephone(const nbt::most::View& m, void*) {
    if ((m.op == 0xC || m.op == 0xD) && m.src >= 0x2000 && m.src <= 0x2FFF && m.src != g_telUnit) {
        printf("[Tel] the telephone unit is at %04X (50/%02X fkt %03X op %X)\n", m.src, m.inst, (unsigned)m.fkt, m.op);
        g_telUnit = m.src;
    }
    if (m.src != g_telUnit || m.fkt != 0x700 || m.inst < 1 || m.inst > 2) return;
    int val;
    if (m.op == 0xC && m.len >= 1) val = m.data[0];
    else if (m.op == 0xF || m.op == 0x9) val = -2;
    else return;
    const int prevConn = g_telConn[m.inst];
    g_telConn[m.inst] = val;
    if (val != prevConn)
        printf("[Tel] 50/%02X PhoneConnectionStatus: %s %02x\n", m.inst, m.op == 0xC ? "status" : "error",
               m.len >= 1 ? m.data[0] : 0);
}

// main thread: subscribe to 50/01..02 PhoneConnectionStatus on link up
void telStatusIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) { g_telNotifyAsk = true; return; }
    const unsigned unit = g_telUnit;
    const uint16_t me = (uint16_t)most.deviceId();
    if (!me) return;
    if (g_telNotifyAsk || unit != g_telNotifyUnit) {
        g_telNotifyAsk = false;
        g_telNotifyUnit = unit;
        bool ok = true;
        for (uint8_t inst = 1; inst <= 2; ++inst) {
            nbt::most::Msg m;
            m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
            m.dst = (uint16_t)unit; m.src = me; m.fblock = 0x50; m.inst = inst; m.fkt = 0x001; m.opType = 0x0;
            const uint8_t reg[5] = { 0x01, (uint8_t)(me >> 8), (uint8_t)me, 0x07, 0x00 };
            m.data.assign(reg, reg + 5);
            ok = most.send(m) && ok;
            m.fkt = 0x700; m.opType = 0x1; m.data.clear();
            ok = most.send(m) && ok;
        }
        printf("[Tel] PhoneConnectionStatus notification + Get to 50/01..02 at %04X: %s\n", unit, ok ? "sent" : "FAILED");
        return;
    }
}

void telAsk(nbt::most::Client& most) {
    g_telConn[1] = g_telConn[2] = -1;
    g_telAskMs = nowMs();
    for (uint8_t inst = 1; inst <= 2; ++inst) {
        nbt::most::Msg m;
        m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
        m.dst = (uint16_t)g_telUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x50; m.inst = inst; m.fkt = 0x700; m.opType = 0x1;
        const bool ok = most.send(m);
        printf("[Tel] Get 50/%02X PhoneConnectionStatus -> %04X: %s\n", inst, g_telUnit, ok ? "sent" : "FAILED");
    }
}

// 1 only over CarPlay, 0 a phone is connected to the car's telephone, -1 not known (yet)
static int telCpOnly() {
    const int a = g_telConn[1], b = g_telConn[2];
    if (a > 0 || b > 0) return 0;
    const bool late = nowMs() - g_telAskMs >= 1500;
    if (a == -1 && b == -1) return -1;
    if ((a == -1 || b == -1) && !late) return -1;   // one still to come
    return 1;
}

// --- a call only over CarPlay: the source to CarPlay's for it, back afterwards (user 2026-11-30) ---
// When no phone is connected to the car's telephone (above), the iPhone's calls come only over CarPlay: the iPhone
// reports a call (kPhoneCall, from ringing / dialling to the end). Then the source goes to CarPlay's (f6) unless it is
// already, so the call plays in CarPlay's sound; when the call is over, back to the one before (or f6 removed when there
// was none), unless the driver chose another source meanwhile. Car sources left for the call (Bluetooth audio, USB, ...)
// are paused by iDrive itself on the switch, as on any source change (a guess, not checked); the phone is not paused for
// our switch back (onSource's "left" pause).
static bool g_callSwitched = false;            // we switched to CarPlay's source for the call

static int g_sourceBeforeCall = -1;            // the source then (-2 none)

static bool g_phoneSeen = false;               // kPhoneCall seen at the last check

static long long g_callSourceNext = 0;

static long long g_phoneSinceMs = 0;           // when kPhoneCall came

// The CarPlay-only call mode (car 2026-12-03, user: an outgoing call showed the telephone volume briefly, then the
// entertainment volume again): our own 093 / 090 are not the car's call (no nbt-cp-car-call), so the iPhone's call counted
// as "only over CarPlay" and the source went to CarPlay's media source over our call connection. In that mode the
// switch waits: none while a ring / call path is asked for or held (g_telBusy) or within 2 s of it, none in the first
// 4 s of a call (the paths come up within ~2 s); only a call without them (failed: its sound is in CarPlay's media mix,
// which needs CarPlay's source to be heard) switches, as before. Not car-tested.

void callSourceIfNeeded(nbt::most::Client& most) {
    const long long now = nowMs();
    if (now < g_callSourceNext) return;
    g_callSourceNext = now + 200;
    const bool phone = access(kPhoneCall, F_OK) == 0 && sessionRunning();
    if (phone && !g_phoneSeen) { telAsk(most); g_phoneSinceMs = now; }   // a new call: ask the car's telephone
    g_phoneSeen = phone;
    const bool cpOnly = phone && telCpOnly() == 1 && access(NBT_RAM_CAR_CALL, F_OK) != 0;
    if (cpOnly != g_cpOnly) printf("[Call] call only over CarPlay: %s\n", cpOnly ? "yes" : "no");
    g_cpOnly = cpOnly;
    if (cpOnly && !g_callSwitched) {
        if (g_lastSource == (int)g_auxSource || g_lastSource == -1) return;   // on it already / not known yet
        if (g_telMode && (g_telBusy || now - g_telBusyMs < 2000 || now - g_phoneSinceMs < 4000)) {
            static long long told = 0;
            if (g_telBusy && told != g_phoneSinceMs) {
                told = g_phoneSinceMs;
                printf("[Call] CarPlay-only call mode: the call is on our call path, the source stays %02X\n",
                       g_lastSource < 0 ? 0xFF : g_lastSource);
            }
            return;
        }
        g_sourceBeforeCall = g_lastSource;
        g_callSwitched = true;
        printf("[Call] call only over CarPlay: source %02X -> %02X\n", g_lastSource < 0 ? 0xFF : g_lastSource, g_auxSource);
        requestSource(most, g_auxSource);
    } else if (!phone && g_callSwitched) {
        g_callSwitched = false;
        if (g_lastSource != (int)g_auxSource) {
            printf("[Call] call over, source %02X chosen meanwhile: left as it is\n", g_lastSource < 0 ? 0xFF : g_lastSource);
            return;
        }
        g_callBackMs = now;
        if (g_sourceBeforeCall == -2) {
            const unsigned h = connectionCmd(most, 0x054, g_auxSource);
            printf("[Call] call over: no source before, remove %02X (handle %04X)\n", g_auxSource, h);
        } else {
            printf("[Call] call over: back to %02X\n", g_sourceBeforeCall);
            requestSource(most, (unsigned)g_sourceBeforeCall);
        }
    }
}

// main thread: the call connection has stayed gone for 2 s
void callIfNeeded() {
    pthread_mutex_lock(&g_voiceMx);
    if (g_callActive && g_callCpCheckMs && nowMs() >= g_callCpCheckMs) {
        g_callCpCheckMs = 0;
        const int st = mediaState();
        if (access(kPhoneCall, F_OK) == 0) {
            printf("[Call] the iPhone's own call: its music left to the iPhone\n");
        } else if (g_callPause && !g_voicePaused && sessionRunning() && g_lastSource == (int)g_auxSource && st == 2) {
            printf("[Call] another phone's call: pause CarPlay until it is over\n");
            wheelKeyLine(127, 1, "CALL_PAUSE");
            wheelKeyLine(127, 0, "CALL_PAUSE");
            g_callPaused = true;
            g_callCpPaused = true;
        } else {
            printf("[Call] another phone's call, source %02X, phone media state %d: nothing to pause\n",
                   g_lastSource < 0 ? 0xFF : g_lastSource, st);
        }
    }
    if (g_callActive && g_callGoneMs && nowMs() - g_callGoneMs >= 2000)
        callOver();
    pthread_mutex_unlock(&g_voiceMx);
}

}  // namespace knob

// nbt_knob: the NBT's Bluetooth audio off for the iPhone while CarPlay runs
#include "knob.hpp"

namespace knob {

uint8_t g_btUserAddr[6];              // under g_btMx: the driver's choice seen on 54/00 (MOST thread), to be kept

unsigned g_btUserSel = 0;

bool g_btUserNew = false;

long long g_btEnsureAt = 0, g_btEnsureAskMs = 0;   // main thread: btEnsureIfNeeded

bool g_btAudio = true;

unsigned g_btSelOff = 0x01, g_btSelOn = 0x03;

// the CarPlay-only call mode for this boot: /fs/ram3/nbt-cp-bt-mode "off" (boot.sh, from "Maintain Bluetooth")
bool g_telMode = false;

bool telModeOff() {
    char b[8] = "";
    FILE* f = fopen(kBtMode, "r");
    if (!f) return false;
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    fclose(f);
    return !strncmp(b, "off", 3);
}

pthread_mutex_t g_btMx = PTHREAD_MUTEX_INITIALIZER;

// The Bluetooth unit's MOST address is not fixed (car 2026-12-03, a trace: 204B on one boot, 204C on others; the other
// head unit devices shift too). It was 204C here, so on a 204B boot every request went nowhere and every answer was
// dropped ("204C not heard yet"), and the iPhone stayed connected. Now learned from the traffic: a message on 54/00 with
// a server answer (status or result, op C / D; not an error, which any device without 54 may send) comes from the unit, also when it answers iDrive. Until then
// 204C; nothing heard 5 s after the start: one Get of BD_Address to 2040..205F (read only), the one that answers is it.
volatile unsigned g_btUnit = 0x204C;

volatile bool g_btUnitKnown = false;

unsigned g_btHandle = 0;              // under g_btMx: our pending request (0 = none)

int g_btResult = 0;                   // under g_btMx: 1 done, -1 refused, 0 waiting

bool g_btUnitSeen = false;            // under g_btMx: 204C has sent something since the start

// main thread
bool g_btOff = false;                 // Audio is off for g_btOffAddr (done, or taken as already so)

uint8_t g_btOffAddr[6];

bool g_btOn = false;                  // Audio on is still to be done for g_btOnAddr

// The CarPlay-only call mode, Audio left off at the start (car 2026-12-04): the previous drive ended during CarPlay,
// so kBtRestore was still there, and at the start the iPhone was given back to the car's Bluetooth at once (Audio on,
// then BTDConnectAs) while CarPlay was still coming up. The iPhone then
// refused CarPlay's channel over and over, and CarPlay only
// came back after another NBT restart, when the leftover was gone. So at such a start Audio on waits: a CarPlay
// session that comes keeps it off as before and gives it back when it ends; none within 1 min (user 2026-12-04: the
// board is expected to be up by then): given back then,
// unless a phone is the car's telephone by then (the driver connected one in iDrive, maybe with other settings): the
// car's telephone is asked (PhoneConnectionStatus, telAsk) and any connected phone leaves everything as it is (the
// leftover is dropped, nothing sent).
long long g_btOnHoldUntil = 0, g_btHoldAskMs = 0;

uint8_t g_btOnAddr[6];

uint8_t g_btReqAddr[6];

unsigned g_btReqSel = 0;

bool g_btReqOff = false;              // the request turns Audio off (not on)

unsigned g_btOffSel = 0, g_btOnSel = 0;   // the phone's own selection, to go back to (0 = not known: g_btSelOn)

std::vector<uint8_t> g_btList;        // under g_btMx: 204C's last device list (C10)

int g_btFails = 0;

long long g_btSentMs = 0, g_btNextMs = 0;

// BTDConnectAs (C11) / BTDDisconnectAs (C12), "Maintain Bluetooth" unticked only (see above): one request at a time,
// three tries 3 s apart, then given up (logged)
unsigned g_btCdHandle = 0;            // under g_btMx: our pending request (0 = none)

int g_btCdResult = 0;                 // under g_btMx: 1 done, -1 refused, 0 waiting

bool g_btCdWant = false;              // main thread: a request still to be done

unsigned g_btCdFkt = 0, g_btCdMask = 0;

uint8_t g_btCdAddr[6];

int g_btCdTries = 0;

long long g_btCdSentMs = 0, g_btCdNextMs = 0;

// Car 2026-12-03, right after a boot: 204C answered nothing for over a minute ("204C not heard yet"), and the
// disconnect, queued only once the selection 00 was answered (or after a minute without), was not sent while CarPlay
// started: the iPhone stayed connected. Now the disconnect goes out with the selection 00 (g_btDiscDone: answered for
// this session), and is tried every 5 s until 204C answers, 3 minutes at most.
bool g_btDiscDone = false;

bool g_btOwnSeen = false;             // under g_btMx

int g_btOwnAsks = 0;

long long g_btOwnNextMs = 0;

unsigned btNextHandle() {
    static unsigned handle = 0x0100;
    handle = (handle + 1) & 0xFFFF;
    if (handle < 0x0100) handle = 0x0100;                         // keep clear of the HMI's small handles
    return handle;
}

bool parseBtAddr(const char* t, uint8_t a[6]) {
    unsigned v[6];
    if (sscanf(t, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; ++i) { if (v[i] > 0xFF) return false; a[i] = (uint8_t)v[i]; }
    return true;
}

// a selection that makes sense for a phone: something ticked, only the known bits, not both telephones
unsigned btSaneSel(unsigned sel) {
    sel &= 0xFF;
    if (!sel || (sel & ~0x17u) || ((sel & 0x01) && (sel & 0x10))) return 0;
    return sel;
}

// `sel`: the selection after the address, if the file has one ("aa:bb:cc:dd:ee:ff 03"), else 0
bool readBtAddr(const char* path, uint8_t a[6], unsigned* sel) {
    char t[64] = {0};
    FILE* f = fopen(path, "r");
    if (!f) return false;
    const size_t n = fread(t, 1, sizeof(t) - 1, f);
    fclose(f);
    t[n] = 0;
    if (sel) {
        unsigned v = 0;
        *sel = n > 17 && sscanf(t + 17, " %x", &v) == 1 ? btSaneSel(v) : 0;
    }
    return parseBtAddr(t, a);
}

// kBtUser: the phone and the driver's selection ("aa:bb:cc:dd:ee:ff 03"; 00 = nothing ticked, kept as such)
bool readBtUser(uint8_t a[6], unsigned* sel) {
    char t[64] = {0};
    FILE* f = fopen(kBtUser, "r");
    if (!f) return false;
    const size_t n = fread(t, 1, sizeof(t) - 1, f);
    fclose(f);
    t[n] = 0;
    unsigned v = 0;
    if (n <= 17 || sscanf(t + 17, " %x", &v) != 1 || !parseBtAddr(t, a)) return false;
    *sel = v & 0x17;
    return true;
}

void writeBtUser(const uint8_t a[6], unsigned sel, const char* why) {
    uint8_t kept[6];
    unsigned keptSel = 0;
    if (readBtUser(kept, &keptSel) && !memcmp(kept, a, 6) && keptSel == (sel & 0x17)) return;   // no flash write
    if (FILE* f = fopen(kBtUser, "w")) {
        fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x %02x\n", a[0], a[1], a[2], a[3], a[4], a[5], sel & 0x17);
        fclose(f);
    }
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x: the driver's selection %02X kept (%s)\n", a[0], a[1], a[2], a[3], a[4],
           a[5], sel & 0x17, why);
}

// the selection to give the phone back: the driver's (kBtUser), else 03; kBtUser written then
unsigned btUserSelFor(const uint8_t a[6]) {
    uint8_t u[6];
    unsigned sel = 0;
    if (readBtUser(u, &sel) && !memcmp(u, a, 6)) return sel;
    writeBtUser(a, g_btSelOn, "none seen yet: telephone and audio");
    return g_btSelOn;
}

// the phone's selection from 204C's last device list (0: no list, not in it, or not sensible)
unsigned btListSel(const uint8_t a[6]) {
    unsigned sel = 0;
    pthread_mutex_lock(&g_btMx);
    const std::vector<uint8_t> l = g_btList;
    pthread_mutex_unlock(&g_btMx);
    for (size_t i = 0; i + 12 <= l.size(); ++i)
        if (!memcmp(&l[i], a, 6)) {
            const unsigned word = (unsigned)l[i + 10] << 8 | l[i + 11];
            sel = btSaneSel(word);
            printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x in the device list (offset %u): FunctionalSupport %04X -> %s %02X\n",
                   a[0], a[1], a[2], a[3], a[4], a[5], (unsigned)i, word, sel ? "selection" : "NOT taken, back to",
                   sel ? sel : g_btSelOn);
            return sel;
        }
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x: %s, back to %02X afterwards\n", a[0], a[1], a[2], a[3], a[4], a[5],
           l.empty() ? "no device list (C10) seen yet" : "not in the device list", g_btSelOn);
    return 0;
}

void btSend(nbt::most::Client& most, const uint8_t a[6], unsigned sel, bool off) {
    const unsigned handle = btNextHandle();
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = (uint16_t)g_btUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x54; m.inst = 0x00; m.fkt = 0xC13; m.opType = 0x6;
    m.hdrTag = 0xFFFFu;
    const uint8_t d[9] = { (uint8_t)(handle >> 8), (uint8_t)handle, a[0], a[1], a[2], a[3], a[4], a[5], (uint8_t)sel };
    m.data.assign(d, d + 9);
    if (sel != g_btReqSel || off != g_btReqOff || memcmp(a, g_btReqAddr, 6)) g_btFails = 0;   // new, not a retry
    memcpy(g_btReqAddr, a, 6); g_btReqSel = sel; g_btReqOff = off; g_btSentMs = nowMs();
    pthread_mutex_lock(&g_btMx);
    g_btHandle = handle; g_btResult = 0;
    pthread_mutex_unlock(&g_btMx);
    const bool ok = most.send(m);
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x Audio %s%s (selection %02X, handle %04X): %s\n", a[0], a[1], a[2], a[3],
           a[4], a[5], off ? "off" : "on", off && !sel ? ", telephone off" : "", sel, handle, ok ? "sent" : "FAILED");
}

// everything from FBlock 54 inst 00: 204C's answer to our request (ResultAck D {handle}, or an error 9 / F), any
// other message from 204C marks it up; our own request comes back too (op 6): ignored
void onBtUnit(const nbt::most::View& m, void*) {
    if ((m.op == 0xC || m.op == 0xD) && m.src >= 0x2000 && m.src <= 0x2FFF && (!g_btUnitKnown || m.src != g_btUnit)) {
        printf("[BT] the Bluetooth unit is at %04X (54/00 fkt %03X op %X)%s\n", m.src, (unsigned)m.fkt, m.op,
               g_btUnitKnown ? ", moved" : "");
        g_btUnit = m.src;
        g_btUnitKnown = true;
    }
    if (m.op == 0x6 && m.fkt == 0xC13 && m.len >= 9 && g_selfDev && m.src != g_selfDev) {   // iDrive's own (see kBtUser)
        pthread_mutex_lock(&g_btMx);
        memcpy(g_btUserAddr, m.data + 2, 6);
        g_btUserSel = m.data[8];
        g_btUserNew = true;
        pthread_mutex_unlock(&g_btMx);
        printf("[BT] iDrive's device menu (from %04X): %02x:%02x:%02x:%02x:%02x:%02x selection %02X\n", m.src, m.data[2],
               m.data[3], m.data[4], m.data[5], m.data[6], m.data[7], m.data[8]);
        return;
    }
    if (m.src != g_btUnit) return;
    unsigned handle = 0;
    bool ours = false;
    pthread_mutex_lock(&g_btMx);
    g_btUnitSeen = true;
    if (m.fkt == 0xC10 && (m.op == 0xC || m.op == 0xD) && m.len >= 8) {   // the device list, to whoever asked
        if (g_btList.size() != m.len || memcmp(&g_btList[0], m.data, m.len)) {
            g_btList.assign(m.data, m.data + m.len);
            printf("[BT] device list (C10 op %X): %u bytes:", m.op, (unsigned)m.len);
            for (size_t i = 0; i < m.len && i < 48; ++i) printf(" %02x", m.data[i]);
            printf("%s\n", m.len > 48 ? " ..." : "");
        }
    }
    if (m.fkt == 0xC13 && m.len >= 2 && (m.op == 0xD || m.op == 0x9 || m.op == 0xF)) {
        handle = (unsigned)m.data[0] << 8 | m.data[1];
        ours = g_btHandle && handle == g_btHandle && g_btResult == 0;
        if (ours) g_btResult = m.op == 0xD ? 1 : -1;
    }
    if (m.fkt == 0x201 && m.op == 0xC && m.len >= 6 && !g_btOwnSeen) {   // BD_Address: the car's own address
        g_btOwnSeen = true;
        char a[24];
        snprintf(a, sizeof(a), "%02X:%02X:%02X:%02X:%02X:%02X\n", m.data[0], m.data[1], m.data[2], m.data[3], m.data[4],
                 m.data[5]);
        if (FILE* f = fopen(kBtOwn, "w")) { fputs(a, f); fclose(f); }
        char kept[24] = "";
        if (FILE* f = fopen(kBtOwnKept, "r")) { if (!fgets(kept, sizeof(kept), f)) kept[0] = 0; fclose(f); }
        if (strcmp(kept, a)) if (FILE* f = fopen(kBtOwnKept, "w")) { fputs(a, f); fclose(f); }
        printf("[BT] the car's own Bluetooth address %02X:%02X:%02X:%02X:%02X:%02X (for CarPlay's bluetoothIDs)\n",
               m.data[0], m.data[1], m.data[2], m.data[3], m.data[4], m.data[5]);
    }
    if ((m.fkt == 0xC11 || m.fkt == 0xC12) && m.len >= 2 && (m.op == 0xD || m.op == 0x9 || m.op == 0xF)) {
        handle = (unsigned)m.data[0] << 8 | m.data[1];
        ours = g_btCdHandle && handle == g_btCdHandle && g_btCdResult == 0;
        if (ours) g_btCdResult = m.op == 0xD ? 1 : -1;
    }
    pthread_mutex_unlock(&g_btMx);
    if (!ours) return;
    printf("[BT] handle %04X (fkt %03X): %s", handle, (unsigned)m.fkt, m.op == 0xD ? "done" : "refused");
    for (size_t i = 2; i < m.len && i < 9; ++i) printf(" %02x", m.data[i]);
    printf("\n");
}

// main thread: Get 54/00 fkt 201 (BD_Address) from 204C until it answers, every 10 s, six times at most
void btOwnIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) return;
    pthread_mutex_lock(&g_btMx);
    const bool seen = g_btOwnSeen;
    pthread_mutex_unlock(&g_btMx);
    const long long now = nowMs();
    static long long start = 0;
    static bool searched = false, knownBefore = false;
    if (!start) start = now;
    if (g_btUnitKnown && !knownBefore) { knownBefore = true; g_btOwnAsks = 0; g_btOwnNextMs = 0; }   // ask it there
    if (!g_btUnitKnown && !searched && now - start >= 5000) {   // nothing heard: who has 54/00?
        searched = true;
        printf("[BT] nothing from the Bluetooth unit at %04X in 5 s: BD_Address asked at 2040..205F\n", g_btUnit);
        for (unsigned a = 0x2040; a <= 0x205F; ++a) {
            nbt::most::Msg q;
            q.txType = 0; q.varTag = 1; q.varVal = 0; q.hdrTag = 0xFFFFu;
            q.dst = (uint16_t)a; q.src = (uint16_t)most.deviceId(); q.fblock = 0x54; q.inst = 0x00; q.fkt = 0x201;
            q.opType = 0x1;
            most.send(q);
        }
    }
    if (seen || g_btOwnAsks >= 6 || now < g_btOwnNextMs) return;
    ++g_btOwnAsks;
    g_btOwnNextMs = now + 10000;
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
    m.dst = (uint16_t)g_btUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x54; m.inst = 0x00; m.fkt = 0x201; m.opType = 0x1;
    const bool ok = most.send(m);
    printf("[BT] Get 54/00 201 BD_Address -> %04X (%d): %s\n", g_btUnit, g_btOwnAsks, ok ? "sent" : "FAILED");
}

// queue BTDConnectAs (connect true) / BTDDisconnectAs for `a` with the profile bits `mask` (01 telephone, 02 audio)
void btCdQueue(const uint8_t a[6], bool connect, unsigned mask) {
    g_btCdWant = true;
    g_btCdFkt = connect ? 0xC11 : 0xC12;
    g_btCdMask = mask & 0x07;
    memcpy(g_btCdAddr, a, 6);
    g_btCdTries = 0;
    g_btCdNextMs = nowMs() + (connect ? 1000 : 500);   // after the selection has settled
}

// main thread, every loop (after btAudioIfNeeded)
void btCdIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) return;
    const long long now = nowMs();
    pthread_mutex_lock(&g_btMx);
    const unsigned pending = g_btCdHandle;
    const int result = g_btCdResult;
    if (pending && (result || now - g_btCdSentMs >= 3000)) g_btCdHandle = 0;
    pthread_mutex_unlock(&g_btMx);
    const char* what = g_btCdFkt == 0xC11 ? "BTDConnectAs" : "BTDDisconnectAs";
    if (pending) {
        if (!result && now - g_btCdSentMs < 3000) return;
        if (result == 1) {
            if (g_btCdFkt == 0xC12) g_btDiscDone = true;
            g_btCdWant = false;
            return;
        }
        if (++g_btCdTries >= 36) {
            printf("[BT] %s %02X: %s 36 times (3 min), given up\n", what, g_btCdMask, result ? "refused" : "no answer");
            g_btCdWant = false;
            return;
        }
        g_btCdNextMs = now + 2000;   // with the 3 s wait for the answer: every 5 s
    }
    if (!g_btCdWant || now < g_btCdNextMs) return;
    const unsigned handle = btNextHandle();
    const uint8_t* a = g_btCdAddr;
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = (uint16_t)g_btUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x54; m.inst = 0x00; m.fkt = (uint16_t)g_btCdFkt;
    m.opType = 0x6;
    m.hdrTag = 0xFFFFu;
    const uint8_t d[9] = { (uint8_t)(handle >> 8), (uint8_t)handle, a[0], a[1], a[2], a[3], a[4], a[5], (uint8_t)g_btCdMask };
    m.data.assign(d, d + 9);
    pthread_mutex_lock(&g_btMx);
    g_btCdHandle = handle; g_btCdResult = 0;
    pthread_mutex_unlock(&g_btMx);
    g_btCdSentMs = now;
    const bool ok = most.send(m);
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x %s %02X (%s, handle %04X): %s\n", a[0], a[1], a[2], a[3], a[4], a[5],
           what, g_btCdMask, g_btCdFkt == 0xC11 ? "connected: the driver's selection, no phone was the car's telephone" : "Maintain Bluetooth off: disconnected during CarPlay",
           handle, ok ? "sent" : "FAILED");
}

void btWriteMarker(const uint8_t a[6], unsigned sel) {
    uint8_t kept[6];
    unsigned keptSel = 0;
    if (readBtAddr(kBtRestore, kept, &keptSel) && !memcmp(kept, a, 6) && keptSel == sel) return;   // no flash write
    if (FILE* f = fopen(kBtRestore, "w")) {
        if (sel) fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x %02x\n", a[0], a[1], a[2], a[3], a[4], a[5], sel);
        else fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x\n", a[0], a[1], a[2], a[3], a[4], a[5]);
        fclose(f);
    }
}

// the request is over (done, or taken as already so)
void btDone() {
    if (g_telMode) {   // Maintain Bluetooth unticked: disconnected during the session (connected after it: below)
        if (g_btReqOff) {
            if (!g_btDiscDone && !(g_btCdWant && g_btCdFkt == 0xC12)) btCdQueue(g_btReqAddr, false, 0x03);
        } else
            g_btDiscDone = false;   // the session is over: the next one disconnects again
    }
    if (!g_btReqOff) { g_btEnsureAt = nowMs() + 5000; g_btEnsureAskMs = 0; }   // connected if no phone is (see kBtUser)
    if (g_btReqOff) {
        g_btOff = true;
        memcpy(g_btOffAddr, g_btReqAddr, 6);
        if (g_btOn && !memcmp(g_btOnAddr, g_btReqAddr, 6)) g_btOn = false;
    } else {
        if (g_btOn && !memcmp(g_btOnAddr, g_btReqAddr, 6)) g_btOn = false;
        if (g_btOff && !memcmp(g_btOffAddr, g_btReqAddr, 6)) g_btOff = false;
        if (!g_btOff) unlink(kBtRestore);
    }
}

// main thread, every loop
void btAudioIfNeeded(nbt::most::Client& most) {
    if (!g_btAudio || most.state() != nbt::most::kUp) return;
    const long long now = nowMs();
    pthread_mutex_lock(&g_btMx);
    const unsigned pending = g_btHandle;
    const int result = g_btResult;
    const bool seen = g_btUnitSeen;
    if (pending && (result || now - g_btSentMs >= 3000)) g_btHandle = 0;
    pthread_mutex_unlock(&g_btMx);
    if (pending) {
        if (!result && now - g_btSentMs < 3000) return;                     // waiting for the answer
        if (result == 1) { g_btFails = 0; btDone(); }
        else {
            ++g_btFails;
            const bool off = g_btReqOff;
            if ((seen && g_btFails >= 3) || (off && g_btFails >= 12)) {
                printf("[BT] selection %02X: %s %d times, taken as already so\n", g_btReqSel,
                       result ? "refused" : "no answer", g_btFails);
                g_btFails = 0;
                btDone();
            } else {
                printf("[BT] selection %02X: %s, again in 5 s%s\n", g_btReqSel, result ? "refused" : "no answer",
                       seen ? "" : " (204C not heard yet)");
                g_btNextMs = now + 5000;
            }
        }
    }
    if (now < g_btNextMs) return;
    g_btNextMs = now + 500;
    uint8_t want[6];
    if (readBtAddr(kBtOff, want)) {                                         // a CarPlay session for `want`
        if (g_btOff && !memcmp(want, g_btOffAddr, 6)) return;              // off already
        if (g_btOff) {                                                      // another phone first: its Audio back on
            g_btOn = true;
            memcpy(g_btOnAddr, g_btOffAddr, 6);
            g_btOnSel = g_btOffSel;
            g_btOff = false;
        }
        if (g_btOn && memcmp(g_btOnAddr, want, 6)) {
            btSend(most, g_btOnAddr, g_btOnSel ? g_btOnSel : g_btSelOn, false);
            return;
        }
        if (!g_btOn) {                                                      // its own selection, once per session
            btListSel(want);                                                // logged only (see kBtUser)
            g_btOffSel = btUserSelFor(want);
        } else
            g_btOffSel = g_btOnSel;                                         // the same phone, still to go back
        g_btOn = false;                                                     // the same phone: off instead of on
        btWriteMarker(want, g_btOffSel);
        btSend(most, want, g_btSelOff, true);
        if (g_telMode && !g_btDiscDone && !(g_btCdWant && g_btCdFkt == 0xC12))   // with it, not after its answer
            btCdQueue(want, false, 0x03);
        return;
    }
    if (g_btOff) {                                                          // the session is over
        g_btOn = true;
        memcpy(g_btOnAddr, g_btOffAddr, 6);
        g_btOnSel = g_btOffSel;
        g_btOff = false;
        g_btOnHoldUntil = 0;                                                // a session ended: back now
    }
    if (g_btOn && now < g_btOnHoldUntil) return;                            // the start's leftover waits (see above)
    if (g_btOn && g_btOnHoldUntil) {                                        // 1 min, no session: is a phone connected?
        if (!g_btHoldAskMs) { g_btHoldAskMs = now; telAsk(most); return; }
        bool known = false;
        const bool connected = carPhoneConnected(&known);
        if (!known && now - g_btHoldAskMs < 2000) return;                   // the answers are on their way
        g_btOnHoldUntil = 0;
        g_btHoldAskMs = 0;
        if (connected) {
            g_btOn = false;
            unlink(kBtRestore);
            printf("[BT] no CarPlay session after the start's wait, and a phone is the car's telephone: left as it is\n");
            return;
        }
        printf("[BT] no CarPlay session after the start's wait, no phone connected%s: the driver's selection set again\n",
               known ? "" : " (not known)");
    }
    if (g_btOn) btSend(most, g_btOnAddr, g_btOnSel ? g_btOnSel : g_btSelOn, false);
}

// main thread, every loop: after a give-back, the phone of kBtUser connected when no phone is the car's telephone
void btEnsureIfNeeded(nbt::most::Client& most) {
    if (!g_btAudio || most.state() != nbt::most::kUp) return;
    pthread_mutex_lock(&g_btMx);
    const bool userNew = g_btUserNew;
    uint8_t ua[6];
    memcpy(ua, g_btUserAddr, 6);
    const unsigned usel = g_btUserSel;
    g_btUserNew = false;
    pthread_mutex_unlock(&g_btMx);
    if (userNew) {   // the driver's own choice: kept, and the give-back of a session running now goes to it
        writeBtUser(ua, usel, "chosen in iDrive");
        if (g_btOff && !memcmp(g_btOffAddr, ua, 6)) g_btOffSel = usel & 0x17;
        if (g_btOn && !memcmp(g_btOnAddr, ua, 6) && (usel & 0x17)) g_btOnSel = usel & 0x17;
    }
    const long long now = nowMs();
    if (!g_btEnsureAt || now < g_btEnsureAt) return;
    uint8_t tmp[6];
    if (g_btOn || g_btOff) { g_btEnsureAt = now + 2000; return; }        // a give-back / a session holds the phone
    if (g_telMode && readBtAddr(kBtOff, tmp)) { g_btEnsureAt = 0; return; }   // CarPlay-only: disconnected meanwhile
    uint8_t a[6];
    unsigned sel = 0;
    if (!readBtUser(a, &sel)) { g_btEnsureAt = 0; return; }
    if (!(sel & 0x03)) { g_btEnsureAt = 0; printf("[BT] the driver's selection %02X: nothing to connect\n", sel); return; }
    if (!g_btEnsureAskMs) { g_btEnsureAskMs = now; telAsk(most); return; }
    bool known = false;
    const bool connected = carPhoneConnected(&known);
    if (!known && now - g_btEnsureAskMs < 2000) return;                    // the answers are on their way
    g_btEnsureAt = 0;
    g_btEnsureAskMs = 0;
    if (connected) { printf("[BT] a phone is the car's telephone: no connect needed\n"); return; }
    printf("[BT] no phone is the car's telephone%s: %02x:%02x:%02x:%02x:%02x:%02x connected (%02X)\n",
           known ? "" : " (not known)", a[0], a[1], a[2], a[3], a[4], a[5], sel & 0x03);
    btCdQueue(a, true, sel & 0x03);
}

}  // namespace knob

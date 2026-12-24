// nbt_knob: the NBT's Bluetooth audio off for the iPhone while CarPlay runs
#include "knob.hpp"

namespace knob {

// --- CarPlay: the NBT's Bluetooth audio off for the iPhone while CarPlay runs ---
// After a call over the NBT's Bluetooth the iPhone may play music to the NBT's Bluetooth audio (A2DP) instead of
// CarPlay. The iPhone asks for it itself: its AirPlay command disableBluetooth {deviceID: its Bluetooth address}.
// iDrive's device configuration, "Audio" unticked / ticked (car trace 2026-11-27, most-bt.txt): HMI -> 204C FBlock 54
// (Bluetooth, Connectivity's "BTDCustomerSelection") inst 00 fkt C13 op 6 StartResultAck {handle hi, lo, address (6),
// selection}: 01 Audio off, 03 on (telephone + audio); 204C answers ResultAck (D) {handle}, and the phone reconnects
// (its telephone too, a few seconds). It is iDrive's own setting, kept by Connectivity. A selection the phone already
// has is not answered at all (car: Audio on while it was on); so once 204C has been heard since the start,
// three unanswered (or refused) requests count as "already so". Before that (at a start the FBlock may not be up)
// Audio on is tried every 5 s until it is answered or 204C is heard; Audio off gives up after a minute.
// nbt_carplay writes kBtOff (the address) on disableBluetooth, native_service removes it when the session ends. While
// it exists, Audio is off for that address; when it goes, Audio is on again at once. kBtRestore (flash) keeps the
// address while Audio may be off: written only when nbt_knob turns it off (not when it holds that address already),
// removed when it is on again. Left over at a start (the NBT went down during a session): Audio on at once; a CarPlay
// session that comes later turns it off again.
// NBT_BT_AUDIO=0 off; NBT_BT_SEL_OFF / NBT_BT_SEL_ON (hex) the two selections.
// "Maintain Bluetooth" unticked (the CarPlay-only call mode, g_telMode, not car-tested): the selection
// during the session is 00 (telephone and audio unticked) instead of 01, so the car builds no Bluetooth call for the
// iPhone and its calls come only over CarPlay (the ring and call paths). Afterwards the phone's own selection comes
// back as above. Car 2026-12-03: 204C takes 00 ("done"), but the iPhone stays connected. So the phone is also
// disconnected while the session runs, the way iDrive's own device menu does it (HmiMain3D, read 2026-12-03: its
// Bluetooth proxy registers BTDConnectAs as 54/00 fkt C11 and BTDDisconnectAs as C12, next to BTDCustomerSelection
// C13, which is the selection above and car-proven; both take StartResultAck {handle (2), address (6), profiles (1,
// 0..7)}, iDrive passes 1, 2 or 3; 01 telephone, 02 audio as in the selection; 204C answers ResultAck {handle,
// address, profiles}): after the selection 00, BTDDisconnectAs 03; after the phone's own selection is back,
// BTDConnectAs with its telephone / audio bits. CAR-INPUT(bt-sel-00-reconnect): whether the iPhone then stays
// disconnected (or connects again by itself) and comes back afterwards.
// The selection to go back to (not car-tested; from a reader's notes on the decompiled Connectivity, not
// ours): the phone's own, not always 03. 204C's device list (54/00 fkt C10) carries each device's FunctionalSupport,
// a word at its address + 10, big-endian (their car logs), whose bits are the selection's: 01 telephone, 02 audio,
// 04 data services, 10 additional telephone. The last list 204C sent (to anyone) is kept; when Audio goes off, the
// phone's bits from it (if it is there and they make sense) are kept with the address in kBtRestore and set again
// afterwards; else NBT_BT_SEL_ON, as before. Every list is logged (length, the phone's record) to check the offset:
// CAR-INPUT(bt-device-list-offset).
// The driver's own choice (after the CarPlay-only mode and a switch to "Maintain Bluetooth", the
// car's Bluetooth no longer connected to the iPhone at a start, also after connecting it by hand; the device list
// then said selection 01 for it). Our changes reach iDrive's own settings, which iDrive saves when it goes to sleep,
// usually during a CarPlay session (and our "Reboot", a hard reset, saves nothing changed since the last sleep), and
// the selection taken back from the device list could be one of ours left over. Now:
//   - kBtUser (flash) keeps the selection the driver chose for the CarPlay phone: the HMI's own BTDCustomerSelection
//     request on 54/00 (iDrive's device menu; ours never go there), or 03 (telephone + audio) when nbt_knob first
//     changes that phone and none was seen. Every give-back is to that selection.
//   - at every start, both modes: that selection is set again (the CarPlay-only mode after 1 min, as the leftover;
//     "Maintain Bluetooth" after 20 s, after the car's own connecting), unless a phone is the car's telephone by then;
//   - after every give-back (a session's end, a start's): the phone connected (BTDConnectAs, its telephone / audio
//     bits) when no phone is the car's telephone 5 s later (btEnsureIfNeeded; until now only in the CarPlay-only mode,
//     right after the give-back). A CarPlay session that comes drops it again as before.
static const char* const kBtUser = NBT_SET_BT_USER;

static uint8_t g_btUserAddr[6];              // under g_btMx: the driver's choice seen on 54/00 (MOST thread), to be kept

static unsigned g_btUserSel = 0;

static bool g_btUserNew = false;

static long long g_btEnsureAt = 0, g_btEnsureAskMs = 0;   // main thread: btEnsureIfNeeded

static const char* const kBtOff = NBT_RAM_BT_OFF;

bool g_btAudio = true;

unsigned g_btSelOff = 0x01, g_btSelOn = 0x03;

// the CarPlay-only call mode for this boot: /fs/ram3/nbt-cp-bt-mode "off" (boot.sh, from "Maintain Bluetooth")
bool g_telMode = false;

static const char* const kBtMode = NBT_RAM_BT_MODE;

bool telModeOff() {
    char b[8] = "";
    FILE* f = fopen(kBtMode, "r");
    if (!f) return false;
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    fclose(f);
    return !strncmp(b, "off", 3);
}

static pthread_mutex_t g_btMx = PTHREAD_MUTEX_INITIALIZER;

// The Bluetooth unit's MOST address is not fixed (car: a trace: 204B on one boot, 204C on others; the other
// head unit devices shift too). It was 204C here, so on a 204B boot every request went nowhere and every answer was
// dropped ("204C not heard yet"), and the iPhone stayed connected. Now learned from the traffic: a message on 54/00 with
// a server answer (status or result, op C / D; not an error, which any device without 54 may send) comes from the unit, also when it answers iDrive. Until then
// 204C; nothing heard 5 s after the start: one Get of BD_Address to 2040..205F (read only), the one that answers is it.
static volatile unsigned g_btUnit = 0x204C;

static volatile bool g_btUnitKnown = false;

static unsigned g_btHandle = 0;              // under g_btMx: our pending request (0 = none)

static int g_btResult = 0;                   // under g_btMx: 1 done, -1 refused, 0 waiting

static bool g_btUnitSeen = false;            // under g_btMx: 204C has sent something since the start

static long long g_btUnitSeenMs = 0;         // main thread: ... and when that was noticed

// main thread
static bool g_btOff = false;                 // Audio is off for g_btOffAddr (done, or taken as already so)

static uint8_t g_btOffAddr[6];

bool g_btOn = false;                  // Audio on is still to be done for g_btOnAddr

// The CarPlay-only call mode, Audio left off at the start (seen in the car): the previous drive ended during CarPlay,
// so kBtRestore was still there, and at the start the iPhone was given back to the car's Bluetooth at once (Audio on,
// then BTDConnectAs) while CarPlay was still coming up. The iPhone then
// refused CarPlay's channel over and over, and CarPlay only
// came back after another NBT restart, when the leftover was gone. So at such a start Audio on waits: a CarPlay
// session that comes keeps it off as before and gives it back when it ends; none within 1 min (the
// board is expected to be up by then): given back then,
// unless a phone is the car's telephone by then (the driver connected one in iDrive, maybe with other settings): the
// car's telephone is asked (PhoneConnectionStatus, telAsk) and any connected phone leaves everything as it is (the
// leftover is dropped, nothing sent).
//
// Wireless CarPlay comes over the car's own Bluetooth, so it needs the opposite: while nbt_carplay waits for the iPhone
// (NBT_RAM_BT_WAIT) the hold ends as soon as the Bluetooth unit has been heard (some 35 s after a start; a request before
// that is lost). At once after a drive that ended during CarPlay (g_btOnLeftover: the selection may still be 00, and then
// the car does not connect the iPhone itself), also with a phone connected, as that one can be another's; else
// kBtCarFirstMs later, as the car connects the phone itself first. Car 2026-12-22: the unit heard at 35.5 s, the
// selection only sent at 78.4 s. As valinet/nbt-aacp 592d0fe4 and 689ebeca.
long long g_btOnHoldUntil = 0, g_btHoldAskMs = 0;

bool g_btOnLeftover = false;

static const long long kBtCarFirstMs = 5000;   // the car's own connecting (car 2026-12-23: its telephone up after 3.3 s)

static const long long kBtRoundMs = 15000;     // from one connect request to the next while nbt_carplay waits

static bool btCarplayWaits() { return access(NBT_RAM_BT_WAIT, F_OK) == 0; }

static long long g_btEnsureSoon = 0;           // g_btEnsureAt's earlier time, while nbt_carplay waits (0 = none)

static long long g_btConnectedAskMs = 0;       // when the unit last took a BTDConnectAs: it is still connecting then

uint8_t g_btOnAddr[6];

static uint8_t g_btReqAddr[6];

static unsigned g_btReqSel = 0;

static bool g_btReqOff = false;              // the request turns Audio off (not on)

unsigned g_btOffSel = 0, g_btOnSel = 0;   // the phone's own selection, to go back to (0 = not known: g_btSelOn)

static std::vector<uint8_t> g_btList;        // under g_btMx: 204C's last device list (C10)

static int g_btFails = 0;

static long long g_btSentMs = 0, g_btNextMs = 0;

// BTDConnectAs (C11) / BTDDisconnectAs (C12), "Maintain Bluetooth" unticked only (see above): one request at a time,
// three tries 3 s apart, then given up (logged)
static unsigned g_btCdHandle = 0;            // under g_btMx: our pending request (0 = none)

static int g_btCdResult = 0;                 // under g_btMx: 1 done, -1 refused, 0 waiting

static bool g_btCdWant = false;              // main thread: a request still to be done

static unsigned g_btCdFkt = 0, g_btCdMask = 0;

static uint8_t g_btCdAddr[6];

static int g_btCdTries = 0;

static long long g_btCdSentMs = 0, g_btCdNextMs = 0;

// Car 2026-12-03, right after a boot: 204C answered nothing for over a minute ("204C not heard yet"), and the
// disconnect, queued only once the selection 00 was answered (or after a minute without), was not sent while CarPlay
// started: the iPhone stayed connected. Now the disconnect goes out with the selection 00 (g_btDiscDone: answered for
// this session), and is tried every 5 s until 204C answers, 3 minutes at most.
static bool g_btDiscDone = false;

// The car's own Bluetooth address (54/00 fkt 201 BD_Address, a property of 204C: HmiMain3D's Bluetooth proxy registers
// CBD_Address there, read 2026-12-03), "Maintain Bluetooth" unticked only: written to kBtOwn for nbt_carplay, which
// adds it to /info's bluetoothIDs. Car 2026-12-03: the iPhone stayed connected to the car's Bluetooth; it only knew
// the CarPlay link's address as this CarPlay car's, so to the iPhone the car's own Bluetooth was another device.
static const char* const kBtOwn = NBT_RAM_BT_OWN_ADDR;

// the same, kept in the package (car: some boots the iPhone left the car's Bluetooth, some not; CarPlay's
// /info can come before 204C answers, so the address is kept from the first answer on and boot.sh-independent:
// nbt_carplay reads the RAM file, else this one). Rewritten only when it differs.
static const char* const kBtOwnKept = NBT_SET_BT_OWN_ADDR;

static bool g_btOwnSeen = false;             // under g_btMx

static int g_btOwnAsks = 0;

static long long g_btOwnNextMs = 0;

static unsigned btNextHandle() {
    static unsigned handle = 0x0100;
    handle = (handle + 1) & 0xFFFF;
    if (handle < 0x0100) handle = 0x0100;                         // keep clear of the HMI's small handles
    return handle;
}

static bool parseBtAddr(const char* t, uint8_t a[6]) {
    unsigned v[6];
    if (sscanf(t, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; ++i) { if (v[i] > 0xFF) return false; a[i] = (uint8_t)v[i]; }
    return true;
}

// a selection that makes sense for a phone: something ticked, only the known bits, not both telephones
static unsigned btSaneSel(unsigned sel) {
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

static void writeBtUser(const uint8_t a[6], unsigned sel, const char* why) {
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
static unsigned btUserSelFor(const uint8_t a[6]) {
    uint8_t u[6];
    unsigned sel = 0;
    if (readBtUser(u, &sel) && !memcmp(u, a, 6)) return sel;
    writeBtUser(a, g_btSelOn, "none seen yet: telephone and audio");
    return g_btSelOn;
}

// the phone's selection from 204C's last device list (0: no list, not in it, or not sensible)
static unsigned btListSel(const uint8_t a[6]) {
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

static void btSend(nbt::most::Client& most, const uint8_t a[6], unsigned sel, bool off) {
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
    if (!g_btUnitSeen)
        if (FILE* f = fopen(NBT_RAM_BT_UP, "w")) fclose(f);   // native_service: nbt_btlink and nbt_carplay now
    g_btUnitSeen = true;
    if (m.fkt == 0xC10 && (m.op == 0xC || m.op == 0xD) && m.len >= 8) {   // the device list, to whoever asked
        if (g_btList.size() != m.len || memcmp(&g_btList[0], m.data, m.len)) {
            g_btList.assign(m.data, m.data + m.len);
            if (FILE* f = fopen(NBT_RAM_BT_LIST, "wb")) { fwrite(m.data, 1, m.len, f); fclose(f); }   // cp_iap2.c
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

// queue BTDConnectAs (connect true) / BTDDisconnectAs for `a` with the profile bits `mask` (01 telephone, 02 audio). A
// connect that nbt_carplay waits for goes out at once: btEnsureIfNeeded has let the selection settle already
static void btCdQueue(const uint8_t a[6], bool connect, unsigned mask) {
    g_btCdWant = true;
    g_btCdFkt = connect ? 0xC11 : 0xC12;
    g_btCdMask = mask & 0x07;
    memcpy(g_btCdAddr, a, 6);
    g_btCdTries = 0;
    g_btCdNextMs = nowMs() + (!connect ? 500 : btCarplayWaits() ? 0 : 1000);   // after the selection has settled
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
            else g_btConnectedAskMs = now;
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

static void btWriteMarker(const uint8_t a[6], unsigned sel) {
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
static void btDone() {
    if (g_telMode) {   // Maintain Bluetooth unticked: disconnected during the session (connected after it: below)
        if (g_btReqOff) {
            if (!g_btDiscDone && !(g_btCdWant && g_btCdFkt == 0xC12)) btCdQueue(g_btReqAddr, false, 0x03);
        } else
            g_btDiscDone = false;   // the session is over: the next one disconnects again
    }
    if (!g_btReqOff) {   // connected if no phone is (see kBtUser): in 5 s, in 1 s while nbt_carplay waits for it
        g_btEnsureAt = nowMs() + 5000;
        g_btEnsureSoon = nowMs() + 1000;
        // at a start not into the car's own connecting, which begins as the unit comes up (kBtCarFirstMs)
        if (g_btUnitSeenMs && g_btEnsureSoon < g_btUnitSeenMs + kBtCarFirstMs) g_btEnsureSoon = g_btUnitSeenMs + kBtCarFirstMs;
        g_btEnsureAskMs = 0;
    }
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
    if (seen && !g_btUnitSeenMs) g_btUnitSeenMs = now;                      // the Bluetooth unit first heard
    const bool waits = g_btOn && g_btOnHoldUntil && btCarplayWaits();
    const bool over = now >= g_btOnHoldUntil ||
                      (waits && g_btUnitSeenMs && now - g_btUnitSeenMs >= (g_btOnLeftover ? 0 : kBtCarFirstMs));
    if (g_btOn && !over) { g_btHoldAskMs = 0; return; }                     // the start's leftover waits (see above)
    if (g_btOn && g_btOnHoldUntil) {                                        // over, no session: is a phone connected?
        // a leftover that CarPlay waits for goes out whatever the telephone unit says, so it is not waited for (car
        // 2026-12-24: 2 s, the selection only at 39.9 s with the unit heard at 36.4 s)
        const bool anyway = waits && g_btOnLeftover;
        if (!g_btHoldAskMs) { g_btHoldAskMs = now; telAsk(most); if (!anyway) return; }
        bool known = false;
        const bool connected = carPhoneConnected(&known);
        if (!known && !anyway && now - g_btHoldAskMs < 2000) return;        // the answers are on their way
        g_btOnHoldUntil = 0;
        g_btHoldAskMs = 0;
        const char* const why = waits ? "nbt_carplay waits for the iPhone" : "no CarPlay session after the start's wait";
        if (connected && !anyway) {
            g_btOn = false;
            unlink(kBtRestore);
            printf("[BT] %s, and a phone is the car's telephone: left as it is\n", why);
            return;
        }
        printf("[BT] %s, %s%s: the driver's selection set again\n", why,
               connected ? "a phone is the car's telephone (maybe another's)" : "no phone connected",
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
        // another phone's selection is no choice of the CarPlay phone (a friend's, connected in iDrive, would have become
        // it; valinet/nbt-aacp 23fab5a). A new CarPlay phone becomes it at its first session (btUserSelFor)
        uint8_t ka[6];
        unsigned ksel = 0;
        if (!readBtUser(ka, &ksel) || !memcmp(ka, ua, 6)) writeBtUser(ua, usel, "chosen in iDrive");
        if (g_btOff && !memcmp(g_btOffAddr, ua, 6)) g_btOffSel = usel & 0x17;
        if (g_btOn && !memcmp(g_btOnAddr, ua, 6) && (usel & 0x17)) g_btOnSel = usel & 0x17;
    }
    const long long now = nowMs();
    // CarPlay waits for the iPhone on the car's Bluetooth: connected again when no phone is, 5 s after the unit is heard
    // (the car connects it itself first; 15 s until 2026-12-24) and every 15 s, after 2 min every minute (the driver came
    // back to the car, or the first try found the iPhone out of reach). Not on top of a connect request that is still to
    // be answered or was taken less than 15 s ago
    static long long waitsSince = 0, nextRound = 0;
    static bool round = false;
    pthread_mutex_lock(&g_btMx);
    const bool heard = g_btUnitSeen;
    pthread_mutex_unlock(&g_btMx);
    const bool waits = btCarplayWaits();
    if (!waits || !heard) waitsSince = 0;
    else if (!waitsSince) { waitsSince = now; nextRound = now + kBtCarFirstMs; }
    else if (now >= nextRound && !g_btEnsureAt && !g_btCdWant &&
             (!g_btConnectedAskMs || now - g_btConnectedAskMs >= kBtRoundMs)) {
        nextRound = now + (now - waitsSince < 120000 ? kBtRoundMs : 60000);
        g_btEnsureAt = now;
        g_btEnsureAskMs = 0;
        round = true;
    }
    // another phone has the car's Bluetooth (cp_iap2.c, bt_phone): the driver's phone is asked for though a phone is the
    // car's telephone, at once and every 15 s while that phone is held
    static long long otherNext = 0;
    bool other = false;
    if (FILE* f = fopen(NBT_RAM_BT_WAIT, "r")) {
        char w[8] = "";
        other = fgets(w, sizeof(w), f) && !strncmp(w, "other", 5);
        fclose(f);
    }
    if (!other) otherNext = 0;
    else if (now >= otherNext && !g_btCdWant && !g_btOn && !g_btOff) {
        uint8_t a[6];
        unsigned sel = 0;
        if (readBtUser(a, &sel) && (sel & 0x03)) {
            otherNext = now + 15000;
            printf("[BT] another phone has the car's Bluetooth: %02x:%02x:%02x:%02x:%02x:%02x connected (%02X)\n", a[0], a[1],
                   a[2], a[3], a[4], a[5], sel & 0x03);
            btCdQueue(a, true, sel & 0x03);
        }
    }
    if (!g_btEnsureAt || (now < g_btEnsureAt && !(waits && g_btEnsureSoon && now >= g_btEnsureSoon))) return;
    uint8_t tmp[6];
    if (g_btOn || g_btOff) { g_btEnsureAt = now + 2000; g_btEnsureSoon = 0; return; }   // a give-back / a session holds the phone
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
    g_btEnsureSoon = 0;
    g_btEnsureAskMs = 0;
    const bool quiet = round;
    round = false;
    if (connected) { if (!quiet) printf("[BT] a phone is the car's telephone: no connect needed\n"); return; }
    printf("[BT] no phone is the car's telephone%s: %02x:%02x:%02x:%02x:%02x:%02x connected (%02X)\n",
           known ? "" : " (not known)", a[0], a[1], a[2], a[3], a[4], a[5], sel & 0x03);
    btCdQueue(a, true, sel & 0x03);
}

}  // namespace knob

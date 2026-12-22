// nbt_knob: MEDIA / RADIO / TEL / NAV: CarPlay's own apps
#include "knob.hpp"

namespace knob {

// No automatic play while the iPhone has a call (car 2026-12-03, user: CarPlay's music played during a call). In the
// CarPlay-only call mode a call whose path failed plays in CarPlay's media mix, so the source goes to CarPlay's for it
// (callSourceIfNeeded); arriving there, the back-on-AUX resume sent PLAY_PAUSE and the iPhone started its music in the
// middle of the call. Every play nbt_knob sends on its own (AUX_BACK_PLAY, VOICE_RESUME, LISTEN_PLAY, CALL_RESUME)
// asks this first; the driver's own keys are not touched. Music playing before an iPhone call comes back after it
// through nbt_carplay (cp_audio.c, "played again after it if the iPhone does not").
bool noPlayInCall(const char* what) {
    if (access(kPhoneCall, F_OK) != 0) return false;
    printf("[Call] %s: not during the iPhone's call\n", what);
    return true;
}

bool telCallNow() { return g_telMode && access(kPhoneCall, F_OK) == 0; }

bool telModeOn() { return g_telMode; }

// The controller's TEL key, or the PHONE key without a call, in the
// CarPlay-only call mode with CarPlay running (user 2026-12-03): CarPlay's Phone app instead of iDrive's Telephone
// menu, which has no phone here. nbt_carplay asks the iPhone for it (/fs/ram3/nbt-cp-ui, cp_tel.c); iDrive still
// jumps to its Telephone menu, and the plugin takes it off again (nbt-cp-phone-back): CarPlay in front "5", BACK as
// soon as our page loses the focus (iDrive's history goes straight back to CarPlay); hidden "3", MENU, then the show
// request. Not car-tested.
// The buttons that open CarPlay's apps (see onKnob). With a session the key opens the phone's own app at once:
//   - TEL the Phone app (/fs/ram3/nbt-cp-ui, cp_tel.c), NAV and MEDIA / RADIO by the keys 65538 / 65537, which
//     nbt_carplay turns into requestUI maps: / nowplaying: (cp_input.c; carplay.nav-url / carplay.media-url replace them).
// iDrive's RADIO / MEDIA may switch the car's source away from CarPlay: it is then switched back (sourceBackIfNeeded).
// iDrive gets its own copy of the key and jumps to its own screen (emulator 2026-12-06: 0.06 .. 0.21 s for all three;
// NAV in the car ~1.3 s, 2026-11-18). That jump is undone with BACK, so it does not stay in iDrive's history:
//   - our page on screen: the plugin sends BACK as soon as our page loses the focus (kRedirect, at most 3 s old);
//   - our page not on screen: redirectIfNeeded (main thread) waits up to 0.4 s for iDrive's screen to change (its
//     HMIControl GraphicalContext, see g_scr), then BACK (back to where the driver was) and the show request; no change
//     by then (a slow jump, or no screen information): the show request at once, and a later jump is the first case.
// Replaces the 1.2 s wait (TEL with our page hidden) and the 4 s re-take of the focus (NAV). Not car-tested.
static const char* const kRedirect = NBT_RAM_REDIRECT;   // "<key> front|hidden": for the plugin

static RedirectState g_rd = {false, "", 0, 0, 0, 0, false};   // under g_scrMx

static pthread_mutex_t g_scrMx = PTHREAD_MUTEX_INITIALIZER;

// iDrive's current screen: HmiMain3D's HMIControl (FBlock CF) GraphicalContext (200) status {u8 0, u8, u16 state, ...}
// (emulator: main menu 858, our page 65535). One notification registration
// and one Get once the link is up and HMIControl's address is known (the MOST server's registry: the entry for FBlock CF
// on our device, else the first). Under g_scrMx.
static unsigned g_scrAddr = 0, g_scrInst = 0, g_scr = 0, g_scrChanges = 0;

static bool g_scrAsk = true, g_scrKnown = false;

void onScrInfo(uint32_t id, const uint8_t* p, uint32_t len, void*) {
    if (id != 0xC0000001u || len < 4) return;
    const uint32_t n = nbt::most::rdLe32(p);
    const unsigned me = g_selfDev;
    unsigned addr = 0, inst = 0;
    for (uint32_t i = 0; i < n && 4 + i * 4 + 4 <= len; ++i) {
        const unsigned a = nbt::most::rdLe16(p + 4 + i * 4), key = nbt::most::rdLe16(p + 6 + i * 4);
        if ((key >> 8) != 0xCF) continue;
        if (!addr || a == me) { addr = a; inst = key & 0xff; }
    }
    if (!addr) return;
    pthread_mutex_lock(&g_scrMx);
    if (addr != g_scrAddr || inst != g_scrInst) { g_scrAddr = addr; g_scrInst = inst; g_scrAsk = true; }
    pthread_mutex_unlock(&g_scrMx);
}

void onScrStatus(const nbt::most::View& m, void*) {
    if (g_selfDev && m.dst != g_selfDev) return;
    if (m.op != 0xC || m.fkt != 0x200 || m.len < 4) return;
    const unsigned state = (unsigned)(m.data[2] << 8 | m.data[3]);
    pthread_mutex_lock(&g_scrMx);
    if (!g_scrKnown || state != g_scr) ++g_scrChanges;
    g_scrKnown = true;
    g_scr = state;
    pthread_mutex_unlock(&g_scrMx);
}

// main thread: the notification registration and the Get, when the link (again) is up
void screenIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) { pthread_mutex_lock(&g_scrMx); g_scrAsk = true; pthread_mutex_unlock(&g_scrMx); return; }
    pthread_mutex_lock(&g_scrMx);
    const bool ask = g_scrAsk && g_scrAddr && g_selfDev;
    const unsigned addr = g_scrAddr, inst = g_scrInst;
    if (ask) g_scrAsk = false;
    pthread_mutex_unlock(&g_scrMx);
    if (!ask) return;
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = (uint16_t)addr; m.src = g_selfDev; m.fblock = 0xCF; m.inst = (uint8_t)inst; m.hdrTag = 0xFFFFu;
    m.fkt = 0x001; m.opType = 0x0;
    const uint8_t reg[5] = { 0x01, (uint8_t)(g_selfDev >> 8), (uint8_t)g_selfDev, 0x02, 0x00 };
    m.data.assign(reg, reg + 5);
    bool ok = most.send(m);
    m.fkt = 0x200; m.opType = 0x1;
    const uint8_t sel = 0;
    m.data.assign(&sel, &sel + 1);
    ok = most.send(m) && ok;
    printf("[Redirect] iDrive's screen: GraphicalContext notification + Get to CF/%02X at %04X: %s\n", inst, addr,
           ok ? "sent" : "FAILED");
}

long long g_sourceCheckAt = 0;   // see sourceBackIfNeeded

// callback thread: a redirected key (see above); false = not redirected (no session)
bool redirectKey(const char* key, unsigned aaKey) {
    if (!sessionRunning()) return false;
    const bool hidden = access(NBT_RAM_HIDDEN, F_OK) == 0;
    if (aaKey == nbt::CPK_TEL) {
        if (FILE* f = fopen(NBT_RAM_UI, "w")) { fputs("phone\n", f); fclose(f); }
    } else {
        if (aaKey == nbt::CPK_MEDIA && g_lastSource == (int)g_auxSource) g_sourceCheckAt = nowMs() + 1500;
        wheelKeyLine(aaKey, 1, "REDIRECT");
        wheelKeyLine(aaKey, 0, "REDIRECT");
    }
    if (FILE* f = fopen(kRedirect, "w")) { fprintf(f, "%s %s\n", key, hidden ? "hidden" : "front"); fclose(f); }
    pthread_mutex_lock(&g_scrMx);
    if (hidden) {
        g_rd.active = true; g_rd.key = key; g_rd.t0 = nowMs(); g_rd.backSent = false;
        g_rd.changes0 = g_scrChanges; g_rd.s0 = g_scr;
    }
    const bool known = g_scrKnown;
    const unsigned s0 = g_scr;
    pthread_mutex_unlock(&g_scrMx);
    printf("[Redirect] %s: %s's own app; %s\n", key, "CarPlay",
           hidden ? (known ? "our page not on screen: BACK after iDrive's jump, then to the front" :
                             "our page not on screen, iDrive's screen not known: to the front") :
                    "our page on screen: the plugin sends BACK after iDrive's jump");
    if (hidden && known) printf("[Redirect]   iDrive's screen now %u\n", s0);
    return true;
}

void redirectIfNeeded(nbt::most::Client& most) {
    pthread_mutex_lock(&g_scrMx);
    if (!g_rd.active) { pthread_mutex_unlock(&g_scrMx); return; }
    const long long now = nowMs();
    const bool jumped = g_scrKnown && g_scrChanges != g_rd.changes0, back = g_rd.backSent;
    const bool returned = g_scrKnown && g_scr == g_rd.s0;
    const unsigned scr = g_scr;
    bool show = false, sendBack = false;
    if (!back) {
        if (jumped && g_scr != g_rd.s0) { sendBack = true; g_rd.backSent = true; g_rd.backAt = now; }
        else if (now - g_rd.t0 >= 400 || !g_scrKnown) { show = true; g_rd.active = false; }
    } else if (returned || now - g_rd.backAt >= 600) { show = true; g_rd.active = false; }
    const long long age = now - g_rd.t0;
    pthread_mutex_unlock(&g_scrMx);
    if (sendBack) {
        printf("[Redirect] iDrive jumped to screen %u after %lld ms: BACK\n", scr, age);
        sendHmiKey(most, 0x02, "BACK");
    }
    if (show) {
        if (FILE* s = fopen(NBT_RAM_SHOW, "w")) { fputs("redirect", s); fclose(s); }
        printf("[Redirect] to the front (show request) after %lld ms%s\n", age,
               back ? (returned ? ", iDrive back on its screen" : ", 0.6 s after BACK") : (jumped ? "" : ", no jump seen"));
    }
}

bool telPhoneApp(const char* key) {
    if (!g_telMode || !sessionRunning() || !carPlaySession()) return false;
    const bool hidden = access(NBT_RAM_HIDDEN, F_OK) == 0;
    if (FILE* f = fopen(NBT_RAM_UI, "w")) { fputs("phone\n", f); fclose(f); }
    if (FILE* f = fopen(NBT_RAM_PHONE_BACK, "w")) { fputs(hidden ? "3\n" : "5\n", f); fclose(f); }
    printf("[Tel] %s: CarPlay's Phone app (not iDrive's Telephone menu), %s\n", key,
           hidden ? "CarPlay to the front" : "BACK after iDrive's jump");
    return true;
}

}  // namespace knob

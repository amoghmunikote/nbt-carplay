// nbt_knob: the controller's keys
#include "knob.hpp"

namespace knob {

// --- a long BACK on the TerminalUI hold state (2026-11-28) ---
// The hold state is a TerminalUI page in full screen (cp_entry_plugin): iDrive gives it the controller (HmiMain3D
// CTerminalUIState::changeToFullscreeenView registers its view events, changeToNormalView unregisters them). Of the
// hard keys, MENU and BACK no longer reached iDrive (car 2026-11-28; OPTION, COM, MEDIA, NAV, MAP still do).
//   BACK: a short press goes to the phone (sent on the release, press + release), a long one (NBT_BACK_LONG_MS, default
//   700 ms) goes to iDrive instead: the picture hides (nbt-cp-leave, nbt-cp-hidden) and BACK is remembered (user
//   2026-11-28; car 2026-11-28: works).
//   MENU: only the picture hides and the page is left, as before. Sending it again the same way as BACK did not work
//   (car 2026-11-28) and was dropped: still open.
// For a remembered key nbt_knob writes /fs/ram3/nbt-cp-tuikey; the plugin then puts the page back to normal view and
// answers with /fs/ram3/nbt-cp-rekey, on which the same key is sent to iDrive (within 3 s), which acts on it as usual.
static uint8_t g_rekeyBit = 0;          // under g_backMx: the hard key's sensor bit (MENU 01, BACK 02)

static const char* g_rekeyName = "";

static long long g_rekeyAt = 0;

static bool g_rekeyReady = false;       // under g_backMx: the plugin answered (normal view), the key can go

// MENU (2026-11-28, second try): the full screen page keeps it from iDrive too, and iDrive acts on MENU on the press.
// The first try sent MENU again while the driver still held it, and iDrive did nothing (guess: a second press while
// its MENU is still down counts for nothing; BACK, which iDrive acts on at the release, worked the same way). So the
// MENU for iDrive goes only after the driver's MENU is released (or 3 s after the press, if no release comes).
static bool g_menuHeld = false;         // under g_backMx

unsigned g_backLongMs = 700;

static bool g_backHeld = false;         // under g_backMx: the driver's BACK is down on the CarPlay page, not sent yet

static bool g_backLong = false;         // ... and held long enough: it is iDrive's

static long long g_backDownMs = 0;

// "Hold BACK to show" (user 2026-11-28; unticked: hold-back-off in the package, looked at on every press): BACK held
// NBT_BACK_LONG_MS while the picture is not on screen brings CarPlay to the front (show request). iDrive
// acts on BACK only on the release, so the long press is seen first; by then the full screen hold page has the
// controller.
static bool g_backOutHeld = false;      // under g_backMx: BACK down with the picture not on screen

static long long g_backOutDownMs = 0;

static void leaveForIdrive(uint8_t bit, const char* name) {   // with g_backMx held
    g_rekeyBit = bit; g_rekeyName = name; g_rekeyAt = nowMs();
    int fd = open(NBT_RAM_LEAVE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    fd = open(NBT_RAM_HIDDEN, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    fd = open(NBT_RAM_TUIKEY, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

// main thread, every loop: a BACK held long enough becomes iDrive's; the plugin's answer -> the key to iDrive
void tuiKeysIfNeeded(nbt::most::Client& most) {
    pthread_mutex_lock(&g_backMx);
    if (g_backHeld && !g_backLong && nowMs() - g_backDownMs >= (long long)g_backLongMs) {
        g_backLong = true;
        leaveForIdrive(0x02, "BACK");
        pthread_mutex_unlock(&g_backMx);
        printf("[Knob] BACK held %u ms: for iDrive, leave CarPlay\n", g_backLongMs);
    } else if (g_backOutHeld && nowMs() - g_backOutDownMs >= (long long)g_backLongMs) {
        g_backOutHeld = false;
        pthread_mutex_unlock(&g_backMx);
        if (FILE* s = fopen(NBT_RAM_SHOW, "w")) {   // "back": also without a session (user 2026-12-06)
            fputs("back", s);
            fclose(s);
        }
        printf("[Knob] BACK held %u ms: CarPlay to the front (show request)\n", g_backLongMs);
    } else pthread_mutex_unlock(&g_backMx);
    if (unlink(NBT_RAM_REKEY) == 0) {
        pthread_mutex_lock(&g_backMx);
        const bool fresh = g_rekeyBit && nowMs() - g_rekeyAt < 3000;
        if (fresh) g_rekeyReady = true; else g_rekeyBit = 0;
        pthread_mutex_unlock(&g_backMx);
        if (!fresh) printf("[Knob] rekey asked, but no key for iDrive in the last 3 s\n");
    }
    pthread_mutex_lock(&g_backMx);
    if (!g_rekeyReady || (g_rekeyBit == 0x01 && g_menuHeld && nowMs() - g_rekeyAt < 3000)) {
        pthread_mutex_unlock(&g_backMx);
        return;
    }
    const uint8_t bit = g_rekeyBit;
    const char* const name = g_rekeyName;
    g_rekeyReady = false;
    g_rekeyBit = 0;
    pthread_mutex_unlock(&g_backMx);
    sendHmiKey(most, bit, name);
}

// The car's icon (user 2026-12-03): CarPlay's BMW icon (nbt_carplay, requestUI) or the phone's "exit to car"
// (aa_video_capture) writes /fs/ram3/nbt-cp-oem. By default MENU, the way the driver's MENU on our page goes (the
// plugin lets it through the full screen page, then it goes to iDrive: iDrive's menu); with "BMW to favourite 8"
// (Advanced, bmw-to-fav8) favourite button 8, whatever the driver has put there. Not car-tested.
void oemIfNeeded(nbt::most::Client& most) {
    if (unlink(NBT_RAM_OEM) != 0) return;
    if (access(NBT_SET_BMW_TO_FAV8, F_OK) == 0) {
        const uint16_t dst = g_hmiDev, src = g_hmiSrc;
        if (!dst || !src) { printf("[Knob] car icon: favourite 8, but the HMI's address is not known yet\n"); return; }
        printf("[Knob] car icon: favourite 8 (%04X->%04X)\n", src, dst);
        pressFavourite(most, src, dst, 8);
        return;
    }
    pthread_mutex_lock(&g_backMx);
    leaveForIdrive(0x02, "BACK");
    pthread_mutex_unlock(&g_backMx);
    printf("[Knob] car icon: MENU (iDrive's menu)\n");
}

// main thread: one hard key press + release to iDrive, as the controller sends it
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what) {
    pthread_mutex_lock(&g_backMx);
    uint16_t src = g_ccsSrc, dst = g_ccsDst;
    const char* from = "last controller key";
    if (!src || !dst) {
        src = g_hmiSrc; dst = g_hmiDev; from = "periodic C06";
        if (!src || !dst) { src = 0x3002; dst = 0x2021; from = "default"; }
    }
    const bool known = g_counterKnown;
    const uint8_t c1 = nextCounter(g_ccsCounter), c2 = nextCounter(c1);
    g_ccsCounter = c2;
    g_ownC20Until = nowMs() + 1000;
    g_ownKey = bit == 0x01 ? "MENU" : bit == 0x02 ? "BACK" : "?";
    pthread_mutex_unlock(&g_backMx);
    printf("[Knob] %s to iDrive for the HMI plugin (%04X->%04X from the %s, counters %02x %02x%s)\n", what, src, dst, from,
           c1, c2, known ? "" : ", controller silent since boot: ff first");
    if (!known) { most.send(rebaseMsg(src, dst)); usleep(100000); }
    most.send(hardKeyMsg(src, dst, c1, true, bit));
    usleep(100000);
    most.send(hardKeyMsg(src, dst, c2, false, bit));
}

// our own key coming back (see g_e5): from our own device, or within 1 s of sendHmiKey the very key it sent
static bool ownKey(const nbt::car::CcsEvent& ev) {
    if (g_e5.valid && g_selfDev && g_e5.src == g_selfDev) return true;
    return nowMs() < g_ownC20Until && !strcmp(ev.what, g_ownKey);
}

void onKnob(const nbt::car::CcsEvent& ev, void*) {
    char line[48];
    int n;
    // the steering wheel's voice button held (CcsInput sends SEARCH 84, "PTT"): Siri / the Google Assistant, unless
    // "Hold voice button for Siri / Google Assistant" is unticked (Advanced, voice-off; user 2026-12-06): then the long
    // press stays with iDrive's voice control, which sees the button anyway
    if (ev.keycode == nbt::CPK_SEARCH && !strcmp(ev.what, "PTT") &&
        access(NBT_SET_VOICE_OFF, F_OK) == 0) {
        if (ev.down) printf("[Knob] voice button held: for iDrive's voice control (Siri / Assistant unticked)\n");
        return;
    }
    // a key, push or tilt: from the controller only (see g_e5); a hard key's message to the log
    if (ev.kind == 1 && !ev.cancel && strcmp(ev.what, "PTT") && g_e5.valid) {
        if (nbt::car::CcsDecoder::slotByName(ev.what) >= 0) {
            printf("[Knob]   %s %s from E5/%02X %03X op %X %04X->%04X:", ev.what, ev.down ? "down" : "up", g_e5.inst,
                   g_e5.fkt, g_e5.op, g_e5.src, g_e5.dst);
            for (unsigned i = 0; i < g_e5.len && i < sizeof(g_e5.d); ++i) printf(" %02x", g_e5.d[i]);
            printf("\n");
        }
        const int proto = g_e5.fkt == 0xC10 || g_e5.fkt == 0xC20 ? 1 : 2;
        if (g_ctrlProto && !(g_selfDev && g_e5.src == g_selfDev) && (g_e5.src != g_ctrlSrc || proto != g_ctrlProto)) {
            printf("[Knob] %s %s ignored: not the controller's (its knob turns: %04X, %s)\n", ev.what,
                   ev.down ? "down" : "up", g_ctrlSrc, g_ctrlProto == 1 ? "C10" : "C46");
            return;
        }
    }
    // BACK on the CarPlay page: short -> the phone (on the release), long -> iDrive (tuiKeysIfNeeded)
    // BACK elsewhere: iDrive's; held long -> CarPlay to the front ("Hold BACK to show", tuiKeysIfNeeded)
    if (ev.keycode == nbt::CPK_BACK && ev.kind == 1) {
        // our own BACK (sendHmiKey, for the HMI plugin) comes back here too: iDrive's, never the phone's (car
        // 2026-12-03: the plugin's BACK after a call also went to the iPhone as a BACK of the driver's)
        if (ownKey(ev)) {
            printf("[Knob] BACK %s: our own (HMI plugin), not for the phone\n", ev.down ? "down" : "up");
            pthread_mutex_lock(&g_backMx);
            g_backHeld = false;
            pthread_mutex_unlock(&g_backMx);
            return;
        }
        const bool hidden = access(NBT_RAM_HIDDEN, F_OK) == 0;
        // "Hold BACK button to open CarPlay" (user 2026-12-06): with or without a session (without one the
        // page shows its status); the plugin has no menu entry any more, so this is the driver's way in
        const bool mayShow = ev.down && !ev.cancel && hidden &&
                             access(NBT_SET_HOLD_BACK_OFF, F_OK) != 0;
        pthread_mutex_lock(&g_backMx);
        if (mayShow) { g_backOutHeld = true; g_backOutDownMs = nowMs(); }
        else if (!ev.down) g_backOutHeld = false;
        if (ev.down && !ev.cancel && !hidden) {
            g_backHeld = true; g_backLong = false; g_backDownMs = nowMs();
            pthread_mutex_unlock(&g_backMx);
            return;
        }
        if (!ev.down && g_backHeld) {
            const bool wasLong = g_backLong;
            g_backHeld = false;
            pthread_mutex_unlock(&g_backMx);
            if (wasLong || ev.cancel) return;
            // no session (user 2026-12-04: the main page is in full screen without one too, which keeps BACK from
            // iDrive): a short BACK is iDrive's, sent again as a long one is (no phone to take it)
            if (!sessionRunning()) {
                pthread_mutex_lock(&g_backMx);
                leaveForIdrive(0x02, "BACK");
                pthread_mutex_unlock(&g_backMx);
                printf("[Knob] BACK (short), no session: for iDrive\n");
                return;
            }
            wheelKeyLine(nbt::CPK_BACK, 1, "BACK (short)");
            wheelKeyLine(nbt::CPK_BACK, 0, "BACK (short)");
            return;
        }
        pthread_mutex_unlock(&g_backMx);
    }
    if (!ev.keycode && ev.kind == 1 && !ev.down && !strcmp(ev.what, "MENU")) {   // MENU released: iDrive's MENU may go
        pthread_mutex_lock(&g_backMx);
        g_menuHeld = false;
        pthread_mutex_unlock(&g_backMx);
    }
    // our own hard key (sendHmiKey: MENU for iDrive's call screens, the driver's MENU sent again) comes back here too:
    // not the driver's, so no leave (car 2026-12-01: the plugin took it for "the driver chose iDrive" and dropped its
    // show). Only that key (ownKey; car 2026-12-04: the driver's NAV right after our BACK was dropped as ours).
    if (!ev.keycode && ev.kind == 1 && ownKey(ev)) {
        printf("[Knob] %s %s: our own (HMI plugin), not the driver's\n", ev.what, ev.down ? "down" : "up");
        return;
    }
    // With an iPhone connected (see redirectKey) the controller's keys open CarPlay's own apps: MEDIA and RADIO (called
    // COM here) Now Playing, TEL (bit 40, "MAP" in ccs_decoder's names; car 2026-12-03: the key after NAV) the Phone
    // app, NAV the maps app. MENU (iDrive's main menu) and OPTION stay with iDrive.
    if (!ev.keycode && ev.kind == 1 && ev.down && !ev.cancel) {
        if ((!strcmp(ev.what, "MEDIA") || !strcmp(ev.what, "COM")) && redirectKey("MEDIA", nbt::CPK_MEDIA)) return;
        if (!strcmp(ev.what, "MAP") && redirectKey("TEL", nbt::CPK_TEL)) return;
        if (!strcmp(ev.what, "NAV") && redirectKey("NAV", nbt::CPK_NAVIGATION)) return;
    }
    // a hard key that stays with iDrive (MENU, OPTION, COM, MEDIA, NAV, MAP: keycode 0) while CarPlay is on
    // screen: tell the HMI page (cp_entry_plugin) that the driver wants iDrive, so it does not pull the page back
    if (!ev.keycode && ev.kind == 1 && ev.down && !ev.cancel && access(NBT_RAM_HIDDEN, F_OK) != 0) {
        int fd = open(NBT_RAM_LEAVE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        // and hide the picture at once: the plugin only reacts to a focus CHANGE of its hold state, which does not come
        // when the state had already lost the focus (car 2026-11-07: MENU without effect after a while)
        fd = open(NBT_RAM_HIDDEN, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        if (!strcmp(ev.what, "MENU")) {   // the full screen page keeps MENU from iDrive: sent again on its release
            pthread_mutex_lock(&g_backMx);
            leaveForIdrive(0x01, "MENU");
            g_menuHeld = true;
            pthread_mutex_unlock(&g_backMx);
        }
        printf("[Knob] %s: leave CarPlay (iDrive key)\n", ev.what);
        return;
    }
    // the same key while the picture is hidden (car 2026-11-18): a show request may still be pending in the HMI plugin
    // (its retry after an ignored focus event), which must not pull CarPlay back over the iDrive screen chosen now
    if (!ev.keycode && ev.kind == 1 && ev.down && !ev.cancel) {
        int fd = open(NBT_RAM_LEAVE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
    }
    if (!ev.keycode) return;
    const bool release = ev.kind == 1 && !ev.down;
    if (!release && access(NBT_RAM_HIDDEN, F_OK) == 0) {
        printf("[Knob] %s ignored: CarPlay page not on screen\n", ev.what);
        return;
    }
    if (ev.kind == 2) n = snprintf(line, sizeof(line), "R %u %d\n", (unsigned)ev.keycode, ev.delta);
    else n = snprintf(line, sizeof(line), "K %u %d\n", (unsigned)ev.keycode, ev.down ? 1 : 0);
    if (n <= 0 || n >= (int)sizeof(line)) return;
    printf("[Knob->CP] %s %s", ev.what, line);
    forward(line, (size_t)n);
}

}  // namespace knob

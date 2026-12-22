// nbt_knob: the steering wheel roller
#include "knob.hpp"

namespace knob {

// --- steering wheel roller -> media keys (see the header) ---
unsigned wheelKey(const char* name, unsigned dflt) {
    const char* v = getenv(name);
    return v && *v ? (unsigned)strtoul(v, 0, 10) : dflt;
}

unsigned g_wheelUp = 87, g_wheelDown = 88, g_wheelPush = 85;

static bool g_wheelPushDown = false;     // under g_backMx (callback thread and main loop)

static bool g_wheelPushLong = false;     // this press was long (handled), its release does nothing

static long long g_wheelPushDownMs = 0;

int g_pushLongMs = 700;

static uint16_t g_wheelLastFkt = 0;

static uint8_t g_wheelLastVal = 0;

static long long g_wheelLastMs = 0;

void wheelKeyLine(unsigned key, int down, const char* what) {
    char line[48];
    const int n = snprintf(line, sizeof(line), "K %u %d\n", key, down);
    if (n <= 0 || n >= (int)sizeof(line)) return;
    printf("[Wheel->CP] %s %s", what, line);
    forward(line, (size_t)n);
}

unsigned g_auxSource = 0xBB;

int g_lastSource = -1;          // -1 unknown until the first status, -2 no main source (empty table)

bool g_wheelAuxOnly = true;

bool wheelAllowed(const char* what) {
    if (!g_wheelAuxOnly || g_lastSource < 0 || g_lastSource == (int)g_auxSource) return true;
    printf("[Wheel] %s ignored: source %02X is not the CarPlay source %02X\n", what, g_lastSource, g_auxSource);
    return false;
}

static long long g_listUntil = 0;      // roller for iDrive's phone list until then

unsigned g_listHoldMs = 4000;

static bool g_phoneDown = false;

// the iPhone's call is only over CarPlay: no phone connected to the car's telephone (callSourceIfNeeded keeps it)
volatile bool g_cpOnly = false;

// PHONE pressed for the cluster's phone list: the list opens on the release (car 2026-12-03: opened on the press, it
// came ~100 ms before the HMI's "Connect telephone", sent on the release, and the cluster showed the HMI's)
static bool g_phoneListPressed = false;

void onWheel(const nbt::most::View& m, void*) {
    if (m.fkt == 0x512) { onVoiceButton(m); return; }                    // voice button (PTTButton1)
    if (m.fkt == 0x401) { onWheelVolume(m); return; }                    // steering wheel volume + / -
    // phone button (01 pressed, 00 released; a copy per HMI receiver): KEYCODE_HEADSETHOOK 79 for CarPlay, which
    // answers / ends a call over its telephony HID (user 2026-11-27: over iDrive's Bluetooth it took ages). Android
    // Auto drops 79 (allowed_key); iDrive still gets the button
    // The CarPlay-only call mode without a call (2026-12-03): the PHONE key opens the cluster's phone list (kl), the
    // hook key does not go to the iPhone then
    const bool listPhone = m.fkt == 0x400 && telModeOn() && !telCallNow() && sessionRunning() && carPlaySession();
    if (m.fkt == 0x400 && m.len >= 1 && (m.data[0] == 1) != g_phoneDown && m.data[0] <= 1) {
        g_phoneDown = m.data[0] == 1;
        if (!listPhone || !g_phoneDown) wheelKeyLine(79, g_phoneDown ? 1 : 0, "PHONE");
        if (!g_phoneDown && g_phoneListPressed) {
            g_phoneListPressed = false;
            kl::event(kl::kPhone, 0);
            return;
        }
    }
    // A call only over CarPlay (2026-12-01: g_cpOnly, the iPhone reports a call and no phone is connected to the car's
    // telephone, see callSourceIfNeeded): the button answers / ends it over CarPlay (cp_input.c), but iDrive, without a
    // phone of its own, opens its Bluetooth connections page (user 2026-11-30). The HMI plugin brings CarPlay back
    // (/fs/ram3/nbt-cp-phone-back: MENU, then the hold, as after iDrive's call screens), and the roller is not kept
    // for iDrive's phone list.
    // The CarPlay-only call mode (2026-12-03): the iPhone is never the car's phone; during its call the button answers /
    // ends over CarPlay, and iDrive jumps to its Telephone menu: "2" asks the plugin to watch for that and bring
    // CarPlay back (cp_entry_plugin, g_phoneJumpFromMs).
    const bool telCall = telCallNow();
    // The CarPlay-only call mode (user 2026-12-03, car: the PHONE key took iDrive to its empty Telephone menu, also
    // with CarPlay hidden). One press arrives once per HMI receiver: the first one counts.
    //   during the iPhone's call: "6", the plugin's call screen state takes iDrive's jump off again (CallScreen)
    //   no call, CarPlay (user 2026-12-03): the cluster's phone list (recent calls / favourites, kl); with CarPlay in
    //   front "5", the plugin takes iDrive's jump to its Telephone menu off again (BACK). "CALL to CarPlay when BT off"
    //   (CarPlay's Phone app on PHONE) is gone with it.
    if (m.fkt == 0x400 && m.len >= 1 && m.data[0] == 1 && telModeOn() && sessionRunning()) {
        static long long last = 0;
        const long long now = nowMs();
        if (now - last < 500) return;
        last = now;
        if (telCall) {   // the HMI plugin's call screen state decides what to do with iDrive's jump (CallScreen)
            if (FILE* f = fopen(NBT_RAM_PHONE_BACK, "w")) { fputs("6\n", f); fclose(f); }
            printf("[Wheel] phone button during the iPhone's call (answer / end over CarPlay)\n");
            return;
        }
        if (listPhone) {
            g_phoneListPressed = true;   // the list on the release
            if (access(NBT_RAM_HIDDEN, F_OK) != 0)
                if (FILE* f = fopen(NBT_RAM_PHONE_BACK, "w")) { fputs("5\n", f); fclose(f); }
            printf("[Wheel] phone button, no call: the cluster's phone list\n");
            return;
        }
    }
    if (m.fkt == 0x400 && m.len >= 1 && m.data[0] == 1 && (g_cpOnly || telCall) &&
        access(NBT_RAM_HIDDEN, F_OK) != 0) {
        if (access(NBT_RAM_PHONE_BACK, F_OK) != 0) {
            if (FILE* f = fopen(NBT_RAM_PHONE_BACK, "w")) { if (telCall) fputs("2\n", f); fclose(f); }
            printf("[Wheel] phone button, call only over CarPlay: back to CarPlay after iDrive's %s\n",
                   telCall ? "Telephone menu" : "Bluetooth page");
        }
        return;
    }
    if (m.fkt == 0x400 && m.len >= 1 && m.data[0] == 1 && g_listHoldMs) {   // phone button pressed
        const bool copy = g_listUntil - (nowMs() + g_listHoldMs) > -200;   // the same press, once per HMI receiver
        g_listUntil = nowMs() + g_listHoldMs;
        if (!copy) printf("[Wheel] phone button: roller stays with iDrive (phone list) until %u s without a turn\n", g_listHoldMs / 1000);
        return;
    }
    if (m.len < 1 || (m.fkt != 0xC30 && m.fkt != 0xC31)) return;
    const uint8_t v = m.data[0];
    const long long t = nowMs();
    // the same message once per HMI receiver, ~1 ms apart: take the first copy only
    if (m.fkt == g_wheelLastFkt && v == g_wheelLastVal && t - g_wheelLastMs < 40) return;
    g_wheelLastFkt = m.fkt; g_wheelLastVal = v; g_wheelLastMs = t;
    static bool seenC30 = false;
    if (m.fkt == 0xC30 && !seenC30) {
        seenC30 = true;
        printf("[Wheel] first roller status %02x after start: baseline only, no key\n", v);
        return;
    }
    if (nowMs() < g_listUntil) {                                         // scrolling iDrive's phone list
        if (m.fkt == 0xC30) g_listUntil = nowMs() + g_listHoldMs;
        printf("[Wheel] %s %02x: phone list open, not for the phone\n", m.fkt == 0xC30 ? "roller" : "push", v);
        return;
    }
    // one step (up 0x80, down 0x7e) and the short push (on its release) go to the cluster's lists (kl, main thread),
    // which also send the media keys
    if (m.fkt == 0xC30) {
        if (v != 0x80 && v != 0x7e && v != 0x7f) printf("[Wheel] roller value %02x: not one step, ignored\n", v);
        if (v == 0x80 || v == 0x7e) kl::event(kl::kTurn, v == 0x7e ? 1 : -1);
    } else {
        // roller push (car 2026-11-23: 01 pressed, 00 released, 3.4 s apart when held; the roller reports 7f once a
        // second meanwhile). Short: on the release, at once (user 2026-12-03: no double push any more, so no wait for
        // a second one). Held NBT_PUSH_LONG_MS (700): the long push (wheelLongIfNeeded, main thread); its release does
        // nothing then.
        pthread_mutex_lock(&g_backMx);
        if (v == 1 && !g_wheelPushDown) {
            g_wheelPushDown = true;
            g_wheelPushDownMs = t;
            g_wheelPushLong = false;
            pthread_mutex_unlock(&g_backMx);
            return;
        }
        if (v != 0 || !g_wheelPushDown) { pthread_mutex_unlock(&g_backMx); return; }
        g_wheelPushDown = false;
        const bool wasLong = g_wheelPushLong;
        pthread_mutex_unlock(&g_backMx);
        if (!wasLong) kl::event(kl::kPush, 0);
    }
}

// --- long roller push (main thread): the cluster's lists take it (kl: the overlay menu, or recent calls / favourites).
// The short-term average speed it toggled until 2026-12-03 is the overlay menu's first row now.
void wheelLongIfNeeded() {
    pthread_mutex_lock(&g_backMx);
    const bool go = g_wheelPushDown && !g_wheelPushLong && nowMs() - g_wheelPushDownMs >= g_pushLongMs;
    if (go) g_wheelPushLong = true;
    pthread_mutex_unlock(&g_backMx);
    if (go) kl::event(kl::kLong, 0);
}

}  // namespace knob

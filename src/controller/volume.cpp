// nbt_knob: volume, mute and the radio panel's keys
#include "knob.hpp"

namespace knob {

unsigned be16(const uint8_t* p) { return (unsigned)p[0] << 8 | p[1]; }

// Volume (car trace 2026-11-27, nbt_knob --trace: knob right / left, mute, steering wheel + / -). The audio master
// 100F sends the HMI FBlock 20/00 fkt C08 Status, 5 bytes, once per step, also on mute (level 0) and unmute:
//   01 00 LL 00 64   [0] 01 (always in the trace: the entertainment volume, assumed), [1..2] the level, [3..4] 100
//                    (its maximum), big endian; e.g. 0x25 .. 0x32 for 8 steps up
// (C30 to 2011 carries the raw step, 0x16 .. 0x1d.) The keys, for reference: knob 15/0C C01 (02 01 right, 01 01 left,
// 00 00 released), mute 15/0C C04 (01 pressed, 00 released), wheel 15/02 401 (00 00 02 01 up, 00 00 01 01 down).
// During a call (car: a call over CarPlay with the call connection 090) the keys set the telephone volume:
//   01 00 3d 19 64   [3] 19 instead of 00, [4] the maximum (100) alone: read as 16 bits it was 0x1964 = 6500, so the
//                    popup showed "Entertainment" almost empty. So: the level [1..2], the kind [3] (00 entertainment,
//                    19 seen only in calls: the telephone), the maximum [4].
// Each C08 -> one line in /fs/ram3/nbt-cp-volume for nbt_decoder's volume popup: "<n> <level> <max> <muted> <type>"
// (n counts up; type 1 entertainment, 2 telephone, 0x100 + the kind byte for others). Muted: the level 0 within 1 s after the mute key, until a level above 0 (level 0 from turning down is
// not muted). Not in a --trace copy.
static const char* const kVolumeFile = NBT_RAM_VOLUME;

static long long g_muteKeyAt = -100000;

static long long g_volKeyAt = -100000;

static long long g_volKnobHeldAt = -100000;

static long long g_volWheelHeldAt = -100000;

static long long g_telVolAt = -100000;

static bool g_volKnobHeld = false;

static bool g_volWheelHeld = false;

static bool g_muted = false;

// The radio's on / off button is for the media only (2026-12-23). The car mutes with connection 008 next to the source
// (car log: table 00 f3 01 00 08 00), which silences everything, Siri's b8 too; iDrive mutes by building 008 and unmutes
// by removing it (CHmiAudioSink in HmiMain3D, 0x899c618 / 0x899d5c2). So on CarPlay's source a press pauses the phone
// and 008 is removed at once: the media is silent because it is paused, everything else plays. The next press plays
// again; music started any other way just plays, at the car's own volume.
const unsigned kCarMute = 0x008;

static pthread_mutex_t g_muteMx = PTHREAD_MUTEX_INITIALIZER;   // keys and table come on the MOST thread, the rest on main

static unsigned g_mutePresses = 0;   // under g_muteMx: presses not handled yet
static bool g_carMuted = false;      // under g_muteMx: 008 is in the table
static bool g_held = false;          // under g_muteMx: the media is muted by the button

static bool g_mutePaused = false;    // under g_muteMx: the pause is ours

bool takeMutePause() {
    pthread_mutex_lock(&g_muteMx);
    const bool was = g_mutePaused;
    g_mutePaused = false;
    pthread_mutex_unlock(&g_muteMx);
    return was;
}

void carMuteInTable(bool in) {
    pthread_mutex_lock(&g_muteMx);
    g_carMuted = in;
    pthread_mutex_unlock(&g_muteMx);
}

static void mediaKey(unsigned key, const char* what) {
    wheelKeyLine(key, 1, what);
    wheelKeyLine(key, 0, what);
}

// main thread, every loop
void radioMuteIfNeeded(nbt::most::Client& most) {
    static int prev = 0;
    static long long pressAt = -100000, playAt = -100000, liftUntil = 0, removedAt = -100000;
    const long long now = nowMs();
    const int st = mediaState();
    pthread_mutex_lock(&g_muteMx);
    const bool pressed = g_mutePresses != 0, carMuted = g_carMuted;
    bool held = g_held, paused = g_mutePaused;
    g_mutePresses = 0;
    pthread_mutex_unlock(&g_muteMx);
    const bool was = held, wasPaused = paused;
    const bool ours = sessionRunning() && g_lastSource == (int)g_auxSource;
    if (!ours) {
        held = false;   // another source: the button is the car's (the pause goes to the source logic: takeMutePause)
        liftUntil = 0;
    } else if (pressed) {
        pressAt = now;
        liftUntil = now + 3000;
        const bool inCall = g_bmwMicBusy || access(kPhoneCall, F_OK) == 0;
        printf("[Mute] radio button: %s (phone media state %d%s)\n", held ? "media again" : "media muted", st,
               inCall ? ", in a call" : "");
        if (!held) {
            held = true;
            // not paused already (just after our own play the state still reads "paused")
            if (!inCall && (st != 3 || now - playAt < 3000)) { paused = true; mediaKey(127, "MUTE_PAUSE"); }
        } else {
            held = false;
            if (paused && !noPlayInCall("UNMUTE_PLAY")) { playAt = now; mediaKey(126, "UNMUTE_PLAY"); }
            paused = false;
        }
    } else if (st == 2 && prev != 2 && prev != 0 && now - pressAt > 1500 && (held || carMuted)) {
        printf("[Mute] the phone plays while muted: unmute\n");
        held = paused = false;
        liftUntil = now + 3000;
    }
    prev = st;
    pthread_mutex_lock(&g_muteMx);
    if (held != was) g_held = held;
    if (paused != wasPaused) g_mutePaused = paused;
    pthread_mutex_unlock(&g_muteMx);
    if (carMuted && now < liftUntil && now - removedAt > 1000) {
        removedAt = now;
        const unsigned h = connectionCmd(most, 0x054, kCarMute);
        printf("[Mute] lift the car's mute: remove %02X (handle %04X)\n", kCarMute, h);
    }
}

// Steering wheel volume +/- (15/02 401: 00 00 02 01 up, 00 00 01 01 down, 00 00 00 00 released)
void onWheelVolume(const nbt::most::View& m) {
    if (m.len < 2) return;
    const long long now = nowMs();
    bool active = false;
    if (m.len >= 4) active = (m.data[2] == 0x01 || m.data[2] == 0x02) && m.data[3] != 0;
    else {
        for (size_t i = 0; i < m.len; ++i)
            if (m.data[i]) { active = true; break; }
    }
    if (active) {
        g_volKeyAt = now;
        g_volWheelHeld = true;
        g_volWheelHeldAt = now;
    } else if (g_volWheelHeld) {
        g_volWheelHeld = false;
        g_volKeyAt = now;
    }
}

// The radio panel's other keys (discussion 40: its next / previous buttons do nothing with CarPlay): which
// 15/0C function they send is not known yet, so every other function is logged with its bytes, the first 20 messages
// of each (C02 is the favourite keypad, above).
static void logPanelKey(const nbt::most::View& m) {
    static unsigned fkts[16], counts[16];
    static int n = 0;
    int i = 0;
    while (i < n && fkts[i] != m.fkt) ++i;
    if (i == n) {
        if (n == 16) return;
        fkts[n] = m.fkt;
        counts[n++] = 0;
    }
    if (++counts[i] > 20) return;
    char hex[3 * 16 + 1] = "";
    for (size_t k = 0; k < m.len && k < 16; ++k) snprintf(hex + 3 * k, 4, " %02X", m.data[k]);
    printf("[Panel] 15/0C fkt %03X, %u bytes:%s\n", (unsigned)m.fkt, (unsigned)m.len, hex);
}

static void panelSkip(const nbt::most::View& m) {
    static int last = 0;
    const int dir = panel::skip(m.data, m.len, last);
    if (!dir) return;
    const char* const what = dir > 0 ? "PANEL_NEXT" : "PANEL_PREVIOUS";
    if (!panel::toPhone(sessionRunning(), g_lastSource, g_auxSource, kl::callNow())) {
        printf("[Panel] %s: left to iDrive (session %d, source %02X, call %d)\n", what, sessionRunning() ? 1 : 0,
               g_lastSource < 0 ? 0xFF : g_lastSource, kl::callNow() ? 1 : 0);
        return;
    }
    const unsigned key = dir > 0 ? 87 : 88;   // KEYCODE_MEDIA_NEXT / _PREVIOUS
    wheelKeyLine(key, 1, what);
    wheelKeyLine(key, 0, what);
}

// Dashboard volume knob (15/0C C01: 02 01 right, 01 01 left, 00 00 released) and mute button (15/0C C04: 01 pressed)
void onVolKnob(const nbt::most::View& m, void*) {
    if (m.fkt != 0xC01 && m.fkt != 0xC04) logPanelKey(m);
    if (m.fkt == panel::kFkt) { panelSkip(m); return; }
    if (m.len < 1) return;
    const long long now = nowMs();
    if (m.fkt == 0xC04) {
        if (m.data[0] == 0x01) {
            if (now - g_muteKeyAt > 500) {   // the copies for the other receivers are the same press
                pthread_mutex_lock(&g_muteMx);
                ++g_mutePresses;
                pthread_mutex_unlock(&g_muteMx);
            }
            g_muteKeyAt = g_volKeyAt = now;
        }
    } else if (m.fkt == 0xC01) {
        if (m.data[0] == 0x01 || m.data[0] == 0x02) {
            g_volKeyAt = now;
            g_volKnobHeld = true;
            g_volKnobHeldAt = now;
        } else if (m.data[0] == 0x00 && g_volKnobHeld) {
            g_volKnobHeld = false;
            g_volKeyAt = now;
        }
    }
}

void onVolume(const nbt::most::View& m, void*) {
    static unsigned long n = 0, ignored = 0;
    if (m.len < 5) return;
    const long long now = nowMs();
    const unsigned level = be16(m.data + 1), kind = m.data[3], max = m.data[4] ? m.data[4] : 100;
    const unsigned type = kind == 0 ? 1 : kind == 0x19 ? 2 : 0x100 + kind;
    if (level == 0 && now - g_muteKeyAt < 1000) g_muted = true;
    else if (level > 0) g_muted = false;
    // Only show the popup in response to user volume controls (knob, mute, wheel +/-); ignore unsolicited
    // C08 broadcasts that the audio master sends on source switches or prompt/call transitions.
    // Real volume steps arrive within ~150 ms; 100F sends a revert C08 (01 00 entertainment) ~500 ms after
    // telephone volume adjustments (seen in the car), so keep the post-key window tight (350 ms) and suppress
    // entertainment (kind 0) C08 while a telephone call is active or right after a telephone volume step.
    const bool userVol = (now - g_volKeyAt < 350) || (now - g_muteKeyAt < 600) ||
                         (g_volKnobHeld && now - g_volKnobHeldAt < 10000) ||
                         (g_volWheelHeld && now - g_volWheelHeldAt < 10000);
    if (!userVol) {
        if (++ignored <= 20)
            printf("[Volume] %u of %u (%02x %02x: ignored, no volume key)\n", level, max, m.data[0], kind);
        return;
    }
    if (kind == 0 && (g_bmwMicBusy || now - g_telVolAt < 1500)) {
        if (++ignored <= 40)
            printf("[Volume] %u of %u (%02x %02x: ignored, entertainment during call)\n", level, max, m.data[0], kind);
        return;
    }
    if (kind == 0x19) g_telVolAt = now;
    pthread_mutex_lock(&g_muteMx);
    const bool held = g_held && kind == 0;   // the popup says MUTE although the car's mute is lifted
    pthread_mutex_unlock(&g_muteMx);
    char line[64], tmp[64];
    const int k = snprintf(line, sizeof(line), "%lu %u %u %d %u\n", ++n, level, max, g_muted || held ? 1 : 0, type);
    snprintf(tmp, sizeof(tmp), "%s.tmp", kVolumeFile);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    const bool ok = write(fd, line, (size_t)k) == k;
    close(fd);
    if (ok) rename(tmp, kVolumeFile);
    if (n <= 20 || (kind && n <= 200))
        printf("[Volume] %u of %u%s (%02x %02x: %s)\n", level, max, g_muted ? ", muted" : "", m.data[0], kind,
               type == 1 ? "entertainment" : type == 2 ? "telephone" : "other");
}

}  // namespace knob

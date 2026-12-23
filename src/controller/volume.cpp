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

// The mute key (the radio's on / off button) also pauses the phone, and unmuting plays again: muting alone left the
// song running. Only while the car's source is CarPlay's and no call is up, and play only after a pause of ours.
// Both callers (onVolume, onSource) run on the MOST thread.
// Calls, Siri and navigation are never paused or muted by it.
static bool g_mutePaused = false;

static long long g_mutePlayAt = -100000;

bool takeMutePause() {
    const bool was = g_mutePaused;
    g_mutePaused = false;
    return was;
}

// Play while muted: CarPlay's connection is set on again (connectionOn), as iDrive unmutes a source; the car's volume is
// its own, so it comes back at the level it had. NBT_RAM_MEDIA_MUTED tells nbt_carplay, which then plays Siri,
// navigation and calls over b8, past the muted source.
static pthread_mutex_t g_muteMx = PTHREAD_MUTEX_INITIALIZER;   // the keys come on the MOST thread, the play on main

static void setMuted(bool muted) {
    if (muted == g_muted) return;
    g_muted = muted;
    printf("[Mute] the car's media is %s\n", muted ? "muted" : "no longer muted");
    if (!muted) unlink(NBT_RAM_MEDIA_MUTED);
    else if (FILE* f = fopen(NBT_RAM_MEDIA_MUTED, "w")) fclose(f);
}

// main thread, every loop: the phone starts playing while the car's media is muted
void unmuteOnPlayIfNeeded(nbt::most::Client& most) {
    static int prev = 0;
    static long long startedAt = -100000, sentAt = 0;
    const long long now = nowMs();
    const int st = mediaState();
    pthread_mutex_lock(&g_muteMx);
    const long long keyAt = g_muteKeyAt;
    const bool muted = g_muted;
    pthread_mutex_unlock(&g_muteMx);
    // not the "playing" still read right after a mute, before our pause takes
    if (st == 2 && prev != 2 && prev != 0 && now - keyAt > 1500) startedAt = now;
    prev = st;
    if (sentAt && now - sentAt > 2000) {
        if (muted) printf("[Mute] no unmuted volume status 2 s after C05: it may not lift the radio button's mute\n");
        sentAt = 0;
    }
    // up to 3 s for the source to come to CarPlay's (playSwitchIfNeeded)
    if (!muted || st != 2 || now - startedAt > 3000 || g_lastSource != (int)g_auxSource || !sessionRunning()) return;
    if (g_bmwMicBusy || access(kPhoneCall, F_OK) == 0) return;
    startedAt = -100000;
    sentAt = now;
    printf("[Mute] the phone plays while muted: unmute\n");
    pthread_mutex_lock(&g_muteMx);
    g_muteKeyAt = now;          // the popup shows the level coming back
    pthread_mutex_unlock(&g_muteMx);
    g_mutePaused = false;       // it plays already
    connectionOn(most, g_auxSource);
}

static void mutePauseIfNeeded(long long now) {
    if (g_muted == g_mutePaused) return;
    if (g_muted) {
        if (!sessionRunning() || g_lastSource != (int)g_auxSource || g_bmwMicBusy || access(kPhoneCall, F_OK) == 0) return;
        // just after our own play the phone's state still reads "paused"
        if (mediaState() == 3 && now - g_mutePlayAt >= 3000) return;
        g_mutePaused = true;
        wheelKeyLine(127, 1, "MUTE_PAUSE");
        wheelKeyLine(127, 0, "MUTE_PAUSE");
    } else {
        g_mutePaused = false;
        if (!sessionRunning() || noPlayInCall("UNMUTE_PLAY")) return;
        g_mutePlayAt = now;
        wheelKeyLine(126, 1, "UNMUTE_PLAY");
        wheelKeyLine(126, 0, "UNMUTE_PLAY");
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
            pthread_mutex_lock(&g_muteMx);
            g_muteKeyAt = g_volKeyAt = now;
            pthread_mutex_unlock(&g_muteMx);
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
    // Only show the popup in response to user volume controls (knob, mute, wheel +/-); ignore unsolicited
    // C08 broadcasts that the audio master sends on source switches or prompt/call transitions.
    // Real volume steps arrive within ~150 ms; 100F sends a revert C08 (01 00 entertainment) ~500 ms after
    // telephone volume adjustments (seen in the car), so keep the post-key window tight (350 ms) and suppress
    // entertainment (kind 0) C08 while a telephone call is active or right after a telephone volume step.
    const bool userVol = (now - g_volKeyAt < 350) || (now - g_muteKeyAt < 600) ||
                         (g_volKnobHeld && now - g_volKnobHeldAt < 10000) ||
                         (g_volWheelHeld && now - g_volWheelHeldAt < 10000);
    // only the media's level (kind 0) says muted or not. A prompt's or a call's own status is not an unmute.
    if (kind == 0) {
        pthread_mutex_lock(&g_muteMx);
        if (level == 0 && now - g_muteKeyAt < 1000) setMuted(true);
        else if (level > 0 && (userVol || (!g_promptBuilt && !g_bmwMicBusy && access(kPhoneCall, F_OK) != 0)))
            setMuted(false);
        pthread_mutex_unlock(&g_muteMx);
    }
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
    else if (kind == 0) mutePauseIfNeeded(now);
    char line[64], tmp[64];
    const int k = snprintf(line, sizeof(line), "%lu %u %u %d %u\n", ++n, level, max, g_muted ? 1 : 0, type);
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

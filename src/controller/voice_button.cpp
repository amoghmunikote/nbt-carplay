// nbt_knob: BMW's voice control over CarPlay music
#include "knob.hpp"

namespace knob {

// --- BMW's voice control over CarPlay music ---
// A short press of the steering-wheel voice button starts the car's own voice dialog, which mutes the music; the phone
// would keep playing into the mute. While CarPlay's source plays and the phone plays, the short press pauses the
// phone (PLAY_PAUSE), and it plays again when the dialog is over: when CarPlay's source, muted by the dialog's
// interrupting connection (state 04 in the 100E table), plays again (state 00). If the source is not muted within 4 s
// of the press, the dialog did not take the sound and the phone plays again then. Leaving CarPlay's source in the
// meantime drops the resume. A long press stays
// with iDrive: nothing here.
// Calls (pause on a call made / answered in iDrive, play again after it). Car 2026-11-20: a call
// does not mute CarPlay's source with state 04; it adds connection 090 to the 100E table (00 f6 01 00 90 01, then
// 00 f6 00 00 90 00). While 090 (or 093, the second phone's in the same category: a guess) is in the table, the
// phone is paused if it played on CarPlay's source; it plays again when the call connection is gone.
// NBT_CALL_PAUSE=0 off.
bool g_callPause = true;

bool g_callActive = false, g_callPaused = false;   // under g_voiceMx

bool isCallConnection(unsigned id) { return id == 0x090 || id == 0x093; }

static bool g_voiceHeld = false;

// The button as Siri's: CarPlay on screen, "Voice button for Siri" ticked, no call, and the HMI plugin's hook is in
// (it keeps the press from iDrive's voice control while NBT_RAM_PTT_SIRI is fresh: plugin_ptt.cpp). Both sides go by
// that file; we latch it at the press.
static bool g_voiceSiri = false;

static void siriFlag(long long now) {
    static long long at = 0;
    if (now - at < 250) return;
    at = now;
    // the controller's RADIO button, the same way (keys.cpp, plugin_ptt.cpp): CarPlay's while its page is on screen
    if (access(NBT_RAM_RADIO_HOOK, F_OK) == 0 && sessionRunning() && carPlaySession() && access(NBT_RAM_HIDDEN, F_OK) != 0) {
        if (FILE* f = fopen(NBT_RAM_RADIO_OURS, "w")) fclose(f);
    } else {
        unlink(NBT_RAM_RADIO_OURS);
    }
    const bool want = access(NBT_RAM_PTT_HOOK, F_OK) == 0 && access(NBT_SET_VOICE_OFF, F_OK) != 0 && sessionRunning() &&
                      carPlaySession() && access(NBT_RAM_HIDDEN, F_OK) != 0 && access(kPhoneCall, F_OK) != 0 &&
                      !g_callActive;
    if (!want) { unlink(NBT_RAM_PTT_SIRI); return; }
    if (FILE* f = fopen(NBT_RAM_PTT_SIRI, "w")) fclose(f);   // its time: the plugin takes it for 3 s
}

static long long g_voiceDownMs = 0;

bool g_voicePaused = false, g_voiceMuted = false;

static long long g_voicePausedMs = 0;

int g_auxState = -1;            // CarPlay's source in the 100E table: 0 playing, 4 muted, -1 not in it

pthread_mutex_t g_voiceMx = PTHREAD_MUTEX_INITIALIZER;   // the button and the table come on the MOST thread, the timer on main

void voiceResume(const char* why) {
    g_voicePaused = false;
    const int st = mediaState();
    const bool play = sessionRunning() && g_lastSource == (int)g_auxSource && st != 2;
    printf("[Voice] %s: phone media state %d%s\n", why, st, play ? ", play again" : ", nothing to do");
    if (play && !noPlayInCall("VOICE_RESUME")) { wheelKeyLine(85, 1, "VOICE_RESUME"); wheelKeyLine(85, 0, "VOICE_RESUME"); }
}

void onVoiceButton(const nbt::most::View& m) {
    if (m.len < 1) return;
    const uint8_t v = m.data[0];
    const long long t = nowMs();
    if (v == 1) {                                  // pressed (copies for the other receivers: already held)
        if (!g_voiceHeld) {
            g_voiceHeld = true;
            g_voiceDownMs = t;
            g_voiceSiri = access(NBT_RAM_PTT_SIRI, F_OK) == 0;
        }
        return;
    }
    if ((v != 0 && v != 3) || !g_voiceHeld) return; // 2 ignored; a release copy after the first one
    g_voiceHeld = false;
    if (v == 3) return;                            // cancelled
    if (g_voiceSiri) {                             // however long it was held; CarPlay ducks its own music: no pause
        printf("[Voice] press: Siri\n");
        wheelKeyLine(nbt::CPK_SEARCH, 1, "VOICE_SIRI");
        wheelKeyLine(nbt::CPK_SEARCH, 0, "VOICE_SIRI");
        return;
    }
    if (t - g_voiceDownMs >= 750) return;          // held: iDrive's long press, no dialog to pause for
    const int st = mediaState();
    pthread_mutex_lock(&g_voiceMx);
    if (g_voicePaused || !sessionRunning() || g_lastSource != (int)g_auxSource || st != 2) {
        printf("[Voice] short press: BMW voice control (source %02X, phone media state %d: no pause)\n",
               g_lastSource < 0 ? 0xFF : g_lastSource, st);
    } else {
        printf("[Voice] short press: BMW voice control, pause the phone until it is over\n");
        wheelKeyLine(85, 1, "VOICE_PAUSE");
        wheelKeyLine(85, 0, "VOICE_PAUSE");
        g_voicePaused = true;
        g_voiceMuted = g_auxState == 4;
        g_voicePausedMs = t;
    }
    pthread_mutex_unlock(&g_voiceMx);
}

// main thread: the dialog did not mute CarPlay's source within 4 s
void voiceIfNeeded() {
    siriFlag(nowMs());
    pthread_mutex_lock(&g_voiceMx);
    if (g_voicePaused && !g_voiceMuted && nowMs() - g_voicePausedMs > 4000) voiceResume("source not muted within 4 s");
    pthread_mutex_unlock(&g_voiceMx);
}

// Call end (an incoming call paused the music, picking it up played it again; it must stay paused
// until the call is over). Ringing and talking need not be one unbroken connection 090 in the table. So the call ends
// only once the table has had no call connection and no other interrupting connection (not a main source, not our b8)
// for 2 s; the [Source] table lines show what the car did.
long long g_callGoneMs = 0;                    // under g_voiceMx: the call connection left the table (0 = still there)

// CarPlay: the iPhone's own calls are left to the iPhone (it pauses and resumes its music itself);
// only another phone's call on the car's telephone pauses CarPlay's music. Which one it is: the iPhone's call state
// (kPhoneCall) 1.5 s after the call connection came; then the explicit Pause (127, media HID 2), and Play (126) after.
long long g_callCpCheckMs = 0;                 // under g_voiceMx: when to decide (0 = nothing to decide)

bool g_callCpPaused = false;                   // under g_voiceMx: that pause was CarPlay's (Play 126 after, not 85)

// under g_voiceMx: the call is over
void callOver() {
    g_callActive = false;
    g_callGoneMs = 0;
    g_callCpCheckMs = 0;
    unlink(NBT_RAM_CAR_CALL);
    const int st = mediaState();
    if (g_callPaused) {
        g_callPaused = false;
        const bool play = sessionRunning() && g_lastSource == (int)g_auxSource && st != 2;
        const unsigned key = g_callCpPaused ? 126 : 85;
        g_callCpPaused = false;
        printf("[Call] call over: phone media state %d%s\n", st, play ? ", play again" : ", nothing to do");
        if (play && !noPlayInCall("CALL_RESUME")) { wheelKeyLine(key, 1, "CALL_RESUME"); wheelKeyLine(key, 0, "CALL_RESUME"); }
    } else {
        printf("[Call] call over\n");
    }
}

// from onSource: a call connection in the table (call = its id, -1 none); other: another interrupting connection is
// in it (not a main source, not our b8)
void callState(int call, bool other) {
    pthread_mutex_lock(&g_voiceMx);
    if (g_callActive) {
        if (call >= 0 || other) {
            if (g_callGoneMs) printf("[Call] call still on (connection %03X)\n", call >= 0 ? call : 0xfff);
            g_callGoneMs = 0;
        } else if (!g_callGoneMs) {
            g_callGoneMs = nowMs();
            printf("[Call] call connection gone: the call is over if it stays gone for 2 s\n");
        }
        pthread_mutex_unlock(&g_voiceMx);
        return;
    }
    if (call < 0) { pthread_mutex_unlock(&g_voiceMx); return; }
    g_callActive = true;
    g_callGoneMs = 0;
    // the HMI plugin sends iDrive's call screen back while CarPlay was on screen (cp_entry_plugin, kCall)
    if (FILE* cf = fopen(NBT_RAM_CAR_CALL, "w")) fclose(cf);
    const int st = mediaState();
    if (carPlaySession()) {   // the iPhone's own call or another phone's: decided in 1.5 s (callIfNeeded)
        g_callCpCheckMs = nowMs() + 1500;
        printf("[Call] call (connection %03X): CarPlay: the iPhone's own call or another phone's, decided in 1.5 s\n",
               call);
    } else {
        printf("[Call] call (connection %03X), source %02X, phone media state %d: nothing to pause\n", call,
               g_lastSource < 0 ? 0xFF : g_lastSource, st);
    }
    pthread_mutex_unlock(&g_voiceMx);
}

}  // namespace knob

// nbt_knob: Listen to CarPlay, resume on return, open when connected
#include "knob.hpp"

namespace knob {

// "Listen to audio" in the menu (HMI plugin): /fs/ram3/nbt-cp-listen -> the source to the phone's /
// CarPlay's and the phone's music playing (no pause: unlike NAV, the item only ever starts it). The plugin ticks the
// item from kSourceFile and kAuxSourceFile.
static const char* const kListen = NBT_RAM_LISTEN;

void listenIfNeeded(nbt::most::Client& most) {
    if (unlink(kListen) != 0) return;
    if (!sessionRunning()) { printf("[Knob] listen: no session\n"); return; }
    const int st = mediaState();
    const bool onAux = g_lastSource == (int)g_auxSource;
    printf("[Knob] listen: source %02X, phone media state %d\n", g_lastSource < 0 ? 0xFF : g_lastSource, st);
    if (!onAux) {
        requestSource(most, g_auxSource);
        if (st == 2) return;                                       // already playing
        if (g_wePaused && g_auxResume) return;                     // the back-to-AUX resume (onSource) starts it
        g_prevMedia = 2;                                           // our own play: no second switch request
        g_mediaNextCheck = nowMs() + 3000;
    } else if (st == 2) return;                                    // on it and playing: nothing to do
    // never a pause: PLAY 126, the media HID's play (nothing when it already plays; the playback
    // state can be unknown)
    const unsigned key = 126;
    if (noPlayInCall("LISTEN_PLAY")) return;
    wheelKeyLine(key, 1, "LISTEN_PLAY");
    wheelKeyLine(key, 0, "LISTEN_PLAY");
}

// MEDIA / RADIO pressed while CarPlay's sound was on: iDrive takes the source away (the radio starts), so back to
// CarPlay's the moment it does (main loop, every 20 ms), and again if iDrive moves it once more. Meanwhile the phone is
// not paused (onSource), so there is nothing to resume. Still away when the time is up: pause it after all.
void sourceBackIfNeeded(nbt::most::Client& most) {
    static long long askedAt = 0;
    if (!g_sourceBackUntil) return;
    const long long now = nowMs();
    const int s = g_lastSource;
    const bool away = s >= 0 && s != (int)g_auxSource;
    if (now >= g_sourceBackUntil) {
        g_sourceBackUntil = 0;
        if (away) { wheelKeyLine(127, 1, "SOURCE_LEFT_PAUSE"); wheelKeyLine(127, 0, "SOURCE_LEFT_PAUSE"); }
        return;
    }
    if (!away || now - askedAt < 700) return;
    askedAt = now;
    printf("[Source] iDrive's key moved the source to %02X: back to CarPlay's %02X\n", s, g_auxSource);
    requestSource(most, g_auxSource);
}

// "Resume playback when coming back" (Settings, below "Listen to", ticked unless resume-back-off):
// when leaving CarPlay (nbt-cp-hidden created), remember whether the phone was playing on our audio
// source; when coming back (nbt-cp-hidden removed), if it was playing when we left and is no longer playing (for
// example because the driver listened to FM Radio / HDD while in iDrive), switch the car's audio source back to ours
// and resume playback. Not while a call is up, and never resumes a manual pause if the audio source never left ours.
static const char* const kResumeBackOff = NBT_SET_RESUME_BACK_OFF;

static bool g_wasVisible = false;

static bool g_playingWhenLeft = false;

void resumeBackIfNeeded(nbt::most::Client& most) {
    const bool running = sessionRunning();
    if (!running) { g_wasVisible = false; g_playingWhenLeft = false; return; }
    const bool visible = access(NBT_RAM_HIDDEN, F_OK) != 0;
    if (visible == g_wasVisible) return;
    g_wasVisible = visible;
    const long long now = nowMs();
    pthread_mutex_lock(&g_auxMx);
    const bool wePaused = g_wePaused;
    const long long auxLeftMs = g_auxLeftMs;
    pthread_mutex_unlock(&g_auxMx);
    if (!visible) {
        const int st = mediaState();
        g_playingWhenLeft = (g_lastSource == (int)g_auxSource && st == 2) || (wePaused && now - auxLeftMs < 3000);
        return;
    }
    const bool wasPlaying = g_playingWhenLeft;
    g_playingWhenLeft = false;
    if (!wasPlaying || access(kResumeBackOff, F_OK) == 0) return;
    const int st = mediaState();
    const bool onAux = g_lastSource == (int)g_auxSource;
    if (onAux && st == 2) return;
    if (noPlayInCall("RESUME_BACK")) return;
    if (!onAux) {
        printf("[Source] back in %s (was playing when left, source %02X, media %d): resuming\n",
               "CarPlay", g_lastSource < 0 ? 0xFF : g_lastSource, st);
        requestSource(most, g_auxSource);
        if (st == 2) return;
        if (wePaused && g_auxResume) return;   // onSource (AUX_BACK_PLAY) starts it once our source is up
        g_prevMedia = 2;
        g_mediaNextCheck = now + 3000;
        const unsigned key = 126;
        wheelKeyLine(key, 1, "RESUME_BACK");
        wheelKeyLine(key, 0, "RESUME_BACK");
    } else if (wePaused) {
        pthread_mutex_lock(&g_auxMx);
        const bool stillPaused = g_wePaused;
        g_wePaused = false;
        pthread_mutex_unlock(&g_auxMx);
        if (!stillPaused) return;
        printf("[Source] back in %s (was playing when left, media %d): resuming\n",
               "CarPlay", st);
        const unsigned key = 126;
        wheelKeyLine(key, 1, "RESUME_BACK");
        wheelKeyLine(key, 0, "RESUME_BACK");
    }
}

// "Open when connected": 0 never, 1 at startup (the default), 2 always
static int openMode() {
    char b[16] = {0};
    if (FILE* f = fopen(kOpenOnConnect, "r")) {
        if (!fgets(b, sizeof(b), f)) b[0] = 0;
        fclose(f);
    }
    if (!strncmp(b, "never", 5)) return 0;
    if (!strncmp(b, "always", 6)) return 2;
    return 1;
}

// the session's picture is about to come (nbt_carplay's stage, cp_step). "running" is said as soon as the iPhone is on
// Bluetooth, about 12 s before: CarPlay opened then showed iDrive's page without a picture (car 2026-12-22)
static bool pictureComes() {
    char b[64] = {0};
    if (FILE* f = fopen(NBT_RAM_STEP, "r")) {
        if (!fgets(b, sizeof(b), f)) b[0] = 0;
        fclose(f);
    }
    return !strncmp(b, "ready", 5) || strstr(b, "waiting for the picture") != 0;
}

// main thread, every 200 ms: a session that starts (see kSessionDone)
void favouritesIfNeeded(nbt::most::Client& most) {
    const long long now = nowMs();
    if (now < g_favNextCheck) return;
    g_favNextCheck = now + 200;                     // native_service writes "running" as soon as a session starts
    char buf[160];
    FILE* f = fopen(NBT_RAM_STATE, "r");
    if (!f) return;
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    if (!strstr(buf, "state=running")) return;
    const char* sp = strstr(buf, "session=");
    const unsigned session = sp ? (unsigned)strtoul(sp + 8, 0, 10) : 0;
    {
        char d[16] = {0};
        if (FILE* df = fopen(kSessionDone, "r")) {
            if (!fgets(d, sizeof(d), df)) d[0] = 0;
            fclose(df);
        }
        if (d[0] && (unsigned)strtoul(d, 0, 10) == session) return;   // this session was taken already
    }
    if (!pictureComes()) return;
    pthread_mutex_lock(&g_backMx);
    const uint16_t dst = g_hmiDev, src = g_hmiSrc;
    pthread_mutex_unlock(&g_backMx);
    if (g_auxButton && (!dst || !src)) return;                    // HMI address not known yet (favourite only)
    // Decoder mode: brought to the front automatically while iDrive was still starting, nbt_decoder's
    // window got stuck for good (picture up at 22.8, 31.5, 32.0, 33.3 s after boot: stuck; 34.3 s: worked; opened by
    // hand later: always worked). With decoder.mode the show waits until the head unit
    // has run for decoder.showdelay seconds (default 40); the session itself starts as early as before.
    if (access(NBT_RAM_NATIVE_DECODER_MODE, F_OK) == 0) {
        static long long minUp = -1;
        if (minUp < 0) {
            minUp = 40;
            if (FILE* d = fopen(NBT_SET_DECODER_SHOWDELAY, "r")) {
                long v;
                if (fscanf(d, "%ld", &v) == 1 && v >= 0 && v <= 300) minUp = v;
                fclose(d);
            }
        }
        struct timespec up;
        clock_gettime(CLOCK_MONOTONIC, &up);
        if (up.tv_sec < minUp) {
            static bool told = false;
            if (!told) {
                told = true;
                printf("[Knob] session start: decoder mode, waiting until %lld s after boot (now %ld s)\n", minUp,
                       (long)up.tv_sec);
            }
            return;   // checked again in 200 ms
        }
    }
    if (FILE* df = fopen(kSessionDone, "w")) { fprintf(df, "%u\n", session); fclose(df); }
    const bool firstThisBoot = access(kFavDone, F_OK) != 0;
    if (FILE* m = fopen(kFavDone, "w")) fclose(m);
    const int mode = openMode();
    printf("[Knob] session %u starts (%s of this boot), Open when connected: %s\n", session,
           firstThisBoot ? "the first" : "not the first", mode == 0 ? "never" : mode == 2 ? "always" : "at startup");
    if (g_auxButton) {
        printf("[Knob] session running: favourite %u (AUX) %04X->%04X\n", g_auxButton, src, dst);
        pressFavourite(most, src, dst, g_auxButton);
        if (g_cpButton) usleep(1500000);                          // let iDrive switch the source first
    }
    if (access(kResumeOff, F_OK) == 0) printf("[Knob] session start: Resume playback unticked\n");
    else if (access(NBT_RAM_CAR_CALL, F_OK) == 0 || access(kPhoneCall, F_OK) == 0)
        printf("[Knob] session start: a call is up, no Resume playback\n");
    else if (FILE* l = fopen(kListen, "w")) {   // listenIfNeeded: our source, then play
        fclose(l);
        printf("[Knob] session start: Resume playback (our source, then play)\n");
    }
    if (access(kFavOff, F_OK) == 0) { printf("[Knob] session start: manual connection, our page is open already\n"); return; }
    if (g_cpButton && (mode == 2 || (mode == 1 && firstThisBoot))) {
        if (FILE* s = fopen(NBT_RAM_SHOW, "w")) fclose(s);   // the HMI plugin shows the picture (see the header)
        printf("[Knob] session start: CarPlay to the front (show request)\n");
    }
}

}  // namespace knob

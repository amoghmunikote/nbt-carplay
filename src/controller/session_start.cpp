// nbt_knob: when a session starts and ends: favourite button, source switch and restore
#include "knob.hpp"

namespace knob {

// --- AUX source through a favourite button (see the header) ---
uint16_t g_hmiDev = 0, g_hmiSrc = 0;   // from the controller's periodic E5/0F C06: HMI address, controller-side sender

void onE5Periodic(const nbt::most::View& m, void*) {
    pthread_mutex_lock(&g_backMx);
    g_hmiDev = m.dst; g_hmiSrc = m.src;
    pthread_mutex_unlock(&g_backMx);
}

static nbt::most::Msg favMsg(uint16_t src, uint16_t dst, unsigned button, uint8_t v) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;      // vehicle-tested
    m.dst = dst; m.src = src; m.fblock = 0x15; m.inst = 0x0C; m.fkt = 0xC02; m.opType = 0xC; m.hdrTag = 0xFFFFu;
    m.data.assign(8, 0);
    m.data[button - 1] = v;
    return m;
}

unsigned g_auxButton = 7, g_cpButton = 8;

long long g_favNextCheck = 0;

void pressFavourite(nbt::most::Client& most, uint16_t src, uint16_t dst, unsigned button) {
    most.send(favMsg(src, dst, button, 2));
    usleep(110000);
    most.send(favMsg(src, dst, button, 1));
    usleep(60000);
    most.send(favMsg(src, dst, button, 0));
}

// main thread, every 200 ms until done: the service's public state
// --- phone starts playing while the source is not AUX: switch the source to AUX (see the header) ---
bool g_playAux = true;

int g_prevMedia = -1;           // -1 = not read yet (the first read is only the starting point)

long long g_mediaNextCheck = 0;

void playSwitchIfNeeded(nbt::most::Client& most) {
    if (!g_playAux) return;
    const long long now = nowMs();
    if (now < g_mediaNextCheck) return;
    g_mediaNextCheck = now + 200;
    // Google Assistant (2026-11-20): its reply plays over b8 (cp_media_out) without a source switch; a "playing" that
    // starts during the voice session (music asked for) is taken once the session is over
    if (access(kVoice, F_OK) == 0) return;
    const int st = mediaState(), prev = g_prevMedia;
    g_prevMedia = st;
    if (prev < 0 || st != 2 || prev == 2) return;                // only the change to "playing"
    if (g_lastSource == -1 || g_lastSource == (int)g_auxSource || !sessionRunning()) return;   // -2 (no source): switch
    printf("[Source] phone plays while the source is %02X\n", g_lastSource < 0 ? 0xFF : g_lastSource);
    requestSource(most, g_auxSource);
}

// --- "Restore audio source" (Advanced, user 2026-11-29): when a session ends, the source it started on comes back ---
// The main source when a session starts (from 100E's table: radio, Bluetooth, AUX, ... or none) is kept; when that
// session ends while CarPlay's source still plays, nbt_knob switches back to it (053, as to f6), or
// removes CarPlay's source (054) when there was none. A session that drops for less than 5 s and comes back (USB
// reconnect) is the same session. Not when the session started on CarPlay's source already, nor when the driver
// chose another source meanwhile. On by default; unticked: restore-source-off in the package (the plugin's checkbox).
static const char* const kRestoreSourceOff = NBT_SET_RESTORE_SOURCE_OFF;

static bool g_sessionUp = false;               // the last state seen (sessionRunning)

static long long g_sessionDownMs = -100000;    // when it went down (0 while up)

static int g_sourceAtStart = -1;               // the main source when the session started (-1 unknown / nothing to restore)

static long long g_restoreNextCheck = 0;

void restoreSourceIfNeeded(nbt::most::Client& most) {
    const long long now = nowMs();
    if (now < g_restoreNextCheck) return;
    g_restoreNextCheck = now + 500;
    const bool up = sessionRunning();
    if (up && !g_sessionUp) {
        if (now - g_sessionDownMs > 5000) {                       // a new session (not a short drop)
            int at = g_lastSource;
            // already on CarPlay's source through our own switch of the last 3 s (the phone started playing
            // right away): the source before that switch
            if (at == (int)g_auxSource && now - g_ourSourceRequestMs < 3000) at = g_sourceBeforeOurSwitch;
            g_sourceAtStart = at == (int)g_auxSource ? -1 : at;   // -2 none, -1 nothing to do
            printf("[Source] session started on %s\n", g_sourceAtStart == -1 ? "CarPlay's source / unknown" :
                   g_sourceAtStart == -2 ? "no source" : "the source before");
            if (g_sourceAtStart >= 0) printf("[Source] source at session start: %02X\n", g_sourceAtStart);
        }
        g_sessionDownMs = 0;
    } else if (!up && g_sessionUp) {
        g_sessionDownMs = now;
    }
    g_sessionUp = up;
    if (up || g_sessionDownMs == 0 || now - g_sessionDownMs < 5000 || g_sourceAtStart == -1) return;
    const int restore = g_sourceAtStart;
    g_sourceAtStart = -1;                                          // once per session
    if (access(kRestoreSourceOff, F_OK) == 0) return;
    if (g_lastSource != (int)g_auxSource) {
        printf("[Source] session over, source %02X is not the phone's: nothing to restore\n",
               g_lastSource < 0 ? 0xFF : g_lastSource);
        return;
    }
    if (restore == -2) {
        const unsigned h = connectionCmd(most, 0x054, g_auxSource);
        printf("[Source] session over: no source before, remove %02X (handle %04X)\n", g_auxSource, h);
    } else {
        printf("[Source] session over: back to %02X\n", restore);
        requestSource(most, (unsigned)restore);
    }
}

}  // namespace knob

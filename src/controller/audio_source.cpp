// nbt_knob: the car's audio source: pause and resume, prompts, source changes
#include "knob.hpp"

namespace knob {

static bool requestSourceNow(nbt::most::Client& most, unsigned source);

// --- pause / resume CarPlay when the audio source leaves / returns to AUX (see the header) ---
bool g_auxPause = true, g_auxResume = true;

bool g_wePaused = false;        // the last pause came from us (resume only then)

long long g_auxLeftMs = -100000; // when onSource paused on source leave (under g_auxMx)

pthread_mutex_t g_auxMx = PTHREAD_MUTEX_INITIALIZER;

bool sessionRunning() {
    char buf[160];
    FILE* f = fopen(NBT_RAM_STATE, "r");
    if (!f) return false;
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "state=running") != 0;
}

// the session is CarPlay's (native_service's kind= line)
bool carPlaySession() {
    char buf[160];
    FILE* f = fopen(NBT_RAM_STATE, "r");
    if (!f) return false;
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "kind=carplay") != 0;
}

int mediaState() {   // 2 = playing, 3 = paused, 0 = unknown
    FILE* f = fopen(NBT_RAM_MEDIA, "r");
    if (!f) return 0;
    int st = 0;
    if (fscanf(f, "%d", &st) != 1) st = 0;
    fclose(f);
    return st;
}

// registers (set) / clears our notification for the source status with the source master 100E
bool sourceNotification(nbt::most::Client& most, bool set) {
    const uint16_t me = (uint16_t)most.deviceId();
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = 0x100E; m.src = me; m.fblock = 0x03; m.inst = 0x00; m.fkt = 0x001; m.opType = 0x0; m.hdrTag = 0xFFFFu;
    const uint8_t d[5] = { (uint8_t)(set ? 0x01 : 0x02), (uint8_t)(me >> 8), (uint8_t)me, 0x0C, 0x03 };
    m.data.assign(d, d + 5);
    const bool ok = most.send(m);
    printf("[Source] notification %s for %04X at 100E: %s\n", set ? "set" : "cleared", me, ok ? "sent" : "FAILED");
    return ok;
}

long long g_ourSourceRequestMs = -100000;   // our own switch request: the AUX that follows is not the driver's

long long g_callBackMs = -100000;          // our switch back after a call only over CarPlay: no "left" pause for it

int g_sourceBeforeOurSwitch = -1;          // the main source when we last switched to the phone's (Restore audio source)

bool g_auxOpensCp = true;

static unsigned nextHandle() {
    static unsigned handle = 0x0100;
    handle = (handle + 1) & 0xFFFF;
    if (handle < 0x0100) handle = 0x0100;                         // keep clear of the HMI's small handles
    return handle;
}

static unsigned g_activityHandle = 0;     // handle of our last C05, for its result's log line

// ConnectionMaster C05, a connection on (1) or off (0): what iDrive itself sends to mute or unmute a source
// (CHmiAudioSink::muteAudioSource in HmiMain3D, 0x899c692 -> 0x8b831b4): op 6, data {handle hi, lo, connection hi, lo,
// on}. Not a toggle. Whether it also lifts the radio button's mute is not known from a car.
bool connectionOn(nbt::most::Client& most, unsigned conn) {
    g_activityHandle = nextHandle();
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = 0x100E; m.src = (uint16_t)most.deviceId(); m.fblock = 0x03; m.inst = 0x00; m.fkt = 0xC05; m.opType = 0x6;
    m.hdrTag = 0xFFFFu;
    const uint8_t d[5] = { (uint8_t)(g_activityHandle >> 8), (uint8_t)g_activityHandle, (uint8_t)(conn >> 8),
                           (uint8_t)conn, 0x01 };
    m.data.assign(d, d + 5);
    const bool ok = most.send(m);
    printf("[Mute] connection %02X on (C05, handle %04X): %s\n", conn, g_activityHandle, ok ? "sent" : "FAILED");
    return ok;
}

// one ConnectionMaster command to 100E (seen in the car): fkt 053 BuildHighSyncConnection / 054 Remove..., op 6
// StartResultAck, data {handle hi, lo, connection hi, lo}. Returns the handle (0 = not sent).
unsigned connectionCmd(nbt::most::Client& most, unsigned fkt, unsigned conn) {
    const unsigned handle = nextHandle();
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = 0x100E; m.src = (uint16_t)most.deviceId(); m.fblock = 0x03; m.inst = 0x00; m.fkt = (uint16_t)fkt; m.opType = 0x6;
    m.hdrTag = 0xFFFFu;
    const uint8_t d[4] = { (uint8_t)(handle >> 8), (uint8_t)handle, (uint8_t)(conn >> 8), (uint8_t)conn };
    m.data.assign(d, d + 4);
    return most.send(m) ? handle : 0;
}

// asks the source master 100E to switch to `source` (ConnectionMaster 053, see the header). Our own source f3 (since
// 2026-12-06) shares io-amp input_multich_0 with Music Collection (HDD) / CD / USB, so the sound writer only opens
// input_multich_0 while f3 is active or kOutWant exists. Asking for f3 touches kOutWant and waits for kOutOpen (at most
// 3 s) before sending 053, then clears kOutWant once C03 confirms f3 (or leaves f3 / times out).
static const char* const kOutOpen = NBT_RAM_OUT_OPEN;

static pthread_mutex_t g_outWantMx = PTHREAD_MUTEX_INITIALIZER;

static long long g_auxPendingSince = 0;

static long long g_outWantSince = 0;

static void clearOutWant() {
    pthread_mutex_lock(&g_outWantMx);
    const bool had = g_auxPendingSince != 0 || g_outWantSince != 0;
    g_auxPendingSince = 0;
    g_outWantSince = 0;
    pthread_mutex_unlock(&g_outWantMx);
    if (had || access(kOutWant, F_OK) == 0) unlink(kOutWant);
}

bool requestSource(nbt::most::Client& most, unsigned source) {
    if (source == g_auxSource && g_auxSource == 0xF3) {
        if (FILE* f = fopen(kOutWant, "w")) fclose(f);
        pthread_mutex_lock(&g_outWantMx);
        g_outWantSince = nowMs();
        if (access(kOutOpen, F_OK) != 0) {
            const bool first = g_auxPendingSince == 0;
            if (first) g_auxPendingSince = g_outWantSince;
            pthread_mutex_unlock(&g_outWantMx);
            if (first) printf("[Source] switch to %02X waits for the sound output to open\n", source);
            return true;
        }
        g_auxPendingSince = 0;
        pthread_mutex_unlock(&g_outWantMx);
        return requestSourceNow(most, source);
    }
    clearOutWant();
    return requestSourceNow(most, source);
}

void auxPendingIfNeeded(nbt::most::Client& most) {
    const long long now = nowMs();
    bool fire = false, open = false, expireWant = false;
    pthread_mutex_lock(&g_outWantMx);
    if (g_auxPendingSince) {
        open = access(kOutOpen, F_OK) == 0;
        if (open || now - g_auxPendingSince >= 3000) {
            g_auxPendingSince = 0;
            fire = true;
        }
    }
    if (g_outWantSince && now - g_outWantSince >= 3000) {
        g_outWantSince = 0;
        expireWant = true;
    }
    pthread_mutex_unlock(&g_outWantMx);
    if (fire) {
        if (!open) printf("[Source] the sound output did not open within 3 s: asking for %02X anyway\n", g_auxSource);
        requestSourceNow(most, g_auxSource);
    }
    if (expireWant) unlink(kOutWant);
}

static bool requestSourceNow(nbt::most::Client& most, unsigned source) {
    g_ourSourceRequestMs = nowMs();
    if (source == g_auxSource && g_lastSource != (int)g_auxSource) g_sourceBeforeOurSwitch = g_lastSource;
    const unsigned handle = connectionCmd(most, 0x053, source);
    printf("[Source] switch to %02X requested (handle %04X): %s\n", source, handle, handle ? "sent" : "FAILED");
    return handle != 0;
}

static const char* const kPromptReq = NBT_RAM_PROMPT;

unsigned g_promptConn = 0xB8;      // NBT_PROMPT_CONN (0 = off)

bool g_promptBuilt = false;        // our b8 is up or requested

static unsigned g_promptHandle = 0;       // handle of our b8 build

static long long g_promptNext = 0;

static const char* const kMicOpen = NBT_RAM_MIC_OPEN;

static bool g_voiceMute = false;

void promptRouteIfNeeded(nbt::most::Client& most) {
    if (!g_promptConn) return;
    const long long now = nowMs();
    if (now < g_promptNext) return;
    g_promptNext = now + 50;
    const bool voice = (access(kVoice, F_OK) == 0 || access(kMicOpen, F_OK) == 0) && g_lastSource >= 0 &&
                       g_lastSource != (int)g_auxSource && sessionRunning();
    if (voice != g_voiceMute) {
        g_voiceMute = voice;
        if (voice) printf("[Prompt] Google Assistant while the source is %02X: mute it (%02X)\n", g_lastSource, g_promptConn);
        else printf("[Prompt] Google Assistant over\n");
    }
    const bool want = (access(kPromptReq, F_OK) == 0 || voice) && sessionRunning();
    if (want && !g_promptBuilt) {
        unlink(kPromptReady);
        g_promptHandle = connectionCmd(most, 0x053, g_promptConn);
        g_promptBuilt = true;
        printf("[Prompt] CarPlay prompt: build %02X (handle %04X)\n", g_promptConn, g_promptHandle);
    } else if (!want && g_promptBuilt) {
        const unsigned h = connectionCmd(most, 0x054, g_promptConn);
        g_promptBuilt = false;
        g_promptHandle = 0;
        unlink(kPromptReady);
        printf("[Prompt] prompt over: remove %02X (handle %04X)\n", g_promptConn, h);
    }
}

// 100E's answer to our build / remove: ResultAck (D) or ErrorAck (9, "06 nn" = parameter nn wrong, 42 not available)
void onSourceResult(const nbt::most::View& m, void*) {
    if ((m.fkt != 0x053 && m.fkt != 0x054 && m.fkt != 0xC05) || m.len < 2 || m.data[0] == 0x00) return;  // handles below 0x0100: the HMI's
    const unsigned handle = (unsigned)m.data[0] << 8 | m.data[1];
    if (m.fkt == 0xC05 && handle != g_activityHandle) return;          // the HMI's own
    printf("[Source] %s handle %04X: %s", m.fkt == 0x053 ? "build" : m.fkt == 0x054 ? "remove" : "on", handle,
           m.op == 0xD ? "done" : m.op == 0x9 || m.op == 0xF ? "ERROR" : "?");
    for (size_t i = 2; i < m.len && i < 8; ++i) printf(" %02x", m.data[i]);
    printf("\n");
    if (m.fkt == 0x053 && handle == g_promptHandle && g_promptBuilt && m.op == 0xD) {
        if (FILE* f = fopen(kPromptReady, "w")) fclose(f);
    }
}

// from onSource: CarPlay's source muted / playing again / gone; other = the first connection in the table that is
// not a main source, -1 none
static void voiceSourceState(int auxState, int other, const nbt::most::View& m) {
    pthread_mutex_lock(&g_voiceMx);
    if (auxState == g_auxState) { pthread_mutex_unlock(&g_voiceMx); return; }
    printf("[Voice] CarPlay source %02X: %s", g_auxSource,
           auxState == 0 ? "playing" : auxState == 4 ? "muted (interrupting connection)" : auxState < 0 ? "not in the table" : "other state");
    if (other >= 0) printf(", other connection %03X", other);
    printf(" (table:");
    for (size_t i = 2; i < m.len && i < 26; ++i) printf(" %02x", m.data[i]);
    printf(")\n");
    g_auxState = auxState;
    if (g_voicePaused) {
        if (auxState == 4) g_voiceMuted = true;
        else if (auxState == 0 && g_voiceMuted) voiceResume("voice dialog over");
        else if (auxState < 0) { g_voicePaused = false; printf("[Voice] CarPlay source left: no resume\n"); }
    }
    pthread_mutex_unlock(&g_voiceMx);
}

// Main audio sources: the connection IDs of category 01 in HmiMain3D's connection table (0x9877344; seen in the car).
// The C03 table can list more than one connection: an interrupting one (traffic news, a prompt, the browser b8) sits
// next to the main source and mutes it. The source is the first main-source entry; none = -2 (car: CD/DVD
// without a disc leaves the table empty, "00 00", so CarPlay music had no connection while nbt_knob still
// believed in F6 and NAV only toggled play / pause).
static const uint16_t kMainSources[] = {
    0x001, 0x068, 0x062, 0x018, 0x020, 0x024, 0x027, 0x028, 0x086, 0x01b, 0x050, 0x053, 0x04d, 0x080, 0x07d,
    0x077, 0x09a, 0x09d, 0x0a0, 0x0b4, 0x0bb, 0x0be, 0x123, 0x0c1, 0x122, 0x1b0, 0x1b3, 0x088, 0x0c7, 0x150,
    0x153, 0x156, 0x159, 0x0ea, 0x0fc, 0x0ed, 0x0fd, 0x0f0, 0x0fe, 0x0f3, 0x0f6, 0x0f9, 0x1d0, 0x1d3, 0x1d6,
    0x0df, 0x100, 0x109, 0x110, 0x119, 0x124, 0x127, 0x12a, 0x12d, 0x200, 0x209, 0x20f, 0x212, 0x10c, 0x11c,
    0x20c, 0x2a0, 0x2a3, 0x166, 0x169, 0x16c, 0x16f, 0x071, 0x220, 0x221
};

static bool isMainSource(unsigned id) {
    for (size_t i = 0; i < sizeof(kMainSources) / sizeof(kMainSources[0]); ++i)
        if (kMainSources[i] == id) return true;
    return false;
}

static int g_prevMain = -1;            // the last real main source (for "AUX chosen", which must look past an empty table)

void onSource(const nbt::most::View& m, void*) {
    if (m.fkt != 0xC03 || m.len < 2) return;
    // {00 00} then per connection {id hi, id lo, state}: state 00 playing, 04 muted by an interrupting connection
    int s = -2, aux = -1, other = -1, call = -1;
    bool interrupting = false, micBusy = false, ring093 = false, call090 = false;
    unsigned foreign = 0;   // the CarPlay-only call mode's guard: a telephone connection not ours
    for (size_t i = 2; i + 2 < (size_t)m.len && i < 2 + 3 * 8; i += 3) {
        const unsigned id = (unsigned)m.data[i] << 8 | m.data[i + 1];
        // our own ring / call connection (the CarPlay-only call mode): no call of the car's own, not interrupting
        const bool ours = (id == 0x093 && g_telRing.ours) || (id == 0x090 && g_telCall.ours);
        if (id == 0x093) ring093 = true;
        if (id == 0x090) call090 = true;
        if (id == g_auxSource && aux < 0) aux = m.data[i + 2];
        if (s == -2 && isMainSource(id)) s = (int)id;
        if (other < 0 && !isMainSource(id)) other = (int)id;
        if (call < 0 && isCallConnection(id) && !ours) call = (int)id;
        if (isBmwMicConnection(id)) micBusy = true;
        if (isBmwMicConnection(id) && !ours && !foreign) foreign = id;
        if (!isMainSource(id) && id != 0xb8 && id != g_auxSource && !ours) interrupting = true;
    }
    g_telForeign = foreign;
    g_telRing.inTable = ring093;
    g_telCall.inTable = call090;
    static uint8_t lastTable[24];
    static size_t lastLen = 0;
    const size_t n = m.len - 2 < sizeof(lastTable) ? m.len - 2 : sizeof(lastTable);
    if (n != lastLen || memcmp(lastTable, m.data + 2, n)) {       // every change, for calls and announcements
        memcpy(lastTable, m.data + 2, n);
        lastLen = n;
        printf("[Source] table:");
        for (size_t i = 0; i < n; ++i) printf(" %02x", lastTable[i]);
        printf("\n");
    }
    g_bmwMicBusy = micBusy;
    voiceSourceState(aux, other, m);
    callState(call, interrupting);
    if (s == g_lastSource) return;                        // the same status once per receiver
    const int prev = g_lastSource;
    g_lastSource = s;
    printf("[Source] %02X -> %02X (table:", prev < 0 ? 0xFF : prev, s < 0 ? 0xFF : s);
    for (size_t i = 2; i < m.len && i < 26; ++i) printf(" %02x", m.data[i]);
    printf(")\n");
    if (FILE* f = fopen(kSourceFile, "w")) {               // for the session's prompt routing (cp_media_out)
        if (s >= 0) fprintf(f, "%04x\n", s); else fputs("none\n", f);
        fclose(f);
    }
    // Clear kOutWant once C03 confirms f3 (kSourceFile now keeps input_multich_0 open), leaves f3, or picks another source.
    if (s == (int)g_auxSource || (prev == (int)g_auxSource && s != (int)g_auxSource) || (s >= 0 && s != (int)g_auxSource))
        clearOutWant();
    const int prevMain = g_prevMain;
    if (s >= 0) g_prevMain = s;
    // AUX chosen in iDrive (the AUX page is the phone's audio, show CarPlay instead): the driver
    // switched to AUX (not our own request of the last 3 s) while a session runs -> show request to the HMI plugin.
    // NBT_AUX_OPENS_AA=0 off.
    if (g_auxOpensCp && prevMain >= 0 && prevMain != (int)g_auxSource && s == (int)g_auxSource &&
        nowMs() - g_ourSourceRequestMs > 3000 && sessionRunning()) {
        if (FILE* f = fopen(NBT_RAM_SHOW, "w")) fclose(f);
        printf("[Source] AUX chosen in iDrive: CarPlay to the front (show request)\n");
    }
    if (!g_auxPause || prev == -1) return;                // -1: the first status after start, nothing changed
    if (nowMs() - g_callBackMs < 3000) return;            // our own switch back after a CarPlay call: no pause
    if (prev == (int)g_auxSource && s != (int)g_auxSource) {
        if (nowMs() < g_sourceBackUntil) return;          // iDrive's RADIO / MEDIA: taken straight back, no pause
        const int st = mediaState();
        // a mute's pause becomes this one: resumed on the way back, and no second key (85 would toggle it on)
        const bool byMute = takeMutePause();
        const bool paused = sessionRunning() && (byMute || st != 3);   // paused by the driver: nothing to resume
        pthread_mutex_lock(&g_auxMx);
        g_wePaused = paused;
        if (paused) g_auxLeftMs = nowMs();
        pthread_mutex_unlock(&g_auxMx);
        printf("[Source] CarPlay source %02X left, phone media state %d\n", g_auxSource, st);
        if (paused && !byMute) { wheelKeyLine(85, 1, "AUX_LEFT_PAUSE"); wheelKeyLine(85, 0, "AUX_LEFT_PAUSE"); }
    } else if (s == (int)g_auxSource) {
        pthread_mutex_lock(&g_auxMx);
        const bool wasPaused = g_wePaused;
        g_wePaused = false;
        pthread_mutex_unlock(&g_auxMx);
        if (wasPaused) {
            const int st = mediaState();
            printf("[Source] back on the CarPlay source %02X, phone media state %d\n", g_auxSource, st);
            if (g_auxResume && sessionRunning() && st != 2 && !noPlayInCall("AUX_BACK_PLAY")) {
                const unsigned key = 126;
                wheelKeyLine(key, 1, "AUX_BACK_PLAY");
                wheelKeyLine(key, 0, "AUX_BACK_PLAY");
            }
        }
    }
}

}  // namespace knob

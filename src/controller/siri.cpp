// nbt_knob: Siri: natp's noise-reduced microphone
#include "knob.hpp"

namespace knob {

// --- Siri over CarPlay: natp's noise-reduced microphone (2026-12-02, not car-tested) ---
// From a reader's notes on the decompiled NBT (not ours): handsfreed's DSI interface DSCPSpeechHandsfreeAudio
// (Nuance_ATP_Audio_Service 1.0) request 3 AddAmxAudioScenario(string) / 4 RemoveAmxAudioScenario(string), answers
// 0x80000003 / 0x80000004 {u32 result, 0 = OK}; with "AmxServerRecognition" natp captures the microphones and puts
// them out noise reduced (no echo cancelling) on /output_mono_MIC_Prepro, 44.1 kHz mono. Through the official
// interface, nothing replaced. nbt_carplay writes kSiriMicWant while Siri's microphone (not a call's) is open; we add
// the scenario and write kSiriMicOk when handsfreed accepts it; nbt_carplay then captures MIC_Prepro instead of the
// raw microphones. CAR-INPUT(handsfreed-scenarios): whether handsfreed takes and answers these requests (Siri's and
// the CarPlay-only call mode's AmxHandsfree_NAD) is not known from this car.
// Never while a telephone connection is in 100E's table: the capture bus serves one reader, natp's
// call would lose its microphone, and the scenario also writes input_stereo_4 channel 2, which the car's own ring
// player needs; one appearing removes it at once. The list (2026-12-03, from the knowledge base shared with us, their
// car tables; before: 090, 093, 160, 048, 065): Bluetooth ring 093 / second phone 163, Bluetooth call 090 / 160,
// eCall 015, telematics 048 / 065, A4A / voice interaction 1e0 / 1e6 / 1ec. Also never while the iPhone reports a call
// (kPhoneCall: from ringing / dialling on), and removed as soon as it does, before 093 / 090 appear. Not car-tested.
// NBT_SIRI_PREPRO=0 off.
static const char* const kSiriMicWant = NBT_RAM_SIRI_MIC_WANT;

static const char* const kSiriScenario = "AmxServerRecognition";

bool g_siriPrepro = true;

volatile bool g_bmwMicBusy = false;   // MOST thread writes: a telephone connection in the table

bool isBmwMicConnection(unsigned id) {   // a telephone, eCall, telematics or voice interaction connection
    switch (id) {
    case 0x093: case 0x163: case 0x090: case 0x160: case 0x015: case 0x048: case 0x065: case 0x1e0: case 0x1e6:
    case 0x1ec:
        return true;
    default:
        return false;
    }
}

nbt::DsiClient g_hf;

static pthread_mutex_t g_hfMx = PTHREAD_MUTEX_INITIALIZER;

static volatile int g_hfAdd = -2;            // the add's answer: -2 none asked, -1 waiting, else handsfreed's result

static bool g_hfActive = false;              // main thread: we added the scenario (or asked to)

static long long g_hfSentMs = 0, g_hfNextMs = 0;

volatile int g_nadAdd = -2;           // the NAD scenario's add answer: -2 none asked, -1 waiting, else the result

static HfAsked g_hfAsked[8];

static int g_hfAskedN = 0;                   // under g_hfMx

void onHfAttached(nbt::DsiClient*, void*) { printf("[Siri] handsfreed (DSCPSpeechHandsfreeAudio) attached\n"); }

void onHfData(nbt::DsiClient*, uint32_t, uint32_t id, uint32_t, const uint8_t* p, uint32_t len, void*) {
    if (id != 0x80000003u && id != 0x80000004u) return;
    const bool has = p && len >= 4;
    const int r = has ? (int)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24) : 1;
    const uint32_t req = id == 0x80000003u ? 3 : 4;
    bool nad = false;
    pthread_mutex_lock(&g_hfMx);
    for (int i = 0; i < g_hfAskedN; ++i)
        if (g_hfAsked[i].req == req) {
            nad = g_hfAsked[i].nad;
            for (int k = i + 1; k < g_hfAskedN; ++k) g_hfAsked[k - 1] = g_hfAsked[k];
            --g_hfAskedN;
            break;
        }
    pthread_mutex_unlock(&g_hfMx);
    printf("[%s] %s('%s'): result %d%s\n", nad ? "Tel" : "Siri", req == 3 ? "AddAmxAudioScenario" : "RemoveAmxAudioScenario",
           nad ? kNadScenario : kSiriScenario, r, !has ? " (no result in the answer)" : r == 0 ? " (OK)" : "");
    if (req == 3) {
        if (nad) g_nadAdd = r == -1 || r == -2 ? 1 : r;
        else g_hfAdd = r == -1 || r == -2 ? 1 : r;   // -1 / -2 are ours: a refusal
    }
}

// from the main loop (handsfreed's connection thread only receives the answers); every send under g_hfMx
bool hfSendScenario(uint32_t req, const char* scenario, bool nad, const char* why) {
    std::vector<uint8_t> p;
    nbt::DsiClient::putString(p, scenario);
    pthread_mutex_lock(&g_hfMx);
    const bool ok = g_hf.attached() && g_hf.sendRequest(req, p);
    if (ok) {
        if (g_hfAskedN == 8) { for (int k = 1; k < 8; ++k) g_hfAsked[k - 1] = g_hfAsked[k]; --g_hfAskedN; }
        g_hfAsked[g_hfAskedN].req = req;
        g_hfAsked[g_hfAskedN++].nad = nad;
    }
    pthread_mutex_unlock(&g_hfMx);
    printf("[%s] %s('%s') (%s): %s\n", nad ? "Tel" : "Siri", req == 3 ? "AddAmxAudioScenario" : "RemoveAmxAudioScenario",
           scenario, why, ok ? "sent" : "FAILED");
    return ok;
}

static bool hfSend(uint32_t req, const char* why) { return hfSendScenario(req, kSiriScenario, false, why); }

static void hfRemove(const char* why) {
    unlink(kSiriMicOk);
    if (g_hfActive) hfSend(4, why);
    g_hfActive = false;
    g_hfAdd = -2;
}

// main thread, every loop
void siriMicIfNeeded() {
    if (!g_siriPrepro) return;
    const bool want = access(kSiriMicWant, F_OK) == 0, conn = g_bmwMicBusy, call = access(kPhoneCall, F_OK) == 0;
    const bool busy = conn || call;
    const long long now = nowMs();
    if (g_hfActive) {
        if (busy) {
            hfRemove(conn ? "a telephone connection in the table" : "the iPhone reports a call");
            g_hfNextMs = now + 2000;
            return;
        }
        if (!want) { hfRemove("Siri's microphone closed"); return; }
        const int r = g_hfAdd;
        if (r == -1 && now - g_hfSentMs > 2000) {
            printf("[Siri] no answer from handsfreed in 2 s: raw microphones (again in 60 s)\n");
            hfRemove("no answer");
            g_hfNextMs = now + 60000;
        } else if (r != -1 && r != 0) {
            printf("[Siri] the scenario was refused: raw microphones (again in 60 s)\n");
            g_hfActive = false;
            g_hfAdd = -2;
            g_hfNextMs = now + 60000;
        } else if (r == 0 && access(kSiriMicOk, F_OK) != 0) {
            if (FILE* f = fopen(kSiriMicOk, "w")) fclose(f);
            printf("[Siri] natp's noise-reduced microphone ready (/output_mono_MIC_Prepro)\n");
        }
        return;
    }
    if (!want || busy || now < g_hfNextMs || !g_hf.attached()) return;
    g_hfAdd = -1;
    g_hfSentMs = now;
    g_hfActive = true;
    if (!hfSend(3, "Siri's microphone opened")) { g_hfActive = false; g_hfAdd = -2; g_hfNextMs = now + 60000; }
}

}  // namespace knob

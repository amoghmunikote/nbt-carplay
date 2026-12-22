// nbt_knob: start-up and the main loop (the header comment is in knob.hpp)
#include "knob.hpp"


using namespace knob;

int main(int argc, char** argv) {
    long seconds = 0;
    bool trace = false;
    // --send dst,fblock,inst,fkt,op,tx,varTag,varVal,tag[,hexbytes]   (hex, may be given several times; sent in order
    // 300 ms apart once the MOST link is up). src = our own device id.
    std::vector<nbt::most::Msg> sends;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--probe")) return probe();
        if (!strcmp(argv[i], "--trace")) trace = true;
        else if (!strcmp(argv[i], "--filter") && i + 1 < argc) {
            char* s = argv[++i];
            while (*s && g_filter_n < 8) { g_filter[g_filter_n++] = (int)strtoul(s, &s, 16); if (*s == ',') ++s; else break; }
        }
        else if (!strcmp(argv[i], "--send") && i + 1 < argc) {
            unsigned v[9]; char hex[400] = "";
            int k = sscanf(argv[++i], "%x,%x,%x,%x,%x,%x,%x,%x,%x,%399s", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], hex);
            if (k < 9) { fprintf(stderr, "bad --send %s\n", argv[i]); return 2; }
            nbt::most::Msg m;
            m.dst = (uint16_t)v[0]; m.src = 0; m.fblock = (uint8_t)v[1]; m.inst = (uint8_t)v[2]; m.fkt = (uint16_t)v[3];
            m.opType = (uint8_t)v[4]; m.txType = v[5]; m.varTag = v[6]; m.varVal = v[7]; m.hdrTag = v[8];
            for (size_t j = 0; k == 10 && hex[j] && hex[j + 1]; j += 2) { unsigned b; sscanf(hex + j, "%2x", &b); m.data.push_back((uint8_t)b); }
            sends.push_back(m);
        }
        else if (!strcmp(argv[i], "--notify") && i + 1 < argc) {
            char* s = argv[++i];
            while (*s && g_notify_n < 4) { g_notify[g_notify_n++] = (int)strtoul(s, &s, 16); if (*s == ',') ++s; else break; }
        }
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atol(argv[++i]);
        else if (!strcmp(argv[i], "--fifo") && i + 1 < argc) g_fifo = argv[++i];
        else { fprintf(stderr, "usage: %s --probe | [--seconds N] [--fifo /fs/ram3/...]\n", argv[0]); return 2; }
    }
    if (strncmp(g_fifo, "/fs/ram3/", 9) || strstr(g_fifo, "..") || seconds < 0) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_stamp = !trace;
    signal(SIGTERM, onSignal);
    signal(SIGINT, onSignal);
    signal(SIGPIPE, SIG_IGN);
    // The user's mapping: only BACK of the hard keys goes to the phone (unless overridden in the environment).
    setenv("NBT_KEY_MENU", "0", 0);
    setenv("NBT_KEY_OPTIONS", "0", 0);
    setenv("NBT_KEY_BACK", "4", 0);
    setenv("NBT_KEY_COM", "0", 0);
    setenv("NBT_KEY_MEDIA", "0", 0);
    setenv("NBT_KEY_NAV", "0", 0);
    setenv("NBT_KEY_MAP", "0", 0);

    static nbt::most::Client most;
    static nbt::car::CcsInput ccs;
    // first every E5 message (see g_e5: the key events' messages; onC20 from it), then CcsInput's decoder
    if (!most.addRoute(0xE5, nbt::most::kAny, nbt::most::kAny, nbt::most::kAny, &onE5, NULL))
        printf("[Knob] no room for the controller message route\n");
    if (!ccs.attach(most, nbt::car::readCcsConfig(), &onKnob, NULL)) return 3;
    g_wheelUp = wheelKey("NBT_WHEEL_UP", 87); g_wheelDown = wheelKey("NBT_WHEEL_DOWN", 88); g_wheelPush = wheelKey("NBT_WHEEL_PUSH", 85);
    if (!most.addRoute(0x15, 0x02, nbt::most::kAny, 0xC, &onWheel, NULL)) printf("[Knob] no room for the steering wheel route\n");
    g_auxButton = wheelKey("NBT_AUX_FAVORITE", 0);
    g_cpButton = wheelKey("NBT_CP_FAVORITE", 1);        // now only on (show request) / 0 = off
    if (g_auxButton > 8 || trace) g_auxButton = 0;   // a --trace copy (tests, boot.sh trace) never presses anything
    if (trace) g_cpButton = 0;
    g_playAux = wheelKey("NBT_PLAY_AUX", 1) != 0 && !trace;
    g_auxOpensCp = wheelKey("NBT_AUX_OPENS_AA", 1) != 0 && !trace;
    g_pushLongMs = wheelKey("NBT_PUSH_LONG_MS", 700);
    g_trip = wheelKey("NBT_TRIP", 1) != 0 && !trace;
    if (g_trip && !most.addRoute(0xE0, 0x00, nbt::most::kAny, 0xC, &onTripStatus, NULL))
        printf("[Knob] no room for the trip computer route\n");
    g_callPause = wheelKey("NBT_CALL_PAUSE", 1) != 0 && !trace;
    if (!most.addRoute(0xE5, 0x0F, 0xC06, 0xC, &onE5Periodic, NULL)) printf("[Knob] no room for the HMI address route\n");
    {
        const char* v = getenv("NBT_AUX_SOURCE");
        if (v && *v) g_auxSource = (unsigned)strtoul(v, 0, 16) & 0xFF;
        g_auxPause = wheelKey("NBT_AUX_PAUSE", 1) != 0 && !trace;   // a --trace copy never sends keys
        g_auxResume = wheelKey("NBT_AUX_RESUME", 1) != 0;
        g_wheelAuxOnly = wheelKey("NBT_WHEEL_AUX_ONLY", 1) != 0;
    g_listHoldMs = wheelKey("NBT_LIST_HOLD_S", 4) * 1000;
    }
    if (!trace && (!most.addRoute(0x20, 0x00, 0xC08, 0xC, &onVolume, NULL) || !most.addRoute(0x15, 0x0C, nbt::most::kAny, 0xC, &onVolKnob, NULL)))
        printf("[Knob] no room for the volume routes\n");
    if (!most.addRoute(0x03, 0x00, 0xC03, 0xC, &onSource, NULL)) printf("[Knob] no room for the audio source route\n");
    if (!trace && !most.addRoute(0xCA, 0x00, nbt::most::kAny, 0xC, &kl::onKombi, NULL))
        printf("[Knob] no room for the cluster list route (the HMI's lists are not answered)\n");
    if (!most.addRoute(0x03, 0x00, 0x053, nbt::most::kAny, &onSourceResult, NULL)) printf("[Knob] no room for the switch result route\n");
    if (!most.addRoute(0x03, 0x00, 0x054, nbt::most::kAny, &onSourceResult, NULL)) printf("[Knob] no room for the remove result route\n");
    g_btAudio = wheelKey("NBT_BT_AUDIO", 1) != 0 && !trace;
    g_telMode = !trace && telModeOff();
    if (g_telMode && getenv("NBT_CP_TEL") && !strcmp(getenv("NBT_CP_TEL"), "0")) {
        // the kill switch: Maintain Bluetooth off behaves as on (only without the shim, linked at boot)
        g_telMode = false;
        printf("[Tel] NBT_CP_TEL=0: Maintain Bluetooth off, but the CarPlay-only call mode is switched off\n");
    }
    if (g_telMode) {
        g_btSelOff = 0x00;   // telephone and audio unticked while CarPlay runs (see kBtOff)
        printf("[Tel] Maintain Bluetooth off: CarPlay-only calls, Bluetooth selection 00 during CarPlay\n");
    }
    if (const char* v = getenv("NBT_BT_SEL_OFF")) if (*v) g_btSelOff = (unsigned)strtoul(v, 0, 16) & 0xFF;
    g_backLongMs = wheelKey("NBT_BACK_LONG_MS", 700);
    if (const char* v = getenv("NBT_BT_SEL_ON")) if (*v) g_btSelOn = (unsigned)strtoul(v, 0, 16) & 0xFF;
    if (!trace && !most.addRoute(0x50, nbt::most::kAny, 0x700, nbt::most::kAny, &onTelephone, NULL))
        printf("[Knob] no room for the telephone route\n");
    if (g_btAudio && !most.addRoute(0x54, 0x00, nbt::most::kAny, nbt::most::kAny, &onBtUnit, NULL)) {
        printf("[Knob] no room for the Bluetooth result route\n");
        g_btAudio = false;
    }
    if (g_btAudio && readBtAddr(kBtRestore, g_btOnAddr, &g_btOnSel)) {   // Audio may still be off from before
        g_btOn = true;
        {
            uint8_t u[6];
            unsigned usel = 0;
            if (readBtUser(u, &usel) && !memcmp(u, g_btOnAddr, 6) && usel) g_btOnSel = usel;   // the driver's (kBtUser)
        }
        if (g_telMode) g_btOnHoldUntil = nowMs() + 60 * 1000;          // not before CarPlay comes (see g_btOnHoldUntil)
        printf("[BT] Audio may have been left off for %02x:%02x:%02x:%02x:%02x:%02x: on again (selection %02X)%s\n",
               g_btOnAddr[0], g_btOnAddr[1], g_btOnAddr[2], g_btOnAddr[3], g_btOnAddr[4], g_btOnAddr[5],
               g_btOnSel ? g_btOnSel : g_btSelOn,
               g_telMode ? ", after the next CarPlay session, or in 1 min if none comes (Maintain Bluetooth off)" : "");
    } else if (g_btAudio && readBtUser(g_btOnAddr, &g_btOnSel) && g_btOnSel) {   // every start: the driver's selection
        g_btOn = true;
        g_btOnHoldUntil = nowMs() + (g_telMode ? 60 : 20) * 1000;      // after CarPlay / the car's own connecting
        printf("[BT] start: %02x:%02x:%02x:%02x:%02x:%02x gets the driver's selection %02X in %d s unless a CarPlay "
               "session comes or a phone is the car's telephone by then, then connected if none is\n", g_btOnAddr[0],
               g_btOnAddr[1], g_btOnAddr[2], g_btOnAddr[3], g_btOnAddr[4], g_btOnAddr[5], g_btOnSel, g_telMode ? 60 : 20);
    }
    {
        const char* v = getenv("NBT_PROMPT_CONN");             // hex, 0 = no prompts over another source
        g_promptConn = trace ? 0 : (v && *v ? (unsigned)strtoul(v, 0, 16) : 0xB8u);
    }
    unlink(kPromptReady);
    unlink(kSiriMicOk);
    g_siriPrepro = wheelKey("NBT_SIRI_PREPRO", 1) != 0 && !trace;
    if (g_siriPrepro || g_telMode) {   // Siri's scenario, and the CarPlay-only call mode's AmxHandsfree_NAD
        g_hf.setQuiet(true);
        g_hf.setCallbacks(&onHfAttached, &onHfData, NULL);
        if (!g_hf.open("DSCPSpeechHandsfreeAudio", "Nuance_ATP_Audio_Service", 1, 0)) {
            printf("[Siri] no DSI client for handsfreed: Siri keeps the raw microphones%s\n",
                   g_telMode ? ", the calls play in CarPlay's sound" : "");
            g_siriPrepro = false;
        }
    }
    if (g_telMode) {   // the CarPlay-only call mode: the audio manager for the ring / call focus
        unlink(kTelHave);
        unlink(kTelForeign);
        telCleanupLoad();
        const char* reg = getenv("NBT_AM_REG");
        g_amReg = reg && !strcmp(reg, "payload") ? AM_REG_PAYLOAD : reg && !strcmp(reg, "none") ? AM_REG_NONE : AM_REG_HEADER;
        g_am.setCallbacks(&onAmAttached, &onAmData, NULL);
        if (!g_am.open("DMMAudioManagement", "AudioManagement", 1, 0))
            printf("[Tel] no DSI client for the audio manager: the calls play in CarPlay's sound\n");
    }
    unlink(kSourceFile);
    unlink(kOutWant);
    if (!trace) if (FILE* f = fopen(kAuxSourceFile, "w")) { fprintf(f, "%04x\n", g_auxSource); fclose(f); }
    if (!trace) unlink(NBT_RAM_CAR_CALL);
    if (trace && !most.setTap(&onTap, NULL)) return 3;
    if (!trace) motionStart(most);   // before most.start: the wheel counters and yaw rate for CarPlay's location
    // iDrive's current screen, for the redirected keys (see g_scr)
    if (!trace && (!most.addRoute(0xCF, nbt::most::kAny, nbt::most::kAny, nbt::most::kAny, &onScrStatus, NULL) ||
                   !most.setInfoTap(&onScrInfo, NULL)))
        printf("[Redirect] no room for iDrive's screen (HMIControl): the redirect goes without it\n");
    if (!most.start("NBTPROJ_KNOB")) return 3;
    printf("nbt_knob: observing the iDrive controller, forwarding to %s%s\n", g_fifo, seconds ? "" : " until SIGTERM");
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long last_report = 0;
    if (!sends.empty()) {
        for (int w = 0; w < 50 && most.state() != nbt::most::kUp; ++w) usleep(100000);
        g_mydev = most.deviceId();
        printf("nbt_knob: link %s, own device 0x%04X, sending %u message(s)\n", nbt::most::linkStateName(most.state()), g_mydev,
               (unsigned)sends.size());
        for (size_t i = 0; i < sends.size() && !g_stop; ++i) { most.send(sends[i]); usleep(300000); }
    } else {
        for (int w = 0; w < 50 && most.state() != nbt::most::kUp; ++w) usleep(100000);
        g_mydev = most.deviceId();
    }
    if (trace && g_notify_n && most.state() == nbt::most::kUp) notifyAll(most, true);
    bool subscribed = false;
    int counterAsks = 0;
    long long nextCounterAsk = 0;
    while (!g_stop) {
        usleep(20000);
        if (most.state() != nbt::most::kUp) subscribed = false;
        else if (!g_selfDev) g_selfDev = (uint16_t)most.deviceId();   // our own keys' source (ownKey, g_e5)
        else if (!subscribed) subscribed = sourceNotification(most, true);   // answered with the current source
        // ask the controller for its counter (see g_selfDev): at start, again after 5 s and 30 s if no answer
        if (!trace && most.state() == nbt::most::kUp && counterAsks < 3 && nowMs() >= nextCounterAsk) {
            pthread_mutex_lock(&g_backMx);
            const bool known = g_counterKnown;
            pthread_mutex_unlock(&g_backMx);
            if (known) counterAsks = 3;
            else {
                g_selfDev = (uint16_t)most.deviceId();
                nbt::most::Msg q;
                q.txType = 0; q.varTag = 1; q.varVal = 0;
                q.dst = 0x3002; q.src = g_selfDev; q.fblock = 0xE5; q.inst = 0x01; q.fkt = 0xC20; q.opType = 0x1;
                q.hdrTag = 0xFFFFu;
                const bool ok = most.send(q);
                printf("[Knob] Get E5/01 C20 to the controller 3002 (counter): %s\n", ok ? "sent" : "FAILED");
                ++counterAsks;
                nextCounterAsk = nowMs() + (counterAsks == 1 ? 5000 : 25000);
            }
        }
        // any other hard key for the HMI plugin (after the parking assistant): /fs/ram3/nbt-cp-hmi-key holds
        // its sensor bit in hex (01 MENU)
        if (!trace) {
            char kb[8] = "";
            if (FILE* kf = fopen(NBT_RAM_HMI_KEY, "r")) {
                if (!fgets(kb, sizeof(kb), kf)) kb[0] = 0;
                fclose(kf);
                unlink(NBT_RAM_HMI_KEY);
                const unsigned bit = (unsigned)strtoul(kb, 0, 16) & 0x7F;
                if (bit) sendHmiKey(most, (uint8_t)bit, bit == 0x02 ? "BACK" : bit == 0x01 ? "MENU" : "key");
            }
        }
        favouritesIfNeeded(most);
        auxPendingIfNeeded(most);
        if (!trace) { screenIfNeeded(most); telStatusIfNeeded(most); redirectIfNeeded(most); }
        if (!trace) restoreSourceIfNeeded(most);       // before the play switch: sees the session start first
        playSwitchIfNeeded(most);
        if (!trace) listenIfNeeded(most);
        if (!trace) sourceBackIfNeeded();
        if (!trace) resumeBackIfNeeded(most);
        if (!trace) oemIfNeeded(most);
        if (!trace) tuiKeysIfNeeded(most);
        if (!trace) { wheelLongIfNeeded(); tripIfNeeded(most); kl::step(most); }
        if (!trace) promptRouteIfNeeded(most);
        if (!trace) btAudioIfNeeded(most);
        if (!trace && g_btAudio) btEnsureIfNeeded(most);
        if (!trace && g_btAudio) btCdIfNeeded(most);
        if (!trace && g_btAudio && g_telMode) btOwnIfNeeded(most);
        siriMicIfNeeded();
        if (g_telMode) telIfNeeded();
        voiceIfNeeded();
        if (!trace) callSourceIfNeeded(most);
        callIfNeeded();
        motionIfNeeded();
        clock_gettime(CLOCK_MONOTONIC, &t);
        long el = (long)(t.tv_sec - t0.tv_sec);
        if (seconds && el >= seconds) break;
        if (el - last_report >= 30) {
            last_report = el;
            pthread_mutex_lock(&g_mx);
            printf("[Knob] t=%lds link=%s forwarded=%u dropped=%u traced=%u\n", el, nbt::most::linkStateName(most.state()), g_sent,
                   g_dropped, g_traced);
            pthread_mutex_unlock(&g_mx);
        }
    }
    unlink(kOutWant);
    if (g_promptBuilt) { connectionCmd(most, 0x054, g_promptConn); unlink(kPromptReady); usleep(200000); }
    if (subscribed) { sourceNotification(most, false); usleep(200000); }
    if (trace && g_notify_n) { notifyAll(most, false); usleep(200000); }
    if (!trace) { kl::finish(most); usleep(200000); }
    printf("nbt_knob: end forwarded=%u dropped=%u\n", g_sent, g_dropped);
    fflush(stdout);
    _exit(0);   // the DSI library threads are not joined; leave without running their destructors
}

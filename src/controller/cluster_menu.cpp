// nbt_knob: the instrument cluster's lists
#include "knob.hpp"

namespace knob {

namespace kl {
static void position(nbt::most::Client& most);

static const char* const kFavFirst = NBT_SET_FAVOURITES_FIRST;

static const char* const kRt = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/";

static const char* const kKindName[] = { "none", "recent calls", "favourites", "incoming call", "dialling", "call",
                                  "call ended", "track", "overlay menu" };

pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;

static Event g_q[32];

static int g_qn = 0;

static long long g_hmiMs = 0;      // the HMI's last list or close to the cluster (a notification to us)

uint16_t g_hmiDev = 0;      // ... and the device it came from

static bool g_hmiHeard = false;    // any FBlock CA message from the HMI: the subscription works

void event(int ev, int arg) {
    pthread_mutex_lock(&g_mx);
    if (g_qn < 32) { g_q[g_qn].ev = ev; g_q[g_qn].arg = arg; ++g_qn; }
    pthread_mutex_unlock(&g_mx);
}

void onKombi(const nbt::most::View& m, void*) {
    if (m.src < 0x2000 || m.src > 0x20FF) return;   // the head unit's devices only (the HMI)
    pthread_mutex_lock(&g_mx);
    g_hmiHeard = true;
    g_hmiDev = m.src;
    pthread_mutex_unlock(&g_mx);
    if (m.fkt != kombi::kInfo && m.fkt != kombi::kContent) return;
    pthread_mutex_lock(&g_mx);
    g_hmiMs = nowMs();
    g_hmiDev = m.src;
    pthread_mutex_unlock(&g_mx);
}

static List g_cur;

static uint8_t g_nextId = 0x80;

static int g_signal = 0;

static long long g_subscribeAt = 0;    // the next notification request (until the HMI answers)

static int g_subscribeTries = 0;

static Call g_call;

static long long g_callPollMs = 0, g_titlePollMs = 0;

static std::string g_title;

static bool readText(const char* path, std::string& out) {
    out.clear();
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char b[1024];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0 && out.size() < 16384) out.append(b, n);
    fclose(f);
    return true;
}

static std::vector<std::string> split(const std::string& s, char c) {
    std::vector<std::string> v;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find(c, a);
        if (b == std::string::npos) { v.push_back(s.substr(a)); return v; }
        v.push_back(s.substr(a, b - a));
        a = b + 1;
    }
}

static void touchFile(const char* path, const char* text) {
    if (FILE* f = fopen(path, "w")) { if (text) fputs(text, f); fclose(f); }
}

static std::string rt(const char* name) { return std::string(kRt) + name; }

void send(nbt::most::Client& most, uint16_t fkt, const std::vector<uint8_t>& d, uint32_t tx) {
    nbt::most::Msg m;
    m.txType = tx; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
    m.dst = 0x0101; m.src = (uint16_t)most.deviceId(); m.fblock = 0xCA; m.inst = 0x00; m.fkt = fkt; m.opType = 0xC;
    m.data = d;
    most.send(m);
}

static uint8_t newId() {
    const uint8_t id = g_nextId;
    g_nextId = g_nextId >= 0xFE ? 0x80 : (uint8_t)(g_nextId + 1);
    return id;
}

// the whole list, under a new id, as the HMI: content (transmission type 1), position, info
void show(nbt::most::Client& most, const char* why) {
    List& c = g_cur;
    c.id = newId();
    send(most, kombi::kContent, kombi::content(c.id, c.rows), 1);
    send(most, kombi::kPosition, kombi::position(c.id, (unsigned)c.rows.size(), c.active, c.focus), 0);
    send(most, kombi::kInfo, kombi::info(c.id, c.info), 0);
    c.sentMs = nowMs();
    std::string t;
    for (size_t i = 0; i < c.rows.size(); ++i) {
        if (i) t += " | ";
        t += c.rows[i].text.empty() ? (c.rows[i].sym == 1 ? "<prev>" : c.rows[i].sym == 2 ? "<next>" : "") : c.rows[i].text;
    }
    printf("[Cluster] %s (%s), list %02X: %s; focus %u%s\n", kKindName[c.kind], why, c.id, t.c_str(), c.focus,
           c.active ? ", marked" : "");
}

static void position(nbt::most::Client& most) {
    send(most, kombi::kPosition, kombi::position(g_cur.id, (unsigned)g_cur.rows.size(), g_cur.active, g_cur.focus), 0);
}

void close(nbt::most::Client& most, const char* why) {
    if (g_cur.kind == kNone) return;
    const uint8_t id = newId();
    send(most, kombi::kContent, kombi::content(id, std::vector<kombi::Row>()), 1);
    send(most, kombi::kPosition, kombi::position(id, 0, 0, 0), 0);
    send(most, kombi::kInfo, kombi::info(id, kombi::closedInfo((uint16_t)g_signal)), 0);
    printf("[Cluster] %s closed (%s)\n", kKindName[g_cur.kind], why);
    g_cur.kind = kNone;
}

static void begin(Kind k, const kombi::Info& info, int timeoutMs) {
    g_cur.kind = k;
    g_cur.rows.clear();
    g_cur.act.clear();
    g_cur.info = info;
    g_cur.focus = g_cur.active = 0;
    g_cur.until = timeoutMs ? nowMs() + timeoutMs : 0;
    g_cur.againAt = g_cur.lateAt = 0;
}

static void add(const kombi::Row& r, const std::string& act) { g_cur.rows.push_back(r); g_cur.act.push_back(act); }

static void addText(const std::string& t, const std::string& act) { add(kombi::textRow(t, !act.empty()), act); }

static void extend() {
    if (g_cur.until)
        g_cur.until = nowMs() + (g_cur.kind == kEnded ? kEndedMs : g_cur.kind == kMedia ? kMediaMs : kTimeoutMs);
}

// the phone's signal bars: the iPhone's signal strength (nbt_carplay, 0..5)
kombi::Info phone(kombi::Info i) {
    std::string s;
    if (readText(NBT_RAM_SIGNAL, s) && !s.empty()) g_signal = atoi(s.c_str());
    i.phone = 1;
    i.signal = (uint16_t)(g_signal < 0 ? 0 : g_signal);
    return i;
}

// --- phone ---
static void phoneList(bool favs) {
    const char* const path = favs ? NBT_RAM_FAVOURITES : NBT_RAM_RECENTS;
    std::string s;
    const bool have = readText(path, s);
    begin(favs ? kFavs : kRecents, phone(kombi::phoneListInfo()), kTimeoutMs);
    const std::vector<std::string> ls = split(s, '\n');
    for (size_t i = 0; i < ls.size() && g_cur.rows.size() < kMaxRows; ++i) {
        const std::vector<std::string> f = split(ls[i], '\t');   // type, number, name
        if (f.size() < 3 || (f[1].empty() && f[2].empty())) continue;
        // favourites: "★ name" (user 2026-12-04: which list is up at a glance; the cluster's font has U+2605, car
        // 2026-12-04, unlike most symbols)
        addText(std::string(favs ? "\xe2\x98\x85 " : "") + (f[2].empty() ? f[1] : f[2]),
                f[1].empty() ? std::string("-") : "dial " + f[1]);
    }
    if (g_cur.rows.empty()) {   // the iPhone sent no list (car 2026-12-03: none came): what works without one
        addText("Redial", "redial");
        addText("Phone app", "phoneapp");
        addText(favs ? (have ? "No favourites" : "Favourites not available")
                     : (have ? "No recent calls" : "Recent calls not available"), "");
    }
    g_cur.focus = 1;
}

static std::string callName() {
    if (!g_call.name.empty()) return g_call.name;
    return g_call.number.empty() ? "Unknown number" : g_call.number;
}

static void ringList() {
    begin(kRing, phone(kombi::callInfo(2)), 0);
    addText(callName(), "");
    addText("Accept", "accept");
    addText("Reject", "reject");
    g_cur.focus = 2;
}

static void dialList() {
    begin(kDial, phone(kombi::callInfo(3)), 0);
    addText(callName(), "");
    addText("Dialling number\xe2\x80\xa6", "");
    addText("Hang up", "hangup");
    g_cur.focus = 3;
}

static void callList() {
    begin(kCall, phone(kombi::callInfo(3)), kTimeoutMs);
    if (!g_call.name.empty()) addText(g_call.name, "");
    if (!g_call.number.empty() || g_call.name.empty()) addText(g_call.number.empty() ? callName() : g_call.number, "");
    addText("Hang up", "hangup");
    g_cur.focus = (unsigned)g_cur.rows.size();
}

static void endedList() {
    begin(kEnded, phone(kombi::callInfo(1)), kEndedMs);
    addText(callName(), "");
    addText("Call ended", "");
}

// a command for the iPhone (nbt_carplay, cp_iap2.c)
static void command(const std::string& c) {
    touchFile(NBT_RAM_CMD_NEW, (c + "\n").c_str());
    rename(NBT_RAM_CMD_NEW, NBT_RAM_CMD);
    printf("[Cluster] to the iPhone: %s\n", c.c_str());
}

// --- track ---
// the track playing: nbt_carplay's file (title, artist, queue position)
static const char* nowFile() { return NBT_RAM_NOWPLAYING; }

static std::string nowTitle() {
    std::string s;
    readText(nowFile(), s);
    return split(s, '\n')[0];
}

// the title as the track list shows it: "|| " before it while paused (user 2026-12-04; the cluster's font has no
// play / pause signs, car 2026-12-04: ASCII is safe), nothing while playing; /fs/ram3/nbt-cp-media (2 playing,
// 3 paused) comes from the phone. A change of either redraws the list (step).
static std::string shownTitle() { return (mediaState() == 3 ? "|| " : "") + nowTitle(); }

// a track list can be shown: a session runs
static bool trackList() {
    return sessionRunning() && carPlaySession();
}

// the track list: the cluster draws symbol 01 (top) as next, 02 (bottom) as previous (car 2026-12-03, user); 10 s
// (user: a track change can take a while over the network)
static void mediaList(unsigned focus) {
    g_title = shownTitle();
    begin(kMedia, kombi::skipListInfo(), kMediaMs);
    add(kombi::symbolRow(1, 2), "next");
    add(kombi::textRow(g_title, true), "playpause");
    add(kombi::symbolRow(2, 1), "prev");
    g_cur.focus = focus;
}

static void mediaKey(unsigned key, const char* what) {
    if (!key) return;
    wheelKeyLine(key, 1, what);
    wheelKeyLine(key, 0, what);
}

// --- overlay menu ---
// the overlay's mode now: 0 Trip (small, page 1), 1 Vehicle (small, page 2), 2 Hidden, 3 Large (nbt_decoder's files)
static int overlayMode() {
    if (access(NBT_RAM_PANEL_OFF, F_OK) == 0) return 2;
    std::string s;
    if (readText(rt("decoder.panelsize").c_str(), s) && !s.compare(0, 4, "full")) return 3;
    return access(NBT_RAM_PANEL_PAGE2, F_OK) == 0 ? 1 : 0;
}

// switches the overlay and keeps it for the next session: panel-at-start ("Show info overlay"), decoder.panelsize
// ("Use large info overlay"), decoder.panelpage2 (the small box starts on its second page, nbt_decoder)
static void overlaySet(int mode) {
    static const char* const names[] = { "Trip", "Vehicle", "Hidden", "Large" };
    if (mode == 2) {
        touchFile(NBT_RAM_PANEL_OFF, 0);
        unlink(rt("panel-at-start").c_str());
    } else {
        if (mode == 3) touchFile(rt("decoder.panelsize").c_str(), "full\n");
        else {
            unlink(rt("decoder.panelsize").c_str());
            if (mode == 1) {
                touchFile(NBT_RAM_PANEL_PAGE2, 0);
                touchFile(rt("decoder.panelpage2").c_str(), 0);
            } else {
                unlink(NBT_RAM_PANEL_PAGE2);
                unlink(rt("decoder.panelpage2").c_str());
            }
        }
        touchFile(rt("panel-at-start").c_str(), 0);
        unlink(NBT_RAM_PANEL_OFF);
    }
    printf("[Cluster] overlay: %s (kept for the next session)\n", names[mode]);
}

static void menuList(unsigned focus) {
    begin(kMenu, kombi::stationListInfo(), kTimeoutMs);
    std::string avg = "Start average";   // the texts: user 2026-12-03
    if (access(NBT_RAM_AVGSPEED, F_OK) == 0) {
        std::string v;   // nbt_decoder: the average so far, once a second ("--" before the first second)
        readText(NBT_RAM_AVGSPEED_NOW, v);
        v = split(v, '\n')[0];
        char b[16] = "--";
        if (!v.empty() && v[0] != '-') snprintf(b, sizeof(b), "%.0f", atof(v.c_str()));
        avg = std::string("Average ") + b + " km/h";
    }
    add(kombi::stationRow(avg), "avg");
    add(kombi::stationRow("Trip"), "mode 0");
    add(kombi::stationRow("Vehicle"), "mode 1");
    add(kombi::stationRow("Hidden"), "mode 2");
    add(kombi::stationRow("Large"), "mode 3");
    const bool alt = access(rt("decoder.altoverlay").c_str(), F_OK) == 0;
    add(kombi::stationRow(alt ? "Alt. position: on" : "Alt. position: off"), "alt");
    g_cur.active = 2 + overlayMode();
    g_cur.focus = focus ? focus : 1;
}

// --- the steering wheel ---
bool callNow() { return g_call.st >= 1 && g_call.st <= 5; }

static bool moveFocus(int dir) {
    for (int i = (int)g_cur.focus - 1 + dir; i >= 0 && i < (int)g_cur.rows.size(); i += dir)
        if (!g_cur.act[i].empty()) { g_cur.focus = (unsigned)i + 1; return true; }
    return false;
}

void act(nbt::most::Client& most, const std::string& a) {
    printf("[Cluster] push on \"%s\" (%s)\n", a.c_str(), kKindName[g_cur.kind]);
    if (a == "accept" || a == "hangup") mediaKey(79, a == "accept" ? "CLUSTER_ACCEPT" : "CLUSTER_HANG_UP");
    else if (a == "reject") command("end");
    else if (a == "redial") { command("redial"); close(most, "redial"); }
    else if (a == "phoneapp") { telPhoneApp("CLUSTER"); close(most, "Phone app"); }
    else if (!a.compare(0, 5, "dial ")) { command(a); close(most, "dialling"); }
    else if (a == "prev") mediaKey(88, "CLUSTER_PREVIOUS");
    else if (a == "next") mediaKey(87, "CLUSTER_NEXT");
    else if (a == "playpause") mediaKey(g_wheelPush, "CLUSTER_PLAY_PAUSE");
    else if (a == "avg") {
        const char* const file = NBT_RAM_AVGSPEED;
        if (unlink(file) == 0) printf("[Cluster] average speed off\n");
        else {
            char b[32];
            snprintf(b, sizeof(b), "%lld\n", nowMs());
            touchFile(file, b);
            printf("[Cluster] average speed on\n");
        }
        menuList(g_cur.focus);
        show(most, "average speed");
    } else if (!a.compare(0, 5, "mode ")) {
        overlaySet(atoi(a.c_str() + 5));
        g_cur.active = 0;   // a new mark: 0 first, then the row, as the HMI marks a new station
        position(most);
        g_cur.active = 2 + overlayMode();
        position(most);
    } else if (a == "alt") {
        const std::string f = rt("decoder.altoverlay");
        if (unlink(f.c_str()) != 0) touchFile(f.c_str(), 0);
        printf("[Cluster] alternative overlay position %s\n", access(f.c_str(), F_OK) == 0 ? "on" : "off");
        menuList(g_cur.focus);
        show(most, "alternative position");
    }
}

// dir +1 a step down (0x7e: the focus one row down), -1 up. In a list (the track list too, user 2026-12-03) it moves
// the focus. With none open (or "Call ended"): the track list with the focus on the arrow of that direction (up:
// next, the top row; down: previous, the bottom one), no skip (user 2026-12-04: a turn is a glance at the title; a
// push on the arrow skips). Without a track list (trackList): the skip at once.
static void onTurn(nbt::most::Client& most, int dir) {
    if (g_cur.kind != kNone && g_cur.kind != kEnded) {
        if (moveFocus(dir)) position(most);
        extend();
        return;
    }
    if (callNow()) return;   // no track skips during the iPhone's call
    if (!wheelAllowed(dir > 0 ? "WHEEL_DOWN" : "WHEEL_UP")) return;
    if (trackList()) {
        mediaList(dir > 0 ? 3 : 1);
        show(most, "turn");
        return;
    }
    mediaKey(dir > 0 ? g_wheelDown : g_wheelUp, dir > 0 ? "WHEEL_DOWN" : "WHEEL_UP");
}

static void onPush(nbt::most::Client& most) {
    if (g_cur.kind != kNone && g_cur.focus && !g_cur.act[g_cur.focus - 1].empty()) {
        const std::string a = g_cur.act[g_cur.focus - 1];
        extend();
        act(most, a);
        return;
    }
    if (g_call.st == 4 || g_call.st == 5) {   // in a call: its list again
        if (telModeOn() && carPlaySession()) { callList(); show(most, "push"); }
        return;
    }
    if (callNow() || g_cur.kind == kRing || g_cur.kind == kDial) return;
    if (!wheelAllowed("WHEEL_PUSH")) return;
    if (trackList()) { mediaList(2); show(most, "push"); return; }
    mediaKey(g_wheelPush, "WHEEL_PUSH");
}

static void onLong(nbt::most::Client& most) {
    if (g_cur.kind == kRecents || g_cur.kind == kFavs) { phoneList(g_cur.kind == kRecents); show(most, "long push"); return; }
    if (g_cur.kind == kRing || g_cur.kind == kDial) return;
    if (g_cur.kind == kMenu) { close(most, "long push"); return; }
    if (!sessionRunning()) return;
    menuList(1);
    show(most, "long push");
}

static void onPhone(nbt::most::Client& most) {
    if ((g_cur.kind == kRecents || g_cur.kind == kFavs) && g_cur.focus && !g_cur.act[g_cur.focus - 1].empty()) {
        act(most, g_cur.act[g_cur.focus - 1]);
        return;
    }
    phoneList(access(kFavFirst, F_OK) == 0);
    show(most, "PHONE");
    g_cur.againAt = nowMs() + kAgainMs;   // after the HMI's "Connect telephone" in any case
    if (!g_hmiHeard) g_cur.lateAt = nowMs() + kLateMs;   // and after its close, unless its notifications come
}

// the iPhone's call (nbt_carplay's /fs/ram3/nbt-cp-call: "status direction", number, name), CarPlay-only call mode
static void callPoll(nbt::most::Client& most) {
    std::string s;
    Call c;
    c.st = c.dir = 0;
    if (readText(NBT_RAM_CALL, s)) {
        const std::vector<std::string> l = split(s, '\n');
        if (sscanf(l[0].c_str(), "%d %d", &c.st, &c.dir) != 2) c.st = c.dir = 0;
        if (l.size() > 1) c.number = l[1];
        if (l.size() > 2) c.name = l[2];
    }
    if (c.st == g_call.st && c.number == g_call.number && c.name == g_call.name) return;
    const int was = g_call.st;
    const bool sameState = c.st == was;
    const bool newText = c.number != g_call.number || c.name != g_call.name;
    g_call = c;
    const bool dialling = c.st == 1 || (c.st == 3 && c.dir != 1);
    if (c.st == 2) {
        ringList();
        show(most, sameState ? "caller known" : "ringing");
    } else if (dialling) {
        dialList();
        show(most, sameState ? "callee known" : "dialling");
    } else if (c.st >= 3 && c.st <= 5) {
        const bool fresh = !(was >= 3 && was <= 5) || (was == 3 && c.dir != 1);
        if (fresh || (newText && g_cur.kind == kCall)) { callList(); show(most, fresh ? "call up" : "caller known"); }
    } else if (was >= 1 && was <= 5) {
        endedList();
        show(most, "call over");
    }
}

static void subscribe(nbt::most::Client& most, bool set) {
    const uint16_t me = (uint16_t)most.deviceId();
    for (unsigned dev = 0x2020; dev <= 0x202F; ++dev) {
        if (!set && g_hmiDev && dev != g_hmiDev) continue;
        nbt::most::Msg m;
        m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
        m.dst = (uint16_t)dev; m.src = me; m.fblock = 0xCA; m.inst = 0x00; m.fkt = 0x001; m.opType = 0x0;
        const uint8_t d[3] = { (uint8_t)(set ? 0x00 : 0x02), (uint8_t)(me >> 8), (uint8_t)me };
        m.data.assign(d, d + 3);
        most.send(m);
        usleep(20000);
    }
    printf("[Cluster] notification %s for the HMI's cluster lists (FBlock CA)\n", set ? "set" : "cleared");
}

void step(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) { g_subscribeAt = 0; g_subscribeTries = 0; return; }
    Event q[32];
    int n;
    long long hmi;
    bool heard;
    pthread_mutex_lock(&g_mx);
    n = g_qn;
    for (int i = 0; i < n; ++i) q[i] = g_q[i];
    g_qn = 0;
    hmi = g_hmiMs;
    heard = g_hmiHeard;
    pthread_mutex_unlock(&g_mx);
    const long long now = nowMs();
    // the HMI's notifications: asked for until it answers (it sends its lists' state at once), again every 10 s (car
    // 2026-12-03: asked once at start, right after boot, the HMI's "Connect telephone" stayed over ours)
    if (!heard && now >= g_subscribeAt) {
        if (g_subscribeAt) printf("[Cluster] the HMI has not answered the notification request yet: again\n");
        subscribe(most, true);
        // every 10 s for a minute, then once a minute: an HMI that never answers (JayJay3071/nbt-android-auto#104) got
        // 16 messages and ~0.36 s of this loop every 10 s for the whole drive; the others answered the first
        g_subscribeAt = now + (++g_subscribeTries < 6 ? kSubscribeMs : 6 * kSubscribeMs);
    }
    const bool phoneMode = telModeOn() && sessionRunning() && carPlaySession();
    if (now - g_callPollMs >= 150) {
        g_callPollMs = now;
        if (phoneMode) callPoll(most);
        else if (g_call.st || !g_call.number.empty()) { g_call = Call(); g_call.st = g_call.dir = 0; }
    }
    for (int i = 0; i < n; ++i) {
        if (q[i].ev == kTurn) onTurn(most, q[i].arg);
        else if (q[i].ev == kPush) onPush(most);
        else if (q[i].ev == kLong) onLong(most);
        else if (q[i].ev == kPhone && phoneMode) onPhone(most);
    }
    if (g_cur.kind == kNone) return;
    if (!sessionRunning()) { close(most, "no session"); return; }
    if ((g_cur.kind == kRing && g_call.st != 2) || (g_cur.kind == kDial && !(g_call.st == 1 || g_call.st == 3))) {
        close(most, "call state");
        return;
    }
    if (g_cur.until && now >= g_cur.until) { close(most, "time"); return; }
    if (g_cur.kind == kMedia && now - g_titlePollMs >= 300) {
        g_titlePollMs = now;
        if (shownTitle() != g_title) {
            const long long until = g_cur.until;
            mediaList(g_cur.focus);
            g_cur.until = until;
            show(most, "title");
            return;
        }
    }
    if (hmi > g_cur.sentMs && now - hmi >= kHmiAfterMs) { show(most, "again, over the HMI's"); return; }
    if (g_cur.againAt && now >= g_cur.againAt) { g_cur.againAt = 0; show(most, "again, after the HMI's own"); return; }
    if (g_cur.lateAt && now >= g_cur.lateAt) { g_cur.lateAt = 0; show(most, "again, after the HMI's close"); }
}

void finish(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) return;
    close(most, "end");
    subscribe(most, false);
}

}

}  // namespace knob

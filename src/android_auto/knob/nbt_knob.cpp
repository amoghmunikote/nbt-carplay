// nbt_knob - iDrive controller -> Android Auto key events for the original NBT (in the installed package, car-proven
// since 2026-11-07).
//
// Observe-only: it registers one DSI client on the MOST server and receives COPIES of the controller's status messages
// (FBlock 0xE5). Nothing is ever sent to the controller or any other function block; the HMI keeps receiving every event.
// The MOST/DSI client and the decoder are the NBT-AAD reference code (src/android_auto/knob/ref, PolyForm Noncommercial,
// notices kept), adapted for this NBT: libsys_dsi_colibry.so.3, MOSTSubSystemIntel.DSYSMOSTServer 4.4.
//
// Mapping wanted by the user (2026-11-06):
//   turn            -> AA rotary (keycode 65536, delta)   = focus forward / back in Android Auto
//   tilt up/down/left/right -> DPAD_UP/DOWN/LEFT/RIGHT (19..22)
//   push            -> DPAD_CENTER (23)
//   BACK key        -> BACK (4)
//   MENU, OPTION, COM, MEDIA, NAV, MAP -> NOT forwarded: they stay with iDrive (they leave the CarPlay page)
// Each event is one text line written to the FIFO the AA session reads (nbt_carplay, cp_input.c):
//   "R <keycode> <delta>\n"   or   "K <keycode> <1 down|0 up>\n"
// While /fs/ram3/nbt-aa-hidden exists (CarPlay page not on screen) presses are not forwarded; releases always are,
// so the phone never keeps a key held down.
//
// The hold state is iDrive's TerminalUI page in full screen (2026-11-28, aa_entry_plugin): iDrive gives it the
// controller, so tilts and BACK no longer move iDrive; the tricks this program used to keep iDrive on the page (BACK
// after a tilt right, the BACK guard and the tilt left guard: C20 messages sent to the HMI) are gone. It still sends a
// hard key to the HMI for the HMI plugin (NAV after the parking assistant). Car-tested with nbt_key: this controller
// speaks the older CCS protocol, E5/01 fkt C20 from 3002 to 2025, one event per message, [2] = message counter; ours
// copy the controller's addresses and continue its counter. Only for C20 controllers (C46/C47 ones: not implemented).
//
// Steering wheel roller (2026-11-12, user: phone audio over AUX, so the wheel's skip buttons did nothing): MOST FBlock
// 0x15 instance 02, op Status, src 3002, one byte each (car trace 2026-11-12, every message arrives twice, once per HMI
// receiver):
//   fkt C30  0x80 = one step up, 0x7e = one step down, 0x7f = no step (also sent with every press)
//   fkt C31  01 pressed, 00 released
// Startup NEXT (user 2026-11-17: once per start, Android Auto skipped to the next song; knob.log of that boot showed one
// WHEEL_UP ~30-60 s after start with nobody touching the roller): the first C30 after nbt_knob starts is a status
// report, not a turn, and is only taken as the baseline now; and only 0x80 / 0x7e count as one step (before, any value
// above / below 0x7f did). The raw value is logged.
// Phone list (user 2026-11-17: the roller also skipped songs while scrolling the contact list opened with the steering
// wheel phone button). Car trace 2026-11-17: the phone button = 15/02 fkt 400 (01 pressed, 00 released); nothing on MOST
// marks the list closing. So after the phone button the roller stays with iDrive until it has been still for
// NBT_LIST_HOLD_S seconds (default 4, the list's own timeout: user 2026-11-17, it closes 4 s after the last turn;
// every step inside the list restarts the time). 0 = off.
// Forwarded as Android Auto media keys, also while the CarPlay page is not on screen: up -> NEXT 87,
// down -> PREVIOUS 88 (user 2026-12-03, as the cluster's track list shows them: next on top; 2026-11-28 to 12-03 the
// other way round), press -> PLAY_PAUSE 85. Override / switch off with NBT_WHEEL_UP / _DOWN / _PUSH = keycode / 0.
// iDrive still gets the roller too.
// 2026-11-13 (user): only while the audio source is AUX (the phone's audio); on Bluetooth / radio the roller is left to
// iDrive alone. Source from the C03 status below (asked for at start); still unknown = treated as AUX.
// NBT_WHEEL_AUX_ONLY=0: always forward, as before.
//
// AUX source + Android Auto in front (2026-11-12, user: phone audio over AUX; favourite button 7 = the AUX page, which
// switches the source; favourite button 8 = the Android Auto entry, which leads straight to the picture while the
// session runs): when the first session of this service is running, nbt_knob presses favourite 7, waits 1.5 s, then
// presses favourite 8. So the car starts into Android Auto with AUX as the source. Later sessions (replug, drop-out)
// press nothing. Car trace 2026-11-12: favourite keypad = FBlock 15 instance 0C fkt C02 op Status, from 3002 to the
// HMI, 8 bytes = one per button, byte N-1: 02 -> 01 (~110 ms) -> 00 (~60 ms). The HMI's address is the destination of
// the controller's periodic E5/0F C06 (every 2 s). NBT_AUX_FAVORITE / NBT_AA_FAVORITE = button 1..8, 0 = off
// (defaults 7 / 8: what these buttons hold in THIS car; a favourite can also hold a phone number).
// 2026-11-13 (user): only favourite 8, as soon as the session runs - AUX is usually the source already, and another
// source may be wanted. NBT_AUX_FAVORITE now defaults to 0 (set it to 7 for the old AUX press).
// Switch (2026-11-12, "Start at boot" in the Android Auto menu): only once per boot (marker /fs/ram3/nbt-aa-fav-done,
// so restarting Android Auto presses nothing), and not while the file start-at-boot.off exists in the package
// (/var/opt/hmi/data/rw/NbtAndroidAutoRT; the menu creates / deletes it, read when the session starts).
// 2026-11-17: no favourite button any more (user: free favourite 8). nbt_knob creates /fs/ram3/nbt-aa-show and the HMI
// plugin brings the picture to the front with its focus event (car 2026-11-17: works while another screen is in front).
// The favourite code stays for NBT_AUX_FAVORITE (off by default).
//
// Pause on source change (2026-11-12, user: phone audio over AUX; music should stop when iDrive switches away from AUX).
// Car trace 2026-11-12 (AUX -> Bluetooth -> AUX -> Radio -> AUX): on every source switch 100E sends FBlock 03 inst 00
// fkt C03 op Status to the HMI (and 2011 / 2038): first "00 00" (2 bytes, the old source off), then 5 bytes with the new
// source in byte 3: BB = AUX, C7 = Bluetooth audio, 01 = radio. When the source leaves AUX while Android Auto runs,
// nbt_knob sends PLAY_PAUSE (85) to the phone; when it comes back to AUX and that pause was ours, PLAY_PAUSE again.
// Not MEDIA_PAUSE 127 / MEDIA_PLAY 126: car 2026-11-13, after a 127 the phone dropped the session and reconnected; 85 is
// the key the steering wheel push has sent without trouble. Drawback: 85 toggles, so music that was already paused when
// AUX was left starts (unheard, the source is not AUX) and is paused again on the way back. So the key goes out only
// while the phone reports "playing": the session writes the phone's media state to /fs/ram3/nbt-aa-media (2 = playing,
// 3 = paused, car 2026-11-13; patches/nbt-aad-aa_session-media-state.patch); no file = unknown = as before.
// Current source at start (car 2026-11-17, nbt_key source): a Get of 03/00 C03 is refused (Error 05), but a
// notification registration with 100E (03/00 fkt 001 Set {01, our device id, 0C 03}) is answered at once with the
// current C03 status, and later switches come to us as well. nbt_knob registers whenever its MOST link comes up and
// clears the registration (02 ...) when it ends normally.
// Source switch (car 2026-11-17, nbt_key cm): 03/00 fkt 053 op StartResultAck to 100E, data {handle hi, handle lo,
// source hi, source lo}: "00 10 00 bb" switched the car to AUX (C03 to the HMI, then ResultAck "00 10"); with 2 or 3
// bytes 100E answers ErrorAck "06 01" (parameter 1 wrong). No HMI page change, the picture stays.
// Play -> AUX (user 2026-11-17): when the phone's media state changes to playing (2) while a session runs and the known
// source is not AUX, nbt_knob switches the source to AUX that way. Only on the change to "playing" (session start with
// autoplay, play on the phone / wheel / in Android Auto), so leaving AUX while music plays is not undone.
// NBT_PLAY_AUX=0 off.
// NBT_AUX_SOURCE = source byte of AUX (hex, default BB), NBT_AUX_PAUSE=0 off, NBT_AUX_RESUME=0 pause only.
// 2026-11-18: with Android Auto sound in the car (aa_media_out) native_service sets NBT_AUX_SOURCE=f6 (main source
// f6, io-amp input input_stereo_1; since 2026-12-06 f3, input_multich_0, and NBT_AUX_OPENS_AA=1) and NBT_AUX_OPENS_AA=0:
// everything above that says AUX then means f6 (now f3), and iDrive's
// own AUX stays factory. Without NBT_AUX_SOURCE the phone's source is AUX.
// NAV (user 2026-11-28): iDrive's alone, like MENU (it acts on the press, so a long press cannot be ours). The play /
// pause on NAV in Android Auto (2026-11-18), NAV bringing CarPlay to the front (2026-11-17) and long NAV cycling
// the info overlay (2026-11-23) are gone: a long BACK brings the picture up ("Hold BACK to show"), "Show info
// overlay" (Settings, also from OPTION's panel) shows / hides the overlay.
//
// usage: nbt_knob --probe                 only dlopen the DSI library and resolve its symbols (no connection)
//        nbt_knob [--seconds N] [--fifo PATH]   observe and forward (default FIFO /fs/ram3/nbt-aa-native/input.fifo)
// Environment: NBT_MOST_ROLE / NBT_MOST_MAJOR / NBT_MOST_MINOR, NBT_DSI_LIB, NBT_KNOB_INST, NBT_KNOB_CCS_INST,
//              NBT_KNOB_INVERT=1, NBT_KEY_<MENU|BACK|OPTIONS|COM|MEDIA|NAV|MAP>=keycode (0 = keep for iDrive)
#include "most/client.hpp"
#include "kombi_list.hpp"
#include "car/ccs_config.hpp"
#include "car/ccs_input.hpp"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <string>
#include <vector>

// knob.log: every line begins with the time since the head unit started (log_stamp.hpp). Off for --trace (those lines
// carry their own time) and for --probe.
#include "log_stamp.hpp"
#include "call_after_ring.hpp"
#include "panel_keys.hpp"
#define printf stamped

namespace {
volatile sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }
const char* g_fifo = "/fs/ram3/nbt-aa-native/input.fifo";
int g_fd = -1;
pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
unsigned g_sent = 0, g_dropped = 0;

void forward(const char* line, size_t n) {
    // DSI callback thread: never block (non-blocking FIFO, a full or absent reader just drops the event)
    pthread_mutex_lock(&g_mx);
    if (g_fd < 0) g_fd = open(g_fifo, O_WRONLY | O_NONBLOCK);
    if (g_fd >= 0 && write(g_fd, line, n) == (ssize_t)n) ++g_sent;
    else {
        ++g_dropped;
        if (g_fd >= 0 && errno != EAGAIN) { close(g_fd); g_fd = -1; }
    }
    pthread_mutex_unlock(&g_mx);
}

long long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

// --- BACK after a tilt right (split-screen mode), see the header ---
pthread_mutex_t g_backMx = PTHREAD_MUTEX_INITIALIZER;
uint16_t g_ccsSrc = 0, g_ccsDst = 0;   // addresses of the controller's last C20
// Controller messages in iDrive (HmiMain3D CHmiCCSController::onCCSPushButton, disassembled 2026-11-19): the counter is
// not checked for sequence. A C20 is dropped when its counter is ff or when the controller is not "alive" yet (no
// message since HMI start); either case marks it alive and makes iDrive send the rotary encoder config again. Other
// drops: sender / receiver not 01 / 1D, HMI power state not 3..5, key state unchanged (press while pressed).
// nbt_knob asks the controller for its counter at start (Get, E5/01 fkt C20, to 3002 from our own device), only to
// know whether the controller has sent anything yet (answer ff: nothing since boot).
uint16_t g_selfDev = 0;
bool g_counterKnown = false;
uint8_t g_ccsCounter = 0;              // its last counter
// our own C20 (sendHmiKey: MENU / BACK for the HMI plugin) comes back here with our own device as its source (car
// 2026-11-19: 2032): while they can still come back, a C20 does not change the controller's addresses or counter
long long g_ownC20Until = 0;
const char* g_ownKey = "";   // the key sendHmiKey sent last ("MENU" / "BACK"), see ownKey
// The message a key event comes from (onE5, registered before CcsInput: it runs first for every E5 message, CcsInput's
// decoder right after it in the same dispatch). Car 2026-12-04, NAV to CarPlay:
//   - a driver's NAV within 1 s of a BACK of ours was taken for our own key and dropped (the rule then: every key
//     within 1 s of one of ours). Now our own is a key from our own device, or within 1 s the very key we sent.
//   - ~1-3 s after NAV over CarPlay, as iDrive opened its navigation, a "MAP" key (TEL on this controller) came that
//     nobody pressed: CarPlay's Phone app was asked for and the plugin sent BACK. A key counts as the driver's only
//     from the controller: the source and protocol of its knob turns (C10: the older CCS protocol, keys in C20; C46:
//     CCS35up, keys in C47 / C4F). Every hard key's message goes to the log (which one that MAP was is not known yet).
struct E5Msg { bool valid; uint16_t src, dst, fkt; uint8_t inst, op, len, d[8]; };
E5Msg g_e5 = {false, 0, 0, 0, 0, 0, 0, {0}};
uint16_t g_ctrlSrc = 0;   // the controller's source address, from its knob turns
int g_ctrlProto = 0;      // 1: C10 turns, C20 keys; 2: C46 turns, C47 / C4F keys

bool sessionRunning();
// the CarPlay picture is on screen AND a phone session runs (NAV's audio action)
bool aaActive() { return access("/fs/ram3/nbt-aa-hidden", F_OK) != 0 && sessionRunning(); }

void onC20(const nbt::most::View& m, void*) {
    if (m.len < 7) return;
    pthread_mutex_lock(&g_backMx);
    if (g_selfDev && m.dst == g_selfDev) {   // the answer to our Get: only its counter
        const bool fresh = !g_counterKnown;
        if (m.data[2] != 0xFF) { g_ccsCounter = m.data[2]; g_counterKnown = true; }
        pthread_mutex_unlock(&g_backMx);
        if (fresh) printf("[Knob] controller answered the Get (from %04X): counter %02x%s\n", m.src, m.data[2],
                          m.data[2] == 0xFF ? " (none)" : "");
        return;
    }
    const long long tm = nowMs();
    if (m.data[2] != 0xFF && tm >= g_ownC20Until) {
        g_ccsSrc = m.src; g_ccsDst = m.dst; g_ccsCounter = m.data[2]; g_counterKnown = true;
    }
    pthread_mutex_unlock(&g_backMx);
}

// every E5 message, first (see g_e5): remembered for the key events CcsInput makes of it; the controller learned from
// its first knob turn; C20 from instance 01 to onC20 as before
void onE5(const nbt::most::View& m, void* user) {
    g_e5.valid = true;
    g_e5.src = m.src; g_e5.dst = m.dst; g_e5.fkt = m.fkt; g_e5.inst = m.inst; g_e5.op = m.op;
    g_e5.len = (uint8_t)(m.len < 255 ? m.len : 255);
    memset(g_e5.d, 0, sizeof(g_e5.d));
    if (m.data) memcpy(g_e5.d, m.data, m.len < sizeof(g_e5.d) ? m.len : sizeof(g_e5.d));
    if (!g_ctrlProto && m.op == 0xC && m.data && !(g_selfDev && m.src == g_selfDev)) {
        if (m.fkt == 0xC10 && m.len >= 7 && m.data[2] != 0xFF && m.data[5] == 0x1E) g_ctrlProto = 1;
        else if (m.fkt == 0xC46 && m.len >= 5) g_ctrlProto = 2;
        if (g_ctrlProto) {
            g_ctrlSrc = m.src;
            printf("[Knob] controller: knob turns from %04X (%s): only its keys count\n", m.src,
                   g_ctrlProto == 1 ? "C10, keys in C20" : "C46, keys in C47 / C4F");
        }
    }
    if (m.inst == 0x01 && m.fkt == 0xC20 && m.op == 0xC) onC20(m, user);
}

uint8_t nextCounter(uint8_t c) { c = (uint8_t)(c + 1); return c == 0xFF ? 0 : c; }   // 0xFF = "ignore" (firmware)

// hard key message as the controller sends it; sensor bit = slot of ccs_decoder.hpp (0x01 MENU, 0x02 BACK, ...)
nbt::most::Msg hardKeyMsg(uint16_t src, uint16_t dst, uint8_t counter, bool down, uint8_t bit) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;      // vehicle-tested
    m.dst = dst; m.src = src; m.fblock = 0xE5; m.inst = 0x01; m.fkt = 0xC20; m.opType = 0xC; m.hdrTag = 0xFFFFu;
    const uint8_t d[7] = { 0x01, 0x1D, counter, (uint8_t)(down ? 1 : 0), 0x00, 0x00, bit };
    m.data.assign(d, d + 7);
    return m;
}
// counter ff, status 3 (no change): dropped by iDrive, which marks the controller alive (see g_selfDev)
nbt::most::Msg rebaseMsg(uint16_t src, uint16_t dst) {
    nbt::most::Msg m = hardKeyMsg(src, dst, 0xFF, false, 0x00);
    m.data[3] = 0x03;
    return m;
}

// --- steering wheel roller -> media keys (see the header) ---
unsigned wheelKey(const char* name, unsigned dflt) {
    const char* v = getenv(name);
    return v && *v ? (unsigned)strtoul(v, 0, 10) : dflt;
}
unsigned g_wheelUp = 87, g_wheelDown = 88, g_wheelPush = 85;
bool g_wheelPushDown = false;     // under g_backMx (callback thread and main loop)
bool g_wheelPushLong = false;     // this press was long (handled), its release does nothing
long long g_wheelPushDownMs = 0;
int g_pushLongMs = 700;
uint16_t g_wheelLastFkt = 0;
uint8_t g_wheelLastVal = 0;
long long g_wheelLastMs = 0;

void wheelKeyLine(unsigned key, int down, const char* what) {
    char line[48];
    const int n = snprintf(line, sizeof(line), "K %u %d\n", key, down);
    if (n <= 0 || n >= (int)sizeof(line)) return;
    printf("[Wheel->AA] %s %s", what, line);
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

// the instrument cluster's lists (below, before main): the roller, its push and long push, the PHONE key go to them
namespace kl {
enum Ev { kTurn, kPush, kLong, kPhone };
void event(int ev, int arg);
}

long long g_listUntil = 0;      // roller for iDrive's phone list until then
unsigned g_listHoldMs = 4000;

void onVoiceButton(const nbt::most::View& m);   // below, with the audio source

bool g_phoneDown = false;
bool telCallNow();   // the CarPlay-only call mode and the iPhone has a call (below, with the mode)
bool telPhoneApp(const char* key);   // the CarPlay-only call mode: CarPlay's Phone app for TEL / PHONE (below)
bool telModeOn();    // the CarPlay-only call mode (below, with the mode)
bool carPlaySession();
// the iPhone's call is only over CarPlay: no phone connected to the car's telephone (callSourceIfNeeded keeps it)
volatile bool g_cpOnly = false;
// PHONE pressed for the cluster's phone list: the list opens on the release (car 2026-12-03: opened on the press, it
// came ~100 ms before the HMI's "Connect telephone", sent on the release, and the cluster showed the HMI's)
bool g_phoneListPressed = false;
void onWheelVolume(const nbt::most::View& m);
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
    // (/fs/ram3/nbt-aa-phone-back: MENU, then the hold, as after iDrive's call screens), and the roller is not kept
    // for iDrive's phone list.
    // The CarPlay-only call mode (2026-12-03): the iPhone is never the car's phone; during its call the button answers /
    // ends over CarPlay, and iDrive jumps to its Telephone menu: "2" asks the plugin to watch for that and bring
    // CarPlay back (aa_entry_plugin, g_phoneJumpFromMs).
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
            if (FILE* f = fopen("/fs/ram3/nbt-aa-phone-back", "w")) { fputs("6\n", f); fclose(f); }
            printf("[Wheel] phone button during the iPhone's call (answer / end over CarPlay)\n");
            return;
        }
        if (listPhone) {
            g_phoneListPressed = true;   // the list on the release
            if (access("/fs/ram3/nbt-aa-hidden", F_OK) != 0)
                if (FILE* f = fopen("/fs/ram3/nbt-aa-phone-back", "w")) { fputs("5\n", f); fclose(f); }
            printf("[Wheel] phone button, no call: the cluster's phone list\n");
            return;
        }
    }
    if (m.fkt == 0x400 && m.len >= 1 && m.data[0] == 1 && (g_cpOnly || telCall) &&
        access("/fs/ram3/nbt-aa-hidden", F_OK) != 0) {
        if (access("/fs/ram3/nbt-aa-phone-back", F_OK) != 0) {
            if (FILE* f = fopen("/fs/ram3/nbt-aa-phone-back", "w")) { if (telCall) fputs("2\n", f); fclose(f); }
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

// --- pause / resume Android Auto when the audio source leaves / returns to AUX (see the header) ---
bool g_auxPause = true, g_auxResume = true;
bool g_wePaused = false;        // the last pause came from us (resume only then)
long long g_auxLeftMs = -100000; // when onSource paused on source leave (under g_auxMx)
pthread_mutex_t g_auxMx = PTHREAD_MUTEX_INITIALIZER;

bool sessionRunning() {
    char buf[160];
    FILE* f = fopen("/fs/ram3/nbt-aa-state", "r");
    if (!f) return false;
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "state=running") != 0;
}

// the session is CarPlay's (native_service's kind= line)
bool carPlaySession() {
    char buf[160];
    FILE* f = fopen("/fs/ram3/nbt-aa-state", "r");
    if (!f) return false;
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "kind=carplay") != 0;
}

int mediaState() {   // 2 = playing, 3 = paused, 0 = unknown
    FILE* f = fopen("/fs/ram3/nbt-aa-media", "r");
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
int g_sourceBeforeOurSwitch = -1;          // the main source when we last switched to Android Auto's (Restore audio source)
bool g_auxOpensAa = true;
// one ConnectionMaster command to 100E (car 2026-11-18): fkt 053 BuildHighSyncConnection / 054 Remove..., op 6
// StartResultAck, data {handle hi, lo, connection hi, lo}. Returns the handle (0 = not sent).
unsigned connectionCmd(nbt::most::Client& most, unsigned fkt, unsigned conn) {
    static unsigned handle = 0x0100;
    handle = (handle + 1) & 0xFFFF;
    if (handle < 0x0100) handle = 0x0100;                         // keep clear of the HMI's small handles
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
const char* const kOutOpen = "/fs/ram3/nbt-aa-out-open";
const char* const kOutWant = "/fs/ram3/nbt-aa-out-want";
pthread_mutex_t g_outWantMx = PTHREAD_MUTEX_INITIALIZER;
long long g_auxPendingSince = 0;
long long g_outWantSince = 0;
bool requestSourceNow(nbt::most::Client& most, unsigned source);
void clearOutWant() {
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
bool requestSourceNow(nbt::most::Client& most, unsigned source) {
    g_ourSourceRequestMs = nowMs();
    if (source == g_auxSource && g_lastSource != (int)g_auxSource) g_sourceBeforeOurSwitch = g_lastSource;
    const unsigned handle = connectionCmd(most, 0x053, source);
    printf("[Source] switch to %02X requested (handle %04X): %s\n", source, handle, handle ? "sent" : "FAILED");
    return handle != 0;
}

// --- CarPlay prompts while another source plays (2026-11-18, aa_media_out) ---
// The session writes prompts that come while the main source is not Android Auto's into io-amp input_stereo_3 and
// creates kPromptReq; nbt_knob then builds connection b8 (the browser: interrupting, mutes the main source, plays
// input_stereo_3; car-tested with nbt_key + nbt_a2i_beep), writes kPromptReady when 100E has built it and removes it
// (054) once kPromptReq is gone. kSourceFile tells the session the current main source.
const char* const kSourceFile = "/fs/ram3/nbt-aa-source";
const char* const kPromptReq = "/fs/ram3/nbt-aa-prompt";
const char* const kPromptReady = "/fs/ram3/nbt-aa-prompt-ready";
unsigned g_promptConn = 0xB8;      // NBT_PROMPT_CONN (0 = off)
bool g_promptBuilt = false;        // our b8 is up or requested
unsigned g_promptHandle = 0;       // handle of our b8 build
long long g_promptNext = 0;

// The Google Assistant (2026-11-20): from the phone's voice session START to its STOP (the session creates and removes
// kVoice; aa_mic creates kMicOpen while the microphone is open), while another source plays (radio, Bluetooth, ...),
// b8 is built as for a prompt: the main source is muted, so the Assistant hears the driver and its answer is heard,
// however long listening, thinking and answering take. Not on Android Auto's own source: the phone handles its music.
const char* const kVoice = "/fs/ram3/nbt-aa-voice";
const char* const kMicOpen = "/fs/ram3/nbt-aa-mic";
bool g_voiceMute = false;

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
    if ((m.fkt != 0x053 && m.fkt != 0x054) || m.len < 2 || m.data[0] == 0x00) return;  // handles below 0x0100: the HMI's
    const unsigned handle = (unsigned)m.data[0] << 8 | m.data[1];
    printf("[Source] %s handle %04X: %s", m.fkt == 0x053 ? "build" : "remove", handle,
           m.op == 0xD ? "done" : m.op == 0x9 ? "ERROR" : "?");
    for (size_t i = 2; i < m.len && i < 8; ++i) printf(" %02x", m.data[i]);
    printf("\n");
    if (m.fkt == 0x053 && handle == g_promptHandle && g_promptBuilt && m.op == 0xD) {
        if (FILE* f = fopen(kPromptReady, "w")) fclose(f);
    }
}

// --- CarPlay: the NBT's Bluetooth audio off for the iPhone while CarPlay runs (2026-11-27) ---
// After a call over the NBT's Bluetooth the iPhone may play music to the NBT's Bluetooth audio (A2DP) instead of
// CarPlay. The iPhone asks for it itself: its AirPlay command disableBluetooth {deviceID: its Bluetooth address}.
// iDrive's device configuration, "Audio" unticked / ticked (car trace 2026-11-27, most-bt.txt): HMI -> 204C FBlock 54
// (Bluetooth, Connectivity's "BTDCustomerSelection") inst 00 fkt C13 op 6 StartResultAck {handle hi, lo, address (6),
// selection}: 01 Audio off, 03 on (telephone + audio); 204C answers ResultAck (D) {handle}, and the phone reconnects
// (its telephone too, a few seconds). It is iDrive's own setting, kept by Connectivity. A selection the phone already
// has is not answered at all (car 2026-11-27: Audio on while it was on); so once 204C has been heard since the start,
// three unanswered (or refused) requests count as "already so". Before that (at a start the FBlock may not be up)
// Audio on is tried every 5 s until it is answered or 204C is heard; Audio off gives up after a minute.
// nbt_carplay writes kBtOff (the address) on disableBluetooth, native_service removes it when the session ends. While
// it exists, Audio is off for that address; when it goes, Audio is on again at once. kBtRestore (flash) keeps the
// address while Audio may be off: written only when nbt_knob turns it off (not when it holds that address already),
// removed when it is on again. Left over at a start (the NBT went down during a session): Audio on at once; a CarPlay
// session that comes later turns it off again.
// NBT_BT_AUDIO=0 off; NBT_BT_SEL_OFF / NBT_BT_SEL_ON (hex) the two selections.
// "Maintain Bluetooth" unticked (the CarPlay-only call mode, g_telMode, 2026-12-03, not car-tested): the selection
// during the session is 00 (telephone and audio unticked) instead of 01, so the car builds no Bluetooth call for the
// iPhone and its calls come only over CarPlay (the ring and call paths). Afterwards the phone's own selection comes
// back as above. Car 2026-12-03: 204C takes 00 ("done"), but the iPhone stays connected. So the phone is also
// disconnected while the session runs, the way iDrive's own device menu does it (HmiMain3D, read 2026-12-03: its
// Bluetooth proxy registers BTDConnectAs as 54/00 fkt C11 and BTDDisconnectAs as C12, next to BTDCustomerSelection
// C13, which is the selection above and car-proven; both take StartResultAck {handle (2), address (6), profiles (1,
// 0..7)}, iDrive passes 1, 2 or 3; 01 telephone, 02 audio as in the selection; 204C answers ResultAck {handle,
// address, profiles}): after the selection 00, BTDDisconnectAs 03; after the phone's own selection is back,
// BTDConnectAs with its telephone / audio bits. CAR-INPUT(bt-sel-00-reconnect): whether the iPhone then stays
// disconnected (or connects again by itself) and comes back afterwards.
// The selection to go back to (2026-12-02, not car-tested; from a reader's notes on the decompiled Connectivity, not
// ours): the phone's own, not always 03. 204C's device list (54/00 fkt C10) carries each device's FunctionalSupport,
// a word at its address + 10, big-endian (their car logs), whose bits are the selection's: 01 telephone, 02 audio,
// 04 data services, 10 additional telephone. The last list 204C sent (to anyone) is kept; when Audio goes off, the
// phone's bits from it (if it is there and they make sense) are kept with the address in kBtRestore and set again
// afterwards; else NBT_BT_SEL_ON, as before. Every list is logged (length, the phone's record) to check the offset:
// CAR-INPUT(bt-device-list-offset).
// The driver's own choice (user 2026-12-04: after the CarPlay-only mode and a switch to "Maintain Bluetooth", the
// car's Bluetooth no longer connected to the iPhone at a start, also after connecting it by hand; the device list
// then said selection 01 for it). Our changes reach iDrive's own settings, which iDrive saves when it goes to sleep,
// usually during a CarPlay session (and our "Reboot", a hard reset, saves nothing changed since the last sleep), and
// the selection taken back from the device list could be one of ours left over. Now:
//   - kBtUser (flash) keeps the selection the driver chose for the CarPlay phone: the HMI's own BTDCustomerSelection
//     request on 54/00 (iDrive's device menu; ours never go there), or 03 (telephone + audio) when nbt_knob first
//     changes that phone and none was seen. Every give-back is to that selection.
//   - at every start, both modes: that selection is set again (the CarPlay-only mode after 1 min, as the leftover;
//     "Maintain Bluetooth" after 20 s, after the car's own connecting), unless a phone is the car's telephone by then;
//   - after every give-back (a session's end, a start's): the phone connected (BTDConnectAs, its telephone / audio
//     bits) when no phone is the car's telephone 5 s later (btEnsureIfNeeded; until now only in the CarPlay-only mode,
//     right after the give-back). A CarPlay session that comes drops it again as before.
const char* const kBtUser = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/bt-user";
uint8_t g_btUserAddr[6];              // under g_btMx: the driver's choice seen on 54/00 (MOST thread), to be kept
unsigned g_btUserSel = 0;
bool g_btUserNew = false;
long long g_btEnsureAt = 0, g_btEnsureAskMs = 0;   // main thread: btEnsureIfNeeded
const char* const kBtOff = "/fs/ram3/nbt-aa-bt-off";
const char* const kBtRestore = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/bt-audio-restore";
bool g_btAudio = true;
unsigned g_btSelOff = 0x01, g_btSelOn = 0x03;
// the CarPlay-only call mode for this boot: /fs/ram3/nbt-cp-bt-mode "off" (boot.sh, from "Maintain Bluetooth")
bool g_telMode = false;
const char* const kBtMode = "/fs/ram3/nbt-cp-bt-mode";
bool telModeOff() {
    char b[8] = "";
    FILE* f = fopen(kBtMode, "r");
    if (!f) return false;
    if (!fgets(b, sizeof(b), f)) b[0] = 0;
    fclose(f);
    return !strncmp(b, "off", 3);
}
pthread_mutex_t g_btMx = PTHREAD_MUTEX_INITIALIZER;
// The Bluetooth unit's MOST address is not fixed (car 2026-12-03, a trace: 204B on one boot, 204C on others; the other
// head unit devices shift too). It was 204C here, so on a 204B boot every request went nowhere and every answer was
// dropped ("204C not heard yet"), and the iPhone stayed connected. Now learned from the traffic: a message on 54/00 with
// a server answer (status or result, op C / D; not an error, which any device without 54 may send) comes from the unit, also when it answers iDrive. Until then
// 204C; nothing heard 5 s after the start: one Get of BD_Address to 2040..205F (read only), the one that answers is it.
volatile unsigned g_btUnit = 0x204C;
volatile bool g_btUnitKnown = false;
unsigned g_btHandle = 0;              // under g_btMx: our pending request (0 = none)
int g_btResult = 0;                   // under g_btMx: 1 done, -1 refused, 0 waiting
bool g_btUnitSeen = false;            // under g_btMx: 204C has sent something since the start
// main thread
bool g_btOff = false;                 // Audio is off for g_btOffAddr (done, or taken as already so)
uint8_t g_btOffAddr[6];
bool g_btOn = false;                  // Audio on is still to be done for g_btOnAddr
// The CarPlay-only call mode, Audio left off at the start (car 2026-12-04): the previous drive ended during CarPlay,
// so kBtRestore was still there, and at the start the iPhone was given back to the car's Bluetooth at once (Audio on,
// then BTDConnectAs) while wireless CarPlay was still coming up (it waits for the bridge board). The iPhone then
// refused the board's iAP2 channel over and over (RFCOMM connection refused, the board's log), and CarPlay only
// came back after another NBT restart, when the leftover was gone. So at such a start Audio on waits: a CarPlay
// session that comes keeps it off as before and gives it back when it ends; none within 1 min (user 2026-12-04: the
// board is expected to be up by then): given back then,
// unless a phone is the car's telephone by then (the driver connected one in iDrive, maybe with other settings): the
// car's telephone is asked (PhoneConnectionStatus, telAsk) and any connected phone leaves everything as it is (the
// leftover is dropped, nothing sent).
long long g_btOnHoldUntil = 0, g_btHoldAskMs = 0;
void telAsk(nbt::most::Client& most);   // below, with the CarPlay-only call mode
bool carPhoneConnected(bool* known);    // ... a phone is the car's telephone (answers to telAsk)
uint8_t g_btOnAddr[6];
uint8_t g_btReqAddr[6];
unsigned g_btReqSel = 0;
bool g_btReqOff = false;              // the request turns Audio off (not on)
unsigned g_btOffSel = 0, g_btOnSel = 0;   // the phone's own selection, to go back to (0 = not known: g_btSelOn)
std::vector<uint8_t> g_btList;        // under g_btMx: 204C's last device list (C10)
int g_btFails = 0;
long long g_btSentMs = 0, g_btNextMs = 0;
// BTDConnectAs (C11) / BTDDisconnectAs (C12), "Maintain Bluetooth" unticked only (see above): one request at a time,
// three tries 3 s apart, then given up (logged)
unsigned g_btCdHandle = 0;            // under g_btMx: our pending request (0 = none)
int g_btCdResult = 0;                 // under g_btMx: 1 done, -1 refused, 0 waiting
bool g_btCdWant = false;              // main thread: a request still to be done
unsigned g_btCdFkt = 0, g_btCdMask = 0;
uint8_t g_btCdAddr[6];
int g_btCdTries = 0;
long long g_btCdSentMs = 0, g_btCdNextMs = 0;
// Car 2026-12-03, right after a boot: 204C answered nothing for over a minute ("204C not heard yet"), and the
// disconnect, queued only once the selection 00 was answered (or after a minute without), was not sent while CarPlay
// started: the iPhone stayed connected. Now the disconnect goes out with the selection 00 (g_btDiscDone: answered for
// this session), and is tried every 5 s until 204C answers, 3 minutes at most.
bool g_btDiscDone = false;
// The car's own Bluetooth address (54/00 fkt 201 BD_Address, a property of 204C: HmiMain3D's Bluetooth proxy registers
// CBD_Address there, read 2026-12-03), "Maintain Bluetooth" unticked only: written to kBtOwn for nbt_carplay, which
// adds it to /info's bluetoothIDs. Car 2026-12-03: the iPhone stayed connected to the car's Bluetooth; it only knew
// the bridge board's address as this CarPlay car's, so to the iPhone the car's own Bluetooth was another device.
const char* const kBtOwn = "/fs/ram3/nbt-bt-own-addr";
// the same, kept in the package (car 2026-12-03: some boots the iPhone left the car's Bluetooth, some not; CarPlay's
// /info can come before 204C answers, so the address is kept from the first answer on and boot.sh-independent:
// nbt_carplay reads the RAM file, else this one). Rewritten only when it differs.
const char* const kBtOwnKept = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/bt-own-addr";
bool g_btOwnSeen = false;             // under g_btMx
int g_btOwnAsks = 0;
long long g_btOwnNextMs = 0;
unsigned btNextHandle() {
    static unsigned handle = 0x0100;
    handle = (handle + 1) & 0xFFFF;
    if (handle < 0x0100) handle = 0x0100;                         // keep clear of the HMI's small handles
    return handle;
}

bool parseBtAddr(const char* t, uint8_t a[6]) {
    unsigned v[6];
    if (sscanf(t, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; ++i) { if (v[i] > 0xFF) return false; a[i] = (uint8_t)v[i]; }
    return true;
}
// a selection that makes sense for a phone: something ticked, only the known bits, not both telephones
unsigned btSaneSel(unsigned sel) {
    sel &= 0xFF;
    if (!sel || (sel & ~0x17u) || ((sel & 0x01) && (sel & 0x10))) return 0;
    return sel;
}
// `sel`: the selection after the address, if the file has one ("aa:bb:cc:dd:ee:ff 03"), else 0
bool readBtAddr(const char* path, uint8_t a[6], unsigned* sel = 0) {
    char t[64] = {0};
    FILE* f = fopen(path, "r");
    if (!f) return false;
    const size_t n = fread(t, 1, sizeof(t) - 1, f);
    fclose(f);
    t[n] = 0;
    if (sel) {
        unsigned v = 0;
        *sel = n > 17 && sscanf(t + 17, " %x", &v) == 1 ? btSaneSel(v) : 0;
    }
    return parseBtAddr(t, a);
}
// kBtUser: the phone and the driver's selection ("aa:bb:cc:dd:ee:ff 03"; 00 = nothing ticked, kept as such)
bool readBtUser(uint8_t a[6], unsigned* sel) {
    char t[64] = {0};
    FILE* f = fopen(kBtUser, "r");
    if (!f) return false;
    const size_t n = fread(t, 1, sizeof(t) - 1, f);
    fclose(f);
    t[n] = 0;
    unsigned v = 0;
    if (n <= 17 || sscanf(t + 17, " %x", &v) != 1 || !parseBtAddr(t, a)) return false;
    *sel = v & 0x17;
    return true;
}
void writeBtUser(const uint8_t a[6], unsigned sel, const char* why) {
    uint8_t kept[6];
    unsigned keptSel = 0;
    if (readBtUser(kept, &keptSel) && !memcmp(kept, a, 6) && keptSel == (sel & 0x17)) return;   // no flash write
    if (FILE* f = fopen(kBtUser, "w")) {
        fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x %02x\n", a[0], a[1], a[2], a[3], a[4], a[5], sel & 0x17);
        fclose(f);
    }
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x: the driver's selection %02X kept (%s)\n", a[0], a[1], a[2], a[3], a[4],
           a[5], sel & 0x17, why);
}
// the selection to give the phone back: the driver's (kBtUser), else 03; kBtUser written then
unsigned btUserSelFor(const uint8_t a[6]) {
    uint8_t u[6];
    unsigned sel = 0;
    if (readBtUser(u, &sel) && !memcmp(u, a, 6)) return sel;
    writeBtUser(a, g_btSelOn, "none seen yet: telephone and audio");
    return g_btSelOn;
}

// the phone's selection from 204C's last device list (0: no list, not in it, or not sensible)
unsigned btListSel(const uint8_t a[6]) {
    unsigned sel = 0;
    pthread_mutex_lock(&g_btMx);
    const std::vector<uint8_t> l = g_btList;
    pthread_mutex_unlock(&g_btMx);
    for (size_t i = 0; i + 12 <= l.size(); ++i)
        if (!memcmp(&l[i], a, 6)) {
            const unsigned word = (unsigned)l[i + 10] << 8 | l[i + 11];
            sel = btSaneSel(word);
            printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x in the device list (offset %u): FunctionalSupport %04X -> %s %02X\n",
                   a[0], a[1], a[2], a[3], a[4], a[5], (unsigned)i, word, sel ? "selection" : "NOT taken, back to",
                   sel ? sel : g_btSelOn);
            return sel;
        }
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x: %s, back to %02X afterwards\n", a[0], a[1], a[2], a[3], a[4], a[5],
           l.empty() ? "no device list (C10) seen yet" : "not in the device list", g_btSelOn);
    return 0;
}

void btSend(nbt::most::Client& most, const uint8_t a[6], unsigned sel, bool off) {
    const unsigned handle = btNextHandle();
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = (uint16_t)g_btUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x54; m.inst = 0x00; m.fkt = 0xC13; m.opType = 0x6;
    m.hdrTag = 0xFFFFu;
    const uint8_t d[9] = { (uint8_t)(handle >> 8), (uint8_t)handle, a[0], a[1], a[2], a[3], a[4], a[5], (uint8_t)sel };
    m.data.assign(d, d + 9);
    if (sel != g_btReqSel || off != g_btReqOff || memcmp(a, g_btReqAddr, 6)) g_btFails = 0;   // new, not a retry
    memcpy(g_btReqAddr, a, 6); g_btReqSel = sel; g_btReqOff = off; g_btSentMs = nowMs();
    pthread_mutex_lock(&g_btMx);
    g_btHandle = handle; g_btResult = 0;
    pthread_mutex_unlock(&g_btMx);
    const bool ok = most.send(m);
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x Audio %s%s (selection %02X, handle %04X): %s\n", a[0], a[1], a[2], a[3],
           a[4], a[5], off ? "off" : "on", off && !sel ? ", telephone off" : "", sel, handle, ok ? "sent" : "FAILED");
}

// everything from FBlock 54 inst 00: 204C's answer to our request (ResultAck D {handle}, or an error 9 / F), any
// other message from 204C marks it up; our own request comes back too (op 6): ignored
void onBtUnit(const nbt::most::View& m, void*) {
    if ((m.op == 0xC || m.op == 0xD) && m.src >= 0x2000 && m.src <= 0x2FFF && (!g_btUnitKnown || m.src != g_btUnit)) {
        printf("[BT] the Bluetooth unit is at %04X (54/00 fkt %03X op %X)%s\n", m.src, (unsigned)m.fkt, m.op,
               g_btUnitKnown ? ", moved" : "");
        g_btUnit = m.src;
        g_btUnitKnown = true;
    }
    if (m.op == 0x6 && m.fkt == 0xC13 && m.len >= 9 && g_selfDev && m.src != g_selfDev) {   // iDrive's own (see kBtUser)
        pthread_mutex_lock(&g_btMx);
        memcpy(g_btUserAddr, m.data + 2, 6);
        g_btUserSel = m.data[8];
        g_btUserNew = true;
        pthread_mutex_unlock(&g_btMx);
        printf("[BT] iDrive's device menu (from %04X): %02x:%02x:%02x:%02x:%02x:%02x selection %02X\n", m.src, m.data[2],
               m.data[3], m.data[4], m.data[5], m.data[6], m.data[7], m.data[8]);
        return;
    }
    if (m.src != g_btUnit) return;
    unsigned handle = 0;
    bool ours = false;
    pthread_mutex_lock(&g_btMx);
    g_btUnitSeen = true;
    if (m.fkt == 0xC10 && (m.op == 0xC || m.op == 0xD) && m.len >= 8) {   // the device list, to whoever asked
        if (g_btList.size() != m.len || memcmp(&g_btList[0], m.data, m.len)) {
            g_btList.assign(m.data, m.data + m.len);
            printf("[BT] device list (C10 op %X): %u bytes:", m.op, (unsigned)m.len);
            for (size_t i = 0; i < m.len && i < 48; ++i) printf(" %02x", m.data[i]);
            printf("%s\n", m.len > 48 ? " ..." : "");
        }
    }
    if (m.fkt == 0xC13 && m.len >= 2 && (m.op == 0xD || m.op == 0x9 || m.op == 0xF)) {
        handle = (unsigned)m.data[0] << 8 | m.data[1];
        ours = g_btHandle && handle == g_btHandle && g_btResult == 0;
        if (ours) g_btResult = m.op == 0xD ? 1 : -1;
    }
    if (m.fkt == 0x201 && m.op == 0xC && m.len >= 6 && !g_btOwnSeen) {   // BD_Address: the car's own address
        g_btOwnSeen = true;
        char a[24];
        snprintf(a, sizeof(a), "%02X:%02X:%02X:%02X:%02X:%02X\n", m.data[0], m.data[1], m.data[2], m.data[3], m.data[4],
                 m.data[5]);
        if (FILE* f = fopen(kBtOwn, "w")) { fputs(a, f); fclose(f); }
        char kept[24] = "";
        if (FILE* f = fopen(kBtOwnKept, "r")) { if (!fgets(kept, sizeof(kept), f)) kept[0] = 0; fclose(f); }
        if (strcmp(kept, a)) if (FILE* f = fopen(kBtOwnKept, "w")) { fputs(a, f); fclose(f); }
        printf("[BT] the car's own Bluetooth address %02X:%02X:%02X:%02X:%02X:%02X (for CarPlay's bluetoothIDs)\n",
               m.data[0], m.data[1], m.data[2], m.data[3], m.data[4], m.data[5]);
    }
    if ((m.fkt == 0xC11 || m.fkt == 0xC12) && m.len >= 2 && (m.op == 0xD || m.op == 0x9 || m.op == 0xF)) {
        handle = (unsigned)m.data[0] << 8 | m.data[1];
        ours = g_btCdHandle && handle == g_btCdHandle && g_btCdResult == 0;
        if (ours) g_btCdResult = m.op == 0xD ? 1 : -1;
    }
    pthread_mutex_unlock(&g_btMx);
    if (!ours) return;
    printf("[BT] handle %04X (fkt %03X): %s", handle, (unsigned)m.fkt, m.op == 0xD ? "done" : "refused");
    for (size_t i = 2; i < m.len && i < 9; ++i) printf(" %02x", m.data[i]);
    printf("\n");
}

// main thread: Get 54/00 fkt 201 (BD_Address) from 204C until it answers, every 10 s, six times at most
void btOwnIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) return;
    pthread_mutex_lock(&g_btMx);
    const bool seen = g_btOwnSeen;
    pthread_mutex_unlock(&g_btMx);
    const long long now = nowMs();
    static long long start = 0;
    static bool searched = false, knownBefore = false;
    if (!start) start = now;
    if (g_btUnitKnown && !knownBefore) { knownBefore = true; g_btOwnAsks = 0; g_btOwnNextMs = 0; }   // ask it there
    if (!g_btUnitKnown && !searched && now - start >= 5000) {   // nothing heard: who has 54/00?
        searched = true;
        printf("[BT] nothing from the Bluetooth unit at %04X in 5 s: BD_Address asked at 2040..205F\n", g_btUnit);
        for (unsigned a = 0x2040; a <= 0x205F; ++a) {
            nbt::most::Msg q;
            q.txType = 0; q.varTag = 1; q.varVal = 0; q.hdrTag = 0xFFFFu;
            q.dst = (uint16_t)a; q.src = (uint16_t)most.deviceId(); q.fblock = 0x54; q.inst = 0x00; q.fkt = 0x201;
            q.opType = 0x1;
            most.send(q);
        }
    }
    if (seen || g_btOwnAsks >= 6 || now < g_btOwnNextMs) return;
    ++g_btOwnAsks;
    g_btOwnNextMs = now + 10000;
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
    m.dst = (uint16_t)g_btUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x54; m.inst = 0x00; m.fkt = 0x201; m.opType = 0x1;
    const bool ok = most.send(m);
    printf("[BT] Get 54/00 201 BD_Address -> %04X (%d): %s\n", g_btUnit, g_btOwnAsks, ok ? "sent" : "FAILED");
}

// queue BTDConnectAs (connect true) / BTDDisconnectAs for `a` with the profile bits `mask` (01 telephone, 02 audio)
void btCdQueue(const uint8_t a[6], bool connect, unsigned mask) {
    g_btCdWant = true;
    g_btCdFkt = connect ? 0xC11 : 0xC12;
    g_btCdMask = mask & 0x07;
    memcpy(g_btCdAddr, a, 6);
    g_btCdTries = 0;
    g_btCdNextMs = nowMs() + (connect ? 1000 : 500);   // after the selection has settled
}

// main thread, every loop (after btAudioIfNeeded)
void btCdIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) return;
    const long long now = nowMs();
    pthread_mutex_lock(&g_btMx);
    const unsigned pending = g_btCdHandle;
    const int result = g_btCdResult;
    if (pending && (result || now - g_btCdSentMs >= 3000)) g_btCdHandle = 0;
    pthread_mutex_unlock(&g_btMx);
    const char* what = g_btCdFkt == 0xC11 ? "BTDConnectAs" : "BTDDisconnectAs";
    if (pending) {
        if (!result && now - g_btCdSentMs < 3000) return;
        if (result == 1) {
            if (g_btCdFkt == 0xC12) g_btDiscDone = true;
            g_btCdWant = false;
            return;
        }
        if (++g_btCdTries >= 36) {
            printf("[BT] %s %02X: %s 36 times (3 min), given up\n", what, g_btCdMask, result ? "refused" : "no answer");
            g_btCdWant = false;
            return;
        }
        g_btCdNextMs = now + 2000;   // with the 3 s wait for the answer: every 5 s
    }
    if (!g_btCdWant || now < g_btCdNextMs) return;
    const unsigned handle = btNextHandle();
    const uint8_t* a = g_btCdAddr;
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = (uint16_t)g_btUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x54; m.inst = 0x00; m.fkt = (uint16_t)g_btCdFkt;
    m.opType = 0x6;
    m.hdrTag = 0xFFFFu;
    const uint8_t d[9] = { (uint8_t)(handle >> 8), (uint8_t)handle, a[0], a[1], a[2], a[3], a[4], a[5], (uint8_t)g_btCdMask };
    m.data.assign(d, d + 9);
    pthread_mutex_lock(&g_btMx);
    g_btCdHandle = handle; g_btCdResult = 0;
    pthread_mutex_unlock(&g_btMx);
    g_btCdSentMs = now;
    const bool ok = most.send(m);
    printf("[BT] %02x:%02x:%02x:%02x:%02x:%02x %s %02X (%s, handle %04X): %s\n", a[0], a[1], a[2], a[3], a[4], a[5],
           what, g_btCdMask, g_btCdFkt == 0xC11 ? "connected: the driver's selection, no phone was the car's telephone" : "Maintain Bluetooth off: disconnected during CarPlay",
           handle, ok ? "sent" : "FAILED");
}

void btWriteMarker(const uint8_t a[6], unsigned sel) {
    uint8_t kept[6];
    unsigned keptSel = 0;
    if (readBtAddr(kBtRestore, kept, &keptSel) && !memcmp(kept, a, 6) && keptSel == sel) return;   // no flash write
    if (FILE* f = fopen(kBtRestore, "w")) {
        if (sel) fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x %02x\n", a[0], a[1], a[2], a[3], a[4], a[5], sel);
        else fprintf(f, "%02x:%02x:%02x:%02x:%02x:%02x\n", a[0], a[1], a[2], a[3], a[4], a[5]);
        fclose(f);
    }
}

// the request is over (done, or taken as already so)
void btDone() {
    if (g_telMode) {   // Maintain Bluetooth unticked: disconnected during the session (connected after it: below)
        if (g_btReqOff) {
            if (!g_btDiscDone && !(g_btCdWant && g_btCdFkt == 0xC12)) btCdQueue(g_btReqAddr, false, 0x03);
        } else
            g_btDiscDone = false;   // the session is over: the next one disconnects again
    }
    if (!g_btReqOff) { g_btEnsureAt = nowMs() + 5000; g_btEnsureAskMs = 0; }   // connected if no phone is (see kBtUser)
    if (g_btReqOff) {
        g_btOff = true;
        memcpy(g_btOffAddr, g_btReqAddr, 6);
        if (g_btOn && !memcmp(g_btOnAddr, g_btReqAddr, 6)) g_btOn = false;
    } else {
        if (g_btOn && !memcmp(g_btOnAddr, g_btReqAddr, 6)) g_btOn = false;
        if (g_btOff && !memcmp(g_btOffAddr, g_btReqAddr, 6)) g_btOff = false;
        if (!g_btOff) unlink(kBtRestore);
    }
}

// main thread, every loop
void btAudioIfNeeded(nbt::most::Client& most) {
    if (!g_btAudio || most.state() != nbt::most::kUp) return;
    const long long now = nowMs();
    pthread_mutex_lock(&g_btMx);
    const unsigned pending = g_btHandle;
    const int result = g_btResult;
    const bool seen = g_btUnitSeen;
    if (pending && (result || now - g_btSentMs >= 3000)) g_btHandle = 0;
    pthread_mutex_unlock(&g_btMx);
    if (pending) {
        if (!result && now - g_btSentMs < 3000) return;                     // waiting for the answer
        if (result == 1) { g_btFails = 0; btDone(); }
        else {
            ++g_btFails;
            const bool off = g_btReqOff;
            if ((seen && g_btFails >= 3) || (off && g_btFails >= 12)) {
                printf("[BT] selection %02X: %s %d times, taken as already so\n", g_btReqSel,
                       result ? "refused" : "no answer", g_btFails);
                g_btFails = 0;
                btDone();
            } else {
                printf("[BT] selection %02X: %s, again in 5 s%s\n", g_btReqSel, result ? "refused" : "no answer",
                       seen ? "" : " (204C not heard yet)");
                g_btNextMs = now + 5000;
            }
        }
    }
    if (now < g_btNextMs) return;
    g_btNextMs = now + 500;
    uint8_t want[6];
    if (readBtAddr(kBtOff, want)) {                                         // a CarPlay session for `want`
        if (g_btOff && !memcmp(want, g_btOffAddr, 6)) return;              // off already
        if (g_btOff) {                                                      // another phone first: its Audio back on
            g_btOn = true;
            memcpy(g_btOnAddr, g_btOffAddr, 6);
            g_btOnSel = g_btOffSel;
            g_btOff = false;
        }
        if (g_btOn && memcmp(g_btOnAddr, want, 6)) {
            btSend(most, g_btOnAddr, g_btOnSel ? g_btOnSel : g_btSelOn, false);
            return;
        }
        if (!g_btOn) {                                                      // its own selection, once per session
            btListSel(want);                                                // logged only (see kBtUser)
            g_btOffSel = btUserSelFor(want);
        } else
            g_btOffSel = g_btOnSel;                                         // the same phone, still to go back
        g_btOn = false;                                                     // the same phone: off instead of on
        btWriteMarker(want, g_btOffSel);
        btSend(most, want, g_btSelOff, true);
        if (g_telMode && !g_btDiscDone && !(g_btCdWant && g_btCdFkt == 0xC12))   // with it, not after its answer
            btCdQueue(want, false, 0x03);
        return;
    }
    if (g_btOff) {                                                          // the session is over
        g_btOn = true;
        memcpy(g_btOnAddr, g_btOffAddr, 6);
        g_btOnSel = g_btOffSel;
        g_btOff = false;
        g_btOnHoldUntil = 0;                                                // a session ended: back now
    }
    if (g_btOn && now < g_btOnHoldUntil) return;                            // the start's leftover waits (see above)
    if (g_btOn && g_btOnHoldUntil) {                                        // 1 min, no session: is a phone connected?
        if (!g_btHoldAskMs) { g_btHoldAskMs = now; telAsk(most); return; }
        bool known = false;
        const bool connected = carPhoneConnected(&known);
        if (!known && now - g_btHoldAskMs < 2000) return;                   // the answers are on their way
        g_btOnHoldUntil = 0;
        g_btHoldAskMs = 0;
        if (connected) {
            g_btOn = false;
            unlink(kBtRestore);
            printf("[BT] no CarPlay session after the start's wait, and a phone is the car's telephone: left as it is\n");
            return;
        }
        printf("[BT] no CarPlay session after the start's wait, no phone connected%s: the driver's selection set again\n",
               known ? "" : " (not known)");
    }
    if (g_btOn) btSend(most, g_btOnAddr, g_btOnSel ? g_btOnSel : g_btSelOn, false);
}

// main thread, every loop: after a give-back, the phone of kBtUser connected when no phone is the car's telephone
void btEnsureIfNeeded(nbt::most::Client& most) {
    if (!g_btAudio || most.state() != nbt::most::kUp) return;
    pthread_mutex_lock(&g_btMx);
    const bool userNew = g_btUserNew;
    uint8_t ua[6];
    memcpy(ua, g_btUserAddr, 6);
    const unsigned usel = g_btUserSel;
    g_btUserNew = false;
    pthread_mutex_unlock(&g_btMx);
    if (userNew) {   // the driver's own choice: kept, and the give-back of a session running now goes to it
        writeBtUser(ua, usel, "chosen in iDrive");
        if (g_btOff && !memcmp(g_btOffAddr, ua, 6)) g_btOffSel = usel & 0x17;
        if (g_btOn && !memcmp(g_btOnAddr, ua, 6) && (usel & 0x17)) g_btOnSel = usel & 0x17;
    }
    const long long now = nowMs();
    if (!g_btEnsureAt || now < g_btEnsureAt) return;
    uint8_t tmp[6];
    if (g_btOn || g_btOff) { g_btEnsureAt = now + 2000; return; }        // a give-back / a session holds the phone
    if (g_telMode && readBtAddr(kBtOff, tmp)) { g_btEnsureAt = 0; return; }   // CarPlay-only: disconnected meanwhile
    uint8_t a[6];
    unsigned sel = 0;
    if (!readBtUser(a, &sel)) { g_btEnsureAt = 0; return; }
    if (!(sel & 0x03)) { g_btEnsureAt = 0; printf("[BT] the driver's selection %02X: nothing to connect\n", sel); return; }
    if (!g_btEnsureAskMs) { g_btEnsureAskMs = now; telAsk(most); return; }
    bool known = false;
    const bool connected = carPhoneConnected(&known);
    if (!known && now - g_btEnsureAskMs < 2000) return;                    // the answers are on their way
    g_btEnsureAt = 0;
    g_btEnsureAskMs = 0;
    if (connected) { printf("[BT] a phone is the car's telephone: no connect needed\n"); return; }
    printf("[BT] no phone is the car's telephone%s: %02x:%02x:%02x:%02x:%02x:%02x connected (%02X)\n",
           known ? "" : " (not known)", a[0], a[1], a[2], a[3], a[4], a[5], sel & 0x03);
    btCdQueue(a, true, sel & 0x03);
}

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
const char* const kSiriMicWant = "/fs/ram3/nbt-cp-siri-mic-want";
const char* const kSiriMicOk = "/fs/ram3/nbt-cp-siri-mic-ok";
const char* const kSiriScenario = "AmxServerRecognition";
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
// The iPhone's call state (nbt_carplay from iAP2: from ringing / dialling to the end, over CarPlay or Bluetooth).
const char* const kPhoneCall = "/fs/ram3/nbt-aa-phonecall";
// No automatic play while the iPhone has a call (car 2026-12-03, user: CarPlay's music played during a call). In the
// CarPlay-only call mode a call whose path failed plays in CarPlay's media mix, so the source goes to CarPlay's for it
// (callSourceIfNeeded); arriving there, the back-on-AUX resume sent PLAY_PAUSE and the iPhone started its music in the
// middle of the call. Every play nbt_knob sends on its own (AUX_BACK_PLAY, VOICE_RESUME, LISTEN_PLAY, CALL_RESUME)
// asks this first; the driver's own keys are not touched. Music playing before an iPhone call comes back after it
// through nbt_carplay (cp_audio.c, "played again after it if the iPhone does not").
bool noPlayInCall(const char* what) {
    if (access(kPhoneCall, F_OK) != 0) return false;
    printf("[Call] %s: not during the iPhone's call\n", what);
    return true;
}
bool telCallNow() { return g_telMode && access(kPhoneCall, F_OK) == 0; }
bool telModeOn() { return g_telMode; }
// The controller's TEL key ("TEL to CarPlay when BT off" ticked: kTelToCp), or the PHONE key without a call, in the
// CarPlay-only call mode with CarPlay running (user 2026-12-03): CarPlay's Phone app instead of iDrive's Telephone
// menu, which has no phone here. nbt_carplay asks the iPhone for it (/fs/ram3/nbt-cp-ui, cp_tel.c); iDrive still
// jumps to its Telephone menu, and the plugin takes it off again (nbt-aa-phone-back): CarPlay in front "5", BACK as
// soon as our page loses the focus (iDrive's history goes straight back to CarPlay); hidden "3", MENU, then the show
// request. Not car-tested.
const char* const kTelToCp = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/tel-to-carplay";
// "Redirect these buttons to CarPlay" (Advanced > its page: MEDIA, TEL, NAV; media-to-phone,
// tel-to-carplay, nav-to-phone; user 2026-12-06; TEL and NAV were Advanced rows of their own before). With a session,
// the key opens the phone's own app at once, as OrpheeGT's build does:
//   - Android Auto: its keys MEDIA 65537, TEL 65540, NAV 65538 (declared in the DHU template's keycodes_supported,
//     aa_video_capture lets them through): its media app, dialer, navigation;
//   - CarPlay: TEL the Phone app (/fs/ram3/nbt-cp-ui, cp_tel.c), NAV and MEDIA by the same keys, which nbt_carplay
//     turns into requestUI maps: / music: (cp_input.c; carplay.nav-url / carplay.media-url replace them).
// iDrive gets its own copy of the key and jumps to its own screen (emulator 2026-12-06: 0.06 .. 0.21 s for all three;
// NAV in the car ~1.3 s, 2026-11-18). That jump is undone with BACK, so it does not stay in iDrive's history:
//   - our page on screen: the plugin sends BACK as soon as our page loses the focus (kRedirect, at most 3 s old);
//   - our page not on screen: redirectIfNeeded (main thread) waits up to 0.4 s for iDrive's screen to change (its
//     HMIControl GraphicalContext, see g_scr), then BACK (back to where the driver was) and the show request; no change
//     by then (a slow jump, or no screen information): the show request at once, and a later jump is the first case.
// Replaces the 1.2 s wait (TEL with our page hidden) and the 4 s re-take of the focus (NAV). Not car-tested.
const char* const kRedirect = "/fs/ram3/nbt-aa-redirect";   // "<key> front|hidden": for the plugin
struct RedirectState { bool active; const char* key; long long t0, backAt; unsigned changes0, s0; bool backSent; };
RedirectState g_rd = {false, "", 0, 0, 0, 0, false};   // under g_scrMx
pthread_mutex_t g_scrMx = PTHREAD_MUTEX_INITIALIZER;
// iDrive's current screen: HmiMain3D's HMIControl (FBlock CF) GraphicalContext (200) status {u8 0, u8, u16 state, ...}
// (emulator: main menu 858, our page 65535). One notification registration
// and one Get once the link is up and HMIControl's address is known (the MOST server's registry: the entry for FBlock CF
// on our device, else the first). Under g_scrMx.
unsigned g_scrAddr = 0, g_scrInst = 0, g_scr = 0, g_scrChanges = 0;
bool g_scrAsk = true, g_scrKnown = false;
void onScrInfo(uint32_t id, const uint8_t* p, uint32_t len, void*) {
    if (id != 0xC0000001u || len < 4) return;
    const uint32_t n = nbt::most::rdLe32(p);
    const unsigned me = g_selfDev;
    unsigned addr = 0, inst = 0;
    for (uint32_t i = 0; i < n && 4 + i * 4 + 4 <= len; ++i) {
        const unsigned a = nbt::most::rdLe16(p + 4 + i * 4), key = nbt::most::rdLe16(p + 6 + i * 4);
        if ((key >> 8) != 0xCF) continue;
        if (!addr || a == me) { addr = a; inst = key & 0xff; }
    }
    if (!addr) return;
    pthread_mutex_lock(&g_scrMx);
    if (addr != g_scrAddr || inst != g_scrInst) { g_scrAddr = addr; g_scrInst = inst; g_scrAsk = true; }
    pthread_mutex_unlock(&g_scrMx);
}
void onScrStatus(const nbt::most::View& m, void*) {
    if (g_selfDev && m.dst != g_selfDev) return;
    if (m.op != 0xC || m.fkt != 0x200 || m.len < 4) return;
    const unsigned state = (unsigned)(m.data[2] << 8 | m.data[3]);
    pthread_mutex_lock(&g_scrMx);
    if (!g_scrKnown || state != g_scr) ++g_scrChanges;
    g_scrKnown = true;
    g_scr = state;
    pthread_mutex_unlock(&g_scrMx);
}
// main thread: the notification registration and the Get, when the link (again) is up
void screenIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) { pthread_mutex_lock(&g_scrMx); g_scrAsk = true; pthread_mutex_unlock(&g_scrMx); return; }
    pthread_mutex_lock(&g_scrMx);
    const bool ask = g_scrAsk && g_scrAddr && g_selfDev;
    const unsigned addr = g_scrAddr, inst = g_scrInst;
    if (ask) g_scrAsk = false;
    pthread_mutex_unlock(&g_scrMx);
    if (!ask) return;
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = (uint16_t)addr; m.src = g_selfDev; m.fblock = 0xCF; m.inst = (uint8_t)inst; m.hdrTag = 0xFFFFu;
    m.fkt = 0x001; m.opType = 0x0;
    const uint8_t reg[5] = { 0x01, (uint8_t)(g_selfDev >> 8), (uint8_t)g_selfDev, 0x02, 0x00 };
    m.data.assign(reg, reg + 5);
    bool ok = most.send(m);
    m.fkt = 0x200; m.opType = 0x1;
    const uint8_t sel = 0;
    m.data.assign(&sel, &sel + 1);
    ok = most.send(m) && ok;
    printf("[Redirect] iDrive's screen: GraphicalContext notification + Get to CF/%02X at %04X: %s\n", inst, addr,
           ok ? "sent" : "FAILED");
}
// callback thread: a redirected key (see above); false = not redirected (no session)
bool redirectKey(const char* key, unsigned aaKey) {
    if (!sessionRunning()) return false;
    const bool hidden = access("/fs/ram3/nbt-aa-hidden", F_OK) == 0;
    if (aaKey == nbt::AAK_TEL) {
        if (FILE* f = fopen("/fs/ram3/nbt-cp-ui", "w")) { fputs("phone\n", f); fclose(f); }
    } else {
        wheelKeyLine(aaKey, 1, "REDIRECT");
        wheelKeyLine(aaKey, 0, "REDIRECT");
    }
    if (FILE* f = fopen(kRedirect, "w")) { fprintf(f, "%s %s\n", key, hidden ? "hidden" : "front"); fclose(f); }
    pthread_mutex_lock(&g_scrMx);
    if (hidden) {
        g_rd.active = true; g_rd.key = key; g_rd.t0 = nowMs(); g_rd.backSent = false;
        g_rd.changes0 = g_scrChanges; g_rd.s0 = g_scr;
    }
    const bool known = g_scrKnown;
    const unsigned s0 = g_scr;
    pthread_mutex_unlock(&g_scrMx);
    printf("[Redirect] %s: %s's own app; %s\n", key, "CarPlay",
           hidden ? (known ? "our page not on screen: BACK after iDrive's jump, then to the front" :
                             "our page not on screen, iDrive's screen not known: to the front") :
                    "our page on screen: the plugin sends BACK after iDrive's jump");
    if (hidden && known) printf("[Redirect]   iDrive's screen now %u\n", s0);
    return true;
}
// main thread, every 20 ms: our page not on screen after a redirected key (see above)
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
void redirectIfNeeded(nbt::most::Client& most) {
    pthread_mutex_lock(&g_scrMx);
    if (!g_rd.active) { pthread_mutex_unlock(&g_scrMx); return; }
    const long long now = nowMs();
    const bool jumped = g_scrKnown && g_scrChanges != g_rd.changes0, back = g_rd.backSent;
    const bool returned = g_scrKnown && g_scr == g_rd.s0;
    const unsigned scr = g_scr;
    bool show = false, sendBack = false;
    if (!back) {
        if (jumped && g_scr != g_rd.s0) { sendBack = true; g_rd.backSent = true; g_rd.backAt = now; }
        else if (now - g_rd.t0 >= 400 || !g_scrKnown) { show = true; g_rd.active = false; }
    } else if (returned || now - g_rd.backAt >= 600) { show = true; g_rd.active = false; }
    const long long age = now - g_rd.t0;
    pthread_mutex_unlock(&g_scrMx);
    if (sendBack) {
        printf("[Redirect] iDrive jumped to screen %u after %lld ms: BACK\n", scr, age);
        sendHmiKey(most, 0x02, "BACK");
    }
    if (show) {
        if (FILE* s = fopen("/fs/ram3/nbt-aa-show", "w")) { fputs("redirect", s); fclose(s); }
        printf("[Redirect] to the front (show request) after %lld ms%s\n", age,
               back ? (returned ? ", iDrive back on its screen" : ", 0.6 s after BACK") : (jumped ? "" : ", no jump seen"));
    }
}
bool telPhoneApp(const char* key) {
    if (!g_telMode || !sessionRunning() || !carPlaySession()) return false;
    const bool hidden = access("/fs/ram3/nbt-aa-hidden", F_OK) == 0;
    if (FILE* f = fopen("/fs/ram3/nbt-cp-ui", "w")) { fputs("phone\n", f); fclose(f); }
    if (FILE* f = fopen("/fs/ram3/nbt-aa-phone-back", "w")) { fputs(hidden ? "3\n" : "5\n", f); fclose(f); }
    printf("[Tel] %s: CarPlay's Phone app (not iDrive's Telephone menu), %s\n", key,
           hidden ? "CarPlay to the front" : "BACK after iDrive's jump");
    return true;
}
nbt::DsiClient g_hf;
pthread_mutex_t g_hfMx = PTHREAD_MUTEX_INITIALIZER;
volatile int g_hfAdd = -2;            // the add's answer: -2 none asked, -1 waiting, else handsfreed's result
bool g_hfActive = false;              // main thread: we added the scenario (or asked to)
long long g_hfSentMs = 0, g_hfNextMs = 0;
// The same client asks for the CarPlay-only call mode's scenario AmxHandsfree_NAD (2026-12-03). The answers (0x80000003
// add, 0x80000004 remove) name no scenario: each goes to the oldest request of its kind still unanswered.
const char* const kNadScenario = "AmxHandsfree_NAD";
volatile int g_nadAdd = -2;           // the NAD scenario's add answer: -2 none asked, -1 waiting, else the result
struct HfAsked { uint32_t req; bool nad; };
HfAsked g_hfAsked[8];
int g_hfAskedN = 0;                   // under g_hfMx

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
bool hfSend(uint32_t req, const char* why) { return hfSendScenario(req, kSiriScenario, false, why); }

void hfRemove(const char* why) {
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

// --- the CarPlay-only call mode: the car's own ring / call connections (2026-12-03, not car-tested) ---
// "Maintain Bluetooth" unticked (g_telMode): nbt_carplay plays the iPhone's calls the car's own way (docs/CARPLAY.md),
// after the knowledge base shared with us (its sections 3, 4 and 7, car-proven there). nbt_carplay opens the streams;
// the audio manager's focus (and, for the call, natp's scenario) is ours to ask for, over DSI:
//   DMMAudioManagement / AudioManagement 1.0; every request's payload the pair {u32 source, u32 sink} (little endian):
//   ring (0x80, 0x01) -> connection 093, call (0x15, 0x01) -> 090. Up: the info ids 0x80000000..0x80000007 registered
//   with a fresh registration id, request 5 RegisterResponses, 2 RequestFocus, wait info 0x80000003 StartAudio (3 s),
//   4 MakeAudible, wait 0x80000004 SetAudible (3 s); 0x80000007 ErrorAudio = failed. Down: 3 ReleaseFocus, wait
//   0x80000006 StopAudio (1.5 s, logged only), 8 UnregisterResponses.
// CAR-INPUT(am-registration): how the registration id goes with a message is not in the knowledge base. Taken here
// as the DSI stream's last argument (DsiClient::sendStream; 0 everywhere else); NBT_AM_REG=payload appends it to the
// pair instead, NBT_AM_REG=none leaves it out (plain setNotification, pair only). Every answer is logged (the client
// is not quiet).
// nbt_carplay -> us: kTelWant, one line "<ring | scenario | call> <counter>", rewritten every second while it wants it
// (the counter not moving for 3 s = nbt_carplay is gone: released as for no line). Us -> nbt_carplay: kTelHave, one
// line "<what> <waiting | ok | failed> <the want's counter>" or "none <counter>". After a failure nothing is asked
// again until the line changes.
// Our own 093 / 090 (from our focus request until the connection leaves the table after our release) are no call of
// the car's own: not in callState (/fs/ram3/nbt-aa-call), not "interrupting".
const char* const kTelWant = "/fs/ram3/nbt-cp-tel-want";
const char* const kTelHave = "/fs/ram3/nbt-cp-tel-have";
nbt::DsiClient g_am;
pthread_mutex_t g_amMx = PTHREAD_MUTEX_INITIALIZER;
enum { AM_REG_HEADER, AM_REG_PAYLOAD, AM_REG_NONE };
int g_amReg = AM_REG_HEADER;
uint32_t g_amRegNext = 0x4e42;          // registration ids, each up a fresh one
struct TelFocus {
    const char* name;
    uint32_t source, sink;
    int step;                           // 0 down, 1 waiting for StartAudio, 2 for SetAudible, 3 up, 4 releasing
    long long at;                       // when the step began
    uint32_t regId;
    volatile bool ours;                 // its connection counts as ours (see above)
    volatile bool inTable;              // MOST thread: its connection is in 100E's table
    volatile int startAudio, setAudible, stopAudio, error;   // DSI thread: infos for this pair since the request
    long long releasedMs, goneMs;       // its last ReleaseFocus; when its connection left the table after that
};
TelFocus g_telRing = { "ring", 0x80, 0x01, 0, 0, 0, false, false, 0, 0, 0, 0, 0, 0 };
TelFocus g_telCall = { "call", 0x15, 0x01, 0, 0, 0, false, false, 0, 0, 0, 0, 0, 0 };

uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// Safety (the knowledge base's section 7, each rule from a car session there; 2026-12-03, not car-tested here):
// - a client that dies keeps its focus (the radio stays muted until something releases it): before every focus /
//   scenario request kTelHeld lists what is held or asked for ("focus 0x80", "focus 0x15", "scenario
//   AmxHandsfree_NAD"); at the next start whatever it lists is released / removed (any client may release a focus), then
//   the file goes. RAM: a reboot takes everything down anyway.
// - the foreign guard: a telephone connection of someone else in 100E's table (the list of isBmwMicConnection, our own
//   093 / 090 excepted: see TelFocus::ours) = everything down at once, nothing up while it lasts; kTelForeign holds its
//   id for nbt_carplay (its plan goes down too), kTelHave says "blocked".
// - the kill switch NBT_CP_TEL=0 (main: g_telMode).
const char* const kTelHeld = "/fs/ram3/nbt-cp-tel-held";
const char* const kTelForeign = "/fs/ram3/nbt-cp-tel-foreign";
volatile unsigned g_telForeign = 0;     // MOST thread: the first foreign telephone connection in the table (0 none)

void onAmAttached(nbt::DsiClient*, void*) { printf("[Tel] audio manager (DMMAudioManagement) attached\n"); }
void onAmData(nbt::DsiClient*, uint32_t type, uint32_t id, uint32_t seq, const uint8_t* p, uint32_t len, void*) {
    if (id < 0x80000000u || id > 0x80000007u) return;
    const bool pair = p && len >= 4;
    const uint32_t src = pair ? le32(p) : 0;
    TelFocus* f = src == g_telRing.source ? &g_telRing : src == g_telCall.source ? &g_telCall : 0;
    if (!pair) f = g_telRing.step == 1 || g_telRing.step == 2 || g_telRing.step == 4 ? &g_telRing
                 : g_telCall.step == 1 || g_telCall.step == 2 || g_telCall.step == 4 ? &g_telCall : 0;
    const char* const what = id == 0x80000003u ? "StartAudio" : id == 0x80000004u ? "SetAudible"
                           : id == 0x80000006u ? "StopAudio" : id == 0x80000007u ? "ErrorAudio" : "info";
    printf("[Tel] %s (0x%08x, type 0x%x, seq %u) for %s%s\n", what, id, type, seq, f ? f->name : "nothing of ours",
           pair ? "" : " (no pair in it: taken for the one waiting)");
    if (!f) return;
    if (id == 0x80000003u) f->startAudio = 1;
    else if (id == 0x80000004u) f->setAudible = 1;
    else if (id == 0x80000006u) f->stopAudio = 1;
    else if (id == 0x80000007u) f->error = 1;
}

// one AudioManagement request with the pair (main thread, as the Siri requests; every send under g_amMx)
bool amSend(uint32_t req, const TelFocus& f, bool withReg, const char* what) {
    std::vector<uint8_t> p;
    nbt::DsiClient::putU32(p, f.source);
    nbt::DsiClient::putU32(p, f.sink);
    if (withReg && g_amReg == AM_REG_PAYLOAD) nbt::DsiClient::putU32(p, f.regId);
    pthread_mutex_lock(&g_amMx);
    const bool ok = g_am.attached() &&
                    g_am.sendStream(0x100u, req, p, withReg && g_amReg == AM_REG_HEADER ? f.regId : 0);
    pthread_mutex_unlock(&g_amMx);
    printf("[Tel] %s %s (%02X, %02X)%s: %s\n", what, f.name, f.source, f.sink,
           withReg && g_amReg != AM_REG_NONE ? " with the registration id" : "", ok ? "sent" : "FAILED");
    return ok;
}

bool g_nadHeld = false;                 // natp's call scenario: added, or asked and not answered (removed on the way down)
// main thread: a ring / call path is asked for or held (telIfNeeded), and when that was last so
bool g_telBusy = false;
long long g_telBusyMs = 0;

void telHeldWrite() {
    const bool ring = g_telRing.step != 0, call = g_telCall.step != 0;
    if (!ring && !call && !g_nadHeld) { unlink(kTelHeld); return; }
    if (FILE* f = fopen(kTelHeld, "w")) {
        if (ring) fputs("focus 0x80\n", f);
        if (call) fputs("focus 0x15\n", f);
        if (g_nadHeld) fputs("scenario AmxHandsfree_NAD\n", f);
        fclose(f);
    }
}

// at the start: what a nbt_knob before us left held (kTelHeld), released once the DSI clients are attached
int g_telCleanup = 0;                   // 1 focus 0x80, 2 focus 0x15, 4 scenario
long long g_telCleanupSince = 0;
bool hfSendScenario(uint32_t req, const char* scenario, bool nad, const char* why);
bool amSend(uint32_t req, const TelFocus& f, bool withReg, const char* what);
void telCleanupLoad() {
    char line[64];
    FILE* f = fopen(kTelHeld, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "focus 0x80", 10)) g_telCleanup |= 1;
        else if (!strncmp(line, "focus 0x15", 10)) g_telCleanup |= 2;
        else if (!strncmp(line, "scenario", 8)) g_telCleanup |= 4;
    }
    fclose(f);
    g_telCleanupSince = nowMs();
    printf("[Tel] left held by an earlier run: %s%s%s\n", g_telCleanup & 1 ? "ring focus " : "",
           g_telCleanup & 2 ? "call focus " : "", g_telCleanup & 4 ? "AmxHandsfree_NAD" : "");
}
// true while it is still to be done (nothing new is asked meanwhile)
bool telCleanupStep() {
    if (!g_telCleanup) return false;
    if (g_telCleanup & 3 && g_am.attached()) {
        if (g_telCleanup & 1) amSend(3, g_telRing, false, "ReleaseFocus (left over)");
        if (g_telCleanup & 2) amSend(3, g_telCall, false, "ReleaseFocus (left over)");
        g_telCleanup &= ~3;
    }
    if (g_telCleanup & 4 && g_hf.attached()) {
        hfSendScenario(4, "AmxHandsfree_NAD", true, "left over");
        g_telCleanup &= ~4;
    }
    if (g_telCleanup && nowMs() - g_telCleanupSince > 30000) {
        printf("[Tel] left-over release: the DSI clients not attached in 30 s, given up\n");
        g_telCleanup = 0;
    }
    if (!g_telCleanup) unlink(kTelHeld);
    return g_telCleanup != 0;
}

// the answer carries the counter of the want it answers (g_telWantN), so nbt_carplay never takes an answer left over
// from an earlier request (a "call ok" of the last call) for one to its new request
unsigned long g_telWantN = 0;
void telHave(const char* line) {
    static char last[32] = "";
    static unsigned long lastN = ~0ul;
    if (!strcmp(last, line) && lastN == g_telWantN) return;
    if (strcmp(last, line)) printf("[Tel] -> nbt_carplay: %s\n", line);
    snprintf(last, sizeof(last), "%s", line);
    lastN = g_telWantN;
    if (FILE* f = fopen(kTelHave, "w")) { fprintf(f, "%s %lu\n", line, g_telWantN); fclose(f); }
}

// up: registrations, RegisterResponses, RequestFocus (the rest in telFocusStep). False: not even sent.
bool telFocusUp(TelFocus& f) {
    f.regId = ++g_amRegNext;
    f.startAudio = f.setAudible = f.stopAudio = f.error = 0;
    f.goneMs = 0;
    pthread_mutex_lock(&g_amMx);
    bool ok = g_am.attached();
    for (uint32_t k = 0; ok && k < 8; ++k) {
        std::vector<uint8_t> none;
        ok = g_amReg == AM_REG_HEADER ? g_am.sendStream(0x101u, 0x80000000u + k, none, f.regId)
                                      : g_am.setNotification(0x80000000u + k);
    }
    pthread_mutex_unlock(&g_amMx);
    printf("[Tel] %s: info ids 0x80000000..7 registered (id %u): %s\n", f.name, f.regId, ok ? "sent" : "FAILED");
    if (!ok) return false;
    f.step = 1;                          // held from here on (kTelHeld before the requests)
    telHeldWrite();
    if (!amSend(5, f, true, "RegisterResponses")) { f.step = 0; telHeldWrite(); return false; }
    f.ours = true;
    if (!amSend(2, f, false, "RequestFocus")) {
        amSend(8, f, true, "UnregisterResponses");
        f.step = 0;
        telHeldWrite();
        return false;
    }
    f.at = nowMs();
    return true;
}

void telFocusDown(TelFocus& f, const char* why) {
    if (f.step == 0 || f.step == 4) return;
    printf("[Tel] %s down (%s)\n", f.name, why);
    amSend(3, f, false, "ReleaseFocus");
    f.step = 4;
    f.at = f.releasedMs = nowMs();
}

// main thread: one focus's progress; returns 1 when it came up now, -1 when it failed now, 0 otherwise
int telFocusStep(TelFocus& f) {
    const long long now = nowMs();
    if (f.step == 4) {   // releasing: StopAudio or 1.5 s (logged only), then UnregisterResponses
        if (f.stopAudio || now - f.at >= 1500) {
            printf("[Tel] %s released (%s)\n", f.name, f.stopAudio ? "StopAudio" : "no StopAudio in 1.5 s");
            amSend(8, f, true, "UnregisterResponses");
            f.step = 0;
            telHeldWrite();
        }
        return 0;
    }
    if (f.step == 0) {
        if (f.ours && !f.inTable) { f.ours = false; f.goneMs = now; }   // our connection has left the table
        return 0;
    }
    if (f.error) { telFocusDown(f, "ErrorAudio"); return -1; }
    if (f.step == 1) {
        if (f.startAudio) {
            if (!amSend(4, f, false, "MakeAudible")) { telFocusDown(f, "MakeAudible not sent"); return -1; }
            f.step = 2;
            f.at = now;
        } else if (now - f.at >= 3000) { telFocusDown(f, "no StartAudio in 3 s"); return -1; }
    } else if (f.step == 2) {
        if (f.setAudible) {
            f.step = 3;
            printf("[Tel] %s up (connection %03X)\n", f.name, f.source == 0x80 ? 0x093 : 0x090);
            return 1;
        }
        if (now - f.at >= 3000) { telFocusDown(f, "no SetAudible in 3 s"); return -1; }
    }
    return 0;
}

// what nbt_carplay wants now: "ring", "scenario", "call" or "" (none, or it stopped refreshing it)
std::string telWant() {
    static std::string last;
    static unsigned long counter = ~0ul;
    static long long movedMs = 0;
    static long long emptyMs = 0;       // since when the file reads as nothing after a want
    static bool emptySaid = false;
    char b[48] = "", what[16] = "";
    unsigned long n = 0;
    if (FILE* f = fopen(kTelWant, "r")) {
        if (!fgets(b, sizeof(b), f)) b[0] = 0;
        fclose(f);
    }
    if (sscanf(b, "%15s %lu", what, &n) != 2) what[0] = 0;
    const long long now = nowMs();
    // "nothing" only once it lasts 500 ms (car 2026-12-12): an nbt_carplay that rewrites the file in place could be
    // read between its truncate and its write, and that empty read took the call connection down mid-call (the far
    // end unheard; once the connection did not come back). nbt_carplay now renames a whole file over it; this guards
    // older ones and anything else that reads empty for a moment.
    if (!what[0] && !last.empty()) {
        if (!emptyMs) emptyMs = now;
        if (now - emptyMs < 500) { snprintf(what, sizeof(what), "%s", last.c_str()); n = counter; }
        else if (!emptySaid) { emptySaid = true; printf("[Tel] %s: the want file reads as nothing for 500 ms: as none\n", last.c_str()); }
    } else { emptyMs = 0; emptySaid = false; }
    if (n != counter || what != last) { counter = n; last = what; movedMs = now; }
    if (what[0]) g_telWantN = n;
    if (what[0] && now - movedMs >= 3000) {
        static bool told = false;
        if (!told) { told = true; printf("[Tel] %s: nbt_carplay stopped asking (3 s): as none\n", what); }
        return std::string();
    }
    return what;
}

bool g_telFailed = false;               // the last want failed: nothing again until it changes
std::string g_telLast;
// natp's call scenario (the knowledge base's section 4): AddAmxAudioScenario("AmxHandsfree_NAD"), answered 0 within
// 5 s = added; not AmxHandsfreeRefCh_NAD (its echo reference is the external amplifier's return, flat without that
// connection: no echo cancelling). Removed after the call focus is down, only if the add was answered 0 or never
// answered (then it may be set).
bool g_nadOk = false;                   // answered 0
long long g_nadAskedMs = 0;

void nadRemove(const char* why) {
    if (!g_nadHeld) return;
    hfSendScenario(4, kNadScenario, true, why);
    g_nadHeld = g_nadOk = false;
    g_nadAdd = -2;
    telHeldWrite();
}

// main thread, every loop (only in the CarPlay-only call mode)
void telIfNeeded() {
    static unsigned foreignShown = 0;
    const unsigned foreign = g_telForeign;
    if (foreign != foreignShown) {   // kTelForeign for nbt_carplay
        foreignShown = foreign;
        if (foreign) {
            if (FILE* f = fopen(kTelForeign, "w")) { fprintf(f, "%03x\n", foreign); fclose(f); }
            printf("[Tel] foreign telephone connection %03X: everything down, nothing up while it lasts\n", foreign);
        } else {
            unlink(kTelForeign);
            printf("[Tel] the foreign telephone connection is gone\n");
        }
    }
    const bool cleaning = telCleanupStep();
    const std::string want = foreign || cleaning ? std::string() : telWant();
    g_telBusy = !want.empty() || g_telRing.step || g_telCall.step || g_nadHeld;   // callSourceIfNeeded
    if (g_telBusy) g_telBusyMs = nowMs();
    const bool wantCall = want == "call", wantScenario = wantCall || want == "scenario";
    if (want != g_telLast) { g_telLast = want; g_telFailed = false; }
    if (want != "ring") telFocusDown(g_telRing, want.empty() ? "nbt_carplay wants nothing" : "the call instead");
    if (!wantCall) telFocusDown(g_telCall, want.empty() ? "nbt_carplay wants nothing" : "the call is not wanted");
    if (telFocusStep(g_telRing) < 0) g_telFailed = true;
    if (telFocusStep(g_telCall) < 0) g_telFailed = true;
    // the order down: the call focus released and unregistered first, then the scenario
    if (!wantScenario && g_telCall.step == 0) nadRemove("the call path is down");
    if (want == "ring") {
        if (g_telRing.step == 0 && !g_telFailed) {
            if (!telFocusUp(g_telRing)) { printf("[Tel] ring: the audio manager is not there\n"); g_telFailed = true; }
        }
        telHave(g_telFailed ? "ring failed" : g_telRing.step == 3 ? "ring ok" : "ring waiting");
        return;
    }
    if (wantScenario) {
        const long long now = nowMs();
        // after a ring: its focus released and its connection 093 out of the car's table first, or natp's call path
        // stays silent for the whole call (call_after_ring.hpp)
        const bool ringGone = callring::mayStart(g_telRing.step, g_telRing.ours, g_telRing.releasedMs,
                                                 g_telRing.goneMs, now);
        static bool ringWaitSaid = false;
        if (!g_nadHeld && !g_telFailed && g_telRing.step == 0 && !ringGone && !ringWaitSaid) {
            ringWaitSaid = true;
            printf("[Tel] call: the ring's connection 093 is still in the table: natp's call path waits for it\n");
        }
        if (!g_nadHeld && !g_telFailed && ringGone) {
            if (ringWaitSaid)
                printf("[Tel] call: natp's call path asked %lld ms after the ring's release (%s)\n",
                       now - g_telRing.releasedMs, g_telRing.ours ? "093 still in the table: given up" : "093 gone");
            ringWaitSaid = false;
            g_nadHeld = true;            // kTelHeld before the request
            telHeldWrite();
            if (!hfSendScenario(3, kNadScenario, true, "the call path")) {
                printf("[Tel] call: handsfreed is not there\n");
                g_nadHeld = false;
                telHeldWrite();
                g_telFailed = true;
            } else {
                g_nadOk = false;
                g_nadAdd = -1;
                g_nadAskedMs = now;
            }
        }
        if (g_nadHeld && !g_nadOk) {
            const int r = g_nadAdd;
            if (r == 0) {
                g_nadOk = true;
                printf("[Tel] %s added after %lld ms\n", kNadScenario, now - g_nadAskedMs);
            } else if (r > 0 || r < -1) {
                printf("[Tel] %s refused (%d)\n", kNadScenario, r);
                g_nadHeld = false;
                g_telFailed = true;
            } else if (now - g_nadAskedMs >= 5000) {
                printf("[Tel] %s: no answer in 5 s (it may be set: removed on the way down)\n", kNadScenario);
                g_telFailed = true;
            }
        }
        if (wantCall && g_nadOk && g_telCall.step == 0 && !g_telFailed) {
            if (!telFocusUp(g_telCall)) { printf("[Tel] call: the audio manager is not there\n"); g_telFailed = true; }
        }
        if (!wantCall)
            telHave(g_telFailed ? "scenario failed" : g_nadOk ? "scenario ok" : "scenario waiting");
        else
            telHave(g_telFailed ? "call failed" : g_telCall.step == 3 ? "call ok" : "call waiting");
        return;
    }
    if (foreign) {
        char b[24];
        snprintf(b, sizeof(b), "blocked %03x", foreign);   // its counter does not matter: taken as it is
        telHave(b);
    } else if (g_telRing.step == 0 && g_telCall.step == 0 && !g_nadHeld) telHave("none");
}

// --- BMW's voice control over CarPlay music (2026-11-20) ---
// A short press of the steering-wheel voice button starts the car's own voice dialog, which mutes the music; the phone
// would keep playing into the mute. While CarPlay's source plays and the phone plays, the short press pauses the
// phone (PLAY_PAUSE), and it plays again when the dialog is over: when CarPlay's source, muted by the dialog's
// interrupting connection (state 04 in the 100E table), plays again (state 00). If the source is not muted within 4 s
// of the press, the dialog did not take the sound and the phone plays again then. Leaving CarPlay's source in the
// meantime drops the resume. A long press is the Google Assistant (CcsInput, NBT_PTT_ASSISTANT): nothing here.
// Calls (user 2026-11-20: pause on a call made / answered in iDrive, play again after it). Car 2026-11-20: a call
// does not mute CarPlay's source with state 04; it adds connection 090 to the 100E table (00 f6 01 00 90 01, then
// 00 f6 00 00 90 00). While 090 (or 093, the second phone's in the same category: a guess) is in the table, the
// phone is paused if it played on CarPlay's source; it plays again when the call connection is gone.
// NBT_CALL_PAUSE=0 off.
bool g_callPause = true;
bool g_callActive = false, g_callPaused = false;   // under g_voiceMx
bool isCallConnection(unsigned id) { return id == 0x090 || id == 0x093; }
bool g_voiceHeld = false;
long long g_voiceDownMs = 0;
bool g_voicePaused = false, g_voiceMuted = false;
long long g_voicePausedMs = 0;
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
        if (!g_voiceHeld) { g_voiceHeld = true; g_voiceDownMs = t; }
        return;
    }
    if ((v != 0 && v != 3) || !g_voiceHeld) return; // 2 ignored; a release copy after the first one
    g_voiceHeld = false;
    if (v == 3 || t - g_voiceDownMs >= 750) return; // cancelled, or a long press (the Assistant)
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
    pthread_mutex_lock(&g_voiceMx);
    if (g_voicePaused && !g_voiceMuted && nowMs() - g_voicePausedMs > 4000) voiceResume("source not muted within 4 s");
    pthread_mutex_unlock(&g_voiceMx);
}

// Call end (user 2026-11-20: an incoming call paused the music, picking it up played it again; it must stay paused
// until the call is over). Ringing and talking need not be one unbroken connection 090 in the table. So the call ends
// only once the table has had no call connection and no other interrupting connection (not a main source, not our b8)
// for 2 s; the [Source] table lines show what the car did.
long long g_callGoneMs = 0;                    // under g_voiceMx: the call connection left the table (0 = still there)
// CarPlay (user 2026-12-01): the iPhone's own calls are left to the iPhone (it pauses and resumes its music itself);
// only another phone's call on the car's telephone pauses CarPlay's music. Which one it is: the iPhone's call state
// (kPhoneCall) 1.5 s after the call connection came; then the explicit Pause (127, media HID 2), and Play (126) after.
long long g_callCpCheckMs = 0;                 // under g_voiceMx: when to decide (0 = nothing to decide)
bool g_callCpPaused = false;                   // under g_voiceMx: that pause was CarPlay's (Play 126 after, not 85)

// under g_voiceMx: the call is over
void callOver() {
    g_callActive = false;
    g_callGoneMs = 0;
    g_callCpCheckMs = 0;
    unlink("/fs/ram3/nbt-aa-call");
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
    // the HMI plugin sends iDrive's call screen back while CarPlay was on screen (aa_entry_plugin, kCall)
    if (FILE* cf = fopen("/fs/ram3/nbt-aa-call", "w")) fclose(cf);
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


// --- the car's telephone: is a phone connected to it? (2026-12-01) ---
// User 2026-12-01: "no 093 / 090 yet" was no test for "only over CarPlay": a call made from CarPlay by an iPhone that is
// also the car's Bluetooth telephone has none for its first seconds either, and got the CarPlay-only handling. The car's
// telephone itself says whether a phone is connected: HmiMain3D's CPxyTelephone, FBlock 50 (base constructor 0x50,
// inst), at 204E (car 2026-12-01, nbt_key: 50/02 answered from 204E, iDrive gets its statuses there), function 700
// PhoneConnectionStatus, one byte (01 with the iPhone connected over Bluetooth, car 2026-12-01; 00 taken as none, not
// checked). When the iPhone reports a call, nbt_knob asks (Get) instances 01 and 02: any non-zero = a phone is the car's
// telephone (its own call path, iDrive's call screen); all zero or no such instance (error) = the call is only over
// CarPlay; no answer within 1.5 s = not known, nothing done. Another phone as the car's telephone while the iPhone is
// only on CarPlay counts as "a phone" too: then nothing is done for the iPhone's call (not handled).
volatile int g_telConn[3] = { -1, -1, -1 };   // per instance 1, 2: -1 no answer yet, -2 error (no such instance), else
volatile int g_telLive[3] = { -1, -1, -1 };   // latest PhoneConnectionStatus (never cleared by telAsk; for TEL forwarding)
long long g_telAskMs = 0;
bool g_telNotifyAsk = true;
unsigned g_telNotifyUnit = 0;
long long g_telPollNext = 0;
// a phone is the car's telephone: any instance non-zero; *known once both instances have answered (or erred)
bool carPhoneConnected(bool* known) {
    *known = g_telConn[1] != -1 && g_telConn[2] != -1;
    return g_telConn[1] > 0 || g_telConn[2] > 0;
}
// latest known telephone connection in iDrive (for "TEL opens Phone app when no telephone in iDrive")
bool idriveTelephoneConnected() {
    return g_telLive[1] > 0 || g_telLive[2] > 0;
}
// the telephone unit's address, learned as the Bluetooth unit's (g_btUnit): 204E until a server message on 50/xx
volatile unsigned g_telUnit = 0x204E;
void onTelephone(const nbt::most::View& m, void*) {
    if ((m.op == 0xC || m.op == 0xD) && m.src >= 0x2000 && m.src <= 0x2FFF && m.src != g_telUnit) {
        printf("[Tel] the telephone unit is at %04X (50/%02X fkt %03X op %X)\n", m.src, m.inst, (unsigned)m.fkt, m.op);
        g_telUnit = m.src;
    }
    if (m.src != g_telUnit || m.fkt != 0x700 || m.inst < 1 || m.inst > 2) return;
    int val;
    if (m.op == 0xC && m.len >= 1) val = m.data[0];
    else if (m.op == 0xF || m.op == 0x9) val = -2;
    else return;
    const int prevConn = g_telConn[m.inst];
    const int prevLive = g_telLive[m.inst];
    g_telConn[m.inst] = val;
    g_telLive[m.inst] = val;
    if (prevConn == -1 || val != prevLive)
        printf("[Tel] 50/%02X PhoneConnectionStatus: %s %02x\n", m.inst, m.op == 0xC ? "status" : "error",
               m.len >= 1 ? m.data[0] : 0);
}
// main thread: subscribe to 50/01..02 PhoneConnectionStatus on link up (and poll every 10 s while TEL forwarding is on
// during a session as a fallback if 50/xx does not push notifications), keeping g_telLive fresh without touching g_telConn
void telStatusIfNeeded(nbt::most::Client& most) {
    if (most.state() != nbt::most::kUp) { g_telNotifyAsk = true; return; }
    const unsigned unit = g_telUnit;
    const uint16_t me = (uint16_t)most.deviceId();
    if (!me) return;
    const long long now = nowMs();
    if (g_telNotifyAsk || unit != g_telNotifyUnit) {
        g_telNotifyAsk = false;
        g_telNotifyUnit = unit;
        g_telPollNext = now + 10000;
        bool ok = true;
        for (uint8_t inst = 1; inst <= 2; ++inst) {
            nbt::most::Msg m;
            m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
            m.dst = (uint16_t)unit; m.src = me; m.fblock = 0x50; m.inst = inst; m.fkt = 0x001; m.opType = 0x0;
            const uint8_t reg[5] = { 0x01, (uint8_t)(me >> 8), (uint8_t)me, 0x07, 0x00 };
            m.data.assign(reg, reg + 5);
            ok = most.send(m) && ok;
            m.fkt = 0x700; m.opType = 0x1; m.data.clear();
            ok = most.send(m) && ok;
        }
        printf("[Tel] PhoneConnectionStatus notification + Get to 50/01..02 at %04X: %s\n", unit, ok ? "sent" : "FAILED");
        return;
    }
    if (now >= g_telPollNext && now - g_telAskMs >= 3000 && sessionRunning() && access(kTelToCp, F_OK) == 0 &&
        access("/fs/ram3/nbt-aa-hmi-down", F_OK) != 0) {
        g_telPollNext = now + 10000;
        for (uint8_t inst = 1; inst <= 2; ++inst) {
            nbt::most::Msg m;
            m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
            m.dst = (uint16_t)unit; m.src = me; m.fblock = 0x50; m.inst = inst; m.fkt = 0x700; m.opType = 0x1;
            most.send(m);
        }
    }
}
void telAsk(nbt::most::Client& most) {
    g_telConn[1] = g_telConn[2] = -1;
    g_telAskMs = nowMs();
    for (uint8_t inst = 1; inst <= 2; ++inst) {
        nbt::most::Msg m;
        m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
        m.dst = (uint16_t)g_telUnit; m.src = (uint16_t)most.deviceId(); m.fblock = 0x50; m.inst = inst; m.fkt = 0x700; m.opType = 0x1;
        const bool ok = most.send(m);
        printf("[Tel] Get 50/%02X PhoneConnectionStatus -> %04X: %s\n", inst, g_telUnit, ok ? "sent" : "FAILED");
    }
}
// 1 only over CarPlay, 0 a phone is connected to the car's telephone, -1 not known (yet)
int telCpOnly() {
    const int a = g_telConn[1], b = g_telConn[2];
    if (a > 0 || b > 0) return 0;
    const bool late = nowMs() - g_telAskMs >= 1500;
    if (a == -1 && b == -1) return -1;
    if ((a == -1 || b == -1) && !late) return -1;   // one still to come
    return 1;
}

// --- a call only over CarPlay: the source to CarPlay's for it, back afterwards (user 2026-11-30) ---
// When no phone is connected to the car's telephone (above), the iPhone's calls come only over CarPlay: the iPhone
// reports a call (kPhoneCall, from ringing / dialling to the end). Then the source goes to CarPlay's (f6) unless it is
// already, so the call plays in CarPlay's sound; when the call is over, back to the one before (or f6 removed when there
// was none), unless the driver chose another source meanwhile. Car sources left for the call (Bluetooth audio, USB, ...)
// are paused by iDrive itself on the switch, as on any source change (a guess, not checked); the phone is not paused for
// our switch back (onSource's "left" pause).
bool g_callSwitched = false;            // we switched to CarPlay's source for the call
int g_sourceBeforeCall = -1;            // the source then (-2 none)
bool g_phoneSeen = false;               // kPhoneCall seen at the last check
long long g_callSourceNext = 0;
long long g_phoneSinceMs = 0;           // when kPhoneCall came
// The CarPlay-only call mode (car 2026-12-03, user: an outgoing call showed the telephone volume briefly, then the
// entertainment volume again): our own 093 / 090 are not the car's call (no nbt-aa-call), so the iPhone's call counted
// as "only over CarPlay" and the source went to CarPlay's media source over our call connection. In that mode the
// switch waits: none while a ring / call path is asked for or held (g_telBusy) or within 2 s of it, none in the first
// 4 s of a call (the paths come up within ~2 s); only a call without them (failed: its sound is in CarPlay's media mix,
// which needs CarPlay's source to be heard) switches, as before. Not car-tested.

void callSourceIfNeeded(nbt::most::Client& most) {
    const long long now = nowMs();
    if (now < g_callSourceNext) return;
    g_callSourceNext = now + 200;
    const bool phone = access(kPhoneCall, F_OK) == 0 && sessionRunning();
    if (phone && !g_phoneSeen) { telAsk(most); g_phoneSinceMs = now; }   // a new call: ask the car's telephone
    g_phoneSeen = phone;
    const bool cpOnly = phone && telCpOnly() == 1 && access("/fs/ram3/nbt-aa-call", F_OK) != 0;
    if (cpOnly != g_cpOnly) printf("[Call] call only over CarPlay: %s\n", cpOnly ? "yes" : "no");
    g_cpOnly = cpOnly;
    if (cpOnly && !g_callSwitched) {
        if (g_lastSource == (int)g_auxSource || g_lastSource == -1) return;   // on it already / not known yet
        if (g_telMode && (g_telBusy || now - g_telBusyMs < 2000 || now - g_phoneSinceMs < 4000)) {
            static long long told = 0;
            if (g_telBusy && told != g_phoneSinceMs) {
                told = g_phoneSinceMs;
                printf("[Call] CarPlay-only call mode: the call is on our call path, the source stays %02X\n",
                       g_lastSource < 0 ? 0xFF : g_lastSource);
            }
            return;
        }
        g_sourceBeforeCall = g_lastSource;
        g_callSwitched = true;
        printf("[Call] call only over CarPlay: source %02X -> %02X\n", g_lastSource < 0 ? 0xFF : g_lastSource, g_auxSource);
        requestSource(most, g_auxSource);
    } else if (!phone && g_callSwitched) {
        g_callSwitched = false;
        if (g_lastSource != (int)g_auxSource) {
            printf("[Call] call over, source %02X chosen meanwhile: left as it is\n", g_lastSource < 0 ? 0xFF : g_lastSource);
            return;
        }
        g_callBackMs = now;
        if (g_sourceBeforeCall == -2) {
            const unsigned h = connectionCmd(most, 0x054, g_auxSource);
            printf("[Call] call over: no source before, remove %02X (handle %04X)\n", g_auxSource, h);
        } else {
            printf("[Call] call over: back to %02X\n", g_sourceBeforeCall);
            requestSource(most, (unsigned)g_sourceBeforeCall);
        }
    }
}

// main thread: the call connection has stayed gone for 2 s
void callIfNeeded() {
    pthread_mutex_lock(&g_voiceMx);
    if (g_callActive && g_callCpCheckMs && nowMs() >= g_callCpCheckMs) {
        g_callCpCheckMs = 0;
        const int st = mediaState();
        if (access(kPhoneCall, F_OK) == 0) {
            printf("[Call] the iPhone's own call: its music left to the iPhone\n");
        } else if (g_callPause && !g_voicePaused && sessionRunning() && g_lastSource == (int)g_auxSource && st == 2) {
            printf("[Call] another phone's call: pause CarPlay until it is over\n");
            wheelKeyLine(127, 1, "CALL_PAUSE");
            wheelKeyLine(127, 0, "CALL_PAUSE");
            g_callPaused = true;
            g_callCpPaused = true;
        } else {
            printf("[Call] another phone's call, source %02X, phone media state %d: nothing to pause\n",
                   g_lastSource < 0 ? 0xFF : g_lastSource, st);
        }
    }
    if (g_callActive && g_callGoneMs && nowMs() - g_callGoneMs >= 2000)
        callOver();
    pthread_mutex_unlock(&g_voiceMx);
}

// from onSource: CarPlay's source muted / playing again / gone; other = the first connection in the table that is
// not a main source, -1 none
void voiceSourceState(int auxState, int other, const nbt::most::View& m) {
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

// Main audio sources: the connection IDs of category 01 in HmiMain3D's connection table (0x9877344, car 2026-11-18).
// The C03 table can list more than one connection: an interrupting one (traffic news, a prompt, the browser b8) sits
// next to the main source and mutes it. The source is the first main-source entry; none = -2 (car 2026-11-18: CD/DVD
// without a disc leaves the table empty, "00 00", so Android Auto music had no connection while nbt_knob still
// believed in F6 and NAV only toggled play / pause).
const uint16_t kMainSources[] = {
    0x001, 0x068, 0x062, 0x018, 0x020, 0x024, 0x027, 0x028, 0x086, 0x01b, 0x050, 0x053, 0x04d, 0x080, 0x07d,
    0x077, 0x09a, 0x09d, 0x0a0, 0x0b4, 0x0bb, 0x0be, 0x123, 0x0c1, 0x122, 0x1b0, 0x1b3, 0x088, 0x0c7, 0x150,
    0x153, 0x156, 0x159, 0x0ea, 0x0fc, 0x0ed, 0x0fd, 0x0f0, 0x0fe, 0x0f3, 0x0f6, 0x0f9, 0x1d0, 0x1d3, 0x1d6,
    0x0df, 0x100, 0x109, 0x110, 0x119, 0x124, 0x127, 0x12a, 0x12d, 0x200, 0x209, 0x20f, 0x212, 0x10c, 0x11c,
    0x20c, 0x2a0, 0x2a3, 0x166, 0x169, 0x16c, 0x16f, 0x071, 0x220, 0x221
};
bool isMainSource(unsigned id) {
    for (size_t i = 0; i < sizeof(kMainSources) / sizeof(kMainSources[0]); ++i)
        if (kMainSources[i] == id) return true;
    return false;
}
int g_prevMain = -1;            // the last real main source (for "AUX chosen", which must look past an empty table)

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
    if (FILE* f = fopen(kSourceFile, "w")) {               // for the session's prompt routing (aa_media_out)
        if (s >= 0) fprintf(f, "%04x\n", s); else fputs("none\n", f);
        fclose(f);
    }
    // Clear kOutWant once C03 confirms f3 (kSourceFile now keeps input_multich_0 open), leaves f3, or picks another source.
    if (s == (int)g_auxSource || (prev == (int)g_auxSource && s != (int)g_auxSource) || (s >= 0 && s != (int)g_auxSource))
        clearOutWant();
    const int prevMain = g_prevMain;
    if (s >= 0) g_prevMain = s;
    // AUX chosen in iDrive (user 2026-11-17: the AUX page is the phone's audio, show Android Auto instead): the driver
    // switched to AUX (not our own request of the last 3 s) while a session runs -> show request to the HMI plugin.
    // NBT_AUX_OPENS_AA=0 off.
    if (g_auxOpensAa && prevMain >= 0 && prevMain != (int)g_auxSource && s == (int)g_auxSource &&
        nowMs() - g_ourSourceRequestMs > 3000 && sessionRunning()) {
        if (FILE* f = fopen("/fs/ram3/nbt-aa-show", "w")) fclose(f);
        printf("[Source] AUX chosen in iDrive: CarPlay to the front (show request)\n");
    }
    if (!g_auxPause || prev == -1) return;                // -1: the first status after start, nothing changed
    if (nowMs() - g_callBackMs < 3000) return;            // our own switch back after a CarPlay call: no pause
    if (prev == (int)g_auxSource && s != (int)g_auxSource) {
        const int st = mediaState();
        const bool paused = sessionRunning() && st != 3;   // already paused: nothing to do, nothing to resume
        pthread_mutex_lock(&g_auxMx);
        g_wePaused = paused;
        if (paused) g_auxLeftMs = nowMs();
        pthread_mutex_unlock(&g_auxMx);
        printf("[Source] CarPlay source %02X left, phone media state %d\n", g_auxSource, st);
        if (paused) { wheelKeyLine(85, 1, "AUX_LEFT_PAUSE"); wheelKeyLine(85, 0, "AUX_LEFT_PAUSE"); }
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

// --- AUX source through a favourite button (see the header) ---
uint16_t g_hmiDev = 0, g_hmiSrc = 0;   // from the controller's periodic E5/0F C06: HMI address, controller-side sender
void onE5Periodic(const nbt::most::View& m, void*) {
    pthread_mutex_lock(&g_backMx);
    g_hmiDev = m.dst; g_hmiSrc = m.src;
    pthread_mutex_unlock(&g_backMx);
}

nbt::most::Msg favMsg(uint16_t src, uint16_t dst, unsigned button, uint8_t v) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;      // vehicle-tested
    m.dst = dst; m.src = src; m.fblock = 0x15; m.inst = 0x0C; m.fkt = 0xC02; m.opType = 0xC; m.hdrTag = 0xFFFFu;
    m.data.assign(8, 0);
    m.data[button - 1] = v;
    return m;
}

unsigned g_auxButton = 7, g_aaButton = 8;
long long g_favNextCheck = 0;
const char* const kFavDone = "/fs/ram3/nbt-aa-fav-done";                          // the first session of this boot
// "Connect automatically" unticked in the menu (2026-11-27, replaces "Start at boot" / start-at-boot.off): the session
// only starts after the driver opened our page, which then is on screen already
const char* const kFavOff = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/gate-on";
// A phone session starts (user 2026-12-06; until then "start at boot", once per boot): each session native_service
// starts (session=N in /fs/ram3/nbt-aa-state, once it says state=running) is taken once; the number taken is kept in
// kSessionDone, so a restarted nbt_knob does not take the same session again.
//   - "Open when connected" (Advanced, open-on-connect in the package: "never", "always"; none = "At startup", the
//     first session of this boot, as start at boot did): the show request. Not with "Connect automatically" unticked
//     (gate-on): that session only started because the driver opened our page.
//   - "Resume playback when connected" (Advanced, ticked unless resume-off; user 2026-12-06): the car's source goes to
//     CarPlay's and the phone plays, exactly what "Play audio from ..." does (kListen, listenIfNeeded:
//     never a pause). Not while a call is up (iDrive's, nbt-aa-call, or the iPhone's own, kPhoneCall).
//   - NBT_AUX_FAVORITE (by hand, off by default): favourite button N, as before.
const char* const kSessionDone = "/fs/ram3/nbt-aa-session-done";
const char* const kOpenOnConnect = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/open-on-connect";
const char* const kResumeOff = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/resume-off";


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
    // Google Assistant (2026-11-20): its reply plays over b8 (aa_media_out) without a source switch; a "playing" that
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
const char* const kRestoreSourceOff = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/restore-source-off";
bool g_sessionUp = false;               // the last state seen (sessionRunning)
long long g_sessionDownMs = -100000;    // when it went down (0 while up)
int g_sourceAtStart = -1;               // the main source when the session started (-1 unknown / nothing to restore)
long long g_restoreNextCheck = 0;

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
        printf("[Source] session over, source %02X is not Android Auto's: nothing to restore\n",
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

// --- trip computer from the cluster (user 2026-11-23: a box over CarPlay, drawn by nbt_decoder) ---
// iDrive's own trip computer page gets it from the cluster over MOST: HmiMain3D's CPxyKombiInterface = FBlock E0/00 at
// 0101 (nbt_key trip, car 2026-11-23, against iDrive's page: start 12:04, 44 min, 30 km, 7.4 l/100 km, 42.1 km/h).
// Status payloads (big endian; the first u16 was 0 in every E0 status, not traced):
//   509 BordcomputerAverage      00 00 01bd 01a5 0043 004a 01 01: u16, speed 1 / speed 2 / consumption 1 /
//                                consumption 2 (x0.1; 2 = the trip computer's), speed unit, consumption unit
//   510 BordcomputerTravelStart  00 00 07ea 17 0c 04 0b: u16, year, day, hour, minute, month (start 12:04)
//   511 BordcomputerTravelData   00 00 0000 2c 001e 0000: u16, hours (assumed: 0 here), minutes, km, s16 (not traced)
// The cluster also sends them to iDrive's notification registrations; the route sees those copies too. A Get from our
// own device every 30 s keeps them fresh (the cluster answers us and iDrive's registrations alike, as on the car).
// Latest values go to /fs/ram3/nbt-aa-tripkombi (key=value lines) whenever one changes. NBT_TRIP=0 off.
const char* const kTripKombi = "/fs/ram3/nbt-aa-tripkombi";
pthread_mutex_t g_tripMx = PTHREAD_MUTEX_INITIALIZER;
int g_tripStartH = -1, g_tripStartM = -1, g_tripHours = -1, g_tripMin = -1, g_tripKm = -1, g_tripCons = -1, g_tripSpeed = -1;
bool g_tripDirty = false;
bool g_trip = true;
long long g_tripNextGet = 0;
unsigned be16(const uint8_t* p) { return (unsigned)p[0] << 8 | p[1]; }
void setTrip(int& v, int x) { if (v != x) { v = x; g_tripDirty = true; } }
// the cluster's "no value" as -1 ("--" on the box): JayJay3071/nbt-android-auto#146 showed 65533 km and 409.3 L/100km,
// each 3 below its field's top (km 16 bit, hours and averages 12 bit: nbt_key.cpp); nbt_decoder only refused 4095
int kombiVal(unsigned v, unsigned noValue) { return v >= noValue ? -1 : (int)v; }

void onTripStatus(const nbt::most::View& m, void*) {
    if (m.src != 0x0101 || m.op != 0xC) return;
    pthread_mutex_lock(&g_tripMx);
    if (m.fkt == 0x509 && m.len >= 10) {
        setTrip(g_tripSpeed, kombiVal(be16(m.data + 4), 0xFFD));
        setTrip(g_tripCons, kombiVal(be16(m.data + 8), 0xFFD));
    } else if (m.fkt == 0x510 && m.len >= 8) {
        setTrip(g_tripStartH, m.data[5] < 24 ? m.data[5] : -1);
        setTrip(g_tripStartM, m.data[6] < 60 ? m.data[6] : -1);
    } else if (m.fkt == 0x511 && m.len >= 7) {
        setTrip(g_tripHours, kombiVal(be16(m.data + 2), 0xFFD));
        setTrip(g_tripMin, m.data[4] < 60 ? m.data[4] : -1);
        setTrip(g_tripKm, kombiVal(be16(m.data + 5), 0xFFFD));
    }
    pthread_mutex_unlock(&g_tripMx);
}

// Volume (car trace 2026-11-27, nbt_knob --trace: knob right / left, mute, steering wheel + / -). The audio master
// 100F sends the HMI FBlock 20/00 fkt C08 Status, 5 bytes, once per step, also on mute (level 0) and unmute:
//   01 00 LL 00 64   [0] 01 (always in the trace: the entertainment volume, assumed), [1..2] the level, [3..4] 100
//                    (its maximum), big endian; e.g. 0x25 .. 0x32 for 8 steps up
// (C30 to 2011 carries the raw step, 0x16 .. 0x1d.) The keys, for reference: knob 15/0C C01 (02 01 right, 01 01 left,
// 00 00 released), mute 15/0C C04 (01 pressed, 00 released), wheel 15/02 401 (00 00 02 01 up, 00 00 01 01 down).
// During a call (car 2026-12-01, a call over CarPlay with the call connection 090) the keys set the telephone volume:
//   01 00 3d 19 64   [3] 19 instead of 00, [4] the maximum (100) alone: read as 16 bits it was 0x1964 = 6500, so the
//                    popup showed "Entertainment" almost empty. So: the level [1..2], the kind [3] (00 entertainment,
//                    19 seen only in calls: the telephone), the maximum [4].
// Each C08 -> one line in /fs/ram3/nbt-aa-volume for nbt_decoder's volume popup: "<n> <level> <max> <muted> <type>"
// (n counts up; type 1 entertainment, 2 telephone, 0x100 + the kind byte for others). Muted: the level 0 within 1 s after the mute key, until a level above 0 (level 0 from turning down is
// not muted). Not in a --trace copy.
const char* const kVolumeFile = "/fs/ram3/nbt-aa-volume";
long long g_muteKeyAt = -100000;
long long g_volKeyAt = -100000;
long long g_volKnobHeldAt = -100000;
long long g_volWheelHeldAt = -100000;
long long g_telVolAt = -100000;
bool g_volKnobHeld = false;
bool g_volWheelHeld = false;
bool g_muted = false;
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
// The radio panel's other keys (2026-12-13, discussion 40: its next / previous buttons do nothing with CarPlay): which
// 15/0C function they send is not known yet, so every other function is logged with its bytes, the first 20 messages
// of each (C02 is the favourite keypad, above).
void logPanelKey(const nbt::most::View& m) {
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
// The radio panel's skip buttons (15/0C C07: 02 next, 01 previous, 00 released; discussion 48) skip the phone's track
// while its music plays on our source (panel_keys.hpp)
namespace kl { bool callNow(); }   // the iPhone has a call (the cluster lists, below)
void panelSkip(const nbt::most::View& m) {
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
        if (m.data[0] == 0x01) g_muteKeyAt = g_volKeyAt = now;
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
    // telephone volume adjustments (car 2026-12-09), so keep the post-key window tight (350 ms) and suppress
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

void tripIfNeeded(nbt::most::Client& most) {
    if (!g_trip || most.state() != nbt::most::kUp) return;
    const long long now = nowMs();
    // Poll KOMBI (0x0101) only while CarPlay is on screen, the trip overlay is enabled, and the HMI
    // plugin is up; unconditional MOST Get polling while idle / locked can keep KOMBI and the MOST ring awake.
    if (now >= g_tripNextGet && aaActive() && access("/fs/ram3/nbt-aa-panel-off", F_OK) != 0 &&
        access("/fs/ram3/nbt-aa-hmi-down", F_OK) != 0) {
        g_tripNextGet = now + 30000;
        static const uint16_t fkts[] = { 0x509, 0x510, 0x511 };
        for (size_t i = 0; i < 3; ++i) {
            nbt::most::Msg q;
            q.txType = 0; q.varTag = 1; q.varVal = 0;
            q.dst = 0x0101; q.src = (uint16_t)most.deviceId(); q.fblock = 0xE0; q.inst = 0x00; q.fkt = fkts[i]; q.opType = 0x1;
            q.hdrTag = 0xFFFFu;
            most.send(q);
        }
    }
    pthread_mutex_lock(&g_tripMx);
    if (!g_tripDirty) { pthread_mutex_unlock(&g_tripMx); return; }
    g_tripDirty = false;
    char buf[200];
    const int n = snprintf(buf, sizeof(buf), "start=%d:%02d\nhours=%d\nminutes=%d\nkm=%d\ncons=%d\nspeed=%d\n", g_tripStartH,
                           g_tripStartM < 0 ? 0 : g_tripStartM, g_tripHours, g_tripMin, g_tripKm, g_tripCons, g_tripSpeed);
    pthread_mutex_unlock(&g_tripMx);
    const int fd = open("/fs/ram3/nbt-aa-tripkombi.new", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    const bool ok = write(fd, buf, (size_t)n) == n;
    close(fd);
    if (ok) rename("/fs/ram3/nbt-aa-tripkombi.new", kTripKombi);
}

// "Listen to audio" in the menu (HMI plugin, 2026-11-27): /fs/ram3/nbt-aa-listen -> the source to Android Auto's /
// CarPlay's and the phone's music playing (no pause: unlike NAV, the item only ever starts it). The plugin ticks the
// item from kSourceFile and kAuxSourceFile.
const char* const kListen = "/fs/ram3/nbt-aa-listen";
const char* const kAuxSourceFile = "/fs/ram3/nbt-aa-auxsource";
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
    // never a pause (user 2026-11-28): CarPlay gets PLAY 126 (the media HID's play, nothing when it already plays; its
    // playback state can be unknown); Android Auto PLAY_PAUSE 85 only when not playing (126 dropped its session)
    const unsigned key = 126;
    if (noPlayInCall("LISTEN_PLAY")) return;
    wheelKeyLine(key, 1, "LISTEN_PLAY");
    wheelKeyLine(key, 0, "LISTEN_PLAY");
}

// "Resume playback when coming back" (Settings, below "Listen to", ticked unless resume-back-off; user 2026-12-08):
// when leaving CarPlay (nbt-aa-hidden created), remember whether the phone was playing on our audio
// source; when coming back (nbt-aa-hidden removed), if it was playing when we left and is no longer playing (for
// example because the driver listened to FM Radio / HDD while in iDrive), switch the car's audio source back to ours
// and resume playback. Not while a call is up, and never resumes a manual pause if the audio source never left ours.
const char* const kResumeBackOff = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/resume-back-off";
bool g_wasVisible = false;
bool g_playingWhenLeft = false;
void resumeBackIfNeeded(nbt::most::Client& most) {
    const bool running = sessionRunning();
    if (!running) { g_wasVisible = false; g_playingWhenLeft = false; return; }
    const bool visible = access("/fs/ram3/nbt-aa-hidden", F_OK) != 0;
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
int openMode() {
    char b[16] = {0};
    if (FILE* f = fopen(kOpenOnConnect, "r")) {
        if (!fgets(b, sizeof(b), f)) b[0] = 0;
        fclose(f);
    }
    if (!strncmp(b, "never", 5)) return 0;
    if (!strncmp(b, "always", 6)) return 2;
    return 1;
}

// main thread, every 200 ms: a session that starts (see kSessionDone)
void favouritesIfNeeded(nbt::most::Client& most) {
    const long long now = nowMs();
    if (now < g_favNextCheck) return;
    g_favNextCheck = now + 200;                     // native_service writes "running" as soon as a session starts
    char buf[160];
    FILE* f = fopen("/fs/ram3/nbt-aa-state", "r");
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
    pthread_mutex_lock(&g_backMx);
    const uint16_t dst = g_hmiDev, src = g_hmiSrc;
    pthread_mutex_unlock(&g_backMx);
    if (g_auxButton && (!dst || !src)) return;                    // HMI address not known yet (favourite only)
    // Decoder mode (2026-11-19): brought to the front automatically while iDrive was still starting, nbt_decoder's
    // window got stuck for good (picture up at 22.8, 31.5, 32.0, 33.3 s after boot: stuck; 34.3 s: worked; opened by
    // hand later: always worked). With decoder.mode the show waits until the head unit
    // has run for decoder.showdelay seconds (default 40); the session itself starts as early as before.
    if (access("/fs/ram3/nbt-aa-native/decoder.mode", F_OK) == 0) {
        static long long minUp = -1;
        if (minUp < 0) {
            minUp = 40;
            if (FILE* d = fopen("/var/opt/hmi/data/rw/NbtAndroidAutoRT/decoder.showdelay", "r")) {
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
        if (g_aaButton) usleep(1500000);                          // let iDrive switch the source first
    }
    if (access(kResumeOff, F_OK) == 0) printf("[Knob] session start: Resume playback unticked\n");
    else if (access("/fs/ram3/nbt-aa-call", F_OK) == 0 || access(kPhoneCall, F_OK) == 0)
        printf("[Knob] session start: a call is up, no Resume playback\n");
    else if (FILE* l = fopen(kListen, "w")) {   // listenIfNeeded: our source, then play
        fclose(l);
        printf("[Knob] session start: Resume playback (our source, then play)\n");
    }
    if (access(kFavOff, F_OK) == 0) { printf("[Knob] session start: manual connection, our page is open already\n"); return; }
    if (g_aaButton && (mode == 2 || (mode == 1 && firstThisBoot))) {
        if (FILE* s = fopen("/fs/ram3/nbt-aa-show", "w")) fclose(s);   // the HMI plugin shows the picture (see the header)
        printf("[Knob] session start: CarPlay to the front (show request)\n");
    }
}


// main thread: a hard key asked for by the HMI plugin (sendHmiKey below). The NAV it sent after the parking screen
// (2026-11-19 to 11-28, /fs/ram3/nbt-aa-hmi-nav) is gone since 2026-12-04: nothing asked for it any more.
// Addresses (car 2026-11-19, nbt_key --watch right after boot): the controller sends to the HMI at 2021 (C20 3002 ->
// 2021, and its periodic E5/0F C06 too). Until then nbt_knob had sent NAV to 2025 when no controller key had been seen
// since boot, and iDrive never got it; after one real press it had learned 3002 -> 2021 and NAV worked. So without a
// controller key seen yet, the addresses of the periodic C06 (every 2 s) are used, as for the favourite buttons.
// The first controller message after an HMI start is dropped by iDrive (HmiMain3D onCCSPushButton: it only marks the
// controller "alive"), and so is any with counter ff: one ff message goes first while the controller is silent.
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);

// --- a long BACK on the TerminalUI hold state (2026-11-28) ---
// The hold state is a TerminalUI page in full screen (aa_entry_plugin): iDrive gives it the controller (HmiMain3D
// CTerminalUIState::changeToFullscreeenView registers its view events, changeToNormalView unregisters them). Of the
// hard keys, MENU and BACK no longer reached iDrive (car 2026-11-28; OPTION, COM, MEDIA, NAV, MAP still do).
//   BACK: a short press goes to the phone (sent on the release, press + release), a long one (NBT_BACK_LONG_MS, default
//   700 ms) goes to iDrive instead: the picture hides (nbt-aa-leave, nbt-aa-hidden) and BACK is remembered (user
//   2026-11-28; car 2026-11-28: works).
//   MENU: only the picture hides and the page is left, as before. Sending it again the same way as BACK did not work
//   (car 2026-11-28) and was dropped: still open.
// For a remembered key nbt_knob writes /fs/ram3/nbt-aa-tuikey; the plugin then puts the page back to normal view and
// answers with /fs/ram3/nbt-aa-rekey, on which the same key is sent to iDrive (within 3 s), which acts on it as usual.
uint8_t g_rekeyBit = 0;          // under g_backMx: the hard key's sensor bit (MENU 01, BACK 02)
const char* g_rekeyName = "";
long long g_rekeyAt = 0;
bool g_rekeyReady = false;       // under g_backMx: the plugin answered (normal view), the key can go
// MENU (2026-11-28, second try): the full screen page keeps it from iDrive too, and iDrive acts on MENU on the press.
// The first try sent MENU again while the driver still held it, and iDrive did nothing (guess: a second press while
// its MENU is still down counts for nothing; BACK, which iDrive acts on at the release, worked the same way). So the
// MENU for iDrive goes only after the driver's MENU is released (or 3 s after the press, if no release comes).
bool g_menuHeld = false;         // under g_backMx
unsigned g_backLongMs = 700;
bool g_backHeld = false;         // under g_backMx: the driver's BACK is down on the CarPlay page, not sent yet
bool g_backLong = false;         // ... and held long enough: it is iDrive's
long long g_backDownMs = 0;
// "Hold BACK to show" (user 2026-11-28; unticked: hold-back-off in the package, looked at on every press): BACK held
// NBT_BACK_LONG_MS while the picture is not on screen brings CarPlay to the front (show request). iDrive
// acts on BACK only on the release, so the long press is seen first; by then the full screen hold page has the
// controller.
bool g_backOutHeld = false;      // under g_backMx: BACK down with the picture not on screen
long long g_backOutDownMs = 0;

void leaveForIdrive(uint8_t bit, const char* name) {   // with g_backMx held
    g_rekeyBit = bit; g_rekeyName = name; g_rekeyAt = nowMs();
    int fd = open("/fs/ram3/nbt-aa-leave", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    fd = open("/fs/ram3/nbt-aa-hidden", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    fd = open("/fs/ram3/nbt-aa-tuikey", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

// main thread, every loop: a BACK held long enough becomes iDrive's; the plugin's answer -> the key to iDrive
void tuiKeysIfNeeded(nbt::most::Client& most) {
    pthread_mutex_lock(&g_backMx);
    if (g_backHeld && !g_backLong && nowMs() - g_backDownMs >= (long long)g_backLongMs) {
        g_backLong = true;
        leaveForIdrive(0x02, "BACK");
        pthread_mutex_unlock(&g_backMx);
        printf("[Knob] BACK held %u ms: for iDrive, leave CarPlay\n", g_backLongMs);
    } else if (g_backOutHeld && nowMs() - g_backOutDownMs >= (long long)g_backLongMs) {
        g_backOutHeld = false;
        pthread_mutex_unlock(&g_backMx);
        if (FILE* s = fopen("/fs/ram3/nbt-aa-show", "w")) {   // "back": also without a session (user 2026-12-06)
            fputs("back", s);
            fclose(s);
        }
        printf("[Knob] BACK held %u ms: CarPlay to the front (show request)\n", g_backLongMs);
    } else pthread_mutex_unlock(&g_backMx);
    if (unlink("/fs/ram3/nbt-aa-rekey") == 0) {
        pthread_mutex_lock(&g_backMx);
        const bool fresh = g_rekeyBit && nowMs() - g_rekeyAt < 3000;
        if (fresh) g_rekeyReady = true; else g_rekeyBit = 0;
        pthread_mutex_unlock(&g_backMx);
        if (!fresh) printf("[Knob] rekey asked, but no key for iDrive in the last 3 s\n");
    }
    pthread_mutex_lock(&g_backMx);
    if (!g_rekeyReady || (g_rekeyBit == 0x01 && g_menuHeld && nowMs() - g_rekeyAt < 3000)) {
        pthread_mutex_unlock(&g_backMx);
        return;
    }
    const uint8_t bit = g_rekeyBit;
    const char* const name = g_rekeyName;
    g_rekeyReady = false;
    g_rekeyBit = 0;
    pthread_mutex_unlock(&g_backMx);
    sendHmiKey(most, bit, name);
}

// The car's icon (user 2026-12-03): CarPlay's BMW icon (nbt_carplay, requestUI) or Android Auto's "exit to car"
// (aa_video_capture) writes /fs/ram3/nbt-aa-oem. By default MENU, the way the driver's MENU on our page goes (the
// plugin lets it through the full screen page, then it goes to iDrive: iDrive's menu); with "BMW to favourite 8"
// (Advanced, bmw-to-fav8) favourite button 8, whatever the driver has put there. Not car-tested.
void oemIfNeeded(nbt::most::Client& most) {
    if (unlink("/fs/ram3/nbt-aa-oem") != 0) return;
    if (access("/var/opt/hmi/data/rw/NbtAndroidAutoRT/bmw-to-fav8", F_OK) == 0) {
        const uint16_t dst = g_hmiDev, src = g_hmiSrc;
        if (!dst || !src) { printf("[Knob] car icon: favourite 8, but the HMI's address is not known yet\n"); return; }
        printf("[Knob] car icon: favourite 8 (%04X->%04X)\n", src, dst);
        pressFavourite(most, src, dst, 8);
        return;
    }
    pthread_mutex_lock(&g_backMx);
    leaveForIdrive(0x02, "BACK");
    pthread_mutex_unlock(&g_backMx);
    printf("[Knob] car icon: MENU (iDrive's menu)\n");
}

// main thread: one hard key press + release to iDrive, as the controller sends it
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what) {
    pthread_mutex_lock(&g_backMx);
    uint16_t src = g_ccsSrc, dst = g_ccsDst;
    const char* from = "last controller key";
    if (!src || !dst) {
        src = g_hmiSrc; dst = g_hmiDev; from = "periodic C06";
        if (!src || !dst) { src = 0x3002; dst = 0x2021; from = "default"; }
    }
    const bool known = g_counterKnown;
    const uint8_t c1 = nextCounter(g_ccsCounter), c2 = nextCounter(c1);
    g_ccsCounter = c2;
    g_ownC20Until = nowMs() + 1000;
    g_ownKey = bit == 0x01 ? "MENU" : bit == 0x02 ? "BACK" : "?";
    pthread_mutex_unlock(&g_backMx);
    printf("[Knob] %s to iDrive for the HMI plugin (%04X->%04X from the %s, counters %02x %02x%s)\n", what, src, dst, from,
           c1, c2, known ? "" : ", controller silent since boot: ff first");
    if (!known) { most.send(rebaseMsg(src, dst)); usleep(100000); }
    most.send(hardKeyMsg(src, dst, c1, true, bit));
    usleep(100000);
    most.send(hardKeyMsg(src, dst, c2, false, bit));
}


// our own key coming back (see g_e5): from our own device, or within 1 s of sendHmiKey the very key it sent
bool ownKey(const nbt::car::CcsEvent& ev) {
    if (g_e5.valid && g_selfDev && g_e5.src == g_selfDev) return true;
    return nowMs() < g_ownC20Until && !strcmp(ev.what, g_ownKey);
}

void onKnob(const nbt::car::CcsEvent& ev, void*) {
    char line[48];
    int n;
    // the steering wheel's voice button held (CcsInput sends SEARCH 84, "PTT"): Siri / the Google Assistant, unless
    // "Hold voice button for Siri / Google Assistant" is unticked (Advanced, voice-off; user 2026-12-06): then the long
    // press stays with iDrive's voice control, which sees the button anyway
    if (ev.keycode == nbt::AAK_SEARCH && !strcmp(ev.what, "PTT") &&
        access("/var/opt/hmi/data/rw/NbtAndroidAutoRT/voice-off", F_OK) == 0) {
        if (ev.down) printf("[Knob] voice button held: for iDrive's voice control (Siri / Assistant unticked)\n");
        return;
    }
    // a key, push or tilt: from the controller only (see g_e5); a hard key's message to the log
    if (ev.kind == 1 && !ev.cancel && strcmp(ev.what, "PTT") && g_e5.valid) {
        if (nbt::car::CcsDecoder::slotByName(ev.what) >= 0) {
            printf("[Knob]   %s %s from E5/%02X %03X op %X %04X->%04X:", ev.what, ev.down ? "down" : "up", g_e5.inst,
                   g_e5.fkt, g_e5.op, g_e5.src, g_e5.dst);
            for (unsigned i = 0; i < g_e5.len && i < sizeof(g_e5.d); ++i) printf(" %02x", g_e5.d[i]);
            printf("\n");
        }
        const int proto = g_e5.fkt == 0xC10 || g_e5.fkt == 0xC20 ? 1 : 2;
        if (g_ctrlProto && !(g_selfDev && g_e5.src == g_selfDev) && (g_e5.src != g_ctrlSrc || proto != g_ctrlProto)) {
            printf("[Knob] %s %s ignored: not the controller's (its knob turns: %04X, %s)\n", ev.what,
                   ev.down ? "down" : "up", g_ctrlSrc, g_ctrlProto == 1 ? "C10" : "C46");
            return;
        }
    }
    // BACK on the CarPlay page: short -> the phone (on the release), long -> iDrive (tuiKeysIfNeeded)
    // BACK elsewhere: iDrive's; held long -> CarPlay to the front ("Hold BACK to show", tuiKeysIfNeeded)
    if (ev.keycode == nbt::AAK_BACK && ev.kind == 1) {
        // our own BACK (sendHmiKey, for the HMI plugin) comes back here too: iDrive's, never the phone's (car
        // 2026-12-03: the plugin's BACK after a call also went to the iPhone as a BACK of the driver's)
        if (ownKey(ev)) {
            printf("[Knob] BACK %s: our own (HMI plugin), not for the phone\n", ev.down ? "down" : "up");
            pthread_mutex_lock(&g_backMx);
            g_backHeld = false;
            pthread_mutex_unlock(&g_backMx);
            return;
        }
        const bool hidden = access("/fs/ram3/nbt-aa-hidden", F_OK) == 0;
        // "Hold BACK button to open CarPlay" (user 2026-12-06): with or without a session (without one the
        // page shows its status); the plugin has no menu entry any more, so this is the driver's way in
        const bool mayShow = ev.down && !ev.cancel && hidden &&
                             access("/var/opt/hmi/data/rw/NbtAndroidAutoRT/hold-back-off", F_OK) != 0;
        pthread_mutex_lock(&g_backMx);
        if (mayShow) { g_backOutHeld = true; g_backOutDownMs = nowMs(); }
        else if (!ev.down) g_backOutHeld = false;
        if (ev.down && !ev.cancel && !hidden) {
            g_backHeld = true; g_backLong = false; g_backDownMs = nowMs();
            pthread_mutex_unlock(&g_backMx);
            return;
        }
        if (!ev.down && g_backHeld) {
            const bool wasLong = g_backLong;
            g_backHeld = false;
            pthread_mutex_unlock(&g_backMx);
            if (wasLong || ev.cancel) return;
            // no session (user 2026-12-04: the main page is in full screen without one too, which keeps BACK from
            // iDrive): a short BACK is iDrive's, sent again as a long one is (no phone to take it)
            if (!sessionRunning()) {
                pthread_mutex_lock(&g_backMx);
                leaveForIdrive(0x02, "BACK");
                pthread_mutex_unlock(&g_backMx);
                printf("[Knob] BACK (short), no session: for iDrive\n");
                return;
            }
            wheelKeyLine(nbt::AAK_BACK, 1, "BACK (short)");
            wheelKeyLine(nbt::AAK_BACK, 0, "BACK (short)");
            return;
        }
        pthread_mutex_unlock(&g_backMx);
    }
    if (!ev.keycode && ev.kind == 1 && !ev.down && !strcmp(ev.what, "MENU")) {   // MENU released: iDrive's MENU may go
        pthread_mutex_lock(&g_backMx);
        g_menuHeld = false;
        pthread_mutex_unlock(&g_backMx);
    }
    // our own hard key (sendHmiKey: MENU for iDrive's call screens, the driver's MENU sent again) comes back here too:
    // not the driver's, so no leave (car 2026-12-01: the plugin took it for "the driver chose iDrive" and dropped its
    // show). Only that key (ownKey; car 2026-12-04: the driver's NAV right after our BACK was dropped as ours).
    if (!ev.keycode && ev.kind == 1 && ownKey(ev)) {
        printf("[Knob] %s %s: our own (HMI plugin), not the driver's\n", ev.what, ev.down ? "down" : "up");
        return;
    }
    // "Forward to CarPlay" (see redirectKey): the controller's MEDIA, TEL (bit 40, "MAP" in
    // ccs_decoder's names; car 2026-12-03: on this controller the key after NAV is TEL, the one called COM is RADIO;
    // forwarded only when no telephone is connected in iDrive) and NAV open the phone's own app instead of iDrive's
    if (!ev.keycode && ev.kind == 1 && ev.down && !ev.cancel) {
        if (!strcmp(ev.what, "MEDIA") && access("/var/opt/hmi/data/rw/NbtAndroidAutoRT/media-to-phone", F_OK) == 0 &&
            redirectKey("MEDIA", nbt::AAK_MEDIA)) return;
        if (!strcmp(ev.what, "MAP") && access(kTelToCp, F_OK) == 0) {
            if (idriveTelephoneConnected()) {
                printf("[Forward] TEL: telephone connected in iDrive (%d/%d), leaving TEL to iDrive\n",
                       (int)g_telLive[1], (int)g_telLive[2]);
            } else if (redirectKey("TEL", nbt::AAK_TEL)) {
                return;
            }
        }
        if (!strcmp(ev.what, "NAV") && access("/var/opt/hmi/data/rw/NbtAndroidAutoRT/nav-to-phone", F_OK) == 0 &&
            redirectKey("NAV", nbt::AAK_NAVIGATION)) return;
    }
    // a hard key that stays with iDrive (MENU, OPTION, COM, MEDIA, NAV, MAP: keycode 0) while Android Auto is on
    // screen: tell the HMI page (aa_entry_plugin) that the driver wants iDrive, so it does not pull the page back
    if (!ev.keycode && ev.kind == 1 && ev.down && !ev.cancel && access("/fs/ram3/nbt-aa-hidden", F_OK) != 0) {
        int fd = open("/fs/ram3/nbt-aa-leave", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        // and hide the picture at once: the plugin only reacts to a focus CHANGE of its hold state, which does not come
        // when the state had already lost the focus (car 2026-11-07: MENU without effect after a while)
        fd = open("/fs/ram3/nbt-aa-hidden", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        if (!strcmp(ev.what, "MENU")) {   // the full screen page keeps MENU from iDrive: sent again on its release
            pthread_mutex_lock(&g_backMx);
            leaveForIdrive(0x01, "MENU");
            g_menuHeld = true;
            pthread_mutex_unlock(&g_backMx);
        }
        printf("[Knob] %s: leave CarPlay (iDrive key)\n", ev.what);
        return;
    }
    // the same key while the picture is hidden (car 2026-11-18): a show request may still be pending in the HMI plugin
    // (its retry after an ignored focus event), which must not pull Android Auto back over the iDrive screen chosen now
    if (!ev.keycode && ev.kind == 1 && ev.down && !ev.cancel) {
        int fd = open("/fs/ram3/nbt-aa-leave", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
    }
    if (!ev.keycode) return;
    const bool release = ev.kind == 1 && !ev.down;
    if (!release && access("/fs/ram3/nbt-aa-hidden", F_OK) == 0) {
        printf("[Knob] %s ignored: CarPlay page not on screen\n", ev.what);
        return;
    }
    if (ev.kind == 2) n = snprintf(line, sizeof(line), "R %u %d\n", (unsigned)ev.keycode, ev.delta);
    else n = snprintf(line, sizeof(line), "K %u %d\n", (unsigned)ev.keycode, ev.down ? 1 : 0);
    if (n <= 0 || n >= (int)sizeof(line)) return;
    printf("[Knob->AA] %s %s", ev.what, line);
    forward(line, (size_t)n);
}

// --trace: observe-only log of EVERY MOST message this client receives (header + first 48 payload bytes), to learn what the
// HMI sends to VideoApp's VideoConnectionMaster / VideoSink when a stock video page opens. Nothing is ever sent.
unsigned g_traced = 0;
int g_filter[8], g_filter_n = 0;          // --filter D7,D8: only these FBlocks (plus everything to/from our device)
// --notify CA (2026-12-03, the cluster's lists): a --trace copy subscribes to all properties of these FBlocks (instance
// 00) at 2020..202F, the head unit's devices (which one hosts an FBlock changes between boots), and unsubscribes at
// its end. The host then sends us what it sends its other subscribers, e.g. iDrive's HMI the cluster's list (FBlock CA,
// KombiMiscFkts: KIListInfo / KIListContent / KIListPosition in HmiMain3D), which is otherwise only sent away from the
// head unit, out of a tap's sight. A device without the FBlock answers with an error, nothing else.
int g_notify[4], g_notify_n = 0;
void notifyAll(nbt::most::Client& most, bool set) {
    const uint16_t me = (uint16_t)most.deviceId();
    for (int f = 0; f < g_notify_n; ++f)
        for (unsigned dev = 0x2020; dev <= 0x202F; ++dev) {
            nbt::most::Msg m;
            m.txType = 0; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
            m.dst = (uint16_t)dev; m.src = me; m.fblock = (uint8_t)g_notify[f]; m.inst = 0x00; m.fkt = 0x001;
            m.opType = 0x0;   // Set: control 00 SetAll / 02 ClearAll, then the device to notify
            const uint8_t d[3] = { (uint8_t)(set ? 0x00 : 0x02), (uint8_t)(me >> 8), (uint8_t)me };
            m.data.assign(d, d + 3);
            most.send(m);
            usleep(20000);
        }
    printf("nbt_knob: notification %s for %04X: FBlock(s)", set ? "set" : "cleared", me);
    for (int f = 0; f < g_notify_n; ++f) printf(" %02X", g_notify[f]);
    printf(" at 2020..202F\n");
}
unsigned g_mydev = 0;
void onTap(const nbt::most::View& m, nbt::most::MsgClass, void*) {
    char line[2048]; int n;   // 600 payload bytes (the cluster's list contents, --notify CA)
    if (g_filter_n) {
        bool hit = g_mydev && (m.dst == g_mydev || m.src == g_mydev);
        for (int i = 0; i < g_filter_n && !hit; ++i) hit = m.fblock == g_filter[i];
        if (!hit) return;
    }
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    n = snprintf(line, sizeof(line), "%ld.%03ld %04X->%04X %02X/%02X fkt=%03X op=%X tx=%u var=%u/%u tag=%u len=%u:", (long)t.tv_sec,
                 t.tv_nsec / 1000000, m.src, m.dst, m.fblock, m.inst, m.fkt, m.op, m.txType, m.varTag, m.varVal, m.hdrTag,
                 (unsigned)m.len);
    for (size_t i = 0; i < m.len && i < 600 && n < (int)sizeof(line) - 4; ++i) n += snprintf(line + n, sizeof(line) - n, " %02x", m.data[i]);
    printf("%s\n", line);
    ++g_traced;
}

int probe() {
    const char* lib = getenv("NBT_DSI_LIB");
    if (!lib || !*lib) lib = "/opt/sys/lib/libsys_dsi_colibry.so.3";
    void* h = dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
    printf("dlopen(%s) -> %s\n", lib, h ? "OK" : dlerror());
    if (!h) return 3;
    // each line: one symbol, or "a|b" = either the Evo name or the original-NBT name
    static const char* const syms[] = {
        "_ZN14CDSIConnectionC1Ev", "_ZN14CDSIConnection3addER10CDSIClient", "_ZN14CDSIConnection5startEv",
        "_ZN10CDSIClientC1EPKcS1_ii", "_ZN10CDSIClient15setNotificationEj",
        "_ZN11CDSIOStreamC1ER11CDSIChannelP13CDSITCPSocketiN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i|"
        "_ZN11CDSIOStreamC1ER11CDSIChannelR13CDSITCPSocketN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i",
        "_ZN11CDSIOStream5writeEPKvj|_ZN11CDSIOStream5writeIiEEvRKT_",
        "_ZN11CDSIOStream4sendEi", "_ZN11CDSIOStreamD1Ev", "_ZTV10CDSIClient", 0
    };
    int missing = 0;
    for (int i = 0; syms[i]; ++i) {
        char name[200]; snprintf(name, sizeof(name), "%s", syms[i]);
        char* alt = strchr(name, '|'); if (alt) *alt++ = 0;
        void* p = dlsym(h, name);
        const char* used = name;
        if (!p && alt) { p = dlsym(h, alt); used = alt; }
        printf("  %-100s %s\n", used, p ? "ok" : "MISSING");
        if (!p) ++missing;
    }
    printf(missing ? "NBT_KNOB_PROBE_MISSING %d\n" : "NBT_KNOB_PROBE_OK\n", missing);
    return missing ? 4 : 0;
}
}

// --- the instrument cluster's lists (user 2026-12-03, not car-tested) ---
// nbt_knob sends the cluster (device 0101, FBlock CA) lists of its own, in the HMI's format (kombi_list.hpp; car
// 2026-12-03: a test list from our device looked exactly like the HMI's). Main thread only (kl::step, every loop
// round); the MOST callbacks only queue the steering wheel's events (kl::event) and note the HMI's lists (onKombi).
//   Phone (the CarPlay-only call mode, "Maintain Bluetooth" unticked, with CarPlay; nbt_carplay's RAM files, cp_iap2.c):
//     PHONE without a call: the iPhone's recent calls (names where known), or its favourites first with "Favourites
//     before Recent calls" (Advanced, favourites-first in the package); the roller moves, its push or PHONE again
//     dials the one in focus (nbt_carplay: InitiateCall); a long push switches between the two lists. Shown on the
//     key's release, again 250 ms later and, until the HMI's notifications come, 3.4 s later (car 2026-12-03: on the
//     press it came before the HMI's "Connect telephone", which the HMI sends on the release, and lost).
//     Incoming: number / name, Accept (the hook key), Reject (nbt_carplay: EndCall), for as long as it rings.
//     Dialling: number / name, "Dialling number…", Hang up, while it dials. In a call: name, number, Hang up, for 5 s
//     after it starts and after each push (the push in the list: Hang up, the hook key). Ended: "Call ended", 3 s.
//     As the HMI's own call screens (car trace 2026-12-03); the phone's signal bars from the iPhone's signal strength.
//   Track (CarPlay, the source ours; user 2026-12-03 after the first car test): a push shows the title between next
//     (top: the cluster draws symbol 01 so) and previous (bottom), the focus on the title; turns move the focus, a
//     push acts on it: next / play-pause / previous; it closes 10 s after the last action (a track change can take a
//     while). With no list open a turn skips at once (up next, down previous). As the HMI's Bluetooth audio skip
//     list. Android Auto: turn and push are the media keys, as before (no title from Android Auto here).
//   Overlay menu (a long push, any session, the source ours): "Start avg speed" (or the running average, a push stops
//     it), Trip / Vehicle / Hidden / Large (the overlay's mode, marked as the radio marks its station; a push switches
//     and keeps it for the next session), "Alt. position" (decoder.altoverlay, as the Advanced setting).
//   A list closes 5 s after the last action (the track list 10 s, call screens: see above).
// The HMI keeps sending its own lists for the same keys (PHONE: "Connect telephone", the roller: its media list) and
// closes them 3-4 s later; the cluster shows the last one it got. So nbt_knob subscribes to the HMI's FBlock CA
// (notification SetAll at 2020..202F, as nbt_knob --notify; every 10 s until the HMI answers) and sends its list again
// 40 ms after each list or close of the HMI's while one of ours is up. The HMI's position updates (C03) are left alone.
namespace {
namespace kl {
const char* const kFavFirst = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/favourites-first";
const char* const kRt = "/var/opt/hmi/data/rw/NbtAndroidAutoRT/";
enum Kind { kNone, kRecents, kFavs, kRing, kDial, kCall, kEnded, kMedia, kMenu };
const char* const kKindName[] = { "none", "recent calls", "favourites", "incoming call", "dialling", "call",
                                  "call ended", "track", "overlay menu" };
enum { kTimeoutMs = 5000, kMediaMs = 10000, kEndedMs = 3000, kMaxRows = 30, kHmiAfterMs = 40, kAgainMs = 250,
       kLateMs = 3400, kSubscribeMs = 10000 };

pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
struct Event { int ev, arg; };
Event g_q[32];
int g_qn = 0;
long long g_hmiMs = 0;      // the HMI's last list or close to the cluster (a notification to us)
uint16_t g_hmiDev = 0;      // ... and the device it came from
bool g_hmiHeard = false;    // any FBlock CA message from the HMI: the subscription works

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

struct List {
    Kind kind;
    std::vector<kombi::Row> rows;
    std::vector<std::string> act;   // per row: what its push does ("" = not selectable)
    kombi::Info info;
    unsigned focus, active;         // 1-based, 0 none
    uint8_t id;
    long long until;                // it closes then (0: stays)
    long long sentMs;
    long long againAt, lateAt;      // the phone list: sent again then (after the HMI's own list, see step)
};
List g_cur;
uint8_t g_nextId = 0x80;
int g_signal = 0;
long long g_subscribeAt = 0;    // the next notification request (until the HMI answers)
int g_subscribeTries = 0;
struct Call { int st, dir; std::string number, name; };
Call g_call;
long long g_callPollMs = 0, g_titlePollMs = 0;
std::string g_title;

bool readText(const char* path, std::string& out) {
    out.clear();
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char b[1024];
    size_t n;
    while ((n = fread(b, 1, sizeof(b), f)) > 0 && out.size() < 16384) out.append(b, n);
    fclose(f);
    return true;
}
std::vector<std::string> split(const std::string& s, char c) {
    std::vector<std::string> v;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find(c, a);
        if (b == std::string::npos) { v.push_back(s.substr(a)); return v; }
        v.push_back(s.substr(a, b - a));
        a = b + 1;
    }
}
void touchFile(const char* path, const char* text) {
    if (FILE* f = fopen(path, "w")) { if (text) fputs(text, f); fclose(f); }
}
std::string rt(const char* name) { return std::string(kRt) + name; }

void send(nbt::most::Client& most, uint16_t fkt, const std::vector<uint8_t>& d, uint32_t tx) {
    nbt::most::Msg m;
    m.txType = tx; m.varTag = 1; m.varVal = 0; m.hdrTag = 0xFFFFu;
    m.dst = 0x0101; m.src = (uint16_t)most.deviceId(); m.fblock = 0xCA; m.inst = 0x00; m.fkt = fkt; m.opType = 0xC;
    m.data = d;
    most.send(m);
}
uint8_t newId() {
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
void position(nbt::most::Client& most) {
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

void begin(Kind k, const kombi::Info& info, int timeoutMs) {
    g_cur.kind = k;
    g_cur.rows.clear();
    g_cur.act.clear();
    g_cur.info = info;
    g_cur.focus = g_cur.active = 0;
    g_cur.until = timeoutMs ? nowMs() + timeoutMs : 0;
    g_cur.againAt = g_cur.lateAt = 0;
}
void add(const kombi::Row& r, const std::string& act) { g_cur.rows.push_back(r); g_cur.act.push_back(act); }
void addText(const std::string& t, const std::string& act) { add(kombi::textRow(t, !act.empty()), act); }
void extend() {
    if (g_cur.until)
        g_cur.until = nowMs() + (g_cur.kind == kEnded ? kEndedMs : g_cur.kind == kMedia ? kMediaMs : kTimeoutMs);
}

// the phone's signal bars: the iPhone's signal strength (nbt_carplay, 0..5)
kombi::Info phone(kombi::Info i) {
    std::string s;
    if (readText("/fs/ram3/nbt-cp-signal", s) && !s.empty()) g_signal = atoi(s.c_str());
    i.phone = 1;
    i.signal = (uint16_t)(g_signal < 0 ? 0 : g_signal);
    return i;
}

// --- phone ---
void phoneList(bool favs) {
    const char* const path = favs ? "/fs/ram3/nbt-cp-favourites" : "/fs/ram3/nbt-cp-recents";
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
std::string callName() {
    if (!g_call.name.empty()) return g_call.name;
    return g_call.number.empty() ? "Unknown number" : g_call.number;
}
void ringList() {
    begin(kRing, phone(kombi::callInfo(2)), 0);
    addText(callName(), "");
    addText("Accept", "accept");
    addText("Reject", "reject");
    g_cur.focus = 2;
}
void dialList() {
    begin(kDial, phone(kombi::callInfo(3)), 0);
    addText(callName(), "");
    addText("Dialling number\xe2\x80\xa6", "");
    addText("Hang up", "hangup");
    g_cur.focus = 3;
}
void callList() {
    begin(kCall, phone(kombi::callInfo(3)), kTimeoutMs);
    if (!g_call.name.empty()) addText(g_call.name, "");
    if (!g_call.number.empty() || g_call.name.empty()) addText(g_call.number.empty() ? callName() : g_call.number, "");
    addText("Hang up", "hangup");
    g_cur.focus = (unsigned)g_cur.rows.size();
}
void endedList() {
    begin(kEnded, phone(kombi::callInfo(1)), kEndedMs);
    addText(callName(), "");
    addText("Call ended", "");
}
// a command for the iPhone (nbt_carplay, cp_iap2.c)
void command(const std::string& c) {
    touchFile("/fs/ram3/nbt-cp-cmd.new", (c + "\n").c_str());
    rename("/fs/ram3/nbt-cp-cmd.new", "/fs/ram3/nbt-cp-cmd");
    printf("[Cluster] to the iPhone: %s\n", c.c_str());
}

// --- track ---
// the track playing: nbt_carplay's file (title, artist, queue position)
const char* nowFile() { return "/fs/ram3/nbt-cp-nowplaying"; }
std::string nowTitle() {
    std::string s;
    readText(nowFile(), s);
    return split(s, '\n')[0];
}
// the title as the track list shows it: "|| " before it while paused (user 2026-12-04; the cluster's font has no
// play / pause signs, car 2026-12-04: ASCII is safe), nothing while playing; /fs/ram3/nbt-aa-media (2 playing,
// 3 paused) comes from the phone. A change of either redraws the list (step).
std::string shownTitle() { return (mediaState() == 3 ? "|| " : "") + nowTitle(); }
// a track list can be shown: a session runs
bool trackList() {
    return sessionRunning() && carPlaySession();
}
// the track list: the cluster draws symbol 01 (top) as next, 02 (bottom) as previous (car 2026-12-03, user); 10 s
// (user: a track change can take a while over the network)
void mediaList(unsigned focus) {
    g_title = shownTitle();
    begin(kMedia, kombi::skipListInfo(), kMediaMs);
    add(kombi::symbolRow(1, 2), "next");
    add(kombi::textRow(g_title, true), "playpause");
    add(kombi::symbolRow(2, 1), "prev");
    g_cur.focus = focus;
}
void mediaKey(unsigned key, const char* what) {
    if (!key) return;
    wheelKeyLine(key, 1, what);
    wheelKeyLine(key, 0, what);
}

// --- overlay menu ---
// the overlay's mode now: 0 Trip (small, page 1), 1 Vehicle (small, page 2), 2 Hidden, 3 Large (nbt_decoder's files)
int overlayMode() {
    if (access("/fs/ram3/nbt-aa-panel-off", F_OK) == 0) return 2;
    std::string s;
    if (readText(rt("decoder.panelsize").c_str(), s) && !s.compare(0, 4, "full")) return 3;
    return access("/fs/ram3/nbt-aa-panel-page2", F_OK) == 0 ? 1 : 0;
}
// switches the overlay and keeps it for the next session: panel-at-start ("Show info overlay"), decoder.panelsize
// ("Use large info overlay"), decoder.panelpage2 (the small box starts on its second page, nbt_decoder)
void overlaySet(int mode) {
    static const char* const names[] = { "Trip", "Vehicle", "Hidden", "Large" };
    if (mode == 2) {
        touchFile("/fs/ram3/nbt-aa-panel-off", 0);
        unlink(rt("panel-at-start").c_str());
    } else {
        if (mode == 3) touchFile(rt("decoder.panelsize").c_str(), "full\n");
        else {
            unlink(rt("decoder.panelsize").c_str());
            if (mode == 1) {
                touchFile("/fs/ram3/nbt-aa-panel-page2", 0);
                touchFile(rt("decoder.panelpage2").c_str(), 0);
            } else {
                unlink("/fs/ram3/nbt-aa-panel-page2");
                unlink(rt("decoder.panelpage2").c_str());
            }
        }
        touchFile(rt("panel-at-start").c_str(), 0);
        unlink("/fs/ram3/nbt-aa-panel-off");
    }
    printf("[Cluster] overlay: %s (kept for the next session)\n", names[mode]);
}
void menuList(unsigned focus) {
    begin(kMenu, kombi::stationListInfo(), kTimeoutMs);
    std::string avg = "Start average";   // the texts: user 2026-12-03
    if (access("/fs/ram3/nbt-aa-avgspeed", F_OK) == 0) {
        std::string v;   // nbt_decoder: the average so far, once a second ("--" before the first second)
        readText("/fs/ram3/nbt-aa-avgspeed-now", v);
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
bool moveFocus(int dir) {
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
        const char* const file = "/fs/ram3/nbt-aa-avgspeed";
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
// push on the arrow skips). CarPlay alike (user 2026-12-04); an Android Auto phone that has sent no
// title yet: the skip at once, as before (trackList).
void onTurn(nbt::most::Client& most, int dir) {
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
void onPush(nbt::most::Client& most) {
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
void onLong(nbt::most::Client& most) {
    if (g_cur.kind == kRecents || g_cur.kind == kFavs) { phoneList(g_cur.kind == kRecents); show(most, "long push"); return; }
    if (g_cur.kind == kRing || g_cur.kind == kDial) return;
    if (g_cur.kind == kMenu) { close(most, "long push"); return; }
    if (!sessionRunning()) return;
    menuList(1);
    show(most, "long push");
}
void onPhone(nbt::most::Client& most) {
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
void callPoll(nbt::most::Client& most) {
    std::string s;
    Call c;
    c.st = c.dir = 0;
    if (readText("/fs/ram3/nbt-cp-call", s)) {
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

void subscribe(nbt::most::Client& most, bool set) {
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
}  // namespace kl
}  // namespace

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
    g_aaButton = wheelKey("NBT_AA_FAVORITE", 1);        // now only on (show request) / 0 = off
    if (g_auxButton > 8 || trace) g_auxButton = 0;   // a --trace copy (tests, boot.sh trace) never presses anything
    if (trace) g_aaButton = 0;
    g_playAux = wheelKey("NBT_PLAY_AUX", 1) != 0 && !trace;
    g_auxOpensAa = wheelKey("NBT_AUX_OPENS_AA", 1) != 0 && !trace;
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
        // the kill switch (2026-12-03): Maintain Bluetooth off behaves as on (only without the shim, linked at boot)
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
    if (!trace) unlink("/fs/ram3/nbt-aa-call");
    if (trace && !most.setTap(&onTap, NULL)) return 3;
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
        // any other hard key for the HMI plugin (2026-11-28, after the parking assistant): /fs/ram3/nbt-aa-hmi-key holds
        // its sensor bit in hex (01 MENU)
        if (!trace) {
            char kb[8] = "";
            if (FILE* kf = fopen("/fs/ram3/nbt-aa-hmi-key", "r")) {
                if (!fgets(kb, sizeof(kb), kf)) kb[0] = 0;
                fclose(kf);
                unlink("/fs/ram3/nbt-aa-hmi-key");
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

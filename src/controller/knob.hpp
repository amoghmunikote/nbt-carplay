// nbt_knob's shared state and functions, one section of declarations after another, as its .cpp files use them.
#ifndef KNOB_HPP
#define KNOB_HPP

// nbt_knob - iDrive controller -> CarPlay key events for the original NBT (in the installed package, car-proven
// since 2026-11-07).
//
// Observe-only: it registers one DSI client on the MOST server and receives COPIES of the controller's status messages
// (FBlock 0xE5). Nothing is ever sent to the controller or any other function block; the HMI keeps receiving every event.
// The MOST/DSI client and the decoder are the NBT-AAD reference code (src/platform, PolyForm Noncommercial,
// notices kept), adapted for this NBT: libsys_dsi_colibry.so.3, MOSTSubSystemIntel.DSYSMOSTServer 4.4.
//
// Mapping wanted by the user (2026-11-06):
//   turn            -> rotary (keycode 65536, delta)   = focus forward / back in CarPlay
//   tilt up/down/left/right -> DPAD_UP/DOWN/LEFT/RIGHT (19..22)
//   push            -> DPAD_CENTER (23)
//   BACK key        -> BACK (4)
//   MENU, OPTION, COM, MEDIA, NAV, MAP -> NOT forwarded: they stay with iDrive (they leave the CarPlay page)
// Each event is one text line written to the FIFO the CarPlay session reads (nbt_carplay, cp_input.c):
//   "R <keycode> <delta>\n"   or   "K <keycode> <1 down|0 up>\n"
// While /fs/ram3/nbt-cp-hidden exists (CarPlay page not on screen) presses are not forwarded; releases always are,
// so the phone never keeps a key held down.
//
// The hold state is iDrive's TerminalUI page in full screen (2026-11-28, cp_entry_plugin): iDrive gives it the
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
// Startup NEXT (user 2026-11-17: once per start, CarPlay skipped to the next song; knob.log of that boot showed one
// WHEEL_UP ~30-60 s after start with nobody touching the roller): the first C30 after nbt_knob starts is a status
// report, not a turn, and is only taken as the baseline now; and only 0x80 / 0x7e count as one step (before, any value
// above / below 0x7f did). The raw value is logged.
// Phone list (user 2026-11-17: the roller also skipped songs while scrolling the contact list opened with the steering
// wheel phone button). Car trace 2026-11-17: the phone button = 15/02 fkt 400 (01 pressed, 00 released); nothing on MOST
// marks the list closing. So after the phone button the roller stays with iDrive until it has been still for
// NBT_LIST_HOLD_S seconds (default 4, the list's own timeout: user 2026-11-17, it closes 4 s after the last turn;
// every step inside the list restarts the time). 0 = off.
// Forwarded as CarPlay media keys, also while the CarPlay page is not on screen: up -> NEXT 87,
// down -> PREVIOUS 88 (user 2026-12-03, as the cluster's track list shows them: next on top; 2026-11-28 to 12-03 the
// other way round), press -> PLAY_PAUSE 85. Override / switch off with NBT_WHEEL_UP / _DOWN / _PUSH = keycode / 0.
// iDrive still gets the roller too.
// 2026-11-13 (user): only while the audio source is AUX (the phone's audio); on Bluetooth / radio the roller is left to
// iDrive alone. Source from the C03 status below (asked for at start); still unknown = treated as AUX.
// NBT_WHEEL_AUX_ONLY=0: always forward, as before.
//
// AUX source + CarPlay in front (2026-11-12, user: phone audio over AUX; favourite button 7 = the AUX page, which
// switches the source; favourite button 8 = the CarPlay entry, which leads straight to the picture while the
// session runs): when the first session of this service is running, nbt_knob presses favourite 7, waits 1.5 s, then
// presses favourite 8. So the car starts into CarPlay with AUX as the source. Later sessions (replug, drop-out)
// press nothing. Car trace 2026-11-12: favourite keypad = FBlock 15 instance 0C fkt C02 op Status, from 3002 to the
// HMI, 8 bytes = one per button, byte N-1: 02 -> 01 (~110 ms) -> 00 (~60 ms). The HMI's address is the destination of
// the controller's periodic E5/0F C06 (every 2 s). NBT_AUX_FAVORITE / NBT_CP_FAVORITE = button 1..8, 0 = off
// (defaults 7 / 8: what these buttons hold in THIS car; a favourite can also hold a phone number).
// 2026-11-13 (user): only favourite 8, as soon as the session runs - AUX is usually the source already, and another
// source may be wanted. NBT_AUX_FAVORITE now defaults to 0 (set it to 7 for the old AUX press).
// Switch (2026-11-12, "Start at boot" in the CarPlay menu): only once per boot (marker /fs/ram3/nbt-cp-fav-done,
// so restarting CarPlay presses nothing), and not while the file start-at-boot.off exists in the package
// (/var/opt/hmi/data/rw/NbtAppleCarplayRT; the menu creates / deletes it, read when the session starts).
// 2026-11-17: no favourite button any more (user: free favourite 8). nbt_knob creates /fs/ram3/nbt-cp-show and the HMI
// plugin brings the picture to the front with its focus event (car 2026-11-17: works while another screen is in front).
// The favourite code stays for NBT_AUX_FAVORITE (off by default).
//
// Pause on source change (2026-11-12, user: phone audio over AUX; music should stop when iDrive switches away from AUX).
// Car trace 2026-11-12 (AUX -> Bluetooth -> AUX -> Radio -> AUX): on every source switch 100E sends FBlock 03 inst 00
// fkt C03 op Status to the HMI (and 2011 / 2038): first "00 00" (2 bytes, the old source off), then 5 bytes with the new
// source in byte 3: BB = AUX, C7 = Bluetooth audio, 01 = radio. When the source leaves AUX while CarPlay runs,
// nbt_knob sends PLAY_PAUSE (85) to the phone; when it comes back to AUX and that pause was ours, PLAY_PAUSE again.
// Not MEDIA_PAUSE 127 / MEDIA_PLAY 126: car 2026-11-13, after a 127 the phone dropped the session and reconnected; 85 is
// the key the steering wheel push has sent without trouble. Drawback: 85 toggles, so music that was already paused when
// AUX was left starts (unheard, the source is not AUX) and is paused again on the way back. So the key goes out only
// while the phone reports "playing": the session writes the phone's media state to /fs/ram3/nbt-cp-media (2 = playing,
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
// autoplay, play on the phone / wheel / in CarPlay), so leaving AUX while music plays is not undone.
// NBT_PLAY_AUX=0 off.
// NBT_AUX_SOURCE = source byte of AUX (hex, default BB), NBT_AUX_PAUSE=0 off, NBT_AUX_RESUME=0 pause only.
// 2026-11-18: with CarPlay sound in the car (cp_media_out) native_service sets NBT_AUX_SOURCE=f6 (main source
// f6, io-amp input input_stereo_1; since 2026-12-06 f3, input_multich_0, and NBT_AUX_OPENS_AA=1) and NBT_AUX_OPENS_AA=0:
// everything above that says AUX then means f6 (now f3), and iDrive's
// own AUX stays factory. Without NBT_AUX_SOURCE the phone's source is AUX.
// NAV (user 2026-11-28): iDrive's alone, like MENU (it acts on the press, so a long press cannot be ours). The play /
// pause on NAV in CarPlay (2026-11-18), NAV bringing CarPlay to the front (2026-11-17) and long NAV cycling
// the info overlay (2026-11-23) are gone: a long BACK brings the picture up ("Hold BACK to show"), "Show info
// overlay" (Settings, also from OPTION's panel) shows / hides the overlay.
//
// usage: nbt_knob --probe                 only dlopen the DSI library and resolve its symbols (no connection)
//        nbt_knob [--seconds N] [--fifo PATH]   observe and forward (default FIFO /fs/ram3/nbt-cp-native/input.fifo)
// Environment: NBT_MOST_ROLE / NBT_MOST_MAJOR / NBT_MOST_MINOR, NBT_DSI_LIB, NBT_KNOB_INST, NBT_KNOB_CCS_INST,
//              NBT_KNOB_INVERT=1, NBT_KEY_<MENU|BACK|OPTIONS|COM|MEDIA|NAV|MAP>=keycode (0 = keep for iDrive)
#include "../common/nbt_paths.h"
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

namespace knob {
#define printf stamped
extern volatile sig_atomic_t g_stop;
void onSignal(int);
extern const char* g_fifo;
extern int g_fd;
extern pthread_mutex_t g_mx;
extern unsigned g_sent, g_dropped;
void forward(const char* line, size_t n);
long long nowMs();
extern pthread_mutex_t g_backMx;
extern uint16_t g_ccsSrc, g_ccsDst;
extern uint16_t g_selfDev;
extern bool g_counterKnown;
extern uint8_t g_ccsCounter;
extern long long g_ownC20Until;
extern const char* g_ownKey;
// The message a key event comes from (onE5, registered before CcsInput: it runs first for every E5 message, CcsInput's
// decoder right after it in the same dispatch). Car 2026-12-04, NAV to CarPlay:
//   - a driver's NAV within 1 s of a BACK of ours was taken for our own key and dropped (the rule then: every key
//     within 1 s of one of ours). Now our own is a key from our own device, or within 1 s the very key we sent.
//   - ~1-3 s after NAV over CarPlay, as iDrive opened its navigation, a "MAP" key (TEL on this controller) came that
//     nobody pressed: CarPlay's Phone app was asked for and the plugin sent BACK. A key counts as the driver's only
//     from the controller: the source and protocol of its knob turns (C10: the older CCS protocol, keys in C20; C46:
//     CCS35up, keys in C47 / C4F). Every hard key's message goes to the log (which one that MAP was is not known yet).
struct E5Msg { bool valid; uint16_t src, dst, fkt; uint8_t inst, op, len, d[8]; };
extern E5Msg g_e5;
extern uint16_t g_ctrlSrc;
extern int g_ctrlProto;
bool sessionRunning();
bool aaActive();
void onC20(const nbt::most::View& m, void*);
void onE5(const nbt::most::View& m, void* user);
uint8_t nextCounter(uint8_t c);
nbt::most::Msg hardKeyMsg(uint16_t src, uint16_t dst, uint8_t counter, bool down, uint8_t bit);
nbt::most::Msg rebaseMsg(uint16_t src, uint16_t dst);
unsigned wheelKey(const char* name, unsigned dflt);
extern unsigned g_wheelUp, g_wheelDown, g_wheelPush;
extern bool g_wheelPushDown;
extern bool g_wheelPushLong;
extern long long g_wheelPushDownMs;
extern int g_pushLongMs;
extern uint16_t g_wheelLastFkt;
extern uint8_t g_wheelLastVal;
extern long long g_wheelLastMs;
void wheelKeyLine(unsigned key, int down, const char* what);
extern unsigned g_auxSource;
extern int g_lastSource;
extern bool g_wheelAuxOnly;
bool wheelAllowed(const char* what);
namespace kl {

enum Ev { kTurn, kPush, kLong, kPhone };
void event(int ev, int arg);
}  // namespace
extern long long g_listUntil;
extern unsigned g_listHoldMs;
void onVoiceButton(const nbt::most::View& m);   // below, with the audio source
extern bool g_phoneDown;
bool telCallNow();   // the CarPlay-only call mode and the iPhone has a call (below, with the mode)
bool telPhoneApp(const char* key);   // the CarPlay-only call mode: CarPlay's Phone app for TEL / PHONE (below)
bool telModeOn();    // the CarPlay-only call mode (below, with the mode)
bool carPlaySession();
extern volatile bool g_cpOnly;
extern bool g_phoneListPressed;
void onWheelVolume(const nbt::most::View& m);
void onWheel(const nbt::most::View& m, void*);
void wheelLongIfNeeded();
extern bool g_auxPause, g_auxResume;
extern bool g_wePaused;
extern long long g_auxLeftMs;
extern pthread_mutex_t g_auxMx;
bool sessionRunning();
bool carPlaySession();
int mediaState();
bool sourceNotification(nbt::most::Client& most, bool set);
extern long long g_ourSourceRequestMs;
extern long long g_callBackMs;
extern int g_sourceBeforeOurSwitch;
extern bool g_auxOpensCp;
unsigned connectionCmd(nbt::most::Client& most, unsigned fkt, unsigned conn);

// asks the source master 100E to switch to `source` (ConnectionMaster 053, see the header). Our own source f3 (since
// 2026-12-06) shares io-amp input_multich_0 with Music Collection (HDD) / CD / USB, so the sound writer only opens
// input_multich_0 while f3 is active or kOutWant exists. Asking for f3 touches kOutWant and waits for kOutOpen (at most
// 3 s) before sending 053, then clears kOutWant once C03 confirms f3 (or leaves f3 / times out).
const char* const kOutOpen = NBT_RAM_OUT_OPEN;
const char* const kOutWant = NBT_RAM_OUT_WANT;
extern pthread_mutex_t g_outWantMx;
extern long long g_auxPendingSince;
extern long long g_outWantSince;
bool requestSourceNow(nbt::most::Client& most, unsigned source);
void clearOutWant();
bool requestSource(nbt::most::Client& most, unsigned source);
void auxPendingIfNeeded(nbt::most::Client& most);
bool requestSourceNow(nbt::most::Client& most, unsigned source);

// --- CarPlay prompts while another source plays (2026-11-18, cp_media_out) ---
// The session writes prompts that come while the main source is not the phone's into io-amp input_stereo_3 and
// creates kPromptReq; nbt_knob then builds connection b8 (the browser: interrupting, mutes the main source, plays
// input_stereo_3; car-tested with nbt_key + nbt_a2i_beep), writes kPromptReady when 100E has built it and removes it
// (054) once kPromptReq is gone. kSourceFile tells the session the current main source.
const char* const kSourceFile = NBT_RAM_SOURCE;
const char* const kPromptReq = NBT_RAM_PROMPT;
const char* const kPromptReady = NBT_RAM_PROMPT_READY;
extern unsigned g_promptConn;
extern bool g_promptBuilt;
extern unsigned g_promptHandle;
extern long long g_promptNext;

// The Google Assistant (2026-11-20): from the phone's voice session START to its STOP (the session creates and removes
// kVoice; cp_mic creates kMicOpen while the microphone is open), while another source plays (radio, Bluetooth, ...),
// b8 is built as for a prompt: the main source is muted, so the Assistant hears the driver and its answer is heard,
// however long listening, thinking and answering take. Not on the phone's own source: the phone handles its music.
const char* const kVoice = NBT_RAM_VOICE;
const char* const kMicOpen = NBT_RAM_MIC_OPEN;
extern bool g_voiceMute;
void promptRouteIfNeeded(nbt::most::Client& most);
void onSourceResult(const nbt::most::View& m, void*);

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
const char* const kBtUser = NBT_SET_BT_USER;
extern uint8_t g_btUserAddr[6];
extern unsigned g_btUserSel;
extern bool g_btUserNew;
extern long long g_btEnsureAt, g_btEnsureAskMs;
const char* const kBtOff = NBT_RAM_BT_OFF;
const char* const kBtRestore = NBT_SET_BT_AUDIO_RESTORE;
extern bool g_btAudio;
extern unsigned g_btSelOff, g_btSelOn;
extern bool g_telMode;
const char* const kBtMode = NBT_RAM_BT_MODE;
bool telModeOff();
extern pthread_mutex_t g_btMx;
extern volatile unsigned g_btUnit;
extern volatile bool g_btUnitKnown;
extern unsigned g_btHandle;
extern int g_btResult;
extern bool g_btUnitSeen;
extern bool g_btOff;
extern uint8_t g_btOffAddr[6];
extern bool g_btOn;
extern long long g_btOnHoldUntil, g_btHoldAskMs;
void telAsk(nbt::most::Client& most);   // below, with the CarPlay-only call mode
bool carPhoneConnected(bool* known);    // ... a phone is the car's telephone (answers to telAsk)
extern uint8_t g_btOnAddr[6];
extern uint8_t g_btReqAddr[6];
extern unsigned g_btReqSel;
extern bool g_btReqOff;
extern unsigned g_btOffSel, g_btOnSel;
extern std::vector<uint8_t> g_btList;
extern int g_btFails;
extern long long g_btSentMs, g_btNextMs;
extern unsigned g_btCdHandle;
extern int g_btCdResult;
extern bool g_btCdWant;
extern unsigned g_btCdFkt, g_btCdMask;
extern uint8_t g_btCdAddr[6];
extern int g_btCdTries;
extern long long g_btCdSentMs, g_btCdNextMs;
extern bool g_btDiscDone;
// The car's own Bluetooth address (54/00 fkt 201 BD_Address, a property of 204C: HmiMain3D's Bluetooth proxy registers
// CBD_Address there, read 2026-12-03), "Maintain Bluetooth" unticked only: written to kBtOwn for nbt_carplay, which
// adds it to /info's bluetoothIDs. Car 2026-12-03: the iPhone stayed connected to the car's Bluetooth; it only knew
// the CarPlay link's address as this CarPlay car's, so to the iPhone the car's own Bluetooth was another device.
const char* const kBtOwn = NBT_RAM_BT_OWN_ADDR;
// the same, kept in the package (car 2026-12-03: some boots the iPhone left the car's Bluetooth, some not; CarPlay's
// /info can come before 204C answers, so the address is kept from the first answer on and boot.sh-independent:
// nbt_carplay reads the RAM file, else this one). Rewritten only when it differs.
const char* const kBtOwnKept = NBT_SET_BT_OWN_ADDR;
extern bool g_btOwnSeen;
extern int g_btOwnAsks;
extern long long g_btOwnNextMs;
unsigned btNextHandle();
bool parseBtAddr(const char* t, uint8_t a[6]);
unsigned btSaneSel(unsigned sel);
bool readBtAddr(const char* path, uint8_t a[6], unsigned* sel = 0);
bool readBtUser(uint8_t a[6], unsigned* sel);
void writeBtUser(const uint8_t a[6], unsigned sel, const char* why);
unsigned btUserSelFor(const uint8_t a[6]);
unsigned btListSel(const uint8_t a[6]);
void btSend(nbt::most::Client& most, const uint8_t a[6], unsigned sel, bool off);
void onBtUnit(const nbt::most::View& m, void*);
void btOwnIfNeeded(nbt::most::Client& most);
void btCdQueue(const uint8_t a[6], bool connect, unsigned mask);
void btCdIfNeeded(nbt::most::Client& most);
void btWriteMarker(const uint8_t a[6], unsigned sel);
void btDone();
void btAudioIfNeeded(nbt::most::Client& most);
void btEnsureIfNeeded(nbt::most::Client& most);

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
const char* const kSiriMicWant = NBT_RAM_SIRI_MIC_WANT;
const char* const kSiriMicOk = NBT_RAM_SIRI_MIC_OK;
const char* const kSiriScenario = "AmxServerRecognition";
extern bool g_siriPrepro;
extern volatile bool g_bmwMicBusy;
bool isBmwMicConnection(unsigned id);
// The iPhone's call state (nbt_carplay from iAP2: from ringing / dialling to the end, over CarPlay or Bluetooth).
const char* const kPhoneCall = NBT_RAM_PHONECALL;
bool noPlayInCall(const char* what);
bool telCallNow();
bool telModeOn();
// The controller's TEL key, or the PHONE key without a call, in the
// CarPlay-only call mode with CarPlay running (user 2026-12-03): CarPlay's Phone app instead of iDrive's Telephone
// menu, which has no phone here. nbt_carplay asks the iPhone for it (/fs/ram3/nbt-cp-ui, cp_tel.c); iDrive still
// jumps to its Telephone menu, and the plugin takes it off again (nbt-cp-phone-back): CarPlay in front "5", BACK as
// soon as our page loses the focus (iDrive's history goes straight back to CarPlay); hidden "3", MENU, then the show
// request. Not car-tested.
// The buttons that open CarPlay's apps (see onKnob). With a session the key opens the phone's own app at once:
//   - TEL the Phone app (/fs/ram3/nbt-cp-ui, cp_tel.c), NAV and MEDIA / RADIO by the keys 65538 / 65537, which
//     nbt_carplay turns into requestUI maps: / nowplaying: (cp_input.c; carplay.nav-url / carplay.media-url replace them).
// iDrive's RADIO / MEDIA may switch the car's source away from CarPlay: it is then switched back (sourceBackIfNeeded).
// iDrive gets its own copy of the key and jumps to its own screen (emulator 2026-12-06: 0.06 .. 0.21 s for all three;
// NAV in the car ~1.3 s, 2026-11-18). That jump is undone with BACK, so it does not stay in iDrive's history:
//   - our page on screen: the plugin sends BACK as soon as our page loses the focus (kRedirect, at most 3 s old);
//   - our page not on screen: redirectIfNeeded (main thread) waits up to 0.4 s for iDrive's screen to change (its
//     HMIControl GraphicalContext, see g_scr), then BACK (back to where the driver was) and the show request; no change
//     by then (a slow jump, or no screen information): the show request at once, and a later jump is the first case.
// Replaces the 1.2 s wait (TEL with our page hidden) and the 4 s re-take of the focus (NAV). Not car-tested.
const char* const kRedirect = NBT_RAM_REDIRECT;   // "<key> front|hidden": for the plugin
struct RedirectState { bool active; const char* key; long long t0, backAt; unsigned changes0, s0; bool backSent; };
extern RedirectState g_rd;
extern pthread_mutex_t g_scrMx;
extern unsigned g_scrAddr, g_scrInst, g_scr, g_scrChanges;
extern bool g_scrAsk, g_scrKnown;
void onScrInfo(uint32_t id, const uint8_t* p, uint32_t len, void*);
void onScrStatus(const nbt::most::View& m, void*);
void screenIfNeeded(nbt::most::Client& most);
extern long long g_sourceCheckAt;
bool redirectKey(const char* key, unsigned aaKey);
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
void redirectIfNeeded(nbt::most::Client& most);
bool telPhoneApp(const char* key);
extern nbt::DsiClient g_hf;
extern pthread_mutex_t g_hfMx;
extern volatile int g_hfAdd;
extern bool g_hfActive;
extern long long g_hfSentMs, g_hfNextMs;
// The same client asks for the CarPlay-only call mode's scenario AmxHandsfree_NAD (2026-12-03). The answers (0x80000003
// add, 0x80000004 remove) name no scenario: each goes to the oldest request of its kind still unanswered.
const char* const kNadScenario = "AmxHandsfree_NAD";
extern volatile int g_nadAdd;
struct HfAsked { uint32_t req; bool nad; };
extern HfAsked g_hfAsked[8];
extern int g_hfAskedN;
void onHfAttached(nbt::DsiClient*, void*);
void onHfData(nbt::DsiClient*, uint32_t, uint32_t id, uint32_t, const uint8_t* p, uint32_t len, void*);
bool hfSendScenario(uint32_t req, const char* scenario, bool nad, const char* why);
bool hfSend(uint32_t req, const char* why);
void hfRemove(const char* why);
void siriMicIfNeeded();

// --- the CarPlay-only call mode: the car's own ring / call connections (2026-12-03, not car-tested) ---
// "Maintain Bluetooth" unticked (g_telMode): nbt_carplay plays the iPhone's calls the car's own way,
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
// the car's own: not in callState (/fs/ram3/nbt-cp-car-call), not "interrupting".
const char* const kTelWant = NBT_RAM_TEL_WANT;
const char* const kTelHave = NBT_RAM_TEL_HAVE;
extern nbt::DsiClient g_am;
extern pthread_mutex_t g_amMx;
enum { AM_REG_HEADER, AM_REG_PAYLOAD, AM_REG_NONE };
extern int g_amReg;
extern uint32_t g_amRegNext;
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
extern TelFocus g_telRing;
extern TelFocus g_telCall;
uint32_t le32(const uint8_t* p);

// Safety (the knowledge base's section 7, each rule from a car session there; 2026-12-03, not car-tested here):
// - a client that dies keeps its focus (the radio stays muted until something releases it): before every focus /
//   scenario request kTelHeld lists what is held or asked for ("focus 0x80", "focus 0x15", "scenario
//   AmxHandsfree_NAD"); at the next start whatever it lists is released / removed (any client may release a focus), then
//   the file goes. RAM: a reboot takes everything down anyway.
// - the foreign guard: a telephone connection of someone else in 100E's table (the list of isBmwMicConnection, our own
//   093 / 090 excepted: see TelFocus::ours) = everything down at once, nothing up while it lasts; kTelForeign holds its
//   id for nbt_carplay (its plan goes down too), kTelHave says "blocked".
// - the kill switch NBT_CP_TEL=0 (main: g_telMode).
const char* const kTelHeld = NBT_RAM_TEL_HELD;
const char* const kTelForeign = NBT_RAM_TEL_FOREIGN;
extern volatile unsigned g_telForeign;
void onAmAttached(nbt::DsiClient*, void*);
void onAmData(nbt::DsiClient*, uint32_t type, uint32_t id, uint32_t seq, const uint8_t* p, uint32_t len, void*);
bool amSend(uint32_t req, const TelFocus& f, bool withReg, const char* what);
extern bool g_nadHeld;
extern bool g_telBusy;
extern long long g_telBusyMs;
void telHeldWrite();
extern int g_telCleanup;
extern long long g_telCleanupSince;
bool hfSendScenario(uint32_t req, const char* scenario, bool nad, const char* why);
bool amSend(uint32_t req, const TelFocus& f, bool withReg, const char* what);
void telCleanupLoad();
bool telCleanupStep();
extern unsigned long g_telWantN;
void telHave(const char* line);
bool telFocusUp(TelFocus& f);
void telFocusDown(TelFocus& f, const char* why);
int telFocusStep(TelFocus& f);
std::string telWant();
extern bool g_telFailed;
extern std::string g_telLast;
extern bool g_nadOk;
extern long long g_nadAskedMs;
void nadRemove(const char* why);
void telIfNeeded();
extern bool g_callPause;
extern bool g_callActive, g_callPaused;
bool isCallConnection(unsigned id);
extern bool g_voiceHeld;
extern long long g_voiceDownMs;
extern bool g_voicePaused, g_voiceMuted;
extern long long g_voicePausedMs;
extern int g_auxState;
extern pthread_mutex_t g_voiceMx;
void voiceResume(const char* why);
void onVoiceButton(const nbt::most::View& m);
void voiceIfNeeded();
extern long long g_callGoneMs;
extern long long g_callCpCheckMs;
extern bool g_callCpPaused;
void callOver();
void callState(int call, bool other);
extern volatile int g_telConn[3];
extern long long g_telAskMs;
extern bool g_telNotifyAsk;
extern unsigned g_telNotifyUnit;
bool carPhoneConnected(bool* known);
extern volatile unsigned g_telUnit;
void onTelephone(const nbt::most::View& m, void*);
void telStatusIfNeeded(nbt::most::Client& most);
void telAsk(nbt::most::Client& most);
int telCpOnly();
extern bool g_callSwitched;
extern int g_sourceBeforeCall;
extern bool g_phoneSeen;
extern long long g_callSourceNext;
extern long long g_phoneSinceMs;
void callSourceIfNeeded(nbt::most::Client& most);
void callIfNeeded();
void voiceSourceState(int auxState, int other, const nbt::most::View& m);

// Main audio sources: the connection IDs of category 01 in HmiMain3D's connection table (0x9877344, car 2026-11-18).
// The C03 table can list more than one connection: an interrupting one (traffic news, a prompt, the browser b8) sits
// next to the main source and mutes it. The source is the first main-source entry; none = -2 (car 2026-11-18: CD/DVD
// without a disc leaves the table empty, "00 00", so CarPlay music had no connection while nbt_knob still
// believed in F6 and NAV only toggled play / pause).
const uint16_t kMainSources[] = {
    0x001, 0x068, 0x062, 0x018, 0x020, 0x024, 0x027, 0x028, 0x086, 0x01b, 0x050, 0x053, 0x04d, 0x080, 0x07d,
    0x077, 0x09a, 0x09d, 0x0a0, 0x0b4, 0x0bb, 0x0be, 0x123, 0x0c1, 0x122, 0x1b0, 0x1b3, 0x088, 0x0c7, 0x150,
    0x153, 0x156, 0x159, 0x0ea, 0x0fc, 0x0ed, 0x0fd, 0x0f0, 0x0fe, 0x0f3, 0x0f6, 0x0f9, 0x1d0, 0x1d3, 0x1d6,
    0x0df, 0x100, 0x109, 0x110, 0x119, 0x124, 0x127, 0x12a, 0x12d, 0x200, 0x209, 0x20f, 0x212, 0x10c, 0x11c,
    0x20c, 0x2a0, 0x2a3, 0x166, 0x169, 0x16c, 0x16f, 0x071, 0x220, 0x221
};
bool isMainSource(unsigned id);
extern int g_prevMain;
void onSource(const nbt::most::View& m, void*);
extern uint16_t g_hmiDev, g_hmiSrc;
void onE5Periodic(const nbt::most::View& m, void*);
nbt::most::Msg favMsg(uint16_t src, uint16_t dst, unsigned button, uint8_t v);
extern unsigned g_auxButton, g_cpButton;
extern long long g_favNextCheck;
const char* const kFavDone = NBT_RAM_FAV_DONE;                          // the first session of this boot
// "Connect automatically" unticked in the menu (2026-11-27, replaces "Start at boot" / start-at-boot.off): the session
// only starts after the driver opened our page, which then is on screen already
const char* const kFavOff = NBT_SET_GATE_ON;
// A phone session starts (user 2026-12-06; until then "start at boot", once per boot): each session native_service
// starts (session=N in /fs/ram3/nbt-cp-state, once it says state=running) is taken once; the number taken is kept in
// kSessionDone, so a restarted nbt_knob does not take the same session again.
//   - "Open when connected" (Advanced, open-on-connect in the package: "never", "always"; none = "At startup", the
//     first session of this boot, as start at boot did): the show request. Not with "Connect automatically" unticked
//     (gate-on): that session only started because the driver opened our page.
//   - "Resume playback when connected" (Advanced, ticked unless resume-off; user 2026-12-06): the car's source goes to
//     CarPlay's and the phone plays, exactly what "Play audio from ..." does (kListen, listenIfNeeded:
//     never a pause). Not while a call is up (iDrive's, nbt-cp-car-call, or the iPhone's own, kPhoneCall).
//   - NBT_AUX_FAVORITE (by hand, off by default): favourite button N, as before.
const char* const kSessionDone = NBT_RAM_SESSION_DONE;
const char* const kOpenOnConnect = NBT_SET_OPEN_ON_CONNECT;
const char* const kResumeOff = NBT_SET_RESUME_OFF;
void pressFavourite(nbt::most::Client& most, uint16_t src, uint16_t dst, unsigned button);
extern bool g_playAux;
extern int g_prevMedia;
extern long long g_mediaNextCheck;
void playSwitchIfNeeded(nbt::most::Client& most);

// --- "Restore audio source" (Advanced, user 2026-11-29): when a session ends, the source it started on comes back ---
// The main source when a session starts (from 100E's table: radio, Bluetooth, AUX, ... or none) is kept; when that
// session ends while CarPlay's source still plays, nbt_knob switches back to it (053, as to f6), or
// removes CarPlay's source (054) when there was none. A session that drops for less than 5 s and comes back (USB
// reconnect) is the same session. Not when the session started on CarPlay's source already, nor when the driver
// chose another source meanwhile. On by default; unticked: restore-source-off in the package (the plugin's checkbox).
const char* const kRestoreSourceOff = NBT_SET_RESTORE_SOURCE_OFF;
extern bool g_sessionUp;
extern long long g_sessionDownMs;
extern int g_sourceAtStart;
extern long long g_restoreNextCheck;
void restoreSourceIfNeeded(nbt::most::Client& most);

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
// Latest values go to /fs/ram3/nbt-cp-tripkombi (key=value lines) whenever one changes. NBT_TRIP=0 off.
const char* const kTripKombi = NBT_RAM_TRIPKOMBI;
extern pthread_mutex_t g_tripMx;
extern int g_tripStartH, g_tripStartM, g_tripHours, g_tripMin, g_tripKm, g_tripCons, g_tripSpeed;
extern bool g_tripDirty;
extern bool g_trip;
extern long long g_tripNextGet;
unsigned be16(const uint8_t* p);
void setTrip(int& v, int x);
int kombiVal(unsigned v, unsigned noValue);
void onTripStatus(const nbt::most::View& m, void*);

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
// Each C08 -> one line in /fs/ram3/nbt-cp-volume for nbt_decoder's volume popup: "<n> <level> <max> <muted> <type>"
// (n counts up; type 1 entertainment, 2 telephone, 0x100 + the kind byte for others). Muted: the level 0 within 1 s after the mute key, until a level above 0 (level 0 from turning down is
// not muted). Not in a --trace copy.
const char* const kVolumeFile = NBT_RAM_VOLUME;
extern long long g_muteKeyAt;
extern long long g_volKeyAt;
extern long long g_volKnobHeldAt;
extern long long g_volWheelHeldAt;
extern long long g_telVolAt;
extern bool g_volKnobHeld;
extern bool g_volWheelHeld;
extern bool g_muted;
void onWheelVolume(const nbt::most::View& m);
void logPanelKey(const nbt::most::View& m);
namespace kl {
bool callNow();}  // namespace
void panelSkip(const nbt::most::View& m);
void onVolKnob(const nbt::most::View& m, void*);
void onVolume(const nbt::most::View& m, void*);
void tripIfNeeded(nbt::most::Client& most);

// "Listen to audio" in the menu (HMI plugin, 2026-11-27): /fs/ram3/nbt-cp-listen -> the source to the phone's /
// CarPlay's and the phone's music playing (no pause: unlike NAV, the item only ever starts it). The plugin ticks the
// item from kSourceFile and kAuxSourceFile.
const char* const kListen = NBT_RAM_LISTEN;
const char* const kAuxSourceFile = NBT_RAM_AUXSOURCE;
void listenIfNeeded(nbt::most::Client& most);
void sourceBackIfNeeded();

// "Resume playback when coming back" (Settings, below "Listen to", ticked unless resume-back-off; user 2026-12-08):
// when leaving CarPlay (nbt-cp-hidden created), remember whether the phone was playing on our audio
// source; when coming back (nbt-cp-hidden removed), if it was playing when we left and is no longer playing (for
// example because the driver listened to FM Radio / HDD while in iDrive), switch the car's audio source back to ours
// and resume playback. Not while a call is up, and never resumes a manual pause if the audio source never left ours.
const char* const kResumeBackOff = NBT_SET_RESUME_BACK_OFF;
extern bool g_wasVisible;
extern bool g_playingWhenLeft;
void resumeBackIfNeeded(nbt::most::Client& most);
int openMode();
void favouritesIfNeeded(nbt::most::Client& most);
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
extern uint8_t g_rekeyBit;
extern const char* g_rekeyName;
extern long long g_rekeyAt;
extern bool g_rekeyReady;
extern bool g_menuHeld;
extern unsigned g_backLongMs;
extern bool g_backHeld;
extern bool g_backLong;
extern long long g_backDownMs;
extern bool g_backOutHeld;
extern long long g_backOutDownMs;
void leaveForIdrive(uint8_t bit, const char* name);
void tuiKeysIfNeeded(nbt::most::Client& most);
void oemIfNeeded(nbt::most::Client& most);
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
bool ownKey(const nbt::car::CcsEvent& ev);
void onKnob(const nbt::car::CcsEvent& ev, void*);
extern unsigned g_traced;
extern int g_filter[8], g_filter_n;
extern int g_notify[4], g_notify_n;
void notifyAll(nbt::most::Client& most, bool set);
extern unsigned g_mydev;
void onTap(const nbt::most::View& m, nbt::most::MsgClass, void*);
int probe();
namespace kl {

const char* const kFavFirst = NBT_SET_FAVOURITES_FIRST;
const char* const kRt = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/";
enum Kind { kNone, kRecents, kFavs, kRing, kDial, kCall, kEnded, kMedia, kMenu };
const char* const kKindName[] = { "none", "recent calls", "favourites", "incoming call", "dialling", "call",
                                  "call ended", "track", "overlay menu" };
enum { kTimeoutMs = 5000, kMediaMs = 10000, kEndedMs = 3000, kMaxRows = 30, kHmiAfterMs = 40, kAgainMs = 250,
       kLateMs = 3400, kSubscribeMs = 10000 };
extern pthread_mutex_t g_mx;
struct Event { int ev, arg; };
extern Event g_q[32];
extern int g_qn;
extern long long g_hmiMs;
extern uint16_t g_hmiDev;
extern bool g_hmiHeard;
void event(int ev, int arg);
void onKombi(const nbt::most::View& m, void*);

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
extern List g_cur;
extern uint8_t g_nextId;
extern int g_signal;
extern long long g_subscribeAt;
extern int g_subscribeTries;
struct Call { int st, dir; std::string number, name; };
extern Call g_call;
extern long long g_callPollMs, g_titlePollMs;
extern std::string g_title;
bool readText(const char* path, std::string& out);
std::vector<std::string> split(const std::string& s, char c);
void touchFile(const char* path, const char* text);
std::string rt(const char* name);
void send(nbt::most::Client& most, uint16_t fkt, const std::vector<uint8_t>& d, uint32_t tx);
uint8_t newId();
void show(nbt::most::Client& most, const char* why);
void position(nbt::most::Client& most);
void close(nbt::most::Client& most, const char* why);
void begin(Kind k, const kombi::Info& info, int timeoutMs);
void add(const kombi::Row& r, const std::string& act);
void addText(const std::string& t, const std::string& act);
void extend();
kombi::Info phone(kombi::Info i);
void phoneList(bool favs);
std::string callName();
void ringList();
void dialList();
void callList();
void endedList();
void command(const std::string& c);
const char* nowFile();
std::string nowTitle();
std::string shownTitle();
bool trackList();
void mediaList(unsigned focus);
void mediaKey(unsigned key, const char* what);
int overlayMode();
void overlaySet(int mode);
void menuList(unsigned focus);
bool callNow();
bool moveFocus(int dir);
void act(nbt::most::Client& most, const std::string& a);
void onTurn(nbt::most::Client& most, int dir);
void onPush(nbt::most::Client& most);
void onLong(nbt::most::Client& most);
void onPhone(nbt::most::Client& most);
void callPoll(nbt::most::Client& most);
void subscribe(nbt::most::Client& most, bool set);
void step(nbt::most::Client& most);
void finish(nbt::most::Client& most);
}  // namespace

}  // namespace knob
#endif

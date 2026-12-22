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
void onE5(const nbt::most::View& m, void* user);
uint8_t nextCounter(uint8_t c);
nbt::most::Msg hardKeyMsg(uint16_t src, uint16_t dst, uint8_t counter, bool down, uint8_t bit);
nbt::most::Msg rebaseMsg(uint16_t src, uint16_t dst);
unsigned wheelKey(const char* name, unsigned dflt);
extern unsigned g_wheelUp, g_wheelDown, g_wheelPush;
extern int g_pushLongMs;
void wheelKeyLine(unsigned key, int down, const char* what);
extern unsigned g_auxSource;
extern int g_lastSource;
extern bool g_wheelAuxOnly;
bool wheelAllowed(const char* what);
namespace kl {

enum Ev { kTurn, kPush, kLong, kPhone };
void event(int ev, int arg);
}  // namespace
extern unsigned g_listHoldMs;
void onVoiceButton(const nbt::most::View& m);   // below, with the audio source
bool telCallNow();   // the CarPlay-only call mode and the iPhone has a call (below, with the mode)
bool telPhoneApp(const char* key);   // the CarPlay-only call mode: CarPlay's Phone app for TEL / PHONE (below)
bool telModeOn();    // the CarPlay-only call mode (below, with the mode)
bool carPlaySession();
extern volatile bool g_cpOnly;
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
const char* const kOutWant = NBT_RAM_OUT_WANT;
bool requestSource(nbt::most::Client& most, unsigned source);
void auxPendingIfNeeded(nbt::most::Client& most);

// --- CarPlay prompts while another source plays (2026-11-18, cp_media_out) ---
// The session writes prompts that come while the main source is not the phone's into io-amp input_stereo_3 and
// creates kPromptReq; nbt_knob then builds connection b8 (the browser: interrupting, mutes the main source, plays
// input_stereo_3; car-tested with nbt_key + nbt_a2i_beep), writes kPromptReady when 100E has built it and removes it
// (054) once kPromptReq is gone. kSourceFile tells the session the current main source.
const char* const kSourceFile = NBT_RAM_SOURCE;
const char* const kPromptReady = NBT_RAM_PROMPT_READY;
extern unsigned g_promptConn;
extern bool g_promptBuilt;

// The Google Assistant (2026-11-20): from the phone's voice session START to its STOP (the session creates and removes
// kVoice; cp_mic creates kMicOpen while the microphone is open), while another source plays (radio, Bluetooth, ...),
// b8 is built as for a prompt: the main source is muted, so the Assistant hears the driver and its answer is heard,
// however long listening, thinking and answering take. Not on the phone's own source: the phone handles its music.
const char* const kVoice = NBT_RAM_VOICE;
void promptRouteIfNeeded(nbt::most::Client& most);
void onSourceResult(const nbt::most::View& m, void*);
const char* const kBtRestore = NBT_SET_BT_AUDIO_RESTORE;
extern bool g_btAudio;
extern unsigned g_btSelOff, g_btSelOn;
extern bool g_telMode;
bool telModeOff();
extern bool g_btOn;
extern long long g_btOnHoldUntil, g_btHoldAskMs;
void telAsk(nbt::most::Client& most);   // below, with the CarPlay-only call mode
bool carPhoneConnected(bool* known);    // ... a phone is the car's telephone (answers to telAsk)
extern uint8_t g_btOnAddr[6];
extern unsigned g_btOffSel, g_btOnSel;
bool readBtAddr(const char* path, uint8_t a[6], unsigned* sel = 0);
bool readBtUser(uint8_t a[6], unsigned* sel);
void onBtUnit(const nbt::most::View& m, void*);
void btOwnIfNeeded(nbt::most::Client& most);
void btCdIfNeeded(nbt::most::Client& most);
void btAudioIfNeeded(nbt::most::Client& most);
void btEnsureIfNeeded(nbt::most::Client& most);
const char* const kSiriMicOk = NBT_RAM_SIRI_MIC_OK;
extern bool g_siriPrepro;
extern volatile bool g_bmwMicBusy;
bool isBmwMicConnection(unsigned id);
// The iPhone's call state (nbt_carplay from iAP2: from ringing / dialling to the end, over CarPlay or Bluetooth).
const char* const kPhoneCall = NBT_RAM_PHONECALL;
bool noPlayInCall(const char* what);
bool telCallNow();
bool telModeOn();
struct RedirectState { bool active; const char* key; long long t0, backAt; unsigned changes0, s0; bool backSent; };
void onScrInfo(uint32_t id, const uint8_t* p, uint32_t len, void*);
void onScrStatus(const nbt::most::View& m, void*);
void screenIfNeeded(nbt::most::Client& most);
extern long long g_sourceCheckAt;
bool redirectKey(const char* key, unsigned aaKey);
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
void redirectIfNeeded(nbt::most::Client& most);
bool telPhoneApp(const char* key);
extern nbt::DsiClient g_hf;
// The same client asks for the CarPlay-only call mode's scenario AmxHandsfree_NAD (2026-12-03). The answers (0x80000003
// add, 0x80000004 remove) name no scenario: each goes to the oldest request of its kind still unanswered.
const char* const kNadScenario = "AmxHandsfree_NAD";
extern volatile int g_nadAdd;
struct HfAsked { uint32_t req; bool nad; };
void onHfAttached(nbt::DsiClient*, void*);
void onHfData(nbt::DsiClient*, uint32_t, uint32_t id, uint32_t, const uint8_t* p, uint32_t len, void*);
bool hfSendScenario(uint32_t req, const char* scenario, bool nad, const char* why);
void siriMicIfNeeded();
const char* const kTelHave = NBT_RAM_TEL_HAVE;
extern nbt::DsiClient g_am;
enum { AM_REG_HEADER, AM_REG_PAYLOAD, AM_REG_NONE };
extern int g_amReg;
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
const char* const kTelForeign = NBT_RAM_TEL_FOREIGN;
extern volatile unsigned g_telForeign;
void onAmAttached(nbt::DsiClient*, void*);
void onAmData(nbt::DsiClient*, uint32_t type, uint32_t id, uint32_t seq, const uint8_t* p, uint32_t len, void*);
extern bool g_telBusy;
extern long long g_telBusyMs;
bool hfSendScenario(uint32_t req, const char* scenario, bool nad, const char* why);
void telCleanupLoad();
void telIfNeeded();
extern bool g_callPause;
extern bool g_callActive, g_callPaused;
bool isCallConnection(unsigned id);
extern bool g_voicePaused, g_voiceMuted;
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
bool carPhoneConnected(bool* known);
void onTelephone(const nbt::most::View& m, void*);
void telStatusIfNeeded(nbt::most::Client& most);
void telAsk(nbt::most::Client& most);
void callSourceIfNeeded(nbt::most::Client& most);
void callIfNeeded();
void onSource(const nbt::most::View& m, void*);
extern uint16_t g_hmiDev, g_hmiSrc;
void onE5Periodic(const nbt::most::View& m, void*);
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
void onTripStatus(const nbt::most::View& m, void*);
void onWheelVolume(const nbt::most::View& m);
namespace kl {
bool callNow();}  // namespace
void onVolKnob(const nbt::most::View& m, void*);
void onVolume(const nbt::most::View& m, void*);
void tripIfNeeded(nbt::most::Client& most);
const char* const kAuxSourceFile = NBT_RAM_AUXSOURCE;
void listenIfNeeded(nbt::most::Client& most);
void sourceBackIfNeeded();
void resumeBackIfNeeded(nbt::most::Client& most);
void favouritesIfNeeded(nbt::most::Client& most);
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
extern unsigned g_backLongMs;
void tuiKeysIfNeeded(nbt::most::Client& most);
void oemIfNeeded(nbt::most::Client& most);
void sendHmiKey(nbt::most::Client& most, uint8_t bit, const char* what);
void onKnob(const nbt::car::CcsEvent& ev, void*);
extern unsigned g_traced;
extern int g_filter[8], g_filter_n;
extern int g_notify[4], g_notify_n;
void notifyAll(nbt::most::Client& most, bool set);
extern unsigned g_mydev;
void onTap(const nbt::most::View& m, nbt::most::MsgClass, void*);
int probe();
namespace kl {
enum Kind { kNone, kRecents, kFavs, kRing, kDial, kCall, kEnded, kMedia, kMenu };
enum { kTimeoutMs = 5000, kMediaMs = 10000, kEndedMs = 3000, kMaxRows = 30, kHmiAfterMs = 40, kAgainMs = 250,
       kLateMs = 3400, kSubscribeMs = 10000 };
extern pthread_mutex_t g_mx;
struct Event { int ev, arg; };
extern uint16_t g_hmiDev;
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
struct Call { int st, dir; std::string number, name; };
void send(nbt::most::Client& most, uint16_t fkt, const std::vector<uint8_t>& d, uint32_t tx);
void show(nbt::most::Client& most, const char* why);
void close(nbt::most::Client& most, const char* why);
kombi::Info phone(kombi::Info i);
bool callNow();
void act(nbt::most::Client& most, const std::string& a);
void step(nbt::most::Client& most);
void finish(nbt::most::Client& most);
}  // namespace

}  // namespace knob
#endif

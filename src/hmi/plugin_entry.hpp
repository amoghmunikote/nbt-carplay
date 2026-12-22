// The CarPlay menu entry's class. Included by plugin.hpp where it belongs in the order of declarations.
#pragma once

namespace plug __attribute__((visibility("hidden"))) {

const char* const kRequest=NBT_RAM_REQUEST;
const char* const kHidden=NBT_RAM_HIDDEN;
const char* const kHmiDown=NBT_RAM_HMI_DOWN;
const char* const kState=NBT_RAM_STATE;
const char* const kLeave=NBT_RAM_LEAVE;
// BACK (seen in the car): iDrive's BACK goes back in iDrive's history, also from the deepest hold level (log: "hold focus
// 0, level 7" -> "page left", never level 6), so it left CarPlay while the phone went back as well. nbt_knob writes
// this flag on the driver's BACK while the picture is on screen; when the page is left within 2 s of it, the Checker
// brings CarPlay back with one hold event (hold(): 1 per s, 10 per minute).
// TerminalUI: the hold state 13 is a <terminalUI> state (iDrive's CTerminalUIState, the stock
// TerminalUIApp's page type). Its property 13 is TERMINALUI_FULLSCREEN (HmiMain3D CTerminalUIState::setProperty,
// 0x896338e in this build: property id - 11 indexes its jump table; 13 with a bool true -> changeToFullscreeenView,
// false -> changeToNormalView). Set on every focus of state 13. Its raAction (726) is what the state sends for the
// controller events it takes (onViewEvent / mapKeyCodeToA4AParam): only counted and logged for now.
const unsigned kTuiFullscreenProperty=13, kTuiAction=726;
// Bringing the page up (action events only, as OrpheeGT does): hold() sends actionEvent 785, which
// performs combinedAction 727 = raAction 728 (logged) + hmiAction 729 to the hold state 13, as if the driver had chosen
// the entry. HmiMain3D's CActionEvent::perform refuses only a plain hmiAction, and has no use counter. Until 2026-12-06
// this was only the first request after an HMI start (car: with the TerminalUI hold state in the app, iDrive
// ignored every focus event of ours until one of our pages had been opened); after that the plugin sent focus events
// from a pool of 500 (200..699), because CFocusEvent::perform refuses each focus event from its 11th use on (car
// 2026-11-18) and iDrive often ignored every second one.
const unsigned kEvOpenApp=785, kOpenAppAction=728;
// In full screen the state also keeps MENU and BACK from iDrive (car: OPTION, COM, MEDIA, NAV, MAP still
// reach it). On MENU and a long BACK (a short one goes to the phone), nbt_knob writes kTuiKey; KeyWatch (every 100 ms
// while the hold state has the focus) then sets the property back to false (changeToNormalView: iDrive gets its keys
// again) and answers with kRekey, on which nbt_knob sends that key to iDrive once more.
const char* const kTuiKey=NBT_RAM_TUIKEY;
const char* const kRekey=NBT_RAM_REKEY;
const unsigned kHoldState=13, kFocus=1, kVisible=11;
// The status line of the hold state 13, model 761 (iDrive covers the start of the line in full
// screen): the status texts with leading spaces, ids kHoldPadFirst.. in the order of kHoldPadOf
// (make_cp_entry_resources.py, HOLD_STATUS). Under it, on two lines, where the settings are: model
// 762 "Press OPTION for" (XML), model 763 "Settings." (XML, text 79); the same leading spaces.
const unsigned kHoldStatusModel=761, kHoldPadFirst=70;
// The session's stage: while native_service's state is a session being set up (connecting, starting,
// running) and /fs/ram3/nbt-cp-step names a stage (not "ready"), label 1084 shows it in place of label 41, on two lines
// (1084, 1085; words wrapped at kStepWidth characters, English only), with the same leading spaces. Otherwise label 41
// shows the status as before and 1085 stays empty. native_service and nbt_carplay write the file
//; "ready" when the first picture arrived. kStepWidth: emulator 2026-12-07, a line of 34
// characters lost its start (iDrive shows the end of a label too long for it), 31 did not; 30 leaves room for wide
// letters.
const unsigned kStatusLabel=41, kStepLabel=1084, kStepModel1=1086, kStepModel2=1087, kStepWidth=30, kHoldPad=30;
const char* const kStepFile=NBT_RAM_STEP;
const unsigned kHoldPadOf[]={2,3,4,5,6,7,8,9,46};
unsigned holdText(unsigned text);
// --- the pages (the menu page 10 of 2026-11-27 and the status page 14 are gone; no menu entry since
//   2026-12-06, applicationType CarSharing, application 16: ConnectedDrive left alone): a long BACK and "Open when connected" open the hold
//   state 13 (above). OPTION there: iDrive's option panel -> Settings, page 40 (the texts are the user's):
//     [x] Connect automatically when a device is plugged in (827 / model 790): no gate-on in the package; unticked = the
//       phone waits until our page is opened (kRequest)
//     [x] Listen to CarPlay (828 / 791, its text by the phone, the only one): ticked while
//       the main source is CarPlay's (nbt_knob's nbt-cp-source vs nbt-cp-auxsource); a click asks
//       nbt_knob (nbt-cp-listen) for that source and play; greyed out without a session
//     [x] Resume playback when coming back (1110 / 1109, no resume-back-off: nbt_knob resumes source &
//       playback when returning to CarPlay if it was playing when we left it),
//     [x] Hold BACK button to open CarPlay (no hold-back-off; also without a session since 2026-12-06),
//     [ ] Display Trip / Vehicle overlay (panel-at-start; also on / off at once),
//     Advanced -> page 42 (the rows that open a page first, then the checkboxes and
//       Reboot last; the
//       pages they open repeat the row's question in grey): a grey note (* = after a reboot, the last entry), then
//       Open when connected: Never / At startup / Always (selection page 46, open-on-connect "never" / "always"; at
//       startup = no file, nbt_knob), [x] Resume playback when connected (no resume-off, nbt_knob: our source and play at
//       each session start), [x] Hold voice button
//       for Siri (no voice-off, nbt_knob), Audio gain: -24 .. +24 dB (a gauge since 2026-12-08,
//       see kGain; audio-gain in dB; 0 = no file; live preview on scroll via changeAction 1111), [x] Show volume changes in CarPlay (no decoder.novolume),
//       Driver side: Automatic / Left / Right (page 48, drive-side "left" / "right", native_service), Color scheme:
//       Automatic / Day / Night (page 49, color-scheme "day" / "night"), Trip / Vehicle overlay position: Right / Left (page 51,
//       decoder.altoverlay "left": nbt_decoder's trip box on that side, clear of the phone's navigation bar; a checkbox
//       until 2026-12-06), Audio source *: F3 (Online Entertainment) / F6 (page 57, audio-source "f6", native_service;
//       2026-12-13, see kAudioSourceChoice), [ ] Always mute audio when announcing navigation (prompts-mute: prompts always go over b8,
//       muting CarPlay music instead of mixing and ducking it), [ ] Use large Trip / Vehicle overlay (decoder.panelsize "full"),
//       [x] Use entire display width * (no split800), [ ] Decode picture from device in software * (decoder.sw),
//       [ ] Limit display rate to 30 FPS * (decoder.30fps: the phone is asked for 30 fps), [ ] Show frame rate overlay
//       (decoder.showfps), [ ] Prefer rounded corners in CarPlay (carplay.rounded, from the next
//       connection; it only changes CarPlay), [ ] Always keep telephone connected via Bluetooth * (maintain-bt-on; unticked by default since
//       2026-12-03, user: the CarPlay-only call mode and no natp shim, from the next boot; boot.sh), 
//       Logging (page 56: see "Logging" below; the last row before the checkboxes),
//       [ ] Steering wheel button shows Favourites first (favourites-first:
//       in the CarPlay-only call mode the PHONE key shows the iPhone's favourites first in the cluster; greyed out while
//       Bluetooth is kept), [ ] BMW app in ... opens button 8 (bmw-to-fav8: the car's
//       icon in CarPlay presses favourite 8 instead of MENU), [x] Restore audio source when disconnected
//       (no restore-source-off), [ ] Hide CarPlay picture (debug) (decoder.debuginteraction:
//       nbt_decoder keeps the picture hidden, so iDrive's behaviour on our pages can be watched),
//       Reset -> page 44: Yes / No (removes every flag and selection file, then both go
//       back to page 42), Reboot (pages 33 / 34)
//     About -> page 52 (shorter 2026-12-07): in grey the name, the copyright, the link and the
//       licence, then each slot's version, the one in use marked (raDataModels, aboutModels), then one button, Reboot
//       and use slot B (A when B is in use; page 53 asks, Yes leads to page 34 as Reboot does; the slot file is written
//       and that slot's mark cleared only when the reboot starts, sysGoFocus). Greyed out while that slot is empty.
// Checkboxes are raActions (PluginApp::addHandler(action, delegate)): the plugin flips the flag file and sets the
// raBoolModel. Flags are read live by their users (native_service before every connection, nbt_knob on every BACK,
// nbt_decoder every second); those marked * (in the text) only apply after a reboot.
const char* const kPkgDir="/var/opt/hmi/data/rw/NbtAppleCarplayRT/";
const char* const kSlotMain="libNbtAppleCarplayMain.so";
const char* const kSlotMark="unproven";
extern char g_slot;
void slotFind();
void slotPath(const char* name,char* out,size_t size);
bool slotHas(char slot,const char* name);
char slotSelected();
void slotChoose(char slot);
void slotVersion(char slot,char* out,size_t size);
const unsigned kSettingsState=40, kAdvancedState=42, kResetState=44;
const unsigned kListenButton=828, kPropEnabled=1, kPropVisible=3;
const unsigned kFavFirstButton=845;   // greyed out while "Always maintain telephone connection over Bluetooth" is ticked
// OPTION in CarPlay: the hold state's optionComponents (XML), iDrive's own option
// panel, titled by model 759, with only Settings (829 -> page 40). Car 2026-11-28: a focus event to page 40 on OPTION
// was ignored, iDrive's OPTION took the focus.
enum Flag { kFlagGate, kFlagSplit, kFlagBackOff, kFlagPanelAuto, kFlagLarge, kFlagSw, kFlag30, kFlagFps, kFlagNoVolume,
            kFlagDebug, kFlagRestoreSource, kFlagAltOverlay, kFlagRounded, kFlagBtOn, kFlagTelCp, kFlagFavFirst,
            kFlagNavPhone, kFlagBmwFav8, kFlagResumeOff, kFlagVoiceOff, kFlagMediaPhone, kFlagSessionLogs,
            kFlagResumeBackOff, kFlagPromptsMute, kFlagCarGps, kFlagHudOff, kFlags };
const char* const kFlagFile[kFlags]={"gate-on","split800","hold-back-off","panel-at-start","decoder.panelsize","decoder.sw",
                                     "decoder.30fps","decoder.showfps","decoder.novolume","decoder.debuginteraction",
                                     "restore-source-off","decoder.altoverlay","carplay.rounded","maintain-bt-on",
                                     "tel-to-carplay","favourites-first","nav-to-phone","bmw-to-fav8","resume-off",
                                     "voice-off","media-to-phone","session-logs","resume-back-off",
                                     "prompts-mute","car-gps-on","hud-off"};
// the files "Reset values" removes besides kFlagFile (older settings; maintain-bt-off: Maintain Bluetooth until
// 2026-12-03, when it was on by default; call-to-carplay: "CALL to CarPlay when BT off" until 2026-12-03;
// decoder.panelpage2: the overlay's "Vehicle" page kept by the cluster's overlay menu, nbt_knob;
// carplay.480: legacy 480p option before in-place hardware decoder reconfiguration made 480p CarPlay the default)
const char* const kOldFlags[]={"anamorph","center800","classic","decoder.hw","start-at-boot.off","nav-off","maintain-bt-off",
                               "call-to-carplay","decoder.panelpage2","carplay.480","audio-resample"};
void pkgPath(const char* name,char* out,size_t size);
bool flagSet(Flag f);
void flagWrite(Flag f,bool on);
// a checkbox: its action, raBoolModel, flag, and whether ticked means the flag is there (else: absent)
struct Box { unsigned action,model; Flag flag; bool tickedWhenSet; };
const Box kBoxes[]={{702,790,kFlagGate,false},{711,792,kFlagSplit,false},{712,793,kFlagBackOff,false},
                    {713,794,kFlagPanelAuto,true},{714,795,kFlagLarge,true},{721,796,kFlagSw,true},
                    {722,797,kFlag30,true},{723,798,kFlagFps,true},{724,799,kFlagNoVolume,false},
                    {725,789,kFlagDebug,true},{733,786,kFlagRestoreSource,false},
                    {736,788,kFlagRounded,true},{737,780,kFlagBtOn,true},
                    {739,782,kFlagFavFirst,true},{741,784,kFlagBmwFav8,true},
                    {903,904,kFlagResumeOff,false},{906,907,kFlagVoiceOff,false},
                    {1092,1093,kFlagSessionLogs,true},{1108,1109,kFlagResumeBackOff,false},
                    {1115,1116,kFlagPromptsMute,true},{1130,1131,kFlagCarGps,true},
                    {1133,1134,kFlagHudOff,true}};
const int kBoxCount=sizeof(kBoxes)/sizeof(kBoxes[0]);
// The selection pages: a row in Advanced, its text by the choice ("Driver side: Automatic"), opens a
// page of radiobuttons (iDrive's one-of-many look: a checkmark, no box; the checkbox class underneath, so the plugin
// keeps exactly one ticked and ticks the chosen one again if a click unticked it). A pick writes the package file (none
// for the default), sets the row's text and goes back to Advanced (BACK, as after Reset). Option i: action
// firstAction+i, its raBoolModel firstModel+i, the row's text firstText+i.
struct Choice { const char* file; const char* name; int n, def; unsigned firstAction, firstModel, rowModel, firstText;
                const char* const* values; };
const char* const kOpenValues[]={"never","startup","always"};                       // nbt_knob (openMode)
const char* const kGainValues[]={"-24","-21","-18","-15","-12","-9","-6","-3","0","3","6","9","12","15","18","21","24"}; // dB
const char* const kSideValues[]={"auto","left","right"};                            // native_service (drive_side)
const char* const kSchemeValues[]={"auto","day","night"};                           // patch 57: night mode
const char* const kOverlayValues[]={"right","left"};                                // nbt_decoder: the trip box
const char* const kAudioSourceValues[]={"f3","f6"};                                 // native_service (audio_source_f6)
const Choice kChoices[]={{"open-on-connect","Open when connected",3,1,917,920,912,81,kOpenValues},
                         {"drive-side","Driver side",3,0,968,971,963,93,kSideValues},
                         {"color-scheme","Color scheme",3,0,981,984,976,96,kSchemeValues},
                         {"decoder.altoverlay","Trip / Vehicle overlay",2,0,1018,1020,1013,140,kOverlayValues},
                         {"audio-source","Audio source",2,0,1126,1128,1120,192,kAudioSourceValues}};
const int kChoiceCount=sizeof(kChoices)/sizeof(kChoices[0]);
const int kChoiceSlots=3+3+3+2+2;
// "Audio source" (Advanced; page 57): F3 (iDrive's Online Entertainment 1, input_multich_0, the default)
// or F6 (input_stereo_1, as until 2026-12-06), so a car without sound on F3 can try F6. native_service reads the
// package file audio-source once at its start (so: * after a reboot). With F6 this plugin leaves Multimedia's Online
// Entertainment row alone (oeDeferredTick): that row's source is F3, which nothing would play.
const int kAudioSourceChoice=4;   // its index in kChoices
// "Audio gain" (Advanced): a gauge (component 930) in place of the row and its selection page 47.
// Its raGaugeModel 933 holds the level in dB (-24 .. +24, increment 3, as the XML says); its changeAction 1111 fires
// on every rotary step so the plugin writes kGainLive in RAM (polled every 50 ms by cp_audio) and
// updates text model 932 ("Audio gain: +3 dB", texts 175 .. 191) in real time; raAction 931 commits audio-gain on
// flash (none for 0 dB) and removes kGainLive. As a Choice for choiceGet / choiceSet, without actions or option models.
const Choice kGain={"audio-gain","Audio gain",17,8,0,0,932,175,kGainValues};
const unsigned kGainAction=931, kGainChangeAction=1111, kGainModel=933;
const int kGainMin=-24, kGainStep=3;
const char* const kGainLive=NBT_RAM_GAIN;
int gaugeStep(int v,int min,int step,int n);
int choiceGet(const Choice& c);
void choiceSet(const Choice& c,int i);
void writeGainLive(int i);
const unsigned kListenAction=703, kListenModel=791, kResetYes=731, kResetNo=732, kRebootNo=734;
// About (Settings > About): its focus, its raDataModels (each slot's version), the button for the
// slot not in use (its text model, greyed out when that slot is empty), page 53's question and its No
const unsigned kAboutState=52, kSlotAskState=53;
const unsigned kAboutSlotModel[2]={1041,1043}, kAboutButton=1044, kAboutButtonModel=1046, kSlotAskModel=1051;
const unsigned kSlotNo=1055;
// --- "Logging" (Advanced, page 56) --------------------------------------------------------------------
// [ ] Enable persistent logging * (session-logs in the package, off by default; boot.sh reads it at the next start of
// the service: the session programs' logs go to the package's logs folder instead of RAM, native_service keeps that
// folder and logs.prev under 20 MB, see installer/payload/slot/boot.sh). Under it, in grey and only while logging is on
// or was on at this start (/fs/ram3/nbt-cp-logging, boot.sh): whether it runs ("since the last start", "starts after a
// reboot", "stops after a reboot"), the sessions logged (CarPlay's session logs in logs and
// logs.prev), the space the two folders take of the 20 MB, and the free and whole size of the storage they are on.
// Free text, English only. Read at each focus of the page and after each tick, nothing in the background.
const unsigned kLogState=56, kLogLine[4]={1094,1095,1096,1097}, kLogModel[4]={1098,1099,1100,1101};
const char* const kLogActive=NBT_RAM_LOGGING;
const long long kLogLimit=20LL*1024*1024;   // native_service's LOG_LIMIT
void logCount(const char* dir,int* sessions,long long* bytes);
enum { kTxtUseSlotA=150, kTxtUseSlotB=151, kTxtAskSlotA=152, kTxtAskSlotB=153 };   // make_cp_entry_resources.py
extern char g_aboutSlot;
extern char g_pendingSlot;
// text ids in NbtAppleCarplay_ALL_Texts.zip (make_cp_entry_resources.py)
enum { kTxtConnectUsb=2, kTxtNoPhone=3, kTxtStarting=4, kTxtRunning=5, kTxtReplug=6, kTxtUnsupported=7,
       kTxtServiceDown=8, kTxtSeveral=9, kTxt169=11, kTxtWide=12, kTxt169On=16, kTxtWideOn=17,
       kTxtReboot=46,
       kTxtTitleAny=1, kTxtTitleCarPlay=57,
       kTxtListenAny=59, kTxtListenCarPlay=60 };
// By the phone that is connected: the page titles (model 759, TargetPoll) and the "Listen to ..."
// checkbox (model 757, showModels). Not the entry button (model 3, stays "CarPlay"): with the entry
// button's model changed at run time, iDrive ignored every focus event of ours after a boot until the app had been
// entered by hand (car: start at boot, long BACK).
const unsigned kTitleModel=759, kListenTextModel=757;
void touch(const char* path);
long mono_s();
void launchService();
void plog(const char* what,int a);
void* autostartThread(void*);
extern volatile sig_atomic_t g_stopping;
long now_s();
long long now_ms();
void plog(const char* what,int a=0);
extern int g_phoneKind;
unsigned readStatus(bool* running);
class Entry;
// --- hold states (car: second design) ---------------------------------------------------------------------
// Problem: every tilt LEFT acted as BACK and every tilt RIGHT opened the split screen; each was undone with a focus event
// (triggerEvent 52). After a few dozen of them the HMI stopped honouring the event (picture gone until a reboot).
// Now: kHoldCount nested inert states (13 .. 13+N-1, each the parent of the next, focus event 52 targets the deepest).
// 2026-11-17: one hold state only. 2026-11-28: a TerminalUI page in full screen keeps the controller and BACK from
// iDrive itself; the re-holds after BACK, tilt left / right and side panels are gone. Hold events now only for show
// requests (a long BACK, start at boot, calls, NAV); since 2026-12-06 actionEvent 785, not focus events.
const unsigned kHoldCount=1;
// Decides, shortly after a hold state lost focus, what happened:
//   another hold state has the focus (BACK climbed a level)         -> nothing
//   a hard key was pressed (flag from nbt_knob)                      -> hide
//   a hold state is still visible (side panel / popup)              -> one re-hold (rate-limited), else wait
//   else (MENU, MEDIA, ... left the page)                           -> hide
class Checker : public bmw::Runnable {
public:
    Entry* e; bool pending;
    Checker():e(0),pending(false) {}
    void run();
};
// Safety net: 2.5 s after a re-hold attempt a hold state must have the focus; otherwise the picture is hidden, so turns
// and presses never drive an invisible iDrive page underneath.
class Verifier : public bmw::Runnable {
public:
    Entry* e; bool pending;
    Verifier():e(0),pending(false) {}
    void run();
};
// 1 s after redirectJump's BACK: our page back, or the action event
class RedirectCheck : public bmw::Runnable {
public:
    Entry* e; bool pending;
    RedirectCheck():e(0),pending(false) {}
    void go(unsigned delay);
    void run();
};
struct HoldSlot { Entry* e; unsigned idx; };
class KeyWatch : public bmw::Runnable {
public:
    Entry* e; bool pending;
    KeyWatch():e(0),pending(false) {}
    void start();
    void run();
};
// Back to the page before after a question page: to 40 after "Reset" (Yes or No), to 42 after "Reboot" (No), to 52
// after "Reboot and use slot A / B" (No). The
// BACK key, as the driver would press it (nbt_knob sends it: /fs/ram3/nbt-cp-hmi-key 02). Focus events to the page
// before were not taken from the question page (car: ten in a row, none took). 1.2 s later it is logged
// whether that page has the focus (menuMask).
class BackTo : public bmw::Runnable {
public:
    bmw::PluginApp* app; Entry* e; unsigned bit; const char* name; bool checking;
    BackTo(unsigned b,const char* n):app(0),e(0),bit(b),name(n),checking(false) {}
    void go(unsigned delay) { if(app){checking=false;app->post(this,delay);} }
    void run();
};
// Show request (to replace favourite 8): a program creates /fs/ram3/nbt-cp-show; the poll below removes it
// and, while CarPlay runs, sends actionEvent 785 (through hold(): rate limit and loop guard apply; focus events
// until 2026-12-06) to bring the picture to the front from wherever iDrive is (car: with a focus event: also
// while another application is in front, at once). The poll starts 5 s after the plugin is
// created (so it also serves "Start at boot", before the page was ever opened) and again from the focus handlers.
// The file may name why: "call" (nbt_carplay's ring), "back" (nbt_knob: a long BACK, "Hold BACK button to open ...",
// user request). "back" opens the page also without a session: it then shows its status (connect a phone); every
// other request (start at boot, calls, NAV, the parking return) is still ignored without a session.
const char* const kShowRequest=NBT_RAM_SHOW;
const char* const kRedirect=NBT_RAM_REDIRECT;   // nbt_knob: a redirected key, "<key> front|hidden" (redirectJump)
void cdsText(const bmw::BasicString<unsigned short>& v,char* out,size_t size);
void cdsLog(const char* name,const char* file,const bmw::BasicString<unsigned short>& v);
extern volatile int g_gear;
bool onGear(void*,const bmw::BasicString<unsigned short>& v);
bool onHeadlights(void*,const bmw::BasicString<unsigned short>& v);
extern bool g_pdcFromCp;
extern volatile bool g_pdcBack;
extern long long g_pdcReturnUntil;
extern bool g_pdcActive;
extern long long g_powerChangeMs, g_lastWantMs, g_powerShowMs;
extern int g_powerShows;
bool onKeyPosition(void*,const bmw::BasicString<unsigned short>& v);
bool onHmiDisplay(void*,const bmw::BasicString<unsigned short>& v);
extern long long g_cpLeftMs;
extern long long g_pdcOnMs;
void pdcOn(const char* why);
void pdcFile(int st);
bool onPdc(void*,const bmw::BasicString<unsigned short>& v);
// iDrive's call screens (during calls iDrive takes the screen from our picture; NAV brought it back).
// A call that starts (connection 090 in the 100E table; nbt_knob: /fs/ram3/nbt-cp-car-call while it is up) with our picture
// on screen, or left less than 3 s before (the call screen can come first), is "over CarPlay" until 6 s after
// it ends. Meanwhile our page losing the focus for 2.5 s without an iDrive key is one of iDrive's call screens (car
// 2026-11-20: one when the call is made, another ~8 s after the other party answered, which the Checker's hold did not
// get back). iDrive ignored our focus events while its call screen was up (whether it takes actionEvent 785 then is
// not known yet), but a hard key gets it off. NAV brought
// iDrive's navigation up first (not wanted), so as after the parking assistant: nbt_knob
// sends MENU (/fs/ram3/nbt-cp-hmi-key 01: iDrive's home screen), the show request follows 900 ms later; at most every
// 3 s. An iDrive key (the driver chose iDrive) ends it until the driver comes back to CarPlay (menu entry,
// long BACK: then it holds again, also for a call that began in iDrive); our own MENU does not count (nbt_knob).
// communication.currentCallInfo (CDS) did not change during a call: only that it changed is logged, never the caller's
// name and number it holds (testers post the plugin log; discussion 60).
const char* const kCall=NBT_RAM_CAR_CALL;
// how long our page must have been off screen before the MENU (car: after 1 s the first MENU came while
// iDrive was still bringing its call screen up, ~0.8 s after the call connection; iDrive put the call screen back over
// its menu and only the retry 3 s later worked; 2.5 s car-tested)
const long long kCallMenuAfterMs=2500;
// The phone button during a call only over CarPlay (nbt_knob: /fs/ram3/nbt-cp-phone-back): iDrive, without a
// phone of its own, opens its Bluetooth connections page. 1.2 s later, if our page has lost the
// focus: MENU, then the show request, as for the call screens.
const char* const kPhoneBack=NBT_RAM_PHONE_BACK;
extern long long g_phoneBackAtMs;
extern long long g_phoneJumpFromMs, g_phoneJumpVerifyAtMs;
extern bool g_phoneJumpDone;
extern long long g_phoneCpPressMs;
struct CallScreen {
    bool on, originCp, driver, cpShown;
    long long startMs, endMs, phoneMs, lostMs, actMs, noCallMs;
    int endStep;
};
extern CallScreen g_cs;
extern long long g_backKeyAtMs, g_ownBackMs;
extern long long g_callStartMs, g_callEndMs, g_callShowMs, g_driverLeftMs, g_callShowAtMs, g_lostSinceMs;
extern bool g_callUp, g_callOverCp;
bool onCallInfo(void*,const bmw::BasicString<unsigned short>&);
// Trip computer box (a box over CarPlay instead of iDrive's split screen; nbt_decoder draws it).
// CDS properties as BMW's apps read them (names from BimmerGestalt's IDriveConnectKit, all in this HmiMain3D's CDS
// table). Car 2026-11-23: driving.averageConsumption {"averageConsumption":{"averageConsumption1":6.7,
// "averageConsumption2":7.4,"unit":1}} (2 = the trip computer's), driving.averageSpeed (the same with averageSpeed1/2),
// sensors.fuel {"fuel":{"range":833,"reserve":0,"tanklevel":52}}, sensors.temperatureExterior {"temperatureExterior":
// 11.5}, engine.temperature {"temperature":{"engine":80,"oil":73}}, engine.consumption {"consumption":0}.
// All latest values go to /fs/ram3/nbt-cp-trip, one line "name json" each, rewritten on every change (RAM); only the
// first value of each property goes to the plugin log. Trip start, duration and distance are not in CDS: nbt_knob
// reads them from the cluster (/fs/ram3/nbt-cp-tripkombi).
// Car 2026-11-23: engine.consumption is a counter (rises at idle, wraps at 65536), not a rate: nbt_decoder turns it
// into L/h, and with driving.speedActual into L/100 km.
const char* const kTripNames[]={"driving.averageConsumption","driving.averageSpeed","sensors.fuel",
    "sensors.temperatureExterior","engine.temperature","engine.consumption","driving.speedActual",
    "sensors.battery"};
const int kTrips=sizeof(kTripNames)/sizeof(kTripNames[0]);
extern bool (*const kTripFns[kTrips])(void*,const bmw::BasicString<unsigned short>&);
// The car's GPS for CarPlay (plugin_car.cpp), only with car-gps-on at the subscription
extern bool g_gpsOn;
extern const char* const kGpsNames[2];
extern bool (*const kGpsFns[2])(void*,const bmw::BasicString<unsigned short>&);
class CdsGpsReport : public bmw::Runnable {
public:
    void run();
};
extern CdsGpsReport g_gpsReport;
class CdsSubscribe : public bmw::Runnable {
public:
    bmw::PluginApp* app;
    bool registered;
    CdsSubscribe():app(0),registered(false) {}
    void run() {
        if(!app||g_stopping)return;
        bmw::BasicString<char> g("driving.gear"),p("sensors.PDCStatus"),d("controls.headlights"),c("communication.currentCallInfo");
        bmw::BasicString<char> kp("driving.keyPosition"),hd("hmi.display");
        bmw::CdsDelegate dg={app,&onGear},dp={app,&onPdc},dd={app,&onHeadlights},dc={app,&onCallInfo};
        bmw::CdsDelegate dk={app,&onKeyPosition},dh={app,&onHmiDisplay};
        app->cdsAddPropertyChangedEventHandler(g,0,dg);
        app->cdsAddPropertyChangedEventHandler(p,0,dp);
        app->cdsAddPropertyChangedEventHandler(d,0,dd);
        app->cdsAddPropertyChangedEventHandler(c,0,dc);
        app->cdsAddPropertyChangedEventHandler(kp,0,dk);
        app->cdsAddPropertyChangedEventHandler(hd,0,dh);
        for(int i=0;i<kTrips;++i){
            bmw::BasicString<char> t(kTripNames[i]);
            bmw::CdsDelegate dt={app,kTripFns[i]};
            app->cdsAddPropertyChangedEventHandler(t,0,dt);
        }
        g_gpsOn=flagSet(kFlagCarGps);   // before the handlers: the first values may come at once
        for(int i=0;g_gpsOn&&i<2;++i){
            bmw::BasicString<char> t(kGpsNames[i]);
            bmw::CdsDelegate dt={app,kGpsFns[i]};
            app->cdsAddPropertyChangedEventHandler(t,0,dt);
        }
        registered=true;
        if(g_gpsOn){app->post(&g_gpsReport,30000);plog("CDS handlers for the car's GPS registered (car-gps-on)",0);}
        plog("CDS handlers for driving.gear, sensors.PDCStatus, controls.headlights, communication.currentCallInfo, driving.keyPosition, hmi.display and the trip computer registered",0);
    }
    void unsubscribe() {
        if(!app||!registered)return;
        registered=false;
        bmw::BasicString<char> g("driving.gear"),p("sensors.PDCStatus"),d("controls.headlights"),c("communication.currentCallInfo");
        bmw::BasicString<char> kp("driving.keyPosition"),hd("hmi.display");
        app->cdsRemovePropertyChangedEventHandler(g);
        app->cdsRemovePropertyChangedEventHandler(p);
        app->cdsRemovePropertyChangedEventHandler(d);
        app->cdsRemovePropertyChangedEventHandler(c);
        app->cdsRemovePropertyChangedEventHandler(kp);
        app->cdsRemovePropertyChangedEventHandler(hd);
        for(int i=0;i<kTrips;++i){
            bmw::BasicString<char> t(kTripNames[i]);
            app->cdsRemovePropertyChangedEventHandler(t);
        }
        for(int i=0;g_gpsOn&&i<2;++i){bmw::BasicString<char> t(kGpsNames[i]);app->cdsRemovePropertyChangedEventHandler(t);}
    }
};
extern CdsSubscribe g_cds;
// HMI thread, every 250 ms once started: titles and texts by the phone, show requests
class TargetPoll : public bmw::Runnable {
public:
    bmw::PluginApp* app; Entry* e; bool active;
    TargetPoll():app(0),e(0),active(false) {}
    void start() { if(!active&&app){active=true;app->post(this,0);} }
    void run();
};
struct BoxSlot { Entry* e; int i; };
struct ChoiceSlot { Entry* e; int c, i; };
class Entry : public bmw::Runnable {
public:
    BoxSlot boxSlots[kBoxCount];
    ChoiceSlot choiceSlots[kChoiceSlots];
    int shownChoice[kChoiceCount];
    int shownGain;   // the Audio gain gauge's step as last set (-1: not yet)
    int shownFavEnabled;
    bmw::PluginApp* app;
    bool stopping, polling, running;
    unsigned focusMask, visibleMask, menuMask;   // menuMask: our menu pages with the focus (1 menu, 2 settings, 4 advanced, 8 reset, 16 about, 64 logging)
    unsigned shownText, shownListenText, shownTitle; int shownBox[kBoxCount], shownListen, shownListenEnabled;
    char shownStep[160]; int shownStepping;   // page 13's session stage (showStep): -1 not shown yet
    long window; unsigned holds; long lastSideHold, lastAutoHold; long long lastSideHoldMs, lastHoldMs, lastFocusMs, lastBoxMs;
    Checker checker;
    Verifier verifier;
    RedirectCheck redirectCheck;
    BackTo backAdvanced, backAbout;   // to page 42 (after Reset / Reboot: No / selection), 52 (after a slot's No)
    TargetPoll target;
    KeyWatch keyWatch;
    HoldSlot slots[kHoldCount];
    Entry():app(0),stopping(false),polling(false),running(false),focusMask(0),visibleMask(0),menuMask(0),
            shownText(0),shownListenText(0),shownTitle(0),shownListen(-1),shownListenEnabled(-1),shownStepping(-1),window(0),holds(0),lastSideHold(0),lastAutoHold(0),lastSideHoldMs(-100000),lastHoldMs(-100000),lastFocusMs(0),lastBoxMs(-100000),
            backAdvanced(4,"back to the advanced page (BACK), there"),backAbout(16,"back to the about page (BACK), there"),showUntilMs(0),showRetryAtMs(0),showAnyway(false) {
        checker.e=this; verifier.e=this; redirectCheck.e=this; target.e=this; keyWatch.e=this; backAdvanced.e=this; backAbout.e=this;
        shownStep[0]=0;
        for(unsigned i=0;i<kHoldCount;++i){slots[i].e=this;slots[i].idx=i;}
        for(int i=0;i<kBoxCount;++i){shownBox[i]=-1;boxSlots[i].e=this;boxSlots[i].i=i;}
        int k=0;
        for(int c=0;c<kChoiceCount;++c){shownChoice[c]=-1;for(int i=0;i<kChoices[c].n;++i,++k){choiceSlots[k].e=this;choiceSlots[k].c=c;choiceSlots[k].i=i;}}
        shownFavEnabled=-1;shownGain=-1;
    }
    bool holdFocused() const { return focusMask!=0; }
    bool holdVisible() const { return visibleMask!=0; }
    void check(unsigned delay) { if(!checker.pending&&!stopping&&app){checker.pending=true;app->post(&checker,delay);} }
    // 5 s (car: with the focus in the split screen iDrive gave it back only after ~4.4 s; 2.5 s hid the picture
    // in between)
    void verify() { if(!verifier.pending&&!stopping&&app){verifier.pending=true;app->post(&verifier,5000);} }
    // counted=false: a show request and its one follow-up (NAV key, parking assistant, AUX): one per driver action, so
    // they do not use up the loop guard (car: a few NAV presses -> "refused by loop guard" for a minute)
    void hold(const char* why,bool counted=true) {
        // review 2026-11-09: on every entry with a session running the checker (+30 ms) and the status poll (+50 ms)
        // each sent the event, 50 ms apart and in the middle of iDrive's page transition; in the log of 2026-11-09 the
        // first ignored event was exactly such a pair. One event per second at most.
        if(g_pdcActive){plog("hold skipped: parking assistant on");touch(kHidden);return;}
        const long long tm=now_ms();
        if(tm-lastHoldMs<1000){plog("hold skipped (one was just sent)");return;}
        lastHoldMs=tm;lastAutoHold=now_s();
        long t=now_s();
        if(t-window>=60){window=t;holds=0;}
        if(counted&&++holds>10){plog("hold refused by loop guard (10/min)");touch(kHidden);return;}
        plog(why,(int)holds);
        plog("  action event",(int)kEvOpenApp);
        plog("  ms since the last focus change",(int)(tm-lastFocusMs>100000?100000:tm-lastFocusMs));
        app->triggerEvent(kEvOpenApp);
        verify();
    }
    // "Listen to audio": the main source is CarPlay's (nbt_knob's files)
    static bool onAaSource() {
        char a[16]={0},b[16]={0};
        int fd=open(NBT_RAM_SOURCE,O_RDONLY);if(fd<0)return false;
        read(fd,a,sizeof(a)-1);close(fd);
        fd=open(NBT_RAM_AUXSOURCE,O_RDONLY);
        if(fd>=0){read(fd,b,sizeof(b)-1);close(fd);}else strcpy(b,"00bb");
        return strtoul(a,0,16)==strtoul(b,0,16)&&strncmp(a,"none",4)!=0;
    }
    // the menu pages' models: each only when it changed
    void showModels(bool force) {
        if(force){
            shownListenText=0;shownListen=shownListenEnabled=shownFavEnabled=-1;
            for(int i=0;i<kBoxCount;++i)shownBox[i]=-1;
            for(int c=0;c<kChoiceCount;++c)shownChoice[c]=-1;
            shownGain=-1;
        }
        const unsigned lt=g_phoneKind?kTxtListenCarPlay:kTxtListenAny;
        if(lt!=shownListenText){bmw::TextID tl(lt);app->updateModel(kListenTextModel,tl);shownListenText=lt;}
        for(int c=0;c<kChoiceCount;++c){
            const Choice& ch=kChoices[c];
            const int v=choiceGet(ch);
            if(v==shownChoice[c])continue;
            for(int i=0;i<ch.n;++i)app->updateModel(ch.firstModel+i,i==v);
            bmw::TextID tr(ch.firstText+v);app->updateModel(ch.rowModel,tr);
            shownChoice[c]=v;
        }
        {   // "Audio gain": the gauge's value in dB and its text
            const int v=choiceGet(kGain);
            if(v!=shownGain){
                app->updateModel(kGainModel,kGainMin+v*kGainStep);
                bmw::TextID tg(kGain.firstText+v);app->updateModel(kGain.rowModel,tg);
                shownGain=v;
            }
        }
        const int favEn=flagSet(kFlagBtOn)?0:1;   // "Show Favourites before Recents": the CarPlay-only call mode only
        if(favEn!=shownFavEnabled){
            static bmw::Parcel* yes=new bmw::Parcel(true);
            static bmw::Parcel* no=new bmw::Parcel(false);
            app->setProperty(kFavFirstButton,kPropEnabled,favEn?*yes:*no);
            shownFavEnabled=favEn;
        }
        for(int i=0;i<kBoxCount;++i){
            const int v=flagSet(kBoxes[i].flag)==kBoxes[i].tickedWhenSet?1:0;
            if(v!=shownBox[i]){app->updateModel(kBoxes[i].model,v!=0);shownBox[i]=v;}
        }
        const int listen=running&&onAaSource()?1:0;
        if(listen!=shownListen){app->updateModel(kListenModel,listen!=0);shownListen=listen;}
        const int en=running?1:0;
        if(en!=shownListenEnabled){
            static bmw::Parcel* yes=new bmw::Parcel(true);
            static bmw::Parcel* no=new bmw::Parcel(false);
            app->setProperty(kListenButton,kPropEnabled,en?*yes:*no);
            shownListenEnabled=en;
        }
    }
    // the hold state's view at its focus: full screen, with or without a session (the page without a
    // session looked different in normal view; one look for every status). The hidden flag cleared either way, so
    // nbt_knob handles MENU / BACK as on the picture (full screen keeps them from iDrive: KeyWatch's normal view and the
    // key sent again; a short BACK without a session goes to iDrive that way too, nbt_knob).
    void holdView(const char* why) {
        static bmw::Parcel* on=new bmw::Parcel(true);
        app->setProperty(kHoldState,kTuiFullscreenProperty,*on);
        if(!g_pdcActive)unlink(kHidden);
        plog(why,running?1:0);
    }
    // HMI thread, every 500 ms while one of our pages has the focus: status text, the settings' models. Those only while
    // a menu page has the focus (its focus refreshes them all, menuFocusBit): none is on the hold state, and with the
    // picture on screen they cost about 30 file look-ups every 500 ms on this thread
    void run() {
        if(stopping||!app){polling=false;return;}
        if(!holdFocused()&&!menuMask){polling=false;return;}
        unsigned text=readStatus(&running);
        if(text!=shownText){
            bmw::TextID th(holdText(text));app->updateModel(kHoldStatusModel,th);
            shownText=text;
        }
        showStep(text);
        if(menuMask)showModels(false);
        app->post(this,500);
    }
    void startPolling(unsigned delay) { if(!polling&&!stopping){polling=true;app->post(this,delay);} }
    // page 13's session stage (kStepFile) on two lines in place of the status line, or the status line and an empty one
    void showStep(unsigned text) {
        char step[160],line1[96],line2[96];
        step[0]=0;
        if(text==kTxtRunning||text==kTxtStarting){
            int fd=open(kStepFile,O_RDONLY);
            if(fd>=0){
                ssize_t n=read(fd,step,sizeof(step)-1);close(fd);
                step[n>0?n:0]=0;
                for(char* c=step;*c;++c)if(*c=='\n'||*c=='\r'){*c=0;break;}
                if(!strcmp(step,"ready"))step[0]=0;
            }
        }
        if(!strcmp(step,shownStep)&&shownStepping==(step[0]!=0))return;
        snprintf(shownStep,sizeof(shownStep),"%s",step);
        static bmw::Parcel* yes=new bmw::Parcel(true);
        static bmw::Parcel* no=new bmw::Parcel(false);
        if(!step[0]){
            if(shownStepping!=0){app->setProperty(kStepLabel,kPropVisible,*no);app->setProperty(kStatusLabel,kPropVisible,*yes);}
            app->updateModel(kStepModel2,"");
            shownStepping=0;
            return;
        }
        // the words up to kStepWidth characters on the first line, the rest (cut at kStepWidth) on the second
        size_t len=strlen(step),cut=len;
        if(len>kStepWidth){
            cut=kStepWidth;
            while(cut>0&&step[cut]!=' ')--cut;
            if(cut==0)cut=kStepWidth;
        }
        snprintf(line1,sizeof(line1),"%*s%.*s",(int)kHoldPad,"",(int)cut,step);
        const char* rest=step+cut;
        while(*rest==' ')++rest;
        snprintf(line2,sizeof(line2),"%*s%.*s",*rest?(int)kHoldPad:0,"",(int)kStepWidth,rest);
        app->updateModel(kStepModel1,line1);
        app->updateModel(kStepModel2,line2);
        if(shownStepping!=1){app->setProperty(kStatusLabel,kPropVisible,*no);app->setProperty(kStepLabel,kPropVisible,*yes);}
        shownStepping=1;
        plog(step,0);
    }
    // pages 40 (settings), 42 (advanced), 44 (reset): models up to date while one is on screen
    static bool menuFocusBit(Entry* e,const bmw::Parcel& p,unsigned bit,const char* what) {
        bool focused=false;p.readBool(focused);
        if(focused)e->menuMask|=bit; else e->menuMask&=~bit;
        e->lastFocusMs=now_ms();
        e->target.start();
        plog(what,focused);
        if(focused&&!e->stopping){
            e->showModels(true);
            e->startPolling(50);
        }
        return true;
    }
    static bool settingsFocus(void* self,const bmw::Parcel& p) { return menuFocusBit(static_cast<Entry*>(self),p,2,"settings focus"); }
    static bool advancedFocus(void* self,const bmw::Parcel& p) { return menuFocusBit(static_cast<Entry*>(self),p,4,"advanced focus"); }
    static bool resetFocus(void* self,const bmw::Parcel& p) { return menuFocusBit(static_cast<Entry*>(self),p,8,"reset page focus"); }
    // About: its texts at each focus (the slots only change with an install or a reboot)
    static bool aboutFocus(void* self,const bmw::Parcel& p) {
        Entry* e=static_cast<Entry*>(self);
        menuFocusBit(e,p,16,"about focus");
        if((e->menuMask&16)&&!e->stopping&&e->app)e->aboutModels();
        return true;
    }
    // "Slot A: <version> (in use)", "Slot B: <version>" / "Slot B: empty" / "Slot B: <version> (broken)" (a mark on the
    // slot not in use: its last start did not run 2 minutes: the version first, the state at the
    // end); English only (free text, not from the text database).
    // The button and page 53's question for the slot not in use (the selected one when not loaded from a slot).
    void aboutModels() {
        char line[96];
        for(int i=0;i<2;++i){
            const char s=(char)('a'+i);
            char v[64];slotVersion(s,v,sizeof(v));
            if(!slotHas(s,kSlotMain))snprintf(line,sizeof(line),"Slot %c: empty",'A'+i);
            else snprintf(line,sizeof(line),"Slot %c: %s%s",'A'+i,v[0]?v:"no version file",
                          s==g_slot?" (in use)":slotHas(s,kSlotMark)?" (broken)":"");
            app->updateModel(kAboutSlotModel[i],line);
        }
        g_aboutSlot=g_slot=='a'?'b':g_slot=='b'?'a':slotSelected();
        bmw::TextID tb(g_aboutSlot=='a'?kTxtUseSlotA:kTxtUseSlotB);app->updateModel(kAboutButtonModel,tb);
        bmw::TextID tq(g_aboutSlot=='a'?kTxtAskSlotA:kTxtAskSlotB);app->updateModel(kSlotAskModel,tq);
        static bmw::Parcel* yes=new bmw::Parcel(true);
        static bmw::Parcel* no=new bmw::Parcel(false);
        app->setProperty(kAboutButton,kPropEnabled,slotHas(g_aboutSlot,kSlotMain)?*yes:*no);
        plog("about: shown, the button offers slot",g_aboutSlot);
    }
    // Logging: its grey lines at each focus (see kLogState)
    static bool loggingFocus(void* self,const bmw::Parcel& p) {
        Entry* e=static_cast<Entry*>(self);
        menuFocusBit(e,p,64,"logging focus");
        if((e->menuMask&64)&&!e->stopping&&e->app)e->loggingModels();
        return true;
    }
    void loggingModels() {
        const bool on=flagSet(kFlagSessionLogs), active=access(kLogActive,F_OK)==0;
        char line[4][96];
        int sessions=0; long long bytes=0;
        char dir[128];pkgPath("logs",dir,sizeof(dir));
        logCount(dir,&sessions,&bytes);
        pkgPath("logs.prev",dir,sizeof(dir));
        logCount(dir,&sessions,&bytes);
        snprintf(line[0],sizeof(line[0]),"%s",on&&active?"Logging since the last start":on?"Logging starts after a reboot"
                                                 :"Logging stops after a reboot");
        snprintf(line[1],sizeof(line[1]),"Sessions logged: %d",sessions);
        snprintf(line[2],sizeof(line[2]),"Space used: %.1f MB of %lld MB",bytes/1048576.0,kLogLimit/1048576);
        struct statvfs fs;
        if(statvfs(kPkgDir,&fs)==0){
            const double unit=fs.f_frsize?(double)fs.f_frsize:(double)fs.f_bsize;
            snprintf(line[3],sizeof(line[3]),"Storage: %.0f MB free of %.0f MB",fs.f_bavail*unit/1048576.0,
                     fs.f_blocks*unit/1048576.0);
        } else snprintf(line[3],sizeof(line[3]),"Storage: size not known");
        const bool shown=on||active;
        static bmw::Parcel* yes=new bmw::Parcel(true);
        static bmw::Parcel* no=new bmw::Parcel(false);
        for(int i=0;i<4;++i){
            app->updateModel(kLogModel[i],line[i]);
            app->setProperty(kLogLine[i],kPropVisible,shown?*yes:*no);
        }
        plog(line[0],shown?1:0);
        plog(line[1],0);
        plog(line[2],0);
        plog(line[3],0);
    }
    // a checkbox (raAction): flip its flag, tick it as the flag now says (one press per 300 ms)
    static bool boxAction(void* self,const bmw::Parcel&) {
        BoxSlot* slot=static_cast<BoxSlot*>(self);
        Entry* e=slot->e;
        const Box& b=kBoxes[slot->i];
        const long long tm=now_ms();
        if(tm-e->lastBoxMs<300){plog("checkbox ignored: pressed just before",(int)b.action);return true;}
        e->lastBoxMs=tm;
        flagWrite(b.flag,!flagSet(b.flag));
        if(b.flag==kFlagPanelAuto){   // "Show info overlay": the start of every session and the one running now
            if(flagSet(b.flag)){unlink(NBT_RAM_PANEL_PAGE2);unlink(NBT_RAM_PANEL_OFF);}
            else touch(NBT_RAM_PANEL_OFF);
        }
        plog("checkbox, action",(int)b.action);
        plog("  ticked now",flagSet(b.flag)==b.tickedWhenSet?1:0);
        e->showModels(false);
        if(b.flag==kFlagSessionLogs&&e->app)e->loggingModels();   // the Logging page's grey lines follow the tick
        return true;
    }
    // a radiobutton of a selection page: that option (see kChoices), then back to Advanced
    static bool choiceAction(void* self,const bmw::Parcel&) {
        ChoiceSlot* slot=static_cast<ChoiceSlot*>(self);
        Entry* e=slot->e;
        const Choice& ch=kChoices[slot->c];
        const long long tm=now_ms();
        if(tm-e->lastBoxMs<300){plog("selection ignored: pressed just before",(int)(ch.firstAction+slot->i));return true;}
        e->lastBoxMs=tm;
        choiceSet(ch,slot->i);
        plog(ch.name,slot->i);
        e->shownChoice[slot->c]=-1;   // every option's model again: a click on the ticked one may have unticked it
        e->showModels(false);
        e->backAdvanced.go(300);
        return true;
    }
    // The gauge (Audio gain, kGain). iDrive's gauge: a press starts the
    // change (its bar turns into steps), the controller moves the value, a second press ends it and only then sends the
    // raAction (BACK ends it too: the action with the value, then the page goes back). The action's parcel: the action's
    // id (uint16) and the gauge's value (int32, in the gauge's unit), big-endian as bmw::Parcel writes them, e.g.
    // "03 a3 00 00 00 09" (action 931, +9 dB): the value is its last 4 bytes.
    static bool gaugeValue(const bmw::Parcel& p,const char* what,int* value) {
        const unsigned n=p.size();
        const unsigned char* d=p.getRawData();
        if(!d||n<4){plog("gauge without a value, parcel bytes",(int)n);return false;}
        const unsigned char* v=d+n-4;
        *value=(int)((unsigned)v[0]<<24|(unsigned)v[1]<<16|(unsigned)v[2]<<8|(unsigned)v[3]);
        plog(what,*value);
        return true;
    }
    static bool gainChangeAction(void* self,const bmw::Parcel& p) {
        Entry* e=static_cast<Entry*>(self);
        int db;
        if(!gaugeValue(p,"audio gain change, dB",&db))return true;
        const int i=gaugeStep(db,kGainMin,kGainStep,kGain.n);
        writeGainLive(i);
        // CAbstractGauge::onModelChanged refreshes both the gauge bar (raGaugeModel) and label (textModel) whenever
        // either model changes; update raGaugeModel first so updating textModel does not snap the bar back to 0.
        e->app->updateModel(kGainModel,kGainMin+i*kGainStep);
        bmw::TextID tg(kGain.firstText+i);e->app->updateModel(kGain.rowModel,tg);
        return true;
    }
    static bool gainAction(void* self,const bmw::Parcel& p) {
        Entry* e=static_cast<Entry*>(self);
        int db;
        if(!gaugeValue(p,"audio gain gauge, dB",&db))return true;
        choiceSet(kGain,gaugeStep(db,kGainMin,kGainStep,kGain.n));
        unlink(kGainLive);
        e->shownGain=-1;   // the gauge's value and text again: the snapped step
        e->showModels(false);
        return true;
    }
    // "Listen to audio": nbt_knob switches the source and starts the music
    static bool listenAction(void* self,const bmw::Parcel&) {
        Entry* e=static_cast<Entry*>(self);
        readStatus(&e->running);
        plog("listen to audio, session running",e->running?1:0);
        if(e->running)touch(NBT_RAM_LISTEN);
        e->showModels(true);
        if(e->running&&!e->shownListen)e->app->updateModel(kListenModel,true);   // ticked at once, nbt_knob follows
        return true;
    }
    // the TerminalUI hold state's action: the controller events iDrive gives the state (see kTuiAction)
    static bool openAppAction(void* self,const bmw::Parcel&) {   // combinedAction 727 ran (kEvOpenApp)
        (void)self;
        plog("app opened by the action event (combined action ran)",0);
        return true;
    }
    static bool tuiAction(void* self,const bmw::Parcel&) {
        static int count=0;
        (void)self;
        if(++count<=50||count%100==0)plog("TerminalUI action, count",count);
        return true;
    }
    // "Reset values": Yes = every setting to its default; both back to page 42 (Advanced)
    static bool resetYes(void* self,const bmw::Parcel&) {
        Entry* e=static_cast<Entry*>(self);
        char path[128];
        for(int i=0;i<kFlags;++i){pkgPath(kFlagFile[i],path,sizeof(path));unlink(path);}
        for(size_t i=0;i<sizeof(kOldFlags)/sizeof(kOldFlags[0]);++i){pkgPath(kOldFlags[i],path,sizeof(path));unlink(path);}
        for(int c=0;c<kChoiceCount;++c){pkgPath(kChoices[c].file,path,sizeof(path));unlink(path);}
        pkgPath(kGain.file,path,sizeof(path));unlink(path);
        unlink(kGainLive);
        plog("settings reset to their defaults",0);
        e->showModels(true);
        e->backAdvanced.go(300);
        return true;
    }
    static bool resetNo(void* self,const bmw::Parcel&) {
        Entry* e=static_cast<Entry*>(self);
        plog("settings reset: no",0);
        e->backAdvanced.go(300);
        return true;
    }
    // "Reboot": No = back to page 42 (Yes is the XML's hmiAction to page 34)
    static bool rebootNo(void* self,const bmw::Parcel&) {
        Entry* e=static_cast<Entry*>(self);
        plog("reboot: no",0);
        e->backAdvanced.go(300);
        return true;
    }
    // "Reboot and use slot B / A" (page 53): No = back to About
    static bool slotNo(void* self,const bmw::Parcel&) {
        Entry* e=static_cast<Entry*>(self);
        plog("reboot and use a slot: no",g_pendingSlot);
        g_pendingSlot=0;
        e->backAbout.go(300);
        return true;
    }
    long long showUntilMs;   // a show request was handled: until then, a lost focus is taken back once (Checker)
    // A show request's event is checked ~1.1 s later (TargetPoll) and, not taken, sent once more instead of hiding after
    // the Verifier's 5 s; the retry itself gets no retry (car: retrying the retry sent an event every 1.26 s).
    // Made for the focus events, of which iDrive ignored every second one (seen in the car); kept with the action event
    // as insurance: the log shows whether it is ever needed.
    long long showRetryAtMs;
    bool showAnyway;                       // that request was a long BACK without a session (its retry too)
    void showHold(const char* why,bool retry=true) {
        const long long before=lastHoldMs;
        hold(why,false);
        if(retry&&lastHoldMs!=before)showRetryAtMs=lastHoldMs+1100;   // only when an event actually went out
    }
    static bool holdFocus(void* self,const bmw::Parcel& p) {
        HoldSlot* s=static_cast<HoldSlot*>(self); Entry* e=s->e;
        bool focused=false;p.readBool(focused);
        if(focused)e->focusMask|=1u<<s->idx; else e->focusMask&=~(1u<<s->idx);
        e->lastFocusMs=now_ms();
        plog(focused?"hold focus 1, level":"hold focus 0, level",(int)s->idx);
        e->target.start();
        if(focused){
            // back on CarPlay during a call (the driver's own way back, the menu entry or a
            // long BACK, after an iDrive key had ended it for this call, or a call that began in iDrive): iDrive's call
            // screens are sent back again from now on, as for a call that began over CarPlay
            if(g_callUp&&!g_callOverCp){
                g_callStartMs=now_ms();g_callOverCp=true;
                plog("call: CarPlay on screen again: iDrive's call screens are sent back again",0);
            }
            // the parking assistant still "on" although iDrive shows our page and the gear is not R (car: 
            // R, N, P and no off came; the picture and the keys stayed blocked until the engine went off): over
            if(pdcOverOnOurFocus(g_pdcActive,g_gear,now_ms()-g_pdcOnMs)){
                g_pdcActive=false;g_pdcFromCp=false;g_pdcBack=false;g_pdcReturnUntil=0;
                pdcFile(2);
                plog("parking assistant: our page has the focus and the gear is not R, taken as off (the car sent no off), gear",g_gear);
            }
            unlink(kLeave);touch(kRequest);   // the phone for us now (gate-on: it waits for this)
            if(readStatus(&e->running)==kTxtServiceDown)launchService();   // service not running: start it now
            e->holdView(e->running?"hold state: focus, full screen, picture shown":"hold state: focus, full screen, no session (status)");
            e->startPolling(50);
            unlink(kTuiKey);   // a key from before this focus does not count
            e->keyWatch.start();
        }
        else {
            if(access(kHidden,F_OK)!=0)g_cpLeftMs=now_ms();   // lost the focus with the picture on screen
            if(redirectJump(e))return true;   // iDrive's jump after a redirected key: BACK at once (see kRedirect)
            e->check(150);             // decide after the HMI has finished its transition (see Checker)
        }
        return true;
    }
    // "Redirect these buttons to CarPlay" (nbt_knob): a redirected MEDIA / TEL / NAV made
    // iDrive jump to its own screen. Our page losing the focus within 3 s of the key (kRedirect's age) is that jump:
    // BACK at once (nbt_knob sends it within 20 ms; iDrive's history goes straight back to our page and keeps no trace of
    // its own screen), checked 1 s later (RedirectCheck: the action event if our page is still not back).
    static bool redirectJump(Entry* e) {
        struct stat st;
        if(g_pdcActive||stat(kRedirect,&st)!=0)return false;
        const long age=(long)time(0)-(long)st.st_mtime;
        if(age<0||age>3){unlink(kRedirect);return false;}
        unlink(kRedirect);
        const int fd=open(NBT_RAM_HMI_KEY,O_WRONLY|O_CREAT|O_TRUNC,0644);
        if(fd>=0){if(write(fd,"02\n",3)!=3){}close(fd);}
        g_ownBackMs=now_ms();
        e->showUntilMs=0;
        e->redirectCheck.go(1000);
        plog("redirect: iDrive jumped to its own screen -> BACK at once",0);
        return true;
    }
    static bool holdVisibility(void* self,const bmw::Parcel& p) {
        HoldSlot* s=static_cast<HoldSlot*>(self); Entry* e=s->e;
        bool visible=false;p.readBool(visible);
        if(visible)e->visibleMask|=1u<<s->idx; else e->visibleMask&=~(1u<<s->idx);
        return true;
    }
};

}  // namespace plug

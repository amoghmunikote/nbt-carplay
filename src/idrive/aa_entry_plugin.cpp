// libNbtAndroidAutoMain.so - the "CarPlay" app (HMI plugin; its place in iDrive: the XML's
// applicationType). Since 2026-12-06 (user) it is in a slot, NbtAndroidAutoRT/slot-a or slot-b, and loaded by the
// loader libNbtAndroidAuto.so that iDrive loads (aa_loader.c: which slot, the "unproven" mark, the stick).
//
// The picture is not drawn by this page: nbt_decoder shows the car's video window in front of the HMI. This plugin
//   - the main page is the hold state 13 (user 2026-12-04: the entry and start at boot open it directly; the menu page
//     10 and the status page 14 are gone, see "the pages" below), iDrive's TerminalUI page type, always in full screen
//     (user 2026-12-04: one look for every status), the picture flag cleared (/fs/ram3/nbt-aa-hidden removed): the
//     picture while a session runs, else the connection status (from /fs/ram3/nbt-aa-state, written by native_service
//     at least every 2 s) and "Press OPTION for ... Settings" under it. Its focus creates /fs/ram3/nbt-aa-request
//     (native_service waits for it while "Connect automatically" is off: gate-on in the package).
//   - OPTION there: iDrive's option panel with Settings (40), Advanced (42) and "Reset values" (44) behind it
//   - brings CarPlay to the front: iDrive is moved to the inert hold state 13, where controller turns /
//     pushes / tilts do nothing in iDrive (nbt_knob forwards them to the phone). Same idea as the NBT-AAD reference
//     rhmiapp state 13 and iDrive's own ST_CarPlay state.
//   - 13 in full screen (2026-11-28): iDrive gives it the controller, so tilts and BACK stay on it (no more re-holds
//     after BACK / tilts, no more nbt_knob guards)
//   - MENU / MEDIA / NAV / COM / MAP / OPTION leave the page the iDrive way: the picture hides, the session keeps running
//     in the background; the entry brings it back at once.
//   - "Reboot" (Advanced; page 33 asks, Yes leads to the inert page 34, No back to 42): reboots the head unit with nbt_reset
//     (UDS 11 01 to the head unit's own diagnostic server).
//   - "Logging" (Advanced, page 56, user 2026-12-07): persistent logging on / off and, in grey, what it has kept (below).
// Hold states 13..20 are nested (see "hold states" below). Loop guard: at most 10 hold events per minute.
// ABI as in experiments/png-pipeline/dynamic_image_plugin.cpp (vehicle-tested PluginApp ctor, addHandler(state,1,...) focus events, post()).
// Checked in this car's libraries: PluginApp::triggerEvent(unsigned), updateModel(unsigned, TextID const&),
// TextID(unsigned) = ID(id, 0x28) (libCoreFramework.A.so); focusEvent/parentId are known to this HmiMain3D.
#include "nbt_image_abi.hpp"
#include "pdc_state.hpp"
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/mman.h>
#include <sys/procfs.h>
#include <dirent.h>
#include <spawn.h>
#include <signal.h>
#include <setjmp.h>
#include <pthread.h>
#include <new>
extern char** environ;
namespace bmw {
class IDispatcher; class Bundle; class IPluginApp;
// Parcel (libCoreFramework): 0x14 bytes {data, size, capacity, allocator, position} (Parcel() @0xbd46). Parcel(bool)
// is only used for setProperty below; those parcels are created once and kept (no exported destructor).
class Parcel { public: Parcel(bool); bool readBool(bool&) const;
               // a gauge's action ("Audio gain"): its bytes (_ZNK3bmw6Parcel4sizeEv, _ZNK3bmw6Parcel10getRawDataEv;
               // a Parcel holds its values big-endian, without tags: readInt32 @0xc02e)
               unsigned size() const; const unsigned char* getRawData() const;
               private: uint32_t storage_[5]; };
template<class R,class A1,class A2,class A3,class A4> struct Delegate {
    void* object;
    R (*stub)(void*,A1);
};
typedef Delegate<bool,const Parcel&,void,void,void> ActionDelegate;
typedef Delegate<bool,const BasicString<unsigned short>&,void,void,void> CdsDelegate;
class TextID {
public:
    explicit TextID(unsigned id);   // _ZN3bmw6TextIDC1Ej -> ID(id, 0x28): {u32 id, u32 type}, trivially destructible
private:
    uint32_t storage_[4];           // 8 bytes used, extra room is harmless
};
class PluginApp {
public:
    PluginApp(IDispatcher&,BasicString<char>,const Bundle&,const Bundle&);
    ~PluginApp();
    void post(Runnable*,unsigned);
    void triggerEvent(unsigned);
    void updateModel(unsigned,const TextID&);
    void updateModel(unsigned,int);   // _ZN3bmw9PluginApp11updateModelEji (in this car's libAppFramework.A.so)
    void addHandler(unsigned,unsigned,const ActionDelegate&);
    // _ZN3bmw9PluginApp10addHandlerEjRKNS_8DelegateIbRKNS_6ParcelEvvvEE: an raAction's handler (the command map that
    // PluginApp::invokeCommand(action id, parcel) calls, libAppFramework.A.so 2026-11-27)
    void addHandler(unsigned,const ActionDelegate&);
    void updateModel(unsigned,bool);  // raBoolModel (checkbox)
    // _ZN3bmw9PluginApp11updateModelEjPKc (this car's libAppFramework.A.so): an raDataModel's text, as BMW's own pages
    // fill labels such as "BT Name:" (About, 2026-12-06)
    void updateModel(unsigned,const char*);
    // this car's libAppFramework.A.so (2026-11-17): start() = state 0/4 -> 1 + PluginAppHandler::start() (the queue of
    // post()ed runnables is served from then on); the HMI calls it only when the page is first opened.
    bool start();
    // _ZN3bmw9PluginApp4stopEv: deactivates if active, finalizes, stops PluginAppHandler, waits for its semaphore, and
    // unregisters from the dispatcher (~PluginApp only calls deactivate() in state 2 and skips stop()).
    void stop();
    void cdsAddPropertyChangedEventHandler(BasicString<char>&,unsigned,const CdsDelegate&);
    void cdsRemovePropertyChangedEventHandler(BasicString<char>&);
    // _ZN3bmw9PluginApp11setPropertyEjjRKNS_6ParcelE: component, RHMI property id (1 enabled, 2 selectable, 3 visible,
    // as in BimmerGestalt's RHMIProperty), value
    void setProperty(unsigned,unsigned,const Parcel&);
private:
    uint32_t opaque_[1024];
};
}
namespace {
const char* const kRequest="/fs/ram3/nbt-aa-request";
const char* const kHidden="/fs/ram3/nbt-aa-hidden";
const char* const kHmiDown="/fs/ram3/nbt-aa-hmi-down";
const char* const kState="/fs/ram3/nbt-aa-state";
const char* const kLeave="/fs/ram3/nbt-aa-leave";
// BACK (car 2026-11-17): iDrive's BACK goes back in iDrive's history, also from the deepest hold level (log: "hold focus
// 0, level 7" -> "page left", never level 6), so it left CarPlay while the phone went back as well. nbt_knob writes
// this flag on the driver's BACK while the picture is on screen; when the page is left within 2 s of it, the Checker
// brings CarPlay back with one hold event (hold(): 1 per s, 10 per minute).
// TerminalUI (2026-11-28): the hold state 13 is a <terminalUI> state (iDrive's CTerminalUIState, the stock
// TerminalUIApp's page type). Its property 13 is TERMINALUI_FULLSCREEN (HmiMain3D CTerminalUIState::setProperty,
// 0x896338e in this build: property id - 11 indexes its jump table; 13 with a bool true -> changeToFullscreeenView,
// false -> changeToNormalView). Set on every focus of state 13. Its raAction (726) is what the state sends for the
// controller events it takes (onViewEvent / mapKeyCodeToA4AParam): only counted and logged for now.
const unsigned kTuiFullscreenProperty=13, kTuiAction=726;
// Bringing the page up (user 2026-12-06: action events only, as OrpheeGT does): hold() sends actionEvent 785, which
// performs combinedAction 727 = raAction 728 (logged) + hmiAction 729 to the hold state 13, as if the driver had chosen
// the entry. HmiMain3D's CActionEvent::perform refuses only a plain hmiAction, and has no use counter. Until 2026-12-06
// this was only the first request after an HMI start (car 2026-11-28: with the TerminalUI hold state in the app, iDrive
// ignored every focus event of ours until one of our pages had been opened); after that the plugin sent focus events
// from a pool of 500 (200..699), because CFocusEvent::perform refuses each focus event from its 11th use on (car
// 2026-11-18) and iDrive often ignored every second one.
const unsigned kEvOpenApp=785, kOpenAppAction=728;
// In full screen the state also keeps MENU and BACK from iDrive (car 2026-11-28; OPTION, COM, MEDIA, NAV, MAP still
// reach it). On MENU and a long BACK (a short one goes to the phone), nbt_knob writes kTuiKey; KeyWatch (every 100 ms
// while the hold state has the focus) then sets the property back to false (changeToNormalView: iDrive gets its keys
// again) and answers with kRekey, on which nbt_knob sends that key to iDrive once more.
const char* const kTuiKey="/fs/ram3/nbt-aa-tuikey";
const char* const kRekey="/fs/ram3/nbt-aa-rekey";
const unsigned kHoldState=13, kFocus=1, kVisible=11;
// The status line of the hold state 13, model 761 (user 2026-12-04: iDrive covers the start of the line in full
// screen): the status texts with leading spaces, ids kHoldPadFirst.. in the order of kHoldPadOf
// (make_aa_entry_resources.py, HOLD_STATUS). Under it, on two lines, where the settings are (user 2026-12-04): model
// 762 "Press OPTION for" (XML), model 763 "Settings." (XML, text 79); the same leading spaces.
const unsigned kHoldStatusModel=761, kHoldPadFirst=70;
// The session's stage (user 2026-12-07): while native_service's state is a session being set up (connecting, starting,
// running) and /fs/ram3/nbt-aa-step names a stage (not "ready"), label 1084 shows it in place of label 41, on two lines
// (1084, 1085; words wrapped at kStepWidth characters, English only), with the same leading spaces. Otherwise label 41
// shows the status as before and 1085 stays empty. native_service and nbt_carplay write the file
// (docs/FORK-CHANGES.md); "ready" when the first picture arrived. kStepWidth: emulator 2026-12-07, a line of 34
// characters lost its start (iDrive shows the end of a label too long for it), 31 did not; 30 leaves room for wide
// letters.
const unsigned kStatusLabel=41, kStepLabel=1084, kStepModel1=1086, kStepModel2=1087, kStepWidth=30, kHoldPad=30;
const char* const kStepFile="/fs/ram3/nbt-aa-step";
const unsigned kHoldPadOf[]={2,3,4,5,6,7,8,9,46};
unsigned holdText(unsigned text) {
    for(unsigned i=0;i<sizeof(kHoldPadOf)/sizeof(kHoldPadOf[0]);++i)if(kHoldPadOf[i]==text)return kHoldPadFirst+i;
    return text;
}
// --- the pages (user 2026-12-04; the menu page 10 of 2026-11-27 and the status page 14 are gone; no menu entry since
//   2026-12-06, applicationType CarSharing, application 16: ConnectedDrive left alone): a long BACK and "Open when connected" open the hold
//   state 13 (above). OPTION there: iDrive's option panel -> Settings, page 40 (the texts are the user's, 2026-12-06):
//     [x] Connect automatically when a device is plugged in (827 / model 790): no gate-on in the package; unticked = the
//       phone waits until our page is opened (kRequest)
//     [x] Listen to CarPlay (828 / 791, its text by the phone, the only one; user 2026-12-06): ticked while
//       the main source is CarPlay's (nbt_knob's nbt-aa-source vs nbt-aa-auxsource); a click asks
//       nbt_knob (nbt-aa-listen) for that source and play; greyed out without a session
//     [x] Resume playback when coming back (1110 / 1109, no resume-back-off, user 2026-12-08: nbt_knob resumes source &
//       playback when returning to CarPlay if it was playing when we left it),
//     [x] Hold BACK button to open CarPlay (no hold-back-off; also without a session since 2026-12-06),
//     [ ] Display Trip / Vehicle overlay (panel-at-start; also on / off at once, user 2026-11-28),
//     Advanced -> page 42 (user 2026-12-06: the rows that open a page first, then the checkboxes and
//       Reboot last (user 2026-12-08); the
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
//       2026-12-03, user: the CarPlay-only call mode and no natp shim, from the next boot; boot.sh), Forward to
//       CarPlay: MEDIA, TEL (its text by the ticks; page 50, 2026-12-06 / 2026-12-08: [ ] MEDIA opens
//       current music app (media-to-phone), [ ] TEL opens Phone app when no telephone in iDrive (tel-to-carplay),
//       [ ] NAV opens current navigation app (nav-to-phone): the key opens the phone's own app, nbt_knob; see redirectJump),
//       Logging (page 56, user 2026-12-07: see "Logging" below; the last row before the checkboxes, user 2026-12-07),
//       [ ] Steering wheel button shows Favourites first (favourites-first:
//       in the CarPlay-only call mode the PHONE key shows the iPhone's favourites first in the cluster; greyed out while
//       Bluetooth is kept, user 2026-12-06), [ ] BMW app in ... opens button 8 (bmw-to-fav8: the car's
//       icon in CarPlay presses favourite 8 instead of MENU), [x] Restore audio source when disconnected
//       (no restore-source-off), [ ] Hide CarPlay picture (debug) (decoder.debuginteraction:
//       nbt_decoder keeps the picture hidden, so iDrive's behaviour on our pages can be watched; 2026-11-28),
//       Reset -> page 44: Yes / No (removes every flag and selection file, then both go
//       back to page 42), Reboot (pages 33 / 34)
//     About -> page 52 (user 2026-12-06, shorter 2026-12-07): in grey the name, the copyright, the link and the
//       licence, then each slot's version, the one in use marked (raDataModels, aboutModels), then one button, Reboot
//       and use slot B (A when B is in use; page 53 asks, Yes leads to page 34 as Reboot does; the slot file is written
//       and that slot's mark cleared only when the reboot starts, sysGoFocus). Greyed out while that slot is empty.
// Checkboxes are raActions (PluginApp::addHandler(action, delegate)): the plugin flips the flag file and sets the
// raBoolModel. Flags are read live by their users (native_service before every connection, nbt_knob on every BACK,
// nbt_decoder every second); those marked * (in the text) only apply after a reboot.
const char* const kPkgDir="/var/opt/hmi/data/rw/NbtAndroidAutoRT/";
// The slot this plugin was loaded from (user 2026-12-06): the loader writes it to /fs/ram3/nbt-aa-slot-info
// ("running=a", aa_loader.c). boot.sh, nbt_reset and the other programs of this version are in that slot's folder; the
// settings stay in kPkgDir, shared by both slots. Not loaded from a slot (no such line): kPkgDir, as before.
const char* const kSlotInfo="/fs/ram3/nbt-aa-slot-info";
const char* const kSlotMain="libNbtAndroidAutoMain.so";
const char* const kSlotMark="unproven";
const char* const kSlotProven="proven";
char g_slot=0;
char g_slotDir[128];
void slotFind() {
    g_slot=0;
    char b[64]={0};
    const int fd=open(kSlotInfo,O_RDONLY);
    if(fd>=0){if(read(fd,b,sizeof(b)-1)<0)b[0]=0;close(fd);}
    const char* r=strstr(b,"running=");
    if(r&&(r[8]=='a'||r[8]=='b'))g_slot=r[8];
    if(g_slot)snprintf(g_slotDir,sizeof(g_slotDir),"%sslot-%c/",kPkgDir,g_slot);
    else snprintf(g_slotDir,sizeof(g_slotDir),"%s",kPkgDir);
}
void slotPath(const char* name,char* out,size_t size) { snprintf(out,size,"%s%s",g_slotDir,name); }
bool slotHas(char slot,const char* name) {
    char p[160];snprintf(p,sizeof(p),"%sslot-%c/%s",kPkgDir,slot,name);
    return access(p,F_OK)==0;
}
// the slot file: the one the loader starts ("a" / "b", a when missing or unreadable, as aa_loader.c reads it)
char slotSelected() {
    char p[160];snprintf(p,sizeof(p),"%sslot",kPkgDir);
    char b[16]={0};
    const int fd=open(p,O_RDONLY);
    if(fd<0)return 'a';
    const int n=read(fd,b,sizeof(b)-1);close(fd);
    for(int i=0;i<n;++i){if(b[i]=='b'||b[i]=='B')return 'b';if(b[i]=='a'||b[i]=='A')return 'a';}
    return 'a';
}
// "Reboot and use slot A / B": the slot file (replaced in one step) and that slot's mark cleared (another try)
void slotChoose(char slot) {
    char p[160],t[168];
    snprintf(p,sizeof(p),"%sslot",kPkgDir);snprintf(t,sizeof(t),"%s.tmp",p);
    const int fd=open(t,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){
        const char b[2]={slot,'\n'};
        const bool ok=write(fd,b,2)==2;
        close(fd);
        if(ok)rename(t,p); else unlink(t);
    }
    snprintf(p,sizeof(p),"%sslot-%c/%s",kPkgDir,slot,kSlotMark);
    unlink(p);
}
// the slot's version file (the installer: the package version, e.g. "2026.12.07.17-b345a1ff+CLEAN"), its first line
void slotVersion(char slot,char* out,size_t size) {
    out[0]=0;
    char p[160];snprintf(p,sizeof(p),"%sslot-%c/version",kPkgDir,slot);
    const int fd=open(p,O_RDONLY);
    if(fd<0)return;
    const int n=read(fd,out,size-1);close(fd);
    out[n>0?n:0]=0;
    for(char* c=out;*c;++c)if(*c=='\n'||*c=='\r'){*c=0;break;}
}
const unsigned kSettingsState=40, kAdvancedState=42, kResetState=44;
const unsigned kListenButton=828, kPropEnabled=1, kPropVisible=3;
const unsigned kFavFirstButton=845;   // greyed out while "Always maintain telephone connection over Bluetooth" is ticked
// OPTION in CarPlay (user 2026-11-28): the hold state's optionComponents (XML), iDrive's own option
// panel, titled by model 759, with only Settings (829 -> page 40). Car 2026-11-28: a focus event to page 40 on OPTION
// was ignored, iDrive's OPTION took the focus.
enum Flag { kFlagGate, kFlagSplit, kFlagBackOff, kFlagPanelAuto, kFlagLarge, kFlagSw, kFlag30, kFlagFps, kFlagNoVolume,
            kFlagDebug, kFlagRestoreSource, kFlagAltOverlay, kFlagRounded, kFlagBtOn, kFlagTelCp, kFlagFavFirst,
            kFlagNavPhone, kFlagBmwFav8, kFlagResumeOff, kFlagVoiceOff, kFlagMediaPhone, kFlagSessionLogs,
            kFlagResumeBackOff, kFlagPromptsMute, kFlags };
const char* const kFlagFile[kFlags]={"gate-on","split800","hold-back-off","panel-at-start","decoder.panelsize","decoder.sw",
                                     "decoder.30fps","decoder.showfps","decoder.novolume","decoder.debuginteraction",
                                     "restore-source-off","decoder.altoverlay","carplay.rounded","maintain-bt-on",
                                     "tel-to-carplay","favourites-first","nav-to-phone","bmw-to-fav8","resume-off",
                                     "voice-off","media-to-phone","session-logs","resume-back-off",
                                     "prompts-mute"};
// the files "Reset values" removes besides kFlagFile (older settings; maintain-bt-off: Maintain Bluetooth until
// 2026-12-03, when it was on by default; call-to-carplay: "CALL to CarPlay when BT off" until 2026-12-03;
// decoder.panelpage2: the overlay's "Vehicle" page kept by the cluster's overlay menu, nbt_knob;
// carplay.480: legacy 480p option before in-place hardware decoder reconfiguration made 480p CarPlay the default)
const char* const kOldFlags[]={"anamorph","center800","classic","decoder.hw","start-at-boot.off","nav-off","maintain-bt-off",
                               "call-to-carplay","decoder.panelpage2","carplay.480","audio-resample"};
void pkgPath(const char* name,char* out,size_t size) { snprintf(out,size,"%s%s",kPkgDir,name); }
bool flagSet(Flag f) {
    char path[128];pkgPath(kFlagFile[f],path,sizeof(path));
    if(f!=kFlagLarge)return access(path,F_OK)==0;
    char b[16]={0};const int fd=open(path,O_RDONLY);   // decoder.panelsize: "full" = large
    if(fd<0)return false;
    const int n=read(fd,b,sizeof(b)-1);close(fd);
    return n>=4&&!strncmp(b,"full",4);
}
void flagWrite(Flag f,bool on) {
    char path[128];pkgPath(kFlagFile[f],path,sizeof(path));
    if(!on){unlink(path);return;}
    const int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    if(f==kFlagLarge)write(fd,"full\n",5);
    close(fd);
    if(f==kFlagSplit){char a[128];pkgPath("anamorph",a,sizeof(a));unlink(a);}
}
// a checkbox: its action, raBoolModel, flag, and whether ticked means the flag is there (else: absent)
struct Box { unsigned action,model; Flag flag; bool tickedWhenSet; };
const Box kBoxes[]={{702,790,kFlagGate,false},{711,792,kFlagSplit,false},{712,793,kFlagBackOff,false},
                    {713,794,kFlagPanelAuto,true},{714,795,kFlagLarge,true},{721,796,kFlagSw,true},
                    {722,797,kFlag30,true},{723,798,kFlagFps,true},{724,799,kFlagNoVolume,false},
                    {725,789,kFlagDebug,true},{733,786,kFlagRestoreSource,false},
                    {736,788,kFlagRounded,true},{737,780,kFlagBtOn,true},{738,781,kFlagTelCp,true},
                    {739,782,kFlagFavFirst,true},{740,783,kFlagNavPhone,true},{741,784,kFlagBmwFav8,true},
                    {903,904,kFlagResumeOff,false},{906,907,kFlagVoiceOff,false},{996,997,kFlagMediaPhone,true},
                    {1092,1093,kFlagSessionLogs,true},{1108,1109,kFlagResumeBackOff,false},
                    {1115,1116,kFlagPromptsMute,true}};
const int kBoxCount=sizeof(kBoxes)/sizeof(kBoxes[0]);
// The selection pages (user 2026-12-06): a row in Advanced, its text by the choice ("Driver side: Automatic"), opens a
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
// "Audio source" (Advanced, 2026-12-13; page 57): F3 (iDrive's Online Entertainment 1, input_multich_0, the default)
// or F6 (input_stereo_1, as until 2026-12-06), so a car without sound on F3 can try F6. native_service reads the
// package file audio-source once at its start (so: * after a reboot). With F6 this plugin leaves Multimedia's Online
// Entertainment row alone (oeDeferredTick): that row's source is F3, which nothing would play.
const int kAudioSourceChoice=4;   // its index in kChoices
// "Audio gain" (Advanced, user 2026-12-08): a gauge (component 930) in place of the row and its selection page 47.
// Its raGaugeModel 933 holds the level in dB (-24 .. +24, increment 3, as the XML says); its changeAction 1111 fires
// on every rotary step so the plugin writes kGainLive in RAM (polled every 50 ms by cp_audio) and
// updates text model 932 ("Audio gain: +3 dB", texts 175 .. 191) in real time; raAction 931 commits audio-gain on
// flash (none for 0 dB) and removes kGainLive. As a Choice for choiceGet / choiceSet, without actions or option models.
const Choice kGain={"audio-gain","Audio gain",17,8,0,0,932,175,kGainValues};
const unsigned kGainAction=931, kGainChangeAction=1111, kGainModel=933;
const int kGainMin=-24, kGainStep=3;
const char* const kGainLive="/fs/ram3/nbt-aa-gain";
// a gauge's value to its step: clamped to the gauge, then the nearest step
int gaugeStep(int v,int min,int step,int n) {
    const int max=min+(n-1)*step;
    if(v<min)v=min;
    if(v>max)v=max;
    return (v-min+step/2)/step;
}
int choiceGet(const Choice& c) {
    char path[128];pkgPath(c.file,path,sizeof(path));
    char b[16]={0};const int fd=open(path,O_RDONLY);
    if(fd<0)return c.def;
    const int n=read(fd,b,sizeof(b)-1);close(fd);
    if(n<=0)return c.def;
    for(int i=0;i<c.n;++i){const size_t l=strlen(c.values[i]);if(!strncmp(b,c.values[i],l)&&(b[l]=='\n'||b[l]==0||b[l]=='\r'))return i;}
    return c.def;
}
void choiceSet(const Choice& c,int i) {
    char path[128];pkgPath(c.file,path,sizeof(path));
    if(i==c.def){unlink(path);return;}
    const int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    char b[16];const int n=snprintf(b,sizeof(b),"%s\n",c.values[i]);
    if(write(fd,b,(size_t)n)!=n){}
    close(fd);
}
void writeGainLive(int i) {
    char tmp[64];snprintf(tmp,sizeof(tmp),"%s.tmp",kGainLive);
    const int fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    char b[16];const int n=snprintf(b,sizeof(b),"%s\n",kGain.values[i]);
    if(write(fd,b,(size_t)n)!=n){}
    close(fd);
    rename(tmp,kGainLive);
}
const unsigned kListenAction=703, kListenModel=791, kResetYes=731, kResetNo=732, kRebootNo=734;
// About (Settings > About, user 2026-12-06): its focus, its raDataModels (each slot's version), the button for the
// slot not in use (its text model, greyed out when that slot is empty), page 53's question and its No
const unsigned kAboutState=52, kSlotAskState=53;
const unsigned kAboutSlotModel[2]={1041,1043}, kAboutButton=1044, kAboutButtonModel=1046, kSlotAskModel=1051;
const unsigned kSlotNo=1055;
// --- "Logging" (Advanced, page 56, user 2026-12-07) --------------------------------------------------------------------
// [ ] Enable persistent logging * (session-logs in the package, off by default; boot.sh reads it at the next start of
// the service: the session programs' logs go to the package's logs folder instead of RAM, native_service keeps that
// folder and logs.prev under 20 MB, see installer/payload/slot/boot.sh). Under it, in grey and only while logging is on
// or was on at this start (/fs/ram3/nbt-aa-logging, boot.sh): whether it runs ("since the last start", "starts after a
// reboot", "stops after a reboot"), the sessions logged (CarPlay's session logs in logs and
// logs.prev), the space the two folders take of the 20 MB, and the free and whole size of the storage they are on.
// Free text, English only. Read at each focus of the page and after each tick, nothing in the background.
const unsigned kLogState=56, kLogLine[4]={1094,1095,1096,1097}, kLogModel[4]={1098,1099,1100,1101};
const char* const kLogActive="/fs/ram3/nbt-aa-logging";
const long long kLogLimit=20LL*1024*1024;   // native_service's LOG_LIMIT
// the session logs and the bytes of one logs folder (missing: nothing)
void logCount(const char* dir,int* sessions,long long* bytes) {
    DIR* d=opendir(dir);
    if(!d)return;
    struct dirent* e;
    while((e=readdir(d))!=0){
        char path[200];snprintf(path,sizeof(path),"%s/%s",dir,e->d_name);
        struct stat st;
        if(stat(path,&st)!=0||!S_ISREG(st.st_mode))continue;
        *bytes+=st.st_size;
        const char* n=e->d_name;   // carplay-<session>.log, capture-<session>.log (not the -last copies)
        const char* rest=!strncmp(n,"carplay-",8)?n+8:!strncmp(n,"capture-",8)?n+8:0;
        if(rest&&*rest>='0'&&*rest<='9')++*sessions;
    }
    closedir(d);
}
enum { kTxtUseSlotA=150, kTxtUseSlotB=151, kTxtAskSlotA=152, kTxtAskSlotB=153 };   // make_aa_entry_resources.py
char g_aboutSlot=0;     // the slot About's button offers: set at About's focus
char g_pendingSlot=0;   // "Reboot and use slot B / A": set by page 53's focus, cleared by page 33's (plain Reboot)
// text ids in NbtAndroidAuto_ALL_Texts.zip (make_aa_entry_resources.py)
enum { kTxtConnectUsb=2, kTxtNoPhone=3, kTxtStarting=4, kTxtRunning=5, kTxtReplug=6, kTxtUnsupported=7,
       kTxtServiceDown=8, kTxtSeveral=9, kTxt169=11, kTxtWide=12, kTxt169On=16, kTxtWideOn=17,
       kTxtReboot=46,
       kTxtTitleAny=1, kTxtTitleCarPlay=57,
       kTxtListenAny=59, kTxtListenCarPlay=60 };
// By the phone that is connected (user 2026-11-28): the page titles (model 759, TargetPoll) and the "Listen to ..."
// checkbox (model 757, showModels). Not the entry button (model 3, stays "CarPlay"): with the entry
// button's model changed at run time, iDrive ignored every focus event of ours after a boot until the app had been
// entered by hand (car 2026-11-28: start at boot, long BACK).
const unsigned kTitleModel=759, kListenTextModel=757;
const unsigned kRedirectRowModel=993, kTxtRedirectFirst=113;   // Advanced's redirect row: 113 + mask (make_aa_entry_resources)
void touch(const char* path) { int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644); if(fd>=0)close(fd); }
// --- automatic start of the CarPlay service (boot.sh of the persistent package), like the NBT-AAD reference:
// QNX spawn() into a new process group, no zombie, stdin/out/err /dev/null. Rate-limited to one start per 30 s.
long g_lastLaunch=0;
long mono_s() { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long)t.tv_sec; }
void launchService() {
    long t=mono_s();
    if(g_lastLaunch&&t-g_lastLaunch<30)return;
    g_lastLaunch=t;
    char boot[160];slotPath("boot.sh",boot,sizeof(boot));   // the slot's own (2026-12-06)
    if(access(boot,R_OK)!=0)return;
    int nul=open("/dev/null",O_RDWR);
    if(nul<0)return;
    int fdmap[3]={nul,nul,nul};
    struct inheritance inh;
    memset(&inh,0,sizeof(inh));
    inh.flags=SPAWN_SETGROUP|SPAWN_SETSIGDEF|SPAWN_SETSIGMASK|SPAWN_NOZOMBIE;
    inh.pgroup=SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    char* argv[]={(char*)"/bin/sh",boot,0};
    char* envp[]={(char*)"PATH=/bin:/usr/bin:/sbin:/usr/sbin:/opt/sys/bin",0};
    spawn("/bin/sh",3,fdmap,&inh,argv,envp);
    close(nul);
}
void plog(const char* what,int a);
// started once from create(): factory-time posts did not run on this HMI (2026-11-06), so a detached thread waits
// no delay (user 2026-11-12): boot.sh is started as soon as the HMI has created the plugin
void* autostartThread(void*) { launchService(); return 0; }
// The slot's "unproven" mark (aa_loader.c, user 2026-12-06): this start ran 2 minutes, so the slot is good; a start that
// does not get so far (iDrive or the head unit went down) leaves it, and the loader starts the other slot next time.
// Once per version (user 2026-12-11): the file "proven" goes into the slot with it, and the loader no longer sets the
// mark, so a later start cut short (woken by a door, asleep again within 2 minutes: car 2026-12-10) does not take the
// slot away; the installer removes "proven" with a new version. A slot proven before: nothing to do here.
// A mark newer than this start is the installer's, writing into this very slot (--slot): it stays, the installer
// removes it when the slot is complete, and the slot is not proven.
// The stability notice (user 2026-12-11): during those 2 minutes nbt_decoder shows "Checking new version for stability
// (m:ss)..." in red over iDrive and over the phone's picture, then "Successfully validated..." in green for 10 s
// (src/android_auto/decoder/nbt_decoder.c, "the stability notice"). kNoticeFile tells it which and until when, in
// CLOCK_MONOTONIC seconds (the same clock in every process): "checking <end>" or "validated <end>". No file: nothing
// to show. In RAM, so a reboot ends it.
const char* const kNoticeFile="/fs/ram3/nbt-aa-notice";
time_t g_startTime=0;
volatile sig_atomic_t g_stopping=0;
void noticeSet(const char* what,long end) {
    if(!what){unlink(kNoticeFile);return;}
    char text[48],tmp[64];
    const int n=snprintf(text,sizeof(text),"%s %ld\n",what,end);
    snprintf(tmp,sizeof(tmp),"%s.tmp",kNoticeFile);
    const int fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    const bool ok=n>0&&write(fd,text,(size_t)n)==n;
    close(fd);
    if(ok)rename(tmp,kNoticeFile); else unlink(tmp);
}
// until the monotonic second end (looked at every 250 ms); false when destroy() came first
bool provenWait(long end) {
    while(mono_s()<end){
        if(g_stopping)return false;
        usleep(250000);
    }
    return !g_stopping;
}
// started by create() only for a slot not proven yet (g_slotProven): a proven one runs nothing of this
bool g_slotProven=false;
void* provenThread(void*) {
    const long end=mono_s()+120;
    noticeSet("checking",end);
    plog("slot not proven yet: checking for 2 minutes, the notice on screen",0);
    if(!provenWait(end)){noticeSet(0,0);return 0;}
    char mark[160];slotPath(kSlotMark,mark,sizeof(mark));
    struct stat st;
    if(stat(mark,&st)==0&&st.st_mtime>g_startTime+5){
        plog("slot ran 2 minutes, its mark is newer (an install): kept",0);
        noticeSet(0,0);
        return 0;
    }
    const int removed=unlink(mark)==0?1:0;
    char proven[160];slotPath(kSlotProven,proven,sizeof(proven));touch(proven);
    plog("slot ran 2 minutes: proven, its mark removed",removed);
    const long shown=mono_s()+10;
    noticeSet("validated",shown);
    provenWait(shown);
    noticeSet(0,0);
    return 0;
}
long now_s() { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long)t.tv_sec; }
long long now_ms() { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long long)t.tv_sec*1000+t.tv_nsec/1000000; }
// small diagnostic log (car 2026-11-07: after a while MENU no longer left our page); bounded to 64 KB
void plog(const char* what,int a=0) {
    const char* const path="/fs/ram3/nbt-aa-plugin.log";
    struct stat st;
    int flags=O_WRONLY|O_CREAT|O_APPEND;
    if(stat(path,&st)==0&&st.st_size>65536)flags=O_WRONLY|O_CREAT|O_TRUNC;
    int fd=open(path,flags,0644);
    if(fd<0)return;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    /* snprintf returns the untruncated length: clamp to buffer size and keep the trailing newline */
    char line[256]; int n=snprintf(line,sizeof(line),"%ld.%03ld %s %d\n",(long)t.tv_sec,t.tv_nsec/1000000,what,a);
    if(n>=(int)sizeof(line)){n=(int)sizeof(line)-1;line[n-1]='\n';}
    if(n>0)write(fd,line,(size_t)n);
    close(fd);
}
// the status text for native_service's state file
static unsigned statusText(const char* buf, bool* running) {
    const bool phone=strstr(buf,"phone=1")!=0;
    if(strstr(buf,"state=running")){*running=true;return kTxtRunning;}
    if(strstr(buf,"state=connecting")||strstr(buf,"state=starting_decoder")||strstr(buf,"state=draining")) return kTxtStarting;
    if(strstr(buf,"state=replug_required")) return kTxtReplug;
    if(strstr(buf,"state=unsupported_device")) return kTxtUnsupported;
    if(strstr(buf,"state=several_devices")) return kTxtSeveral;
    if(strstr(buf,"state=waiting_for_hmi")) return phone?kTxtStarting:kTxtNoPhone;   // request just written
    if(strstr(buf,"state=waiting_for_phone")) return kTxtNoPhone;
    return kTxtConnectUsb;
}
// reads native_service's public status; returns the text to show, *running = a CarPlay session is active
int g_phoneKind=0;   // native_service's kind=: 0 none, 1 CarPlay
unsigned readStatus(bool* running) {
    *running=false;
    g_phoneKind=0;
    struct stat st;
    if(stat(kState,&st)!=0||time(0)-st.st_mtime>8) return kTxtServiceDown;   // rewritten every 2 s while alive
    char buf[160]; int fd=open(kState,O_RDONLY); if(fd<0) return kTxtServiceDown;
    ssize_t n=read(fd,buf,sizeof(buf)-1); close(fd); if(n<=0) return kTxtServiceDown; buf[n]=0;
    const unsigned text=statusText(buf,running);
    g_phoneKind=strstr(buf,"kind=carplay")?1:0;
    // 2026-11-24: a setting change started nbt_decoder again, its picture comes back only after a reboot ("Restart
    // system" below on the same page)
    return strstr(buf,"reboot=1")?kTxtReboot:text;
}
class Entry;
// --- hold states (car 2026-11-07, second design) ---------------------------------------------------------------------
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
// BACK key, as the driver would press it (nbt_knob sends it: /fs/ram3/nbt-aa-hmi-key 02). Focus events to the page
// before were not taken from the question page (car 2026-12-01: ten in a row, none took). 1.2 s later it is logged
// whether that page has the focus (menuMask).
class BackTo : public bmw::Runnable {
public:
    bmw::PluginApp* app; Entry* e; unsigned bit; const char* name; bool checking;
    BackTo(unsigned b,const char* n):app(0),e(0),bit(b),name(n),checking(false) {}
    void go(unsigned delay) { if(app){checking=false;app->post(this,delay);} }
    void run();
};
// Show request (2026-11-17, to replace favourite 8): a program creates /fs/ram3/nbt-aa-show; the poll below removes it
// and, while CarPlay runs, sends actionEvent 785 (through hold(): rate limit and loop guard apply; focus events
// until 2026-12-06) to bring the picture to the front from wherever iDrive is (car 2026-11-17, with a focus event: also
// while another application is in front, at once). The poll starts 5 s after the plugin is
// created (so it also serves "Start at boot", before the page was ever opened) and again from the focus handlers.
// The file may name why: "call" (nbt_carplay's ring), "back" (nbt_knob: a long BACK, "Hold BACK button to open ...",
// user 2026-12-06). "back" opens the page also without a session: it then shows its status (connect a phone); every
// other request (start at boot, calls, NAV, the parking return) is still ignored without a session.
const char* const kShowRequest="/fs/ram3/nbt-aa-show";
const char* const kRedirect="/fs/ram3/nbt-aa-redirect";   // nbt_knob: a redirected key, "<key> front|hidden" (redirectJump)
// Early start (2026-11-17): car log of 2026-11-17 - nothing post()ed ran before the page was first opened (the HMI calls
// PluginApp::start() only then), so the show request did nothing at boot. create() now calls start() itself (a later
// start() from the HMI finds state 1 and just returns true; init()/onInit still come from the HMI as before).
// Car data: CDS properties driving.gear and sensors.PDCStatus (names from NBT-AAD's EVO app), subscribed 3 s after
// create; every change goes to the plugin log and to /fs/ram3/nbt-aa-gear / nbt-aa-pdc. Car 2026-11-17: both exist on
// this NBT; '{"PDCStatus":1}' = parking assistant on screen, 2 = off; gear read '{"gear":15}' in P.
// Back after parking (user 2026-11-17: after the parking assistant iDrive returned to its last screen, not to our picture
// Auto): when PDCStatus becomes 1 while the picture is on screen (no nbt-aa-hidden yet: the PDC value comes ~150 ms
// before the page loses focus), its end (2) creates the show request, so CarPlay comes back.
void cdsText(const bmw::BasicString<unsigned short>& v,char* out,size_t size) {
    const unsigned short* p=*reinterpret_cast<const unsigned short* const*>(&v);   // data_ = the UTF-16 text itself
    size_t n=0;
    while(p&&p[n]&&n<size-1){out[n]=p[n]<0x80?(char)p[n]:'?';++n;}
    out[n]=0;
}
void cdsLog(const char* name,const char* file,const bmw::BasicString<unsigned short>& v) {
    char text[160];cdsText(v,text,sizeof(text));
    char line[200];snprintf(line,sizeof(line),"CDS %s = '%s'",name,text);
    plog(line,0);
    int fd=open(file,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){size_t l=strlen(text);text[l]='\n';write(fd,text,l+1);close(fd);}
}
volatile int g_gear=-1;   // the last driving.gear number (pdc_state.hpp), -1 not known yet
bool onGear(void*,const bmw::BasicString<unsigned short>& v){
    cdsLog("driving.gear","/fs/ram3/nbt-aa-gear",v);
    char text[160];cdsText(v,text,sizeof(text));
    const int g=carNumber(text);
    if(g>=0)g_gear=g;
    return true;
}
// Night mode (user 2026-11-17: Waze stayed white at night): the core advertises the NIGHT_MODE sensor but nothing fed it,
// so the phone always got day. NBT-AAD's vehicle.dayNightChangeOver answers '{"error":400}' on this NBT: HmiMain3D's CDS
// table has no day/night property (car 2026-11-17). controls.headlights ('{"headlights":%d}') is used instead and goes
// to /fs/ram3/nbt-aa-headlights, read by the session: headlights on = night.
bool onHeadlights(void*,const bmw::BasicString<unsigned short>& v){cdsLog("controls.headlights","/fs/ram3/nbt-aa-headlights",v);return true;}
// Parking assistant over CarPlay (car 2026-11-19, decoder mode):
// - on: the Checker sometimes saw the hold page still visible under it and took the focus back, so the picture covered
//   the parking assistant. Now the picture is hidden at once and nothing is held while it is on.
// - "was CarPlay on screen": iDrive took the focus from our page ~0.9 s BEFORE PDCStatus became 1, so the hidden flag
//   alone said no. Our page losing the focus with the picture shown less than 3 s before counts too.
// - off with its button: iDrive returns to the application it saved when the parking screen opened (HmiMain3D,
//   docs/PARKING-RETURN.md). As applicationType "Multimedia" that was application 1, whose return is the screen of the
//   current audio source; ours (f6) has none, so iDrive stayed on its inactive parking screen, took no focus event of
//   ours, and only a controller key got it off (until 2026-12-04: MENU from nbt_knob, then the hold; until 2026-11-28
//   NAV). Since 2026-12-04 the plugin is applicationType "OnlineServices" (application 7, the ConnectedDrive menu, car
//   2026-12-04: the parking screen saves 7 and iDrive comes back into our app by itself). It opened our page 10 then
//   (the entry's page) and the plugin held from there; since 2026-12-04 (later) the entry's page is the hold state 13
//   itself, so iDrive's return is the picture (holdFocus). Already back on the hold page (its focus before the parking
//   assistant's off): the picture again. Since 2026-12-06 applicationType "CarSharing" (application 16; no menu entry,
//   ConnectedDrive left alone): whether iDrive returns into application 16 the same way is to be tried in the car.
bool g_pdcFromAa=false;       // the parking assistant came up over the CarPlay picture
volatile bool g_pdcBack=false; // the parking assistant went off over CarPlay (TargetPoll: see above)
long long g_pdcReturnUntil=0;  // after the parking assistant's off: iDrive's return expected until then (logged)
bool g_pdcActive=false;       // parking assistant on: never hold, picture hidden
// The display coming on (user 2026-12-03): with the car unlocked, the NBT starts with its display off; CarPlay /
// CarPlay connects and is shown, and when the driver presses START, the display comes on, the picture shows for a
// second, then iDrive puts its own pages in front. CDS driving.keyPosition (the key / terminal state) and hmi.display
// (the display's state) are watched: their values are not known yet, so every value goes to the plugin log
// ("CDS driving.keyPosition = ...") and ANY change of either opens a 12 s window (g_powerChangeMs). In it, if our page
// lost the focus while the picture was the last thing the driver had (shown or focused after their last iDrive key),
// the show request brings it back, at most 3 times, 2 s apart (TargetPoll::run). Not car-tested.
long long g_powerChangeMs=0,g_lastWantMs=0,g_powerShowMs=0;
int g_powerShows=0;
void powerValue(const char* name,const char* file,const bmw::BasicString<unsigned short>& v,char* last,size_t size) {
    char text[160];cdsText(v,text,sizeof(text));
    const bool first=!last[0];
    const bool changed=!first&&strcmp(text,last)!=0;
    snprintf(last,size,"%s",text[0]?text:"(empty)");
    cdsLog(name,file,v);
    if(changed){g_powerChangeMs=now_ms();g_powerShows=0;plog("display / key state changed: the picture is kept in front for 12 s",0);}
}
bool onKeyPosition(void*,const bmw::BasicString<unsigned short>& v){
    static char last[160]="";powerValue("driving.keyPosition","/fs/ram3/nbt-aa-keyposition",v,last,sizeof(last));return true;}
bool onHmiDisplay(void*,const bmw::BasicString<unsigned short>& v){
    static char last[160]="";powerValue("hmi.display","/fs/ram3/nbt-aa-hmidisplay",v,last,sizeof(last));return true;}
long long g_pdcOffMs=-100000; // when it last went off over CarPlay
long long g_aaLeftMs=-100000; // our page last lost the focus with the picture shown
long long g_pdcOnMs=0;        // when it last came on
const char* const kPdcFile="/fs/ram3/nbt-aa-pdc";   // CDS sensors.PDCStatus as text; nbt_decoder reads it every 20 ms
// the parking assistant on (CDS PDCStatus 1, or iDrive opening its display, which can come first: pdc_state.hpp)
void pdcOn(const char* why){
    if(!g_pdcActive){
        g_pdcFromAa=access(kHidden,F_OK)!=0||now_ms()-g_aaLeftMs<3000||now_ms()-g_pdcOffMs<3000;
        g_pdcOnMs=now_ms();
        plog(why,g_pdcFromAa?1:0);
    }
    g_pdcActive=true;
    touch(kHidden);
}
// the value nbt_decoder sees, ahead of the car's (1 = on: the picture goes at once; 2 = off)
void pdcFile(int st){
    const int fd=open(kPdcFile,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    char t[32];const int n=snprintf(t,sizeof t,"{\"PDCStatus\":%d}\n",st);
    write(fd,t,(size_t)n);close(fd);
}
bool onPdc(void*,const bmw::BasicString<unsigned short>& v){
    cdsLog("sensors.PDCStatus",kPdcFile,v);
    char text[160];cdsText(v,text,sizeof(text));
    const int st=carNumber(text);
    if(st==1)pdcOn("parking assistant on, CarPlay was on screen");
    else if(st==2){
        g_pdcActive=false;
        if(g_pdcFromAa){
            g_pdcFromAa=false;
            g_pdcOffMs=now_ms();
            unlink(kLeave);
            g_pdcBack=true;                                   // TargetPoll: iDrive's own return, then CarPlay
            plog("parking assistant off: back to CarPlay",0);
        }
    }
    return true;
}
// iDrive's call screens (user 2026-11-20: during calls iDrive takes the screen from our picture; NAV brought it back).
// A call that starts (connection 090 in the 100E table; nbt_knob: /fs/ram3/nbt-aa-call while it is up) with our picture
// on screen, or left less than 3 s before (the call screen can come first), is "over CarPlay" until 6 s after
// it ends. Meanwhile our page losing the focus for 2.5 s without an iDrive key is one of iDrive's call screens (car
// 2026-11-20: one when the call is made, another ~8 s after the other party answered, which the Checker's hold did not
// get back). iDrive ignored our focus events while its call screen was up (whether it takes actionEvent 785 then is
// not known yet), but a hard key gets it off. NAV brought
// iDrive's navigation up first (user 2026-11-30: not wanted), so as after the parking assistant (2026-12-01): nbt_knob
// sends MENU (/fs/ram3/nbt-aa-hmi-key 01: iDrive's home screen), the show request follows 900 ms later; at most every
// 3 s. An iDrive key (the driver chose iDrive) ends it until the driver comes back to CarPlay (menu entry,
// long BACK: then it holds again, also for a call that began in iDrive); our own MENU does not count (nbt_knob).
// communication.currentCallInfo (CDS) did not change during a call: only that it changed is logged, never the caller's
// name and number it holds (testers post the plugin log; discussion 60).
const char* const kCall="/fs/ram3/nbt-aa-call";
// how long our page must have been off screen before the MENU (car 2026-12-01: after 1 s the first MENU came while
// iDrive was still bringing its call screen up, ~0.8 s after the call connection; iDrive put the call screen back over
// its menu and only the retry 3 s later worked; 2.5 s car-tested)
const long long kCallMenuAfterMs=2500;
// The phone button during a call only over CarPlay (2026-12-01; nbt_knob: /fs/ram3/nbt-aa-phone-back): iDrive, without a
// phone of its own, opens its Bluetooth connections page (user 2026-11-30). 1.2 s later, if our page has lost the
// focus: MENU, then the show request, as for the call screens.
const char* const kPhoneBack="/fs/ram3/nbt-aa-phone-back";
long long g_phoneBackAtMs=0;
// TEL on the controller ("TEL to CarPlay when BT off") in the CarPlay-only call mode: nbt_carplay asks the iPhone for
// its Phone app, and iDrive jumps to its Telephone menu (the key cannot be blocked). PHONE without a call there (the
// cluster's phone list, nbt_knob 2026-12-03): "5" with CarPlay in front, iDrive's jump taken off the same way. CarPlay hidden ("3" from nbt_knob): CarPlay to the front after the jump (MENU, then the show
// request, as for "1"). CarPlay in front ("5"): BACK as soon as our page loses the focus (iDrive's history goes
// straight back to CarPlay); not back 1.5 s later: MENU and the show request. Given up 3.5 s after the press.
long long g_phoneJumpFromMs=0,g_phoneJumpVerifyAtMs=0;
bool g_phoneJumpDone=false;
// the last PHONE / TEL press with CarPlay in front ("5"): a call starting within 3 s of it started in CarPlay, even
// while iDrive's jump has the screen (car 2026-12-03: a call dialled with PHONE from the cluster's list started during
// the jump, was taken as started in iDrive, and BACK went "back to iDrive" after it)
long long g_phoneCpPressMs=-100000;
// The screen around the iPhone's calls in the CarPlay-only call mode: ONE state per call (user 2026-12-03: the hooks
// before, each added for one case, clashed with each other and with iDrive's own reactions; the result depended on
// timing). Decided once at the call's start: where the driver was (originCp: CarPlay on screen, or iDrive).
//   During the call the call screen is CarPlay's (nbt_carplay brings it to the front at the ring). When our page loses
//   the focus without an iDrive key of the driver's: BACK if a PHONE press caused it (iDrive's jump to its Telephone
//   menu / Bluetooth page; BACK keeps iDrive's history as it was), the show request otherwise. An iDrive key of the
//   driver's (g_driverLeftMs, the leave flag): their choice, nothing more for this call except taking a PHONE jump off
//   again (BACK 1.2 s after the press, CarPlay not in front).
//   After the call (no /fs/ram3/nbt-aa-phonecall for 1 s): started in CarPlay: CarPlay stays (iDrive takes the screen
//   when our 090 ends: the show request, for 4 s). Started in iDrive: back to that screen, iDrive's own return left
//   alone; 1.2 s after the end, if a PHONE press hung up (its jump page is on top), BACK; then, if CarPlay is still in
//   front, BACK once more. The driver chose a screen: nothing.
// Every step logged ("call screen: ..."). BACK from our page: the hold state's full screen keeps BACK from iDrive, so
// the normal view first, the key 300 ms later. No 4 s focus grab of the show request during a call (its Checker would
// take the focus back on its own and put the jump page into iDrive's history). CAR-INPUT(phone-key-jump). Not
// car-tested.
const char* const kPhoneCallFlag="/fs/ram3/nbt-aa-phonecall";
struct CallScreen {
    bool on, originCp, driver, cpShown;
    long long startMs, endMs, phoneMs, lostMs, actMs, noCallMs;
    int endStep;
};
CallScreen g_cs={false,false,false,false,0,0,0,0,0,0,0};
long long g_backKeyAtMs=0,g_ownBackMs=-100000;
bool telModeOff() {   // /fs/ram3/nbt-cp-bt-mode "off" (boot.sh): the CarPlay-only call mode this boot
    char b[8]={0};
    const int fd=open("/fs/ram3/nbt-cp-bt-mode",O_RDONLY);
    if(fd<0)return false;
    const int n=read(fd,b,sizeof(b)-1);
    close(fd);
    return n>=3&&!strncmp(b,"off",3);
}
long long g_callStartMs=0,g_callEndMs=0,g_callShowMs=-100000,g_driverLeftMs=-100000,g_callShowAtMs=0,g_lostSinceMs=0;
bool g_callUp=false,g_callOverAa=false;
bool onCallInfo(void*,const bmw::BasicString<unsigned short>&){
    plog("CDS communication.currentCallInfo changed",0);
    return true;
}
// Trip computer box (user 2026-11-23: a box over CarPlay instead of iDrive's split screen; nbt_decoder draws it).
// CDS properties as BMW's apps read them (names from BimmerGestalt's IDriveConnectKit, all in this HmiMain3D's CDS
// table). Car 2026-11-23: driving.averageConsumption {"averageConsumption":{"averageConsumption1":6.7,
// "averageConsumption2":7.4,"unit":1}} (2 = the trip computer's), driving.averageSpeed (the same with averageSpeed1/2),
// sensors.fuel {"fuel":{"range":833,"reserve":0,"tanklevel":52}}, sensors.temperatureExterior {"temperatureExterior":
// 11.5}, engine.temperature {"temperature":{"engine":80,"oil":73}}, engine.consumption {"consumption":0}.
// All latest values go to /fs/ram3/nbt-aa-trip, one line "name json" each, rewritten on every change (RAM); only the
// first value of each property goes to the plugin log. Trip start, duration and distance are not in CDS: nbt_knob
// reads them from the cluster (/fs/ram3/nbt-aa-tripkombi).
// Car 2026-11-23: engine.consumption is a counter (rises at idle, wraps at 65536), not a rate: nbt_decoder turns it
// into L/h, and with driving.speedActual into L/100 km.
const char* const kTripNames[]={"driving.averageConsumption","driving.averageSpeed","sensors.fuel",
    "sensors.temperatureExterior","engine.temperature","engine.consumption","driving.speedActual",
    "sensors.battery"};
const int kTrips=sizeof(kTripNames)/sizeof(kTripNames[0]);
char g_trip[kTrips][160];
bool g_tripLogged[kTrips];
template<int I> bool onTrip(void*,const bmw::BasicString<unsigned short>& v){
    cdsText(v,g_trip[I],sizeof(g_trip[I]));
    if(!g_tripLogged[I]){
        g_tripLogged[I]=true;
        char line[220];snprintf(line,sizeof(line),"CDS %s = '%s' (first value)",kTripNames[I],g_trip[I]);
        plog(line,0);
    }
    char buf[kTrips*200];size_t n=0;
    for(int i=0;i<kTrips;++i)
        if(g_trip[i][0])n+=snprintf(buf+n,sizeof(buf)-n,"%s %s\n",kTripNames[i],g_trip[i]);
    int fd=open("/fs/ram3/nbt-aa-trip.new",O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){write(fd,buf,n);close(fd);rename("/fs/ram3/nbt-aa-trip.new","/fs/ram3/nbt-aa-trip");}
    return true;
}
bool (*const kTripFns[kTrips])(void*,const bmw::BasicString<unsigned short>&)={&onTrip<0>,&onTrip<1>,&onTrip<2>,
    &onTrip<3>,&onTrip<4>,&onTrip<5>,&onTrip<6>,&onTrip<7>};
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
        registered=true;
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
    }
};
CdsSubscribe g_cds;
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
    unsigned shownRedirectText; int shownFavEnabled;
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
        shownRedirectText=0;shownFavEnabled=-1;shownGain=-1;
    }
    bool holdFocused() const { return focusMask!=0; }
    bool holdVisible() const { return visibleMask!=0; }
    void check(unsigned delay) { if(!checker.pending&&!stopping&&app){checker.pending=true;app->post(&checker,delay);} }
    // 5 s (car 2026-11-08: with the focus in the split screen iDrive gave it back only after ~4.4 s; 2.5 s hid the picture
    // in between)
    void verify() { if(!verifier.pending&&!stopping&&app){verifier.pending=true;app->post(&verifier,5000);} }
    // counted=false: a show request and its one follow-up (NAV key, parking assistant, AUX): one per driver action, so
    // they do not use up the loop guard (car 2026-11-18: a few NAV presses -> "refused by loop guard" for a minute)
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
        int fd=open("/fs/ram3/nbt-aa-source",O_RDONLY);if(fd<0)return false;
        read(fd,a,sizeof(a)-1);close(fd);
        fd=open("/fs/ram3/nbt-aa-auxsource",O_RDONLY);
        if(fd>=0){read(fd,b,sizeof(b)-1);close(fd);}else strcpy(b,"00bb");
        return strtoul(a,0,16)==strtoul(b,0,16)&&strncmp(a,"none",4)!=0;
    }
    // the menu pages' models: each only when it changed
    void showModels(bool force) {
        if(force){
            shownListenText=shownRedirectText=0;shownListen=shownListenEnabled=shownFavEnabled=-1;
            for(int i=0;i<kBoxCount;++i)shownBox[i]=-1;
            for(int c=0;c<kChoiceCount;++c)shownChoice[c]=-1;
            shownGain=-1;
        }
        const unsigned lt=g_phoneKind?kTxtListenCarPlay:kTxtListenAny;
        if(lt!=shownListenText){bmw::TextID tl(lt);app->updateModel(kListenTextModel,tl);shownListenText=lt;}
        {   // "Forward to CarPlay: MEDIA, TEL" (user 2026-12-06 / 2026-12-08): what is ticked on page 50
            const unsigned mask=(flagSet(kFlagMediaPhone)?1:0)|(flagSet(kFlagTelCp)?2:0)|(flagSet(kFlagNavPhone)?4:0);
            const unsigned rt=kTxtRedirectFirst+mask;
            if(rt!=shownRedirectText){bmw::TextID tr(rt);app->updateModel(kRedirectRowModel,tr);shownRedirectText=rt;}
        }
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
    // the hold state's view at its focus: full screen, with or without a session (user 2026-12-04: the page without a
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
    // picture on screen they cost about 30 file look-ups every 500 ms on this thread (emulator 2026-12-12)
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
    // slot not in use: its last start did not run 2 minutes; user 2026-12-07: the version first, the state at the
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
            if(flagSet(b.flag)){unlink("/fs/ram3/nbt-aa-panel-page2");unlink("/fs/ram3/nbt-aa-panel-off");}
            else touch("/fs/ram3/nbt-aa-panel-off");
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
    // The gauge (Audio gain, kGain). iDrive's gauge (emulator 2026-12-08): a press starts the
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
        if(e->running)touch("/fs/ram3/nbt-aa-listen");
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
    // the Verifier's 5 s; the retry itself gets no retry (car 2026-11-18: retrying the retry sent an event every 1.26 s).
    // Made for the focus events, of which iDrive ignored every second one (car 2026-11-18); kept with the action event
    // as insurance (user 2026-12-06): the log shows whether it is ever needed.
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
            // back on CarPlay during a call (user 2026-12-01: the driver's own way back, the menu entry or a
            // long BACK, after an iDrive key had ended it for this call, or a call that began in iDrive): iDrive's call
            // screens are sent back again from now on, as for a call that began over CarPlay
            if(g_callUp&&!g_callOverAa){
                g_callStartMs=now_ms();g_callOverAa=true;
                plog("call: CarPlay on screen again: iDrive's call screens are sent back again",0);
            }
            // the parking assistant still "on" although iDrive shows our page and the gear is not R (car 2026-12-13:
            // R, N, P and no off came; the picture and the keys stayed blocked until the engine went off): over
            if(pdcOverOnOurFocus(g_pdcActive,g_gear,now_ms()-g_pdcOnMs)){
                g_pdcActive=false;g_pdcFromAa=false;g_pdcBack=false;g_pdcReturnUntil=0;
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
            if(access(kHidden,F_OK)!=0)g_aaLeftMs=now_ms();   // lost the focus with the picture on screen
            if(redirectJump(e))return true;   // iDrive's jump after a redirected key: BACK at once (see kRedirect)
            e->check(150);             // decide after the HMI has finished its transition (see Checker)
        }
        return true;
    }
    // "Redirect these buttons to CarPlay" (nbt_knob, 2026-12-06): a redirected MEDIA / TEL / NAV made
    // iDrive jump to its own screen. Our page losing the focus within 3 s of the key (kRedirect's age) is that jump:
    // BACK at once (nbt_knob sends it within 20 ms; iDrive's history goes straight back to our page and keeps no trace of
    // its own screen), checked 1 s later (RedirectCheck: the action event if our page is still not back).
    static bool redirectJump(Entry* e) {
        struct stat st;
        if(g_pdcActive||stat(kRedirect,&st)!=0)return false;
        const long age=(long)time(0)-(long)st.st_mtime;
        if(age<0||age>3){unlink(kRedirect);return false;}
        unlink(kRedirect);
        const int fd=open("/fs/ram3/nbt-aa-hmi-key",O_WRONLY|O_CREAT|O_TRUNC,0644);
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
// Decoder mode at boot (car 2026-11-20): shown before about 34-40 s of uptime, nbt_decoder's window stalls for good
// (docs/DECODER.md, Boot). Only nbt_knob's "start at boot" waited; NAV at 33.5 s brought the picture up at 34.6 s and
// iDrive's own screen stayed. Every show request now waits until decoder.showdelay (default 40) s of uptime: the request
// file stays and is taken by the first poll after that.
bool showTooEarly() {
    if(access("/fs/ram3/nbt-aa-native/decoder.mode",F_OK)!=0)return false;
    static long minUp=-1;
    if(minUp<0){
        minUp=40;
        if(FILE* d=fopen("/var/opt/hmi/data/rw/NbtAndroidAutoRT/decoder.showdelay","r")){
            long v;
            if(fscanf(d,"%ld",&v)==1&&v>=0&&v<=300)minUp=v;
            fclose(d);
        }
    }
    if(now_s()>=minUp)return false;
    static bool told=false;
    if(!told){told=true;plog("show request held until this many s of uptime (decoder mode)",(int)minUp);}
    return true;
}
// see CallScreen
void csBack(Entry* e,long long now,const char* why) {
    if(e->holdFocused()){
        static bmw::Parcel* off=new bmw::Parcel(false);
        e->app->setProperty(kHoldState,kTuiFullscreenProperty,*off);   // full screen keeps BACK from iDrive
        g_backKeyAtMs=now+300;
    } else g_backKeyAtMs=now;
    e->showUntilMs=0;
    g_cs.actMs=now;
    plog(why,0);
}
void callScreenStep(Entry* e,long long now,bool running) {
    const bool call=access(kPhoneCallFlag,F_OK)==0;
    const bool focused=e->holdFocused();
    if(call&&!g_cs.on){
        if(!running||!telModeOff())return;
        g_cs=CallScreen();
        const bool cpPress=!focused&&now-g_phoneCpPressMs<3000;   // iDrive's PHONE jump over CarPlay, see g_phoneCpPressMs
        g_cs.on=true;g_cs.originCp=focused||cpPress;g_cs.cpShown=g_cs.originCp;g_cs.startMs=now;
        if(cpPress)plog("call screen: iDrive has the screen, but PHONE was pressed over CarPlay just before",0);
        unlink(kLeave);   // an iDrive key from before the call is not a choice made during it
        plog(focused?"call screen: call started in CarPlay (CarPlay stays after it)":
                     "call screen: call started in iDrive (back to that screen after it)",0);
    }
    if(!g_cs.on)return;
    if(!g_cs.driver&&(g_driverLeftMs>g_cs.startMs||(!focused&&access(kLeave,F_OK)==0))){
        g_cs.driver=true;
        plog("call screen: the driver chose another screen: left as it is (PHONE jumps still taken off)",0);
    }
    if(focused&&!g_cs.driver)g_cs.cpShown=true;
    if(g_backKeyAtMs)return;   // a BACK of ours on its way: judge after it
    const bool phoneRecent=g_cs.phoneMs&&now-g_cs.phoneMs<2500;
    if(call){
        g_cs.noCallMs=0;
        if(g_cs.driver||!g_cs.cpShown){   // CarPlay not the call's screen: only a PHONE jump taken off again
            if(g_cs.phoneMs&&now-g_cs.phoneMs>=1200){
                g_cs.phoneMs=0;
                if(running&&!focused&&!g_pdcActive)csBack(e,now,"call screen: PHONE jump taken off (BACK)");
            }
            return;
        }
        if(running&&!focused&&!g_pdcActive){
            if(!g_cs.lostMs)g_cs.lostMs=now;
            if(now-g_cs.lostMs>=300&&now-g_cs.actMs>=1500){
                if(phoneRecent){g_cs.phoneMs=0;csBack(e,now,"call screen: PHONE jump over CarPlay: BACK to CarPlay");}
                else{g_cs.actMs=now;touch(kShowRequest);plog("call screen: iDrive took the screen during the call: CarPlay back",0);}
            }
        } else g_cs.lostMs=0;
        return;
    }
    // the call is over
    if(!g_cs.noCallMs){g_cs.noCallMs=now;return;}
    if(now-g_cs.noCallMs<1000)return;
    if(!g_cs.endMs){
        g_cs.endMs=now;g_cs.endStep=0;g_cs.lostMs=0;
        plog(g_cs.driver?"call screen: call over, the driver's screen left as it is":
             g_cs.originCp?"call screen: call over, CarPlay stays":"call screen: call over, back to the screen in iDrive",0);
    }
    const long long age=now-g_cs.endMs;
    if(g_cs.driver){
        if(g_cs.phoneMs&&now-g_cs.phoneMs>=1200){
            g_cs.phoneMs=0;
            if(running&&!focused&&!g_pdcActive)csBack(e,now,"call screen: PHONE jump taken off (BACK)");
        }
        if(age>=3000)g_cs.on=false;
        return;
    }
    if(g_cs.originCp){   // CarPlay stays: iDrive's return when our 090 ended (or a PHONE jump) undone
        if(running&&!focused&&!g_pdcActive&&now-g_cs.actMs>=1500){
            if(phoneRecent){g_cs.phoneMs=0;csBack(e,now,"call screen: PHONE jump at the hang-up: BACK to CarPlay");}
            else{g_cs.actMs=now;touch(kShowRequest);plog("call screen: iDrive took the screen at the call's end: CarPlay back",0);}
        }
        if(age>=4000){g_cs.on=false;plog(focused?"call screen: done, CarPlay in front":"call screen: done",0);}
        return;
    }
    // started in iDrive: back to that screen
    if(g_cs.endStep==0&&age>=1200){
        g_cs.endStep=1;
        if(g_cs.phoneMs&&g_cs.phoneMs>g_cs.startMs&&now-g_cs.phoneMs<5000&&running&&!focused&&!g_pdcActive){
            g_cs.phoneMs=0;
            csBack(e,now,"call screen: hung up with PHONE: its jump page taken off (BACK)");
            return;
        }
    }
    if(g_cs.endStep==1&&now-g_cs.actMs>=1200){
        g_cs.endStep=2;
        if(running&&focused&&!g_pdcActive)csBack(e,now,"call screen: CarPlay still in front: BACK to the screen in iDrive");
        else plog("call screen: iDrive is back on its screen",0);
    }
    if(g_cs.endStep==2&&now-g_cs.actMs>=1500)g_cs.on=false;
}

static void oeDeferredTick();
static void oeSyncRowLabel(int kind);
static void oeProcessLeaveBack(Entry* e);

void TargetPoll::run() {
    if(!app||!e||e->stopping){active=false;return;}
    oeDeferredTick();   // deferred OE hold-state registration & text-id row label once integration finishes
    oeProcessLeaveBack(e);
    bool running=false;
    readStatus(&running);
    oeSyncRowLabel(g_phoneKind);
    {
        const unsigned title=g_phoneKind?kTxtTitleCarPlay:kTxtTitleAny;
        if(title!=e->shownTitle){
            bmw::TextID tt(title);app->updateModel(kTitleModel,tt);e->shownTitle=title;
        }
    }
    {   // after the parking assistant (see g_pdcFromAa): iDrive comes back into our app by itself, on the hold state
        const long long now=now_ms();
        if(g_pdcBack){
            g_pdcBack=false;
            // already back on the hold page (its focus came before the parking assistant's off; with the focus after it,
            // holdFocus shows the picture): the picture again
            if(running&&e->holdFocused()){if(unlink(kHidden)==0)plog("parking assistant off: iDrive is back on our page by itself, picture shown",0);}
            else if(running){
                g_pdcReturnUntil=now+6000;
                plog("parking assistant off: waiting for iDrive to bring our page back",0);
            }
        }
        if(g_pdcReturnUntil&&(e->holdFocused()||now>g_pdcReturnUntil)){
            plog(e->holdFocused()?"parking assistant off: iDrive brought our page back":
                 "parking assistant off: iDrive did not bring our page back within 6 s",0);
            g_pdcReturnUntil=0;
        }
    }
    {   // iDrive's call screens (see kCall)
        const long long now=now_ms();
        const bool up=access(kCall,F_OK)==0;
        if(up!=g_callUp){
            g_callUp=up;
            plog(up?"call: connection 090 up":"call: connection 090 gone",0);
            if(up){
                g_callStartMs=now;
                g_callOverAa=running&&(access(kHidden,F_OK)!=0||now-g_aaLeftMs<3000);
                if(g_callOverAa)plog("call over CarPlay: iDrive's call screens are sent back until 6 s after it",0);
            }
            else g_callEndMs=now;
        }
        if(running&&!e->holdFocused()){if(!g_lostSinceMs)g_lostSinceMs=now;}
        else g_lostSinceMs=0;
        {
            char pb[8]={0};
            const int pfd=open(kPhoneBack,O_RDONLY);
            if(pfd>=0){read(pfd,pb,sizeof(pb)-1);close(pfd);}
            if(unlink(kPhoneBack)==0&&running){
                if(pb[0]=='6'){   // PHONE during the iPhone's call: see CallScreen
                    g_cs.phoneMs=now;e->showUntilMs=0;
                    plog("call screen: PHONE pressed (iDrive jumps to its Telephone menu / Bluetooth page)",0);
                }
                else if(pb[0]=='5'){g_phoneJumpFromMs=now;g_phoneCpPressMs=now;g_phoneJumpDone=false;plog("TEL / phone button, CarPlay in front: BACK after iDrive's jump",0);}
                else if(pb[0]=='3'){g_phoneBackAtMs=now+1200;plog("TEL / phone button: CarPlay's Phone app, CarPlay to the front in 1.2 s",0);}
                else{g_phoneBackAtMs=now+1200;plog("phone button, call only over CarPlay: back to CarPlay in 1.2 s",0);}
            }
        }
        if(g_phoneJumpFromMs){
            const long long age=now-g_phoneJumpFromMs;
            if(!g_phoneJumpDone&&age<=2000&&running&&!e->holdFocused()&&!g_pdcActive){
                g_phoneJumpDone=true;
                touch(kHidden);
                unlink(kLeave);
                if(now<e->showUntilMs)plog("phone button: our page lost the focus, a show request is still active (it takes the focus back), ms",(int)age);
                else{
                    g_backKeyAtMs=now;   // our page has no focus: no normal view needed
                    plog("phone button: our page lost the focus (iDrive's jump), ms after the press -> BACK to CarPlay",(int)age);
                }
                g_phoneJumpVerifyAtMs=now+1500;
            }else if(age>=3500){
                g_phoneJumpFromMs=0;
                if(e->holdFocused())plog(g_phoneJumpDone?"phone button: CarPlay back":"phone button: no jump seen, CarPlay stayed",0);
                else plog("phone button: CarPlay not back 3.5 s after the press: given up",0);
            }
        }
        if(g_phoneBackAtMs&&now>=g_phoneBackAtMs){
            g_phoneBackAtMs=0;
            if(running&&!e->holdFocused()&&!g_pdcActive){
                touch(kHidden);
                unlink(kLeave);
                touch(kShowRequest);   // no MENU first any more (2026-12-04, OnlineServices: see the parking assistant)
                plog("phone button: iDrive's page over CarPlay -> show request",0);
            }
            else plog("phone button: our page still focused, nothing to do",0);
        }
        if(g_phoneJumpVerifyAtMs&&now>=g_phoneJumpVerifyAtMs){
            g_phoneJumpVerifyAtMs=0;
            if(e->holdFocused())plog("phone button: CarPlay back after BACK",0);
            else if(running&&!g_pdcActive){   // BACK did not land on CarPlay: the show request (no MENU first since 2026-12-04)
                touch(kShowRequest);
                plog("phone button: CarPlay not back after BACK -> show request",0);
            }
        }
        callScreenStep(e,now,running);
        if(g_backKeyAtMs&&now>=g_backKeyAtMs){
            g_backKeyAtMs=0;
            int fd=open("/fs/ram3/nbt-aa-hmi-key",O_WRONLY|O_CREAT|O_TRUNC,0644);
            if(fd>=0){write(fd,"02\n",3);close(fd);}
            g_ownBackMs=now;
            plog("BACK to iDrive (nbt_knob sends it)",0);
        }
        if(g_callShowAtMs&&now>=g_callShowAtMs){g_callShowAtMs=0;touch(kShowRequest);plog("call screen: show request after the MENU",0);}
        if(g_callOverAa){
            if(g_driverLeftMs>g_callStartMs){g_callOverAa=false;g_callShowAtMs=0;plog("call screen: the driver chose iDrive",0);}
            else if(!g_callUp&&now-g_callEndMs>6000){g_callOverAa=false;plog("call screens: over",0);}
            else if(running&&!g_pdcActive&&g_lostSinceMs&&now-g_lostSinceMs>=kCallMenuAfterMs&&now-g_callShowMs>=3000){
                g_callShowMs=now;
                touch(kHidden);   // the call screen is on screen
                unlink(kLeave);
                int fd=open("/fs/ram3/nbt-aa-hmi-key",O_WRONLY|O_CREAT|O_TRUNC,0644);
                if(fd>=0){write(fd,"01\n",3);close(fd);}
                g_callShowAtMs=now+900;
                plog("call screen over CarPlay -> MENU to iDrive",0);
            }
        }
    }
    // the display / key state changed (see g_powerChangeMs): iDrive's pages over the picture the driver had
    {
    const long long now=now_ms();
    if(running&&e->holdFocused())g_lastWantMs=now;
    if(g_powerChangeMs){
        if(now-g_powerChangeMs>12000){
            g_powerChangeMs=0;
            plog(g_powerShows?"display / key state: window over, the picture brought back this many times":"display / key state: window over, nothing to do",g_powerShows);
        }else if(running&&!e->holdFocused()&&!g_pdcActive&&!g_cs.on&&g_lastWantMs>0&&g_lastWantMs>g_driverLeftMs&&
                 access(kLeave,F_OK)!=0&&g_powerShows<3&&now-g_powerShowMs>=2000&&access(kShowRequest,F_OK)!=0){
            ++g_powerShows;g_powerShowMs=now;
            touch(kShowRequest);
            plog("display / key state: iDrive's page over the picture the driver had -> show request",(int)(now-g_powerChangeMs));
        }
    }
    }
    char showWhy[8]={0};
    if(access(kShowRequest,F_OK)==0&&!showTooEarly()){
        const int sfd=open(kShowRequest,O_RDONLY);
        if(sfd>=0){if(read(sfd,showWhy,sizeof(showWhy)-1)<0)showWhy[0]=0;close(sfd);}
    }
    if(access(kShowRequest,F_OK)==0&&!showTooEarly()&&unlink(kShowRequest)==0){
        if(!strncmp(showWhy,"call",4))plog("call screen: the ring brings CarPlay to the front",0);
        // NAV (car 2026-11-18): iDrive opens its navigation ~1.3 s after the key, after the show request has already
        // brought our picture back, and so took the screen again; with it already on screen (NAV pressed in
        // CarPlay) it always did. For 4 s the Checker takes the focus back once more. Not during an iPhone call
        // in the CarPlay-only call mode: the call screen's state does that (CallScreen).
        if(running)e->showUntilMs=g_cs.on||!strncmp(showWhy,"redirect",8)?0:now_ms()+4000;   // redirect: see redirectJump
        unlink(kLeave);                    // an iDrive key from before this request (written also while hidden)
        const bool backAsk=!strncmp(showWhy,"back",4);   // the driver's own way in
        if(!running&&!backAsk)plog("show request ignored: CarPlay not running",0);
        else if(e->holdFocused()){
            if(!g_pdcActive&&unlink(kHidden)==0)plog("show request: page still focused, picture shown again",0);
            else plog("show request: already on screen",0);
        }
        else{
            e->showAnyway=!running;
            e->showHold(running?"show request":"show request from the driver (long BACK), no session: the status page");
        }
    }

    if(e->showRetryAtMs&&now_ms()>=e->showRetryAtMs){
        e->showRetryAtMs=0;
        const bool anyway=e->showAnyway;
        e->showAnyway=false;
        // the driver left our page with an iDrive key in between (car 2026-11-18: RADIO right after NAV was pulled
        // back): no retry, no follow-up
        if(access(kLeave,F_OK)==0){e->showUntilMs=0;plog("show request retry dropped: CarPlay left",0);}
        else if((running||anyway)&&!e->holdFocused())
            e->showHold("show request not taken -> action event once more",false);
    }
    app->post(this,250);   // 250 ms: show requests (NAV key, parking assistant) take effect quickly
}
void KeyWatch::start() { if(!pending&&e&&e->app&&!e->stopping){pending=true;e->app->post(this,100);} }
void KeyWatch::run() {
    pending=false;
    if(!e||e->stopping||!e->app||!e->holdFocused())return;
    oeProcessLeaveBack(e);
    if(unlink(kTuiKey)==0){
        static bmw::Parcel* off=new bmw::Parcel(false);
        e->app->setProperty(kHoldState,kTuiFullscreenProperty,*off);
        touch(kRekey);
        plog("TerminalUI: MENU or a long BACK, normal view, nbt_knob sends the key again",0);
    }
    start();
}

void Checker::run() {
    pending=false;
    if(!e||e->stopping||!e->app||e->holdFocused())return;    // BACK only climbed one hold level: nothing to do
    readStatus(&e->running);
    if(unlink(kLeave)==0){plog("check: leave key");g_driverLeftMs=now_ms();touch(kHidden);e->showUntilMs=0;e->showRetryAtMs=0;return;}
    if(e->running&&now_ms()<e->showUntilMs){
        const long long wait=1000-(now_ms()-e->lastHoldMs);       // hold() sends at most one event per second
        if(wait>0){e->check((unsigned)wait+50);plog("check: focus taken after a show request, hold in ms",(int)wait);return;}
        e->showUntilMs=0;
        e->showHold("check: focus taken after a show request (NAV: iDrive navigation) -> hold");
        return;
    }
    plog("check: page left");
    touch(kHidden);                                        // the page was left: hide the picture
}
void RedirectCheck::go(unsigned delay) { if(!pending&&e&&e->app&&!e->stopping){pending=true;e->app->post(this,delay);} }
void RedirectCheck::run() {
    pending=false;
    if(!e||e->stopping||!e->app)return;
    if(e->holdFocused()){plog("redirect: our page back after BACK",0);return;}
    if(access(kLeave,F_OK)==0){plog("redirect: the driver chose iDrive meanwhile",0);return;}
    e->showHold("redirect: our page not back 1 s after BACK -> action event",false);
}
void Verifier::run() {
    pending=false;
    if(!e||e->stopping||!e->app||e->holdFocused())return;
    plog("verify: no hold state focused -> hide");
    touch(kHidden);
}
void BackTo::run() {
    if(!app)return;
    if(checking){
        checking=false;
        plog(name,e&&(e->menuMask&bit)?1:0);
        return;
    }
    int fd=open("/fs/ram3/nbt-aa-hmi-key",O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){if(write(fd,"02\n",3)!=3){}close(fd);}
    checking=true;
    app->post(this,1200);
}

// --- "Restart system" (moved from the NbtReboot plugin, 2026-11-12) ---------------------------------------------------
// Page 33 asks ("Reboot head unit now?", grey as page 44's question), Yes leads to the inert page 34, No back to page 42. When page 34 gets the focus,
// nbt_reset from the package sends UDS 11 01 (hardReset) to the head unit's own diagnostic server (127.0.0.1:6801,
// src/idrive/reboot/hsfz.h; through the car's gateway until 2026-12-07), the same request as Tool32's
// STEUERGERAETE_RESET (car 2026-11-12, through the gateway: accepted, the head unit rebooted). No HMI process is touched.
// Guards (the HMI may restore the last page after a reboot, which must never restart the head unit again):
//   - nothing within the first 30 s after boot (kept here: a mistake would be a reboot loop)
//   - only when page 33 got the focus less than 2 minutes before (the driver opened it and pushed the button)
//   - at most one start per 30 s (lifted again when the attempt failed)
// Page 34 says why nothing happens: a guard's reason, or nbt_reset's result. nbt_reset runs through /bin/sh, which
// writes its exit code to /fs/ram3/nbt-reboot.rc; a Runnable on the HMI thread polls that file every 500 ms for 20 s.
// nbt_reset's output: /fs/ram3/nbt-reboot.log.
const unsigned kSysAskState=33, kSysGoState=34, kSysModel=85;
enum { kTxtSysRestarting=24, kTxtSysTooEarly=25, kTxtSysRunning=26, kTxtSysOpenAgain=27, kTxtSysNoGateway=28,
       kTxtSysRefused=29, kTxtSysNoAnswer=30 };
const char* const kSysRc="/fs/ram3/nbt-reboot.rc";
const char* const kSysLog="/fs/ram3/nbt-reboot.log";
const long kSysBootGuard=30, kSysAskWindow=120, kSysRepeatGuard=30;
long g_sysAsk=-100000, g_sysLastRun=-100000;
bmw::PluginApp* g_sysApp=0;
void sysShow(unsigned text) { if(g_sysApp){bmw::TextID tx(text);g_sysApp->updateModel(kSysModel,tx);} }

// a program of the slot through /bin/sh, its exit code into rc; stdout and stderr appended to log. The HMI's own
// environment: its LD_LIBRARY_PATH finds libsocket.so.3 (car 2026-11-12: with PATH only, the loader failed with
// "Could not load library libsocket.so.3")
bool runSlotProgram(const char* name,const char* args,const char* log,const char* rc) {
    int out=open(log,O_WRONLY|O_CREAT|O_APPEND,0644);
    int nul=open("/dev/null",O_RDWR);
    if(nul<0){if(out>=0)close(out);return false;}
    int fdmap[3]={nul,out>=0?out:nul,out>=0?out:nul};
    struct inheritance inh;
    memset(&inh,0,sizeof(inh));
    inh.flags=SPAWN_SETGROUP|SPAWN_SETSIGDEF|SPAWN_SETSIGMASK|SPAWN_NOZOMBIE;
    inh.pgroup=SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    char tool[160];slotPath(name,tool,sizeof(tool));   // the slot's own (2026-12-06)
    char cmd[320];
    snprintf(cmd,sizeof(cmd),"%s %s; echo $? > %s",tool,args,rc);
    char* argv[]={(char*)"/bin/sh",(char*)"-c",cmd,0};
    bool ok=spawn("/bin/sh",3,fdmap,&inh,argv,environ)>=0;
    close(nul);
    if(out>=0)close(out);
    return ok;
}
bool sysRunReset() { return runSlotProgram("nbt_reset","",kSysLog,kSysRc); }

// HMI thread: waits for nbt_reset's exit code and shows the result on page 34
class SysPoll : public bmw::Runnable {
public:
    long started; bool active;
    SysPoll():started(0),active(false) {}
    void start() { started=mono_s(); if(!active&&g_sysApp){active=true;g_sysApp->post(this,500);} }
    void run() {
        active=false;
        if(!g_sysApp)return;
        int fd=open(kSysRc,O_RDONLY);
        if(fd<0){
            if(mono_s()-started<20){active=true;g_sysApp->post(this,500);return;}
            plog("system restart: no result from nbt_reset within 20 s",0);
            sysShow(kTxtSysNoAnswer);g_sysLastRun=-100000;
            return;
        }
        char buf[8]; ssize_t n=read(fd,buf,sizeof(buf)-1); close(fd);
        int rc=n>0&&buf[0]>='0'&&buf[0]<='9'?buf[0]-'0':-1;
        if(rc==0){plog("system restart: reset accepted",0);return;}     // the head unit restarts: "Rebooting ..." stays
        plog("system restart failed, nbt_reset exit",rc);
        sysShow(rc==2?kTxtSysRefused:rc==3?kTxtSysNoAnswer:kTxtSysNoGateway);
        g_sysLastRun=-100000;                                          // failed: a new attempt is allowed at once
    }
};
SysPoll g_sysPoll;

int g_sysHandlerObject=0;   // a null delegate object makes the HMI skip the handler (car 2026-11-12)
bool sysAskFocus(void*,const bmw::Parcel& p) {
    bool focused=false;p.readBool(focused);
    if(focused){g_sysAsk=mono_s();g_pendingSlot=0;plog("system restart page focus",1);}
    return true;
}
bool slotAskFocus(void*,const bmw::Parcel& p) {
    bool focused=false;p.readBool(focused);
    if(focused){g_sysAsk=mono_s();g_pendingSlot=g_aboutSlot;plog("reboot and use a slot: page focus, slot",g_aboutSlot);}
    return true;
}
bool sysGoFocus(void*,const bmw::Parcel& p) {
    bool focused=false;p.readBool(focused);
    if(!focused)return true;
    const long t=mono_s();
    if(t<kSysBootGuard){plog("system restart ignored: less than 30 s after boot",0);sysShow(kTxtSysTooEarly);return true;}
    if(t-g_sysAsk>kSysAskWindow){plog("system restart ignored: page 33 not opened just before",0);sysShow(kTxtSysOpenAgain);return true;}
    if(t-g_sysLastRun<kSysRepeatGuard){plog("system restart ignored: already started",0);sysShow(kTxtSysRunning);return true;}
    g_sysLastRun=t;
    if(g_pendingSlot){   // "Reboot and use slot B / A": from this reboot on (2026-12-06)
        slotChoose(g_pendingSlot);
        plog("reboot: slot chosen, its mark cleared",g_pendingSlot);
        g_pendingSlot=0;
    }
    plog("system restart requested, running nbt_reset",0);
    sysShow(kTxtSysRestarting);
    unlink(kSysRc);
    if(!sysRunReset()){plog("system restart: could not start nbt_reset",0);sysShow(kTxtSysNoGateway);g_sysLastRun=-100000;return true;}
    g_sysPoll.start();
    return true;
}

Entry entry;
bool created=false;

// --- Online Entertainment (OE) service takeover -----------------------------------------------------------------------
// Takes over BMW's Online Entertainment row in Multimedia (command id 4, audio source f3) so it becomes
// "CarPlay" (translated via text id kTxtTitleAny = 1), opens our hold state (remote id 13, global HmiId
// resolved dynamically from CRemoteApplicationIds), keeps native command id 4 so updateSelectionMark ticks it when f3
// is active, and handles MEDIA presses via our replaced CMultimediaOEService::requestBestState. Works identically
// whether OE is provisioned or not. No BMW binary is modified on disk; only vtable pointers in writable heap objects
// are swapped to replacement vtables in our .data section. All addresses and offsets are resolved at runtime by name
// strings and Itanium C++ ABI RTTI (no hardcoded build addresses).
static sigjmp_buf g_oeJump;
static void oeSegvGuard(int) { siglongjmp(g_oeJump,1); }
static pthread_mutex_t g_oeMu=PTHREAD_MUTEX_INITIALIZER;

struct OeMap { unsigned long long start,end; int x,w; };
// One procfs list for the three scans (they all run under g_oeMu), not a static 96 KB in each: 192 KB less of
// HmiMain3D's RAM for good. Not mapped per call: the scans read every mapping in the list, and one freed after the
// list was taken would fault. got is the process's whole count, which can be more than the list holds: only the
// entries filled are read.
static int oeMaps(OeMap* out,int omax){
    static procfs_mapinfo info[2048];
    int as=open("/proc/self/as",O_RDONLY); if(as<0)return 0;
    int total=0; if(devctl(as,DCMD_PROC_MAPINFO,NULL,0,&total)!=EOK||total<=0){close(as);return 0;}
    if(total>2048)total=2048; int got=0;
    if(devctl(as,DCMD_PROC_MAPINFO,info,total*sizeof(info[0]),&got)!=EOK){close(as);return 0;}
    close(as);
    if(got>total)got=total;
    int n=0;
    for(int i=0;i<got&&n<omax;++i){
        if(info[i].vaddr>=0xc0000000ULL)continue;
        if(!(info[i].flags&PROT_READ))continue;
        out[n].start=info[i].vaddr; out[n].end=info[i].vaddr+info[i].size;
        out[n].x=(info[i].flags&PROT_EXEC)?1:0; out[n].w=(info[i].flags&PROT_WRITE)?1:0; ++n;
    }
    return n;
}
static int oeInMaps(const OeMap* m,int n,unsigned long a,int needExec){
    for(int i=0;i<n;++i) if(a>=m[i].start&&a<m[i].end&&(!needExec||m[i].x))return 1;
    return 0;
}
static int oeInRodata(const OeMap* m,int n,unsigned long a){
    for(int i=0;i<n;++i) if(a>=m[i].start&&a<m[i].end) return !m[i].w;
    return 0;
}
static const unsigned char* oeFindBytes(const unsigned char* s,const unsigned char* e,const unsigned char* pat,size_t L){
    if(!L||s+L>e)return 0;
    const unsigned char first=pat[0];
    const unsigned char* p=s;
    while(p+L<=e){
        const unsigned char* hit=(const unsigned char*)memchr(p,first,(size_t)(e-L-p+1));
        if(!hit)return 0;
        if(L==1||memcmp(hit+1,pat+1,L-1)==0)return hit;
        p=hit+1;
    }
    return 0;
}
static unsigned long oeFindStr(const OeMap* m,int n,const char* s){
    static const unsigned long long kTail=8ULL*1024*1024;
    const size_t L=strlen(s)+1;
    const unsigned char* pat=(const unsigned char*)s;
    // Scan HmiMain3D's own image (< 0x10000000) first, checking the tail (.rodata) of large segments before .text;
    // fall back to remaining non-writable maps if not found.
    for(int pass=0;pass<2;++pass){
        for(int i=0;i<n;++i){
            if(m[i].w)continue;   // name/assert/RTTI strings live in read-only image segments
            const int mainImg=(m[i].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned char* b=(const unsigned char*)(unsigned long)m[i].start;
            const unsigned char* e=(const unsigned char*)(unsigned long)m[i].end;
            if((unsigned long long)(e-b)>kTail){
                const unsigned char* mid=e-kTail;
                const unsigned char* hit=oeFindBytes(mid,e,pat,L);
                if(hit)return (unsigned long)hit;
                const unsigned char* e1=(mid+L<=e)?(mid+L):e;
                hit=oeFindBytes(b,e1,pat,L);
                if(hit)return (unsigned long)hit;
            } else {
                const unsigned char* hit=oeFindBytes(b,e,pat,L);
                if(hit)return (unsigned long)hit;
            }
        }
    }
    return 0;
}
static int oeIsFunc(unsigned long f){
    return f&&*(unsigned char*)f==0x55&&*(unsigned char*)(f+1)==0x89&&*(unsigned char*)(f+2)==0xe5;
}
// find `68 <imm>` (push imm32) in executable maps; walk back to the nearest 55 89 e5; returns the function entry or 0
static unsigned long oeFuncByPushRef(const OeMap* m,int n,unsigned long imm){
    const unsigned int want=(unsigned int)imm;
    for(int pass=0;pass<2;++pass){
        for(int i=0;i<n;++i){
            if(!m[i].x)continue;
            const int mainImg=(m[i].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned char* s=(const unsigned char*)(unsigned long)m[i].start;
            const unsigned char* e=(const unsigned char*)(unsigned long)m[i].end;
            const unsigned char* p=s;
            while(p+5<=e){
                const unsigned char* hit=(const unsigned char*)memchr(p,0x68,(size_t)(e-5-p+1));
                if(!hit)break;
                if(*(const unsigned int*)(hit+1)==want){
                    for(int b=0;b<0x600&&hit-b>=s;++b)
                        if(hit[-b]==0x55&&hit[-b+1]==0x89&&hit[-b+2]==0xe5) return (unsigned long)(hit-b);
                }
                p=hit+1;
            }
        }
    }
    return 0;
}
static int oeVtableValid(const OeMap* m,int n,unsigned long vt){
    if(!vt||!oeInRodata(m,n,vt)||!oeInRodata(m,n,vt-8))return 0;
    if(*(int*)(vt-8)!=0)return 0;
    const unsigned long f=*(unsigned int*)vt;
    return oeInMaps(m,n,f,1)&&oeInMaps(m,n,f+2,1)&&oeIsFunc(f);
}
static unsigned long oeFindVtableInRange(const OeMap* m,int n,unsigned long ti,
                                         unsigned long long start,unsigned long long end){
    const unsigned long long a=(start+3ULL)&~3ULL;
    if(a+4ULL>end)return 0;
    const unsigned int* p=(const unsigned int*)(unsigned long)a;
    const unsigned int* e=(const unsigned int*)(unsigned long)(end&~3ULL);
    const unsigned int want=(unsigned int)ti;
    for(;p<e;++p){
        if(*p!=want)continue;
        const unsigned long vt=(unsigned long)p+4;
        if(oeVtableValid(m,n,vt))return vt;
    }
    return 0;
}
static unsigned long oeVtableForTi(const OeMap* m,int n,unsigned long ti,int preferMap){
    static const unsigned long long kTail=8ULL*1024*1024;
    if(preferMap>=0&&!m[preferMap].w){
        const unsigned long long tail=(m[preferMap].end-m[preferMap].start>kTail)?(m[preferMap].end-kTail):m[preferMap].start;
        const unsigned long vt=oeFindVtableInRange(m,n,ti,tail,m[preferMap].end);
        if(vt)return vt;
    }
    for(int pass=0;pass<2;++pass){
        for(int j=0;j<n;++j){
            if(m[j].w)continue;
            const int mainImg=(m[j].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned long long tail=(m[j].end-m[j].start>kTail)?(m[j].end-kTail):m[j].start;
            unsigned long vt=oeFindVtableInRange(m,n,ti,tail,m[j].end);
            if(vt)return vt;
            if(tail>m[j].start){
                vt=oeFindVtableInRange(m,n,ti,m[j].start,tail);
                if(vt)return vt;
            }
        }
    }
    return 0;
}
// RTTI: mangled name string -> type_info (+4 == nameAddr) -> primary vtable (-4 == typeInfo, -8 == 0)
static unsigned long oeVtableByRtti(const OeMap* m,int n,unsigned long nameAddr){
    static const unsigned long long kTail=8ULL*1024*1024;
    const unsigned int want=(unsigned int)nameAddr;
    for(int pass=0;pass<2;++pass){
        for(int i=0;i<n;++i){
            if(m[i].w)continue;
            const int mainImg=(m[i].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned long long tail=(m[i].end-m[i].start>kTail)?(m[i].end-kTail):m[i].start;
            for(int half=0;half<2;++half){
                const unsigned long long rs=(half==0)?tail:m[i].start;
                const unsigned long long re=(half==0)?m[i].end:tail;
                if(rs>=re)continue;
                const unsigned int* p=(const unsigned int*)(unsigned long)((rs+3ULL)&~3ULL);
                const unsigned int* e=(const unsigned int*)(unsigned long)(re&~3ULL);
                for(;p<e;++p){
                    if(*p!=want)continue;
                    const unsigned long ti=(unsigned long)p-4;
                    const unsigned long vt=oeVtableForTi(m,n,ti,i);
                    if(vt)return vt;
                }
            }
        }
    }
    return 0;
}
static const char* oeTiName(const OeMap* m,int n,unsigned long ti){
    if(!oeInMaps(m,n,ti,0)||!oeInMaps(m,n,ti+11,0))return 0;
    const unsigned long nm=*(unsigned int*)(ti+4);
    if(!oeInMaps(m,n,nm,0))return 0;
    const char c=*(const char*)nm;
    return (c>='1'&&c<='9')||c=='N'?(const char*)nm:0;
}
// Walk Itanium C++ ABI __si_class_type_info / __vmi_class_type_info base tree for base class `want`.
static long oeBaseOffset(const OeMap* m,int n,unsigned long ti,const char* want,long off,int depth,
                         long parentEnd,long* end){
    const char* nm=oeTiName(m,n,ti);
    if(!nm||depth>8)return -1;
    if(strcmp(nm,want)==0){ if(end)*end=parentEnd; return off; }
    const unsigned flags=*(unsigned int*)(ti+8),cnt=*(unsigned int*)(ti+12);
    if(flags<16&&cnt>0&&cnt<16&&oeInMaps(m,n,ti+16+8*cnt-1,0)){
        int ok=1;
        for(unsigned k=0;k<cnt&&ok;++k) if(!oeTiName(m,n,*(unsigned int*)(ti+16+8*k)))ok=0;
        if(ok){
            for(unsigned k=0;k<cnt;++k){
                const long of=*(long*)(ti+20+8*k);
                if(of&1)continue;   // virtual base
                long kEnd=parentEnd;
                for(unsigned j=k+1;j<cnt;++j){ const long oj=*(long*)(ti+20+8*j); if(!(oj&1)){kEnd=off+(oj>>8);break;} }
                const long r=oeBaseOffset(m,n,*(unsigned int*)(ti+16+8*k),want,off+(of>>8),depth+1,kEnd,end);
                if(r>=0)return r;
            }
            return -1;
        }
    }
    const unsigned long b=*(unsigned int*)(ti+8);
    return oeTiName(m,n,b)?oeBaseOffset(m,n,b,want,off,depth+1,parentEnd,end):-1;
}
// Extract the first %d pushed before a unique OTF trace format string "[CMultimediaActivitySelection::%s] ...(%d..."
static int oeCmdIdByTrace(const OeMap* m,int n,const char* fmt,int* sites){
    *sites=0;
    const unsigned long s=oeFindStr(m,n,fmt); if(!s)return -1;
    const unsigned int want=(unsigned int)s;
    int id=-1;
    for(int pass=0;pass<2&&*sites==0;++pass){
        for(int i=0;i<n;++i){
            if(!m[i].x)continue;
            const int mainImg=(m[i].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned char* b=(const unsigned char*)(unsigned long)m[i].start;
            const unsigned char* e=(const unsigned char*)(unsigned long)m[i].end;
            const unsigned char* p=b+10;
            while(p+5<=e){
                const unsigned char* hit=(const unsigned char*)memchr(p,0x68,(size_t)(e-5-p+1));
                if(!hit)break;
                if(*(const unsigned int*)(hit+1)==want){
                    ++*sites; id=-1;
                    if(hit[-5]==0x68){
                        if(hit[-7]==0x6a)id=(signed char)hit[-6];
                        else if(hit[-10]==0x68)id=(int)(hit[-9]|(hit[-8]<<8)|(hit[-7]<<16)|((unsigned)hit[-6]<<24));
                    }
                }
                p=hit+1;
            }
        }
    }
    return *sites==1?id:-1;
}
static unsigned long oeClassTi(const OeMap* m,int n,unsigned long x){
    if(!oeInMaps(m,n,x,0)||!oeInMaps(m,n,x+3,0))return 0;
    const unsigned long vt=*(volatile unsigned int*)x;
    if(!oeInRodata(m,n,vt)||!oeInRodata(m,n,vt-4))return 0;
    const unsigned long ti=*(unsigned int*)(vt-4);
    return oeTiName(m,n,ti)?ti:0;
}
// Decode an x86 GCC non-virtual this-adjustment thunk (`addl $imm, 4(%esp)` + jmp/fallthrough) to its target function.
static unsigned long oeThunkTarget(const OeMap* m,int n,unsigned long thk){
    if(!oeInMaps(m,n,thk,1)||!oeInMaps(m,n,thk+15,1))return 0;
    const unsigned char* p=(const unsigned char*)thk;
    if(p[0]==0x81&&p[1]==0x44&&p[2]==0x24&&p[3]==0x04) p+=8;      // addl $imm32, 4(%esp)
    else if(p[0]==0x83&&p[1]==0x44&&p[2]==0x24&&p[3]==0x04) p+=5; // addl $imm8, 4(%esp)
    else return 0;
    if(p[0]==0xeb) p+=2+(signed char)p[1];                        // jmp rel8
    else if(p[0]==0xe9) p+=5+*(const int*)(p+1);                  // jmp rel32
    else while(p[0]==0x90) ++p;                                   // nop padding before fallthrough
    const unsigned long tgt=(unsigned long)p;
    return (oeInMaps(m,n,tgt,1)&&oeInMaps(m,n,tgt+2,1)&&oeIsFunc(tgt))?tgt:0;
}
// Copy a vtable plus its 2-dword Itanium header (offset_to_top, type_info*) into `dst`; returns slot count.
static int oeCopyVtable(const OeMap* m,int n,unsigned long origVt,unsigned long* dst,int maxSlots){
    if(!oeInRodata(m,n,origVt-8)||!oeInRodata(m,n,origVt))return 0;
    dst[0]=*(unsigned int*)(origVt-8);
    dst[1]=*(unsigned int*)(origVt-4);
    int cnt=0;
    for(;cnt<maxSlots;++cnt){
        if(!oeInRodata(m,n,origVt+4*(unsigned long)cnt+3))break;
        const unsigned long f=*(unsigned int*)(origVt+4*(unsigned long)cnt);
        if(!oeInMaps(m,n,f,1))break;
        dst[2+cnt]=f;
    }
    return cnt;
}
static int oeFindSlot(const unsigned long* vtSlots,int cnt,unsigned long target,int fallback){
    if(target){
        for(int i=0;i<cnt;++i) if(vtSlots[i]==target)return i;
    }
    return (fallback>=0&&fallback<cnt)?fallback:-1;
}

// Resolved build-independent symbols, RTTI offsets, live heap objects, and replacement vtables
static unsigned long g_oeSelVt=0,g_oeSelTi=0;
static unsigned long g_oeSvcVt=0,g_oeSvcTi=0;
static unsigned long g_oeBtnVt=0,g_oeBtnTi=0;
static unsigned long g_oeAppMgrVt=0;
static unsigned long g_oeAdd=0,g_oeRowVis=0,g_oeRowVisCmd=0,g_oeSetVal=0;
static long g_oeSelBase=-1,g_oeSelEnd=-1,g_oeSelProvOff=-1,g_oeSelConnOff=-1,g_oeSelCtxOff=-1;
static long g_oeSvcBspOff=-1,g_oeSvcProvOff=-1,g_oeSvcCtxOff=-1;
static int g_oeCmdId=-1;

static unsigned long g_oeSelObj=0,g_oeSvcObj=0,g_oeModelQ=0,g_oeAppMgrObj=0;
static unsigned long g_oeHoldHmiId=0;       // global HmiId for our hold state 13 (e.g., 70001)
static unsigned long g_oeTitleHandles[2]={0,0}; // SHmiResourceHandle for Any(1), Apple CarPlay(57)
static bool g_oeHooked=false;
static bool g_oeAppMgrHooked=false;
static bool g_oeRegistered=false;
static int g_oeAppliedTitleKind=-1;         // -1 = not yet applied; 0 = Any, 1 = Apple CarPlay
static bool g_oeGiveUp=false;
static int g_oeRetries=0;
static long long g_oeNextTryMs=0;
static volatile int g_oeLeaveBack=0;
static long long g_oeLeaveBackAtMs=0;
static long long g_oeSrcChangeMs=0;   // last onAudioSourceConnected/Disconnected on tHMI_Main (guards oeHookRequestBestState)
static int g_oeMacroSavedHold=0;
static int g_oeAudioCmdSlot=-1;
static unsigned long g_oeGetAudioCmdFn=0;
static unsigned long g_oeGetAudioDevFn=0,g_oeGetActiveSrcFn=0,g_oeIsMmSrcFn=0;

// Replacement vtables in writable .data (each starts with [0]=offset_to_top, [1]=type_info*, [2..]=slots)
static unsigned long g_oeSvcVtNew[2+64];
static unsigned long g_oeSvcBspVtNew[2+32];
static unsigned long g_oeSvcProvVtNew[2+16];
static unsigned long g_oeSelVtNew[2+128];
static unsigned long g_oeSelProvVtNew[2+16];
static unsigned long g_oeSelConnVtNew[2+8];
static unsigned long g_oeAppMgrVtNew[2+16];
static unsigned long g_oeSvcVtOrig=0,g_oeSvcBspVtOrig=0,g_oeSvcProvVtOrig=0;
static unsigned long g_oeSelVtOrig=0,g_oeSelProvVtOrig=0,g_oeSelConnVtOrig=0,g_oeAppMgrVtOrig=0;
static unsigned long g_oeOrigGetBestState=0;
static unsigned long g_oeOrigGetBestStateImpl=0;
static unsigned long g_oeOrigOnConn0=0,g_oeOrigOnConn1=0;
static unsigned long g_oeOrigGetActiveApp=0;
static unsigned long g_oeOrigActivateMacroApp=0;

static int oeIsTableModel(const OeMap* m,int n,unsigned long x){
    if(!oeClassTi(m,n,x))return 0;
    for(unsigned long a=*(volatile unsigned int*)x;oeInRodata(m,n,a)&&oeInRodata(m,n,a+3);a+=4){
        const unsigned long f=*(unsigned int*)a;
        if(f==g_oeRowVis)return 1;
        if(!oeInMaps(m,n,f,1))return 0;
    }
    return 0;
}
static unsigned long oeModelIn(const OeMap* m,int n,unsigned long x,int words,long* at){
    unsigned long model=0; int hits=0;
    for(int i=0;i<words;++i){
        if(!oeInMaps(m,n,x+4*(unsigned long)i,0)||!oeInMaps(m,n,x+4*(unsigned long)i+3,0))break;
        const unsigned long y=*(volatile unsigned int*)(x+4*(unsigned long)i);
        if(y&&y!=model&&oeIsTableModel(m,n,y)){ model=y; *at=4*i; ++hits; }
    }
    return hits==1?model:0;
}

static int oeResolve(){
    if(g_oeSelVt&&g_oeSvcVt&&g_oeBtnVt&&g_oeAdd&&g_oeRowVis&&g_oeRowVisCmd&&g_oeSetVal&&
       g_oeSelBase>=0&&g_oeSelProvOff>=0&&g_oeSvcBspOff>=0&&g_oeSvcProvOff>=0&&g_oeSvcCtxOff>=0&&g_oeCmdId>=0)
        return 1;
    const long long t0=now_ms();
    static OeMap maps[1024];
    const int n=oeMaps(maps,1024); if(!n)return 0;
    char msg[240]; int ok=0;
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_oeJump,1)==0){
        const unsigned long sAdd=oeFindStr(maps,n,"addMainTableState");
        const unsigned long sRow=oeFindStr(maps,n,"setRowVisible");
        const unsigned long sCmd=oeFindStr(maps,n,"setRowVisibleForCommandID");
        const unsigned long sSetVal=oeFindStr(maps,n,"Cached Model but row not in cache: %u");
        const unsigned long sSel=oeFindStr(maps,n,"28CMultimediaActivitySelection");
        const unsigned long sSvc=oeFindStr(maps,n,"20CMultimediaOEService");
        const unsigned long sBtn=oeFindStr(maps,n,"20CAbstractEntryButton");
        const unsigned long sAppMgr=oeFindStr(maps,n,"22CHmiApplicationManager");

        const unsigned long add=sAdd?oeFuncByPushRef(maps,n,sAdd):0;
        const unsigned long rowVis=sRow?oeFuncByPushRef(maps,n,sRow):0;
        const unsigned long rowVisCmd=sCmd?oeFuncByPushRef(maps,n,sCmd):0;
        const unsigned long setVal=sSetVal?oeFuncByPushRef(maps,n,sSetVal):0;
        const unsigned long selVt=sSel?oeVtableByRtti(maps,n,sSel):0;
        const unsigned long svcVt=sSvc?oeVtableByRtti(maps,n,sSvc):0;
        const unsigned long btnVt=sBtn?oeVtableByRtti(maps,n,sBtn):0;
        const unsigned long appMgrVt=sAppMgr?oeVtableByRtti(maps,n,sAppMgr):0;
        const unsigned long selTi=selVt?*(unsigned int*)(selVt-4):0;
        const unsigned long svcTi=svcVt?*(unsigned int*)(svcVt-4):0;
        const unsigned long btnTi=btnVt?*(unsigned int*)(btnVt-4):0;

        long selEnd=-1;
        const long selBase=selTi?oeBaseOffset(maps,n,selTi,"25CHmiSelectionActivityBase",0,0,-1,&selEnd):-1;
        const long selProv=selTi?oeBaseOffset(maps,n,selTi,"43IDevOnlineEntertainmentProvisioningListener",0,0,-1,NULL):-1;
        const long selConn=selTi?oeBaseOffset(maps,n,selTi,"28IDevConnectionMasterListener",0,0,-1,NULL):-1;
        const long selCtx=selTi?oeBaseOffset(maps,n,selTi,"18CHmiContextWrapper",0,0,-1,NULL):-1;
        long svcBsp=svcTi?oeBaseOffset(maps,n,svcTi,"26CBestStateProviderAbstract",0,0,-1,NULL):-1;
        if(svcBsp<0&&svcTi) svcBsp=oeBaseOffset(maps,n,svcTi,"18IBestStateProvider",0,0,-1,NULL);
        const long svcProv=svcTi?oeBaseOffset(maps,n,svcTi,"43IDevOnlineEntertainmentProvisioningListener",0,0,-1,NULL):-1;
        const long svcCtx=svcTi?oeBaseOffset(maps,n,svcTi,"18CHmiContextWrapper",0,0,-1,NULL):-1;

        int addSites=0,rmSites=0;
        const int idAdd=oeCmdIdByTrace(maps,n,"[CMultimediaActivitySelection::%s] OE provisioned -> "
                                       "addMainTableState(%d, [StateId] %d) and setRowVisible(%d)",&addSites);
        const int idRm=oeCmdIdByTrace(maps,n,"[CMultimediaActivitySelection::%s] OE NOT provisioned -> "
                                      "removeMainTableState(%d) and setRowVisible(%d)",&rmSites);
        const int cmdId=(idAdd>=0&&idAdd==idRm)?idAdd:-1;

        // Resolve CMultimediaActivitySelection::getCommandIdForCurrentAudioSource() vtable slot (slot 66, +0x108)
        // from CHmiActivityEntertainmentSelection::updateSelectionMark's first `call *disp32(%eax)` (ff 90 <disp32>).
        int audioCmdSlot=-1;
        const unsigned long sUpdSel=oeFindStr(maps,n,"[CHmiActivityEntertainmentSelection::%s] %s: "
                                              "Command id from audio is %d, last opened main state [StateId] %d");
        const unsigned long updSel=sUpdSel?oeFuncByPushRef(maps,n,sUpdSel):0;
        if(oeIsFunc(updSel)&&oeInMaps(maps,n,updSel+63,1)){
            const unsigned char* p=(const unsigned char*)updSel;
            for(int k=0;k<56;++k){
                if(p[k]==0xff&&p[k+1]==0x90){
                    const unsigned int disp=*(const unsigned int*)(p+k+2);
                    if((disp&3)==0&&disp>=0x80&&disp<0x200){ audioCmdSlot=(int)(disp>>2); break; }
                }
            }
        }

        if(oeIsFunc(add)&&oeIsFunc(rowVis)&&oeIsFunc(rowVisCmd)&&oeIsFunc(setVal)&&
           selVt&&svcVt&&btnVt&&selBase>=0&&selEnd>selBase&&selProv>=0&&
           svcBsp>=0&&svcProv>=0&&svcCtx>=0&&cmdId>=0){
            g_oeSelVt=selVt; g_oeSelTi=selTi;
            g_oeSvcVt=svcVt; g_oeSvcTi=svcTi;
            g_oeBtnVt=btnVt; g_oeBtnTi=btnTi;
            g_oeAppMgrVt=appMgrVt;
            g_oeAdd=add; g_oeRowVis=rowVis; g_oeRowVisCmd=rowVisCmd; g_oeSetVal=setVal;
            g_oeSelBase=selBase; g_oeSelEnd=selEnd; g_oeSelProvOff=selProv;
            g_oeSelConnOff=selConn; g_oeSelCtxOff=selCtx;
            g_oeSvcBspOff=svcBsp; g_oeSvcProvOff=svcProv; g_oeSvcCtxOff=svcCtx;
            g_oeCmdId=cmdId;
            g_oeAudioCmdSlot=audioCmdSlot;
            ok=1;
        }
        snprintf(msg,sizeof msg,"oe resolve: selVt=0x%lx svcVt=0x%lx btnVt=0x%lx appMgrVt=0x%lx add=0x%lx setVal=0x%lx cmd=%d audioSlot=%d -> %s (%lld ms)",
                 selVt,svcVt,btnVt,appMgrVt,add,setVal,cmdId,audioCmdSlot,ok?"OK":"FAIL",now_ms()-t0);
        plog(msg,0);
        snprintf(msg,sizeof msg,"oe offsets: selBase=+0x%lx..+0x%lx selProv=+0x%lx selConn=+0x%lx selCtx=+0x%lx svcBsp=+0x%lx svcProv=+0x%lx svcCtx=+0x%lx",
                 selBase,selEnd,selProv,selConn,selCtx,svcBsp,svcProv,svcCtx);
        plog(msg,0);
    } else {
        plog("oe resolve: fault during resolution",0);
    }
    sigaction(SIGSEGV,&old,NULL);
    return ok;
}

// SHmiResourceHandle returned by value from IHmiResourceProvider::getTextHandle (i386 SysV ABI: hidden sret + ret $4)
struct OeResHandle { uint32_t raw; };

// Walk THmiMap<uint32_t, uint32_t> binary search tree (CRemoteApplicationIds + 128) for key -> value.
static unsigned long oeBstLookup(const OeMap* m,int n,unsigned long root,unsigned long key){
    unsigned long cur=root;
    for(int steps=0;cur&&steps<128;++steps){
        if(!oeInMaps(m,n,cur,0)||!oeInMaps(m,n,cur+19,0))return 0;
        const unsigned long k=*(volatile unsigned int*)(cur+12);
        if(k==key) return *(volatile unsigned int*)(cur+16);
        cur=*(volatile unsigned int*)(cur+(key<k?0:4));
    }
    return 0;
}

// Read ASCII subset of a UTF-16 CHmiString (len at +20, cap at +24, inline/ptr buffer at +4) into `out`.
static int oeReadHmiString(const OeMap* m,int n,unsigned long sObj,char* out,size_t cap){
    if(!cap)return 0;
    out[0]=0;
    if(!oeInMaps(m,n,sObj,0)||!oeInMaps(m,n,sObj+27,0))return 0;
    const unsigned long len=*(volatile unsigned int*)(sObj+20);
    const unsigned long scap=*(volatile unsigned int*)(sObj+24);
    if(len==0||len>256)return 0;
    const unsigned long buf=(scap>7)?*(volatile unsigned int*)(sObj+4):(sObj+4);
    if(!oeInMaps(m,n,buf,0)||!oeInMaps(m,n,buf+2*len-1,0))return 0;
    size_t j=0;
    for(unsigned long i=0;i<len&&j+1<cap;++i){
        const unsigned short ch=*(volatile unsigned short*)(buf+2*i);
        out[j++]=(ch>=32&&ch<127)?(char)ch:'?';
    }
    out[j]=0;
    return (int)j;
}

// Resolve our plugin's hold page global HmiId (remote id kHoldState = 13) and SHmiResourceHandles for our title texts
// (Any / Apple CarPlay) by locating our integrated CAbstractEntryButton on the heap.
static void oeResolvePluginIdsLocked(){
    if(g_oeHoldHmiId&&g_oeTitleHandles[0])return;
    if(!g_oeBtnVt)return;
    static OeMap maps[1024];
    const int nmaps=oeMaps(maps,1024); if(!nmaps)return;
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_oeJump,1)==0){
        const unsigned int btnVt=(unsigned int)g_oeBtnVt;
        for(int m=0;m<nmaps&&!(g_oeHoldHmiId&&g_oeTitleHandles[0]);++m){
            if(!maps[m].w||maps[m].end-maps[m].start<0x80)continue;
            const unsigned int* cur=(const unsigned int*)(unsigned long)maps[m].start;
            const unsigned int* end=(const unsigned int*)(unsigned long)((maps[m].end-0x80+4)&~3ULL);
            for(;cur<end&&!(g_oeHoldHmiId&&g_oeTitleHandles[0]);++cur){
                if(*cur!=btnVt)continue;
                const unsigned long p=(unsigned long)cur;
                // Secondary vtable at +4 must share CAbstractEntryButton's type_info with offset-to-top == -4
                const unsigned long v2=*(volatile unsigned int*)(p+4);
                if(!oeInRodata(maps,nmaps,v2)||!oeInRodata(maps,nmaps,v2-8))continue;
                if(*(unsigned int*)(v2-4)!=g_oeBtnTi||*(int*)(v2-8)!=-4)continue;

                const unsigned long btn=(unsigned long)p;
                // btn->vt[23] (+92): getApplication(); app->vt[30] (+120): getRemoteApplication()
                const unsigned long app=((unsigned long(*)(unsigned long))(*(unsigned int*)(g_oeBtnVt+92)))(btn);
                if(!app||!oeInMaps(maps,nmaps,app,0))continue;
                const unsigned long appVt=*(volatile unsigned int*)app;
                if(!oeInRodata(maps,nmaps,appVt)||!oeInRodata(maps,nmaps,appVt+123))continue;
                const unsigned long appDesc=((unsigned long(*)(unsigned long))(*(unsigned int*)(appVt+120)))(app);
                if(!appDesc||!oeInMaps(maps,nmaps,appDesc,0)||!oeInMaps(maps,nmaps,appDesc+155,0))continue;
                const unsigned long descVt=*(volatile unsigned int*)appDesc;
                if(!oeInRodata(maps,nmaps,descVt)||!oeInRodata(maps,nmaps,descVt+15))continue;
                const unsigned long nameStr=((unsigned long(*)(unsigned long))(*(unsigned int*)(descVt+12)))(appDesc);
                char appName[64];
                if(!oeReadHmiString(maps,nmaps,nameStr,appName,sizeof appName))continue;
                if(!strstr(appName,"NbtAndroidAuto"))continue;

                // CRemoteApplicationIds is at *(appDesc + 152); its +128 BST maps remoteId -> global HmiId
                const unsigned long remIds=*(volatile unsigned int*)(appDesc+152);
                if(remIds&&oeInMaps(maps,nmaps,remIds+128,0)&&!g_oeHoldHmiId){
                    const unsigned long root=*(volatile unsigned int*)(remIds+128);
                    const unsigned long hmiId=oeBstLookup(maps,nmaps,root,kHoldState);
                    if(hmiId){
                        g_oeHoldHmiId=hmiId;
                        char msg[160];
                        snprintf(msg,sizeof msg,"oe plugin: app='%s' hold state %u -> HmiId %lu",appName,kHoldState,hmiId);
                        plog(msg,0);
                    }
                }
                // btn->vt[24] (+96): getResourceProvider(); prov->vt[7] (+28): getTextHandle(textId, 1)
                if(!g_oeTitleHandles[0]){
                    const unsigned long prov=((unsigned long(*)(unsigned long))(*(unsigned int*)(g_oeBtnVt+96)))(btn);
                    if(prov&&oeInMaps(maps,nmaps,prov,0)){
                        const unsigned long provVt=*(volatile unsigned int*)prov;
                        if(oeInRodata(maps,nmaps,provVt)&&oeInRodata(maps,nmaps,provVt+31)){
                            typedef OeResHandle (*GetTextHandleFn)(unsigned long,unsigned,int);
                            const GetTextHandleFn fn=*(const GetTextHandleFn*)(provVt+28);
                            static const unsigned kTitleIds[2]={kTxtTitleAny,kTxtTitleCarPlay};
                            for(int k=0;k<2;++k){
                                const OeResHandle h=fn(prov,kTitleIds[k],1);
                                if(((h.raw>>24)&0xff)==0x20) g_oeTitleHandles[k]=h.raw;
                            }
                            if(g_oeTitleHandles[0]){
                                char msg[192];
                                snprintf(msg,sizeof msg,"oe plugin: title handles any=0x%08lx carplay=0x%08lx",
                                         g_oeTitleHandles[0],g_oeTitleHandles[1]);
                                plog(msg,0);
                            }
                        }
                    }
                }
            }
        }
    } else {
        plog("oe plugin: fault while resolving plugin ids",0);
    }
    sigaction(SIGSEGV,&old,NULL);
}

// Change the OE row's title cell in Multimedia's table model Q using CHmiGfxVariant + setValue to point at our
// plugin's SHmiResourceHandle for Any ("CarPlay") or Apple CarPlay.
static void oeApplyRowLabelLocked(int kind){
    const int k=kind==1?1:0;
    const volatile int applied=g_oeTitleHandles[k]?k:0;
    const unsigned long want=g_oeTitleHandles[applied];
    if(applied==g_oeAppliedTitleKind||!g_oeModelQ||!g_oeSetVal||!want||g_oeCmdId<0)return;
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_oeJump,1)==0){
        const unsigned long qVt=*(volatile unsigned int*)g_oeModelQ;
        // Q->vt[8] (+32) = getIndexForCommandID(Q, cmdId); Q->vt[17] (+68) = getColCount(Q); Q->vt[3] (+12) = getValue
        const int idx=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+32)))(g_oeModelQ,g_oeCmdId);
        if(idx>=0){
            const unsigned cols=((unsigned(*)(unsigned long))(*(unsigned int*)(qVt+68)))(g_oeModelQ);
            for(unsigned c=0;c<cols&&c<16;++c){
                unsigned long* cellPtr=((unsigned long*(*)(unsigned long,int,unsigned))(*(unsigned int*)(qVt+12)))(g_oeModelQ,idx,c);
                if(!cellPtr||!*cellPtr)continue;
                unsigned long* var=(unsigned long*)(*cellPtr);
                unsigned long* ft=(unsigned long*)var[0];
                if(!ft||!ft[4])continue;
                const char* tname=*(const char**)(ft[4]+4);
                if(!tname||strcmp(tname,"18SHmiResourceHandle")!=0)continue;
                const unsigned long curHandle=var[1];
                if(((curHandle>>24)&0xff)!=0x20)continue;   // 0x20 = eTypeString (skip image/icon columns)
                unsigned long newVar[3]={ (unsigned long)ft, want, 0 };
                ((void(*)(unsigned long,unsigned,unsigned,unsigned long*,int,int))g_oeSetVal)(g_oeModelQ,(unsigned)idx,c,newVar,1,0);
                g_oeAppliedTitleKind=applied;
                char msg[160];
                snprintf(msg,sizeof msg,"oe label: row %d col %u kind=%d handle 0x%08lx -> 0x%08lx (setValue=0x%lx)",
                         idx,c,applied,curHandle,want,g_oeSetVal);
                plog(msg,0);
                break;
            }
        }
    } else {
        plog("oe label: fault during setValue",0);
    }
    sigaction(SIGSEGV,&old,NULL);
}

// Deferred registration + row label update (runs once integration has assigned our hold state's global HmiId).
static void oeEnsureDeferredLocked(){
    if(!g_oeHooked)return;
    oeResolvePluginIdsLocked();
    if(!g_oeRegistered&&g_oeHoldHmiId&&g_oeSelObj&&g_oeAdd&&g_oeCmdId>=0){
        ((void(*)(unsigned long,int,unsigned long,int))g_oeAdd)(g_oeSelObj+(unsigned long)g_oeSelBase,g_oeCmdId,g_oeHoldHmiId,0);
        if(g_oeModelQ&&g_oeRowVisCmd)
            ((void(*)(unsigned long,int,int))g_oeRowVisCmd)(g_oeModelQ,g_oeCmdId,1);
        g_oeRegistered=true;
        char msg[160];
        snprintf(msg,sizeof msg,"oe register: addMainTableState(cmd=%d, HmiId=%lu) + row visible",g_oeCmdId,g_oeHoldHmiId);
        plog(msg,0);
    }
    const int kind=g_phoneKind==1?1:0;
    const int useKind=g_oeTitleHandles[kind]?kind:0;
    if(g_oeAppliedTitleKind!=useKind&&g_oeTitleHandles[useKind])
        oeApplyRowLabelLocked(useKind);
}

static void oeProcessLeaveBack(Entry* e){
    if(!g_oeLeaveBack||!e||e->stopping||!e->app)return;
    g_oeLeaveBack=0;
    if(e->holdFocused()){
        static bmw::Parcel* off=new bmw::Parcel(false);
        e->app->setProperty(kHoldState,kTuiFullscreenProperty,*off);   // full screen keeps BACK from iDrive
        g_backKeyAtMs=now_ms()+300;
    } else {
        g_backKeyAtMs=now_ms();
    }
    e->showUntilMs=0;
    plog("oe hook: MEDIA while on hold page -> normal view + BACK to iDrive",0);
}

// Sync Multimedia's table model Q checkmark on HmiMain3D's own tHMI_Main thread whenever CDevConnectionMaster
// notifies CMultimediaActivitySelection (IDevConnectionMasterListener::onAudioSourceConnected / Disconnected).
// - HmiMain3D's own updateSelectionMark() skips Q->setRowSelected() whenever Multimedia's lastMainState is a media
//   source (e.g. Music collection), relying on mainStateChanged() which never sees our app 16 (CarSharing) hold page.
// - Running on tHMI_Main on actual audio-source changes has zero polling lag, never races with mainStateChanged() when
//   clicking Music collection before MOST leaves F3, ticks CarPlay/AA (cmdId 4) only while F3 is active, and always
//   re-ticks Music collection / CD/DVD / External devices when audio switches back to them (so BACK shows them ticked).
static void oeHookOnConnSync(void* selfSel,const char* why){
    g_oeSrcChangeMs=now_ms();
    if(!selfSel||!g_oeModelQ||g_oeCmdId<0||!g_oeGetAudioCmdFn)return;
    const int audioCmd=((int(*)(void*))g_oeGetAudioCmdFn)(selfSel);
    bool isMM=false;
    if(g_oeSelCtxOff>=0&&g_oeGetAudioDevFn&&g_oeGetActiveSrcFn&&g_oeIsMmSrcFn){
        void* const dev=((void*(*)(unsigned long))g_oeGetAudioDevFn)((unsigned long)selfSel+(unsigned long)g_oeSelCtxOff);
        if(dev){
            const int src=((int(*)(void*,int))g_oeGetActiveSrcFn)(dev,0);
            isMM=(((unsigned char(*)(void*,int))g_oeIsMmSrcFn)(dev,src)!=0);
        }
    } else {
        isMM=(audioCmd==g_oeCmdId)?Entry::onAaSource():(audioCmd>0);
    }
    const unsigned long qVt=*(volatile unsigned int*)g_oeModelQ;
    typedef void (*SetSelFn)(unsigned long,int,bool);
    const SetSelFn setSel=*(const SetSelFn*)(qVt+0x54);
    if(isMM&&audioCmd>0){
        const int targetIdx=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+0x20)))(g_oeModelQ,audioCmd);
        if(targetIdx>=0){
            const int rows=((int(*)(unsigned long))(*(unsigned int*)(qVt+0x40)))(g_oeModelQ);
            for(int r=0;r<rows&&r<64;++r){
                const int cmd=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+0x1c)))(g_oeModelQ,r);
                if(cmd==100||cmd==101)continue;   // skip Sound / Tone (matches updateSelectionMark)
                setSel(g_oeModelQ,r,r==targetIdx);
            }
        }
    } else if(audioCmd==g_oeCmdId){
        const int oeIdx=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+0x20)))(g_oeModelQ,g_oeCmdId);
        if(oeIdx>=0) setSel(g_oeModelQ,oeIdx,false);
    }
    char msg[128];
    snprintf(msg,sizeof msg,"oe checkmark (%s): isMM=%d audioCmd=%d",why,isMM?1:0,audioCmd);
    plog(msg,0);
}
static void oeHookOnConn0(void* selfSel){
    if(g_oeOrigOnConn0) ((void(*)(void*))g_oeOrigOnConn0)(selfSel);
    oeHookOnConnSync(selfSel,"conn");
}
static void oeHookOnConn0Thunk(void* selfConn){
    oeHookOnConn0((char*)selfConn-g_oeSelConnOff);
}
static void oeHookOnConn1(void* selfSel){
    if(g_oeOrigOnConn1) ((void(*)(void*))g_oeOrigOnConn1)(selfSel);
    oeHookOnConnSync(selfSel,"disc");
}
static void oeHookOnConn1Thunk(void* selfConn){
    oeHookOnConn1((char*)selfConn-g_oeSelConnOff);
}

// --- Replacement virtual methods for CMultimediaOEService, CMultimediaActivitySelection & CHmiApplicationManager ------
// Hook CHmiApplicationManager::activateMacroApplication(int macroApp, bool open) (slot 6) so that if our hold page
// (CarPlay) was on screen when PDC / SideView / NightVision opened, closing it always returns directly
// to our hold page regardless of which audio source is active. All other screens keep stock BMW behavior.
// Note: on close (open == false), CMacroKeysController already verifies PDC is active (curApp == 10 or state 0x8cab)
// before calling activateMacroApplication, and curApp is not always 10 when state 0x8cab is active, so we do NOT gate
// close on inMacro.
static void oeHookActivateMacroApplication(void* self,int macroApp,bool open){
    const int curApp=g_oeOrigGetActiveApp?((int(*)(void*))g_oeOrigGetActiveApp)(self):-1;
    const bool inMacro=(curApp==10||curApp==11||curApp==12);
    if(open){
        if(!inMacro){
            g_oeMacroSavedHold=entry.holdFocused()?1:0;
            char msg[160];
            snprintf(msg,sizeof msg,"oe hook: activateMacroApplication(app=%d, open=1) curApp=%d holdFocused=%d",
                     macroApp,curApp,g_oeMacroSavedHold);
            plog(msg,0);
        }
        // the park display can open before CDS says R (car 2026-12-13: 0.37 s): the picture goes now, not with the gear,
        // so the camera's picture never starts under ours (pdc_state.hpp, docs/DECODER.md "Reverse and the head unit
        // reset"); PDCStatus 1 from the car follows and changes nothing more
        if(parkDisplayOpening(macroApp,open)){
            if(!g_pdcActive)pdcFile(1);
            pdcOn("parking assistant: iDrive opens its display, picture hidden at once, CarPlay was on screen");
        }
        if(g_oeOrigActivateMacroApp)
            ((void(*)(void*,int,bool))g_oeOrigActivateMacroApp)(self,macroApp,open);
        return;
    }
    const bool returnToHold=(g_oeMacroSavedHold!=0);
    g_oeMacroSavedHold=0;
    {
        char msg[160];
        snprintf(msg,sizeof msg,"oe hook: activateMacroApplication(app=%d, open=0) curApp=%d savedHold=%d",
                 macroApp,curApp,returnToHold?1:0);
        plog(msg,0);
    }
    if(returnToHold){
        pthread_mutex_lock(&g_oeMu);
        oeEnsureDeferredLocked();
        const unsigned long holdId=g_oeHoldHmiId;
        const unsigned long svcObj=g_oeSvcObj;
        const long ctxOff=g_oeSvcCtxOff;
        pthread_mutex_unlock(&g_oeMu);
        if(holdId&&svcObj&&ctxOff>=0){
            g_pdcActive=false;
            g_pdcFromAa=false;
            g_pdcBack=false;
            g_pdcReturnUntil=0;
            const unsigned long ctx=svcObj+(unsigned long)ctxOff;
            const unsigned long ctxVt=*(unsigned int*)ctx;
            void* const sm=((void*(*)(unsigned long,int))(*(unsigned int*)(ctxVt+16)))(ctx,10);
            if(sm){
                const unsigned long smVt=*(unsigned int*)sm;
                ((void(*)(void*,unsigned long))(*(unsigned int*)(smVt+52)))(sm,holdId);
                plog("oe hook: PDC close -> switched directly to hold HmiId",(int)holdId);
                return;
            }
        }
    }
    if(g_oeOrigActivateMacroApp)
        ((void(*)(void*,int,bool))g_oeOrigActivateMacroApp)(self,macroApp,open);
}

static void oeHookRequestBestState(void* self,unsigned /*userParam*/,int requestFocus,int forceStateChange){
    // Pressing MEDIA while already on our hold page (CarPlay / AA) invokes requestBestState(..., force=1) because
    // HmiMain3D sees f3 as the active audio source. Re-opening holdId would leave us on the TerminalUI screen while
    // nbt_knob has hidden the picture; instead exit fullscreen and send BACK in iDrive to return to Multimedia.
    // Ignore non-MEDIA row clicks (force=0, which HmiMain3D can fire twice ~5 ms apart), focus transitions that just
    // happened (<600 ms, e.g. PDC return), and MEDIA presses redirected to the phone (fresh kRedirect).
    if(entry.holdFocused()){
        const long long now=now_ms();
        if(!forceStateChange||now-entry.lastFocusMs<600){
            plog("oe hook: requestBestState while hold focused (non-MEDIA/recent), ignored",forceStateChange?1:0);
            return;
        }
        // Switching audio from Radio/HDD to F3 while already on CarPlay / AA makes HmiMain3D invoke
        // requestBestState(..., force=1) ~4 ms after onAudioSourceConnected(F3); do not mistake that for a MEDIA press.
        if(now-g_oeSrcChangeMs<1500){
            plog("oe hook: requestBestState while hold focused (audio source just changed), ignored",(int)(now-g_oeSrcChangeMs));
            return;
        }
        struct stat st;
        const bool redirected=(stat(kRedirect,&st)==0&&time(0)-st.st_mtime<=3);
        if(redirected){
            plog("oe hook: requestBestState while hold focused (redirected MEDIA), ignored",0);
            return;
        }
        if(now-g_oeLeaveBackAtMs>=1000){
            g_oeLeaveBackAtMs=now;
            g_oeLeaveBack=1;
            plog("oe hook: MEDIA while hold focused -> BACK to Multimedia",1);
        }
        return;
    }

    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    const unsigned long selObj=g_oeSelObj;
    const unsigned long addFn=g_oeAdd;
    const long selBase=g_oeSelBase;
    const long ctxOff=g_oeSvcCtxOff;
    const int cmdId=g_oeCmdId;
    pthread_mutex_unlock(&g_oeMu);

    char msg[160];
    snprintf(msg,sizeof msg,"oe hook: requestBestState(focus=%d, force=%d) -> HmiId %lu",
             requestFocus?1:0,forceStateChange?1:0,holdId);
    plog(msg,0);
    if(!holdId)return;
    if(selObj&&addFn&&selBase>=0&&cmdId>=0)
        ((void(*)(unsigned long,int,unsigned long,int))addFn)(selObj+(unsigned long)selBase,cmdId,holdId,0);
    // Navigate via IHmiStateManager, identical to CEntertainmentOEServiceAbstract::requestBestState:
    //   sm = (self + ctxOff)->vt[4](10);
    //   force ? sm->vt[13](holdId) : sm->vt[11](holdId, requestFocus);
    if(self&&ctxOff>=0){
        const unsigned long ctx=(unsigned long)self+(unsigned long)ctxOff;
        const unsigned long ctxVt=*(unsigned int*)ctx;
        void* const sm=((void*(*)(unsigned long,int))(*(unsigned int*)(ctxVt+16)))(ctx,10);
        if(sm){
            const unsigned long smVt=*(unsigned int*)sm;
            if(forceStateChange)
                ((void(*)(void*,unsigned long))(*(unsigned int*)(smVt+52)))(sm,holdId);
            else
                ((void(*)(void*,unsigned long,int))(*(unsigned int*)(smVt+44)))(sm,holdId,requestFocus?1:0);
        }
    }
}
static void oeHookRequestBestStateBsp(void* selfBsp,unsigned userParam,int requestFocus,int forceStateChange){
    oeHookRequestBestState((char*)selfBsp-g_oeSvcBspOff,userParam,requestFocus,forceStateChange);
}
static unsigned long oeHookGetBestState(void* selfBsp,unsigned userParam,int ignoreZone,int trace){
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    pthread_mutex_unlock(&g_oeMu);
    if(holdId)return holdId;
    if(g_oeOrigGetBestState)
        return ((unsigned long(*)(void*,unsigned,int,int))g_oeOrigGetBestState)(selfBsp,userParam,ignoreZone,trace);
    return 0;
}
static unsigned long oeHookGetBestStateImpl(void* self,unsigned userParam){
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    pthread_mutex_unlock(&g_oeMu);
    if(holdId)return holdId;
    if(g_oeOrigGetBestStateImpl)
        return ((unsigned long(*)(void*,unsigned))g_oeOrigGetBestStateImpl)(self,userParam);
    return 0;
}
static unsigned long oeHookGetBestStateImplBsp(void* selfBsp,unsigned userParam){
    return oeHookGetBestStateImpl((char*)selfBsp-g_oeSvcBspOff,userParam);
}
static void oeHookSvcProvChanged(void*){
    plog("oe hook: CMultimediaOEService::onProvisioningChanged suppressed",0);
}
static void oeHookSvcProvChangedThunk(void* selfProv){
    oeHookSvcProvChanged((char*)selfProv-g_oeSvcProvOff);
}
static void oeHookSelProvChanged(void*){
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    const unsigned long selObj=g_oeSelObj;
    const unsigned long modelQ=g_oeModelQ;
    const unsigned long addFn=g_oeAdd;
    const unsigned long visCmd=g_oeRowVisCmd;
    const long selBase=g_oeSelBase;
    const int cmdId=g_oeCmdId;
    pthread_mutex_unlock(&g_oeMu);

    plog("oe hook: CMultimediaActivitySelection::onProvisioningChanged -> provisioned branch",0);
    if(selObj&&addFn&&selBase>=0&&cmdId>=0&&holdId)
        ((void(*)(unsigned long,int,unsigned long,int))addFn)(selObj+(unsigned long)selBase,cmdId,holdId,0);
    if(modelQ&&visCmd&&cmdId>=0)
        ((void(*)(unsigned long,int,int))visCmd)(modelQ,cmdId,1);
}
static void oeHookSelProvChangedThunk(void* selfProv){
    oeHookSelProvChanged((char*)selfProv-g_oeSelProvOff);
}

// Hook live CHmiApplicationManager singleton (Meyers singleton in .bss, initialized via `movl $vt, addr` = c7 05 addr vt)
// so activateMacroApplication returns to our hold page after PDC when CarPlay was on screen.
// Safe to call under g_oeMu + SIGSEGV guard.
static void oeHookAppMgrLocked(const OeMap* maps,int nmaps){
    if(g_oeAppMgrHooked||!g_oeAppMgrVt)return;
    const unsigned int wantVt=(unsigned int)g_oeAppMgrVt;
    unsigned long mgrObj=0; int hits=0;
    for(int pass=0;pass<2&&hits==0;++pass){
        for(int m=0;m<nmaps;++m){
            if(!maps[m].x)continue;
            const int mainImg=(maps[m].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned char* s=(const unsigned char*)(unsigned long)maps[m].start;
            const unsigned char* e=(const unsigned char*)(unsigned long)maps[m].end;
            const unsigned char* p=s;
            while(p+10<=e){
                const unsigned char* hit=(const unsigned char*)memchr(p,0xc7,(size_t)(e-10-p+1));
                if(!hit)break;
                if(hit[1]==0x05&&*(const unsigned int*)(hit+6)==wantVt){
                    const unsigned long addr=*(const unsigned int*)(hit+2);
                    if(addr!=mgrObj){ mgrObj=addr; ++hits; }
                }
                p=hit+1;
            }
        }
    }
    char msg[160];
    if(hits!=1||!mgrObj){
        snprintf(msg,sizeof msg,"oe appMgr: %d singleton site(s) for vt=0x%lx",hits,g_oeAppMgrVt);
        plog(msg,0);
        return;
    }
    int writable=0;
    for(int m=0;m<nmaps;++m){
        if(maps[m].w&&mgrObj>=maps[m].start&&mgrObj+0x20<=maps[m].end){ writable=1; break; }
    }
    if(!writable||*(volatile unsigned int*)mgrObj!=(unsigned int)g_oeAppMgrVt){
        snprintf(msg,sizeof msg,"oe appMgr: singleton 0x%lx not ready (w=%d cur=0x%x)",
                 mgrObj,writable,writable?*(volatile unsigned int*)mgrObj:0u);
        plog(msg,0);
        return;
    }
    const int nMgr=oeCopyVtable(maps,nmaps,g_oeAppMgrVt,g_oeAppMgrVtNew,16);
    if(nMgr<7){
        snprintf(msg,sizeof msg,"oe appMgr: unexpected vtable size %d",nMgr);
        plog(msg,0);
        return;
    }
    g_oeOrigGetActiveApp=g_oeAppMgrVtNew[2+3];
    g_oeOrigActivateMacroApp=g_oeAppMgrVtNew[2+6];
    g_oeAppMgrVtNew[2+6]=(unsigned long)&oeHookActivateMacroApplication;
    g_oeAppMgrObj=mgrObj;
    g_oeAppMgrVtOrig=g_oeAppMgrVt;
    *(volatile unsigned int*)mgrObj=(unsigned int)(unsigned long)&g_oeAppMgrVtNew[2];
    g_oeAppMgrHooked=true;
    snprintf(msg,sizeof msg,"oe appMgr: hooked obj=0x%lx (slots=%d, getActive=0x%lx, activateMacro=0x%lx)",
             mgrObj,nMgr,g_oeOrigGetActiveApp,g_oeOrigActivateMacroApp);
    plog(msg,0);
}

// Find live CMultimediaActivitySelection & CMultimediaOEService on the heap, swap their vtable pointers to our .data
// vtables, and show the OE row immediately. Safe to retry until both objects exist.
static void oeTakeoverAttempt(){
    pthread_mutex_lock(&g_oeMu);
    if(g_oeHooked&&(!g_oeAppMgrVt||g_oeAppMgrHooked)){ pthread_mutex_unlock(&g_oeMu); return; }
    const long long t0=now_ms();
    if(!oeResolve()){ pthread_mutex_unlock(&g_oeMu); return; }
    static OeMap maps[1024];
    const int nmaps=oeMaps(maps,1024);
    if(!nmaps){ pthread_mutex_unlock(&g_oeMu); return; }
    char msg[240];
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_oeJump,1)==0){
        if(!g_oeAppMgrHooked&&g_oeAppMgrVt) oeHookAppMgrLocked(maps,nmaps);
        unsigned long selObj=0,svcObj=0;
        const unsigned long selNeed=(unsigned long)(g_oeSelProvOff+4>g_oeSelEnd?g_oeSelProvOff+4:g_oeSelEnd);
        const unsigned long svcNeed=(unsigned long)(g_oeSvcProvOff+4>g_oeSvcBspOff+4?g_oeSvcProvOff+4:g_oeSvcBspOff+4);
        const unsigned int selVt=(unsigned int)g_oeSelVt;
        const unsigned int svcVt=(unsigned int)g_oeSvcVt;
        for(int m=0;m<nmaps&&!g_oeHooked&&(!selObj||!svcObj);++m){
            if(!maps[m].w)continue;
            const unsigned int* cur=(const unsigned int*)(unsigned long)maps[m].start;
            const unsigned int* end=(const unsigned int*)(unsigned long)(maps[m].end&~3ULL);
            for(;cur<end&&(!selObj||!svcObj);++cur){
                const unsigned int w=*cur;
                if(w!=selVt&&w!=svcVt)continue;
                const unsigned long long p=(unsigned long long)(unsigned long)cur;
                if(!selObj&&w==selVt&&p+selNeed<=maps[m].end){
                    const unsigned long vBase=*(volatile unsigned int*)(p+(unsigned long)g_oeSelBase);
                    const unsigned long vProv=*(volatile unsigned int*)(p+(unsigned long)g_oeSelProvOff);
                    if(oeInRodata(maps,nmaps,vBase)&&oeInRodata(maps,nmaps,vBase-8)&&
                       *(unsigned int*)(vBase-4)==g_oeSelTi&&*(int*)(vBase-8)==-(int)g_oeSelBase&&
                       oeInRodata(maps,nmaps,vProv)&&oeInRodata(maps,nmaps,vProv-8)&&
                       *(unsigned int*)(vProv-4)==g_oeSelTi&&*(int*)(vProv-8)==-(int)g_oeSelProvOff){
                        selObj=(unsigned long)p;
                    }
                } else if(!svcObj&&w==svcVt&&p+svcNeed<=maps[m].end){
                    const unsigned long vBsp=*(volatile unsigned int*)(p+(unsigned long)g_oeSvcBspOff);
                    const unsigned long vProv=*(volatile unsigned int*)(p+(unsigned long)g_oeSvcProvOff);
                    if(oeInRodata(maps,nmaps,vBsp)&&oeInRodata(maps,nmaps,vBsp-8)&&
                       *(unsigned int*)(vBsp-4)==g_oeSvcTi&&*(int*)(vBsp-8)==-(int)g_oeSvcBspOff&&
                       oeInRodata(maps,nmaps,vProv)&&oeInRodata(maps,nmaps,vProv-8)&&
                       *(unsigned int*)(vProv-4)==g_oeSvcTi&&*(int*)(vProv-8)==-(int)g_oeSvcProvOff){
                        svcObj=(unsigned long)p;
                    }
                }
            }
        }
        if(!g_oeHooked){
            snprintf(msg,sizeof msg,"oe takeover: selObj=0x%lx svcObj=0x%lx",selObj,svcObj);
            plog(msg,0);
        }
        if(!g_oeHooked&&selObj&&svcObj){
            // Locate Multimedia list widget P and its CHmiDefaultTableModel Q inside CHmiSelectionActivityBase
            static const int kWindow=64;
            unsigned long Q=0; long pAt=-1,qAt=-1; int pHits=0;
            for(long o=g_oeSelBase;o<g_oeSelEnd;o+=4){
                const unsigned long x=*(volatile unsigned int*)(selObj+(unsigned long)o);
                const unsigned long xti=oeClassTi(maps,nmaps,x);
                if(!xti||oeBaseOffset(maps,nmaps,xti,"12CHmiUIObject",0,0,-1,NULL)<0)continue;
                long at=-1;
                const unsigned long y=oeModelIn(maps,nmaps,x,kWindow,&at);
                if(!y)continue;
                ++pHits; Q=y; pAt=o; qAt=at;
            }
            snprintf(msg,sizeof msg,"oe takeover: list P=+0x%lx (%d hit(s)) model Q=0x%lx (P+0x%lx)",pAt,pHits,Q,qAt);
            plog(msg,0);
            if(pHits==1&&Q){
                const unsigned long svcBspOrig=*(volatile unsigned int*)(svcObj+(unsigned long)g_oeSvcBspOff);
                const unsigned long svcProvOrig=*(volatile unsigned int*)(svcObj+(unsigned long)g_oeSvcProvOff);
                const unsigned long selProvOrig=*(volatile unsigned int*)(selObj+(unsigned long)g_oeSelProvOff);
                const unsigned long selConnOrig=(g_oeSelConnOff>=0)?*(volatile unsigned int*)(selObj+(unsigned long)g_oeSelConnOff):0;

                const int nSvc=oeCopyVtable(maps,nmaps,g_oeSvcVt,g_oeSvcVtNew,64);
                const int nSvcBsp=oeCopyVtable(maps,nmaps,svcBspOrig,g_oeSvcBspVtNew,32);
                const int nSvcProv=oeCopyVtable(maps,nmaps,svcProvOrig,g_oeSvcProvVtNew,16);
                const int nSel=oeCopyVtable(maps,nmaps,g_oeSelVt,g_oeSelVtNew,128);
                const int nSelProv=oeCopyVtable(maps,nmaps,selProvOrig,g_oeSelProvVtNew,16);
                const int nSelConn=selConnOrig?oeCopyVtable(maps,nmaps,selConnOrig,g_oeSelConnVtNew,8):0;

                // Match primary slots from secondary thunks (fallback to verified ABI slots 3, 24, 19, 78)
                const int sReq=oeFindSlot(&g_oeSvcVtNew[2],nSvc,oeThunkTarget(maps,nmaps,g_oeSvcBspVtNew[2+3]),3);
                const int sBest=oeFindSlot(&g_oeSvcVtNew[2],nSvc,oeThunkTarget(maps,nmaps,g_oeSvcBspVtNew[2+8]),24);
                const int sSvcProv=oeFindSlot(&g_oeSvcVtNew[2],nSvc,oeThunkTarget(maps,nmaps,g_oeSvcProvVtNew[2+0]),19);
                const int sSelProv=oeFindSlot(&g_oeSelVtNew[2],nSel,oeThunkTarget(maps,nmaps,g_oeSelProvVtNew[2+0]),78);
                const int sSelConn0=(nSelConn>=2)?oeFindSlot(&g_oeSelVtNew[2],nSel,oeThunkTarget(maps,nmaps,g_oeSelConnVtNew[2+0]),-1):-1;
                const int sSelConn1=(nSelConn>=2)?oeFindSlot(&g_oeSelVtNew[2],nSel,oeThunkTarget(maps,nmaps,g_oeSelConnVtNew[2+1]),-1):-1;

                if(nSvc>sBest&&nSvcBsp>8&&nSvcProv>=1&&nSel>sSelProv&&nSelProv>=1&&
                   sReq>=0&&sBest>=0&&sSvcProv>=0&&sSelProv>=0){
                    g_oeOrigGetBestState=g_oeSvcBspVtNew[2+0];
                    g_oeOrigGetBestStateImpl=g_oeSvcVtNew[2+sBest];
                    const int sAudioCmd=(g_oeAudioCmdSlot>=0&&g_oeAudioCmdSlot<nSel)?g_oeAudioCmdSlot:(nSel>66?66:-1);
                    const unsigned long audioFn=(sAudioCmd>=0)?g_oeSelVtNew[2+sAudioCmd]:0;
                    g_oeGetAudioCmdFn=(audioFn&&oeIsFunc(audioFn))?audioFn:0;
                    // Extract first 3 direct calls from getCommandIdForCurrentAudioSource:
                    //   getAudioDev(selObj + selCtxOff), getActiveAudioSource(dev, 0), isMultimediaAudioSource(dev, src)
                    if(g_oeGetAudioCmdFn&&oeInMaps(maps,nmaps,g_oeGetAudioCmdFn+63,1)){
                        unsigned long f[3]={0,0,0}; int fi=0;
                        const unsigned char* cp=(const unsigned char*)g_oeGetAudioCmdFn;
                        for(int k=0;k<58&&fi<3;){
                            if(cp[k]==0xe8){
                                const unsigned long tgt=(unsigned long)(cp+k+5)+(unsigned long)(*(const int*)(cp+k+1));
                                if(oeInMaps(maps,nmaps,tgt,1)&&oeInMaps(maps,nmaps,tgt+2,1)&&oeIsFunc(tgt)){
                                    f[fi++]=tgt; k+=5; continue;
                                }
                            }
                            ++k;
                        }
                        if(fi==3){ g_oeGetAudioDevFn=f[0]; g_oeGetActiveSrcFn=f[1]; g_oeIsMmSrcFn=f[2]; }
                    }

                    // Patch replacement vtables in our .data section
                    g_oeSvcVtNew[2+sReq]=(unsigned long)&oeHookRequestBestState;
                    g_oeSvcVtNew[2+sBest]=(unsigned long)&oeHookGetBestStateImpl;
                    g_oeSvcVtNew[2+sSvcProv]=(unsigned long)&oeHookSvcProvChanged;

                    g_oeSvcBspVtNew[2+0]=(unsigned long)&oeHookGetBestState;
                    g_oeSvcBspVtNew[2+3]=(unsigned long)&oeHookRequestBestStateBsp;
                    g_oeSvcBspVtNew[2+8]=(unsigned long)&oeHookGetBestStateImplBsp;

                    g_oeSvcProvVtNew[2+0]=(unsigned long)&oeHookSvcProvChangedThunk;

                    g_oeSelVtNew[2+sSelProv]=(unsigned long)&oeHookSelProvChanged;
                    g_oeSelProvVtNew[2+0]=(unsigned long)&oeHookSelProvChangedThunk;
                    if(nSelConn>=2&&sSelConn0>=0&&sSelConn1>=0){
                        g_oeOrigOnConn0=g_oeSelVtNew[2+sSelConn0];
                        g_oeOrigOnConn1=g_oeSelVtNew[2+sSelConn1];
                        g_oeSelVtNew[2+sSelConn0]=(unsigned long)&oeHookOnConn0;
                        g_oeSelVtNew[2+sSelConn1]=(unsigned long)&oeHookOnConn1;
                        g_oeSelConnVtNew[2+0]=(unsigned long)&oeHookOnConn0Thunk;
                        g_oeSelConnVtNew[2+1]=(unsigned long)&oeHookOnConn1Thunk;
                        g_oeSelConnVtOrig=selConnOrig;
                    }

                    g_oeSelObj=selObj;
                    g_oeSvcObj=svcObj;
                    g_oeModelQ=Q;
                    g_oeSvcVtOrig=g_oeSvcVt;
                    g_oeSvcBspVtOrig=svcBspOrig;
                    g_oeSvcProvVtOrig=svcProvOrig;
                    g_oeSelVtOrig=g_oeSelVt;
                    g_oeSelProvVtOrig=selProvOrig;

                    // Swap vtable pointers on the live heap objects
                    *(volatile unsigned int*)svcObj=(unsigned int)(unsigned long)&g_oeSvcVtNew[2];
                    *(volatile unsigned int*)(svcObj+(unsigned long)g_oeSvcBspOff)=(unsigned int)(unsigned long)&g_oeSvcBspVtNew[2];
                    *(volatile unsigned int*)(svcObj+(unsigned long)g_oeSvcProvOff)=(unsigned int)(unsigned long)&g_oeSvcProvVtNew[2];
                    *(volatile unsigned int*)selObj=(unsigned int)(unsigned long)&g_oeSelVtNew[2];
                    *(volatile unsigned int*)(selObj+(unsigned long)g_oeSelProvOff)=(unsigned int)(unsigned long)&g_oeSelProvVtNew[2];
                    if(g_oeSelConnVtOrig)
                        *(volatile unsigned int*)(selObj+(unsigned long)g_oeSelConnOff)=(unsigned int)(unsigned long)&g_oeSelConnVtNew[2];
                    g_oeHooked=true;

                    // Show the OE row immediately (command id 4 stays intact for native audio-source tick)
                    ((void(*)(unsigned long,int,int))g_oeRowVisCmd)(Q,g_oeCmdId,1);
                    snprintf(msg,sizeof msg,"oe takeover: vtables swapped (svc=%d bsp=%d prov=%d sel=%d selProv=%d conn=%d slots=%d,%d,%d,%d connSlots=%d,%d audioFn=0x%lx), row visible (%lld ms)",
                             nSvc,nSvcBsp,nSvcProv,nSel,nSelProv,nSelConn,sReq,sBest,sSvcProv,sSelProv,sSelConn0,sSelConn1,g_oeGetAudioCmdFn,now_ms()-t0);
                    plog(msg,0);
                } else {
                    snprintf(msg,sizeof msg,"oe takeover: unexpected vtable sizes (%d,%d,%d,%d,%d) slots (%d,%d,%d,%d)",
                             nSvc,nSvcBsp,nSvcProv,nSel,nSelProv,sReq,sBest,sSvcProv,sSelProv);
                    plog(msg,0);
                }
            }
        }
    } else {
        plog("oe takeover: fault while scanning/swapping",0);
    }
    sigaction(SIGSEGV,&old,NULL);
    pthread_mutex_unlock(&g_oeMu);
}

static void oeRestoreVtables(){
    pthread_mutex_lock(&g_oeMu);
    if(g_oeHooked||g_oeAppMgrHooked){
        struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
        if(sigsetjmp(g_oeJump,1)==0){
            if(g_oeSvcObj&&g_oeSvcVtOrig&&*(volatile unsigned int*)g_oeSvcObj==(unsigned int)(unsigned long)&g_oeSvcVtNew[2])
                *(volatile unsigned int*)g_oeSvcObj=(unsigned int)g_oeSvcVtOrig;
            if(g_oeSvcObj&&g_oeSvcBspOff>=0&&g_oeSvcBspVtOrig&&
               *(volatile unsigned int*)(g_oeSvcObj+(unsigned long)g_oeSvcBspOff)==(unsigned int)(unsigned long)&g_oeSvcBspVtNew[2])
                *(volatile unsigned int*)(g_oeSvcObj+(unsigned long)g_oeSvcBspOff)=(unsigned int)g_oeSvcBspVtOrig;
            if(g_oeSvcObj&&g_oeSvcProvOff>=0&&g_oeSvcProvVtOrig&&
               *(volatile unsigned int*)(g_oeSvcObj+(unsigned long)g_oeSvcProvOff)==(unsigned int)(unsigned long)&g_oeSvcProvVtNew[2])
                *(volatile unsigned int*)(g_oeSvcObj+(unsigned long)g_oeSvcProvOff)=(unsigned int)g_oeSvcProvVtOrig;
            if(g_oeSelObj&&g_oeSelVtOrig&&*(volatile unsigned int*)g_oeSelObj==(unsigned int)(unsigned long)&g_oeSelVtNew[2])
                *(volatile unsigned int*)g_oeSelObj=(unsigned int)g_oeSelVtOrig;
            if(g_oeSelObj&&g_oeSelProvOff>=0&&g_oeSelProvVtOrig&&
               *(volatile unsigned int*)(g_oeSelObj+(unsigned long)g_oeSelProvOff)==(unsigned int)(unsigned long)&g_oeSelProvVtNew[2])
                *(volatile unsigned int*)(g_oeSelObj+(unsigned long)g_oeSelProvOff)=(unsigned int)g_oeSelProvVtOrig;
            if(g_oeSelObj&&g_oeSelConnOff>=0&&g_oeSelConnVtOrig&&
               *(volatile unsigned int*)(g_oeSelObj+(unsigned long)g_oeSelConnOff)==(unsigned int)(unsigned long)&g_oeSelConnVtNew[2])
                *(volatile unsigned int*)(g_oeSelObj+(unsigned long)g_oeSelConnOff)=(unsigned int)g_oeSelConnVtOrig;
            if(g_oeAppMgrObj&&g_oeAppMgrVtOrig&&*(volatile unsigned int*)g_oeAppMgrObj==(unsigned int)(unsigned long)&g_oeAppMgrVtNew[2])
                *(volatile unsigned int*)g_oeAppMgrObj=(unsigned int)g_oeAppMgrVtOrig;
            plog("oe takeover: original vtables restored on destroy()",0);
        } else {
            plog("oe takeover: fault while restoring vtables on destroy()",0);
        }
        sigaction(SIGSEGV,&old,NULL);
        g_oeHooked=false;
        g_oeAppMgrHooked=false;
    }
    pthread_mutex_unlock(&g_oeMu);
}

static void oeSyncRowLabel(int kind){
    const int k=kind==1?1:0;
    const int want=g_oeTitleHandles[k]?k:0;
    if(!g_oeHooked||g_oeAppliedTitleKind<0||want==g_oeAppliedTitleKind||!g_oeTitleHandles[want])return;
    pthread_mutex_lock(&g_oeMu);
    oeApplyRowLabelLocked(want);
    pthread_mutex_unlock(&g_oeMu);
}

static void oeDeferredTick(){
    static const int kOeMaxRetries=20;
    static const long long kOeRetryMs=2000;
    // Audio source F6 (Advanced, kAudioSourceChoice): no takeover of the Online Entertainment row, whose source is F3.
    // Decided once per HMI start, as native_service decides the source once per start.
    static int f6=-1;
    if(f6<0){
        f6=choiceGet(kChoices[kAudioSourceChoice])==1?1:0;
        if(f6){g_oeGiveUp=true;plog("oe takeover: off, audio source F6 (Advanced > Audio source)",0);}
    }
    if(f6)return;
    if((g_oeHooked&&g_oeRegistered&&g_oeAppliedTitleKind>=0&&(!g_oeAppMgrVt||g_oeAppMgrHooked))||g_oeGiveUp)return;
    const long long now=now_ms();
    if(g_oeNextTryMs&&now<g_oeNextTryMs)return;
    g_oeNextTryMs=now+kOeRetryMs;
    if(++g_oeRetries>kOeMaxRetries){
        g_oeGiveUp=true;
        char msg[160];
        snprintf(msg,sizeof msg,"oe deferred: retry cap (%d) reached (hooked=%d appMgr=%d reg=%d ren=%d), stopping poll",
                 kOeMaxRetries,g_oeHooked?1:0,g_oeAppMgrHooked?1:0,g_oeRegistered?1:0,g_oeAppliedTitleKind>=0?1:0);
        plog(msg,0);
        return;
    }
    if(!g_oeHooked||(g_oeAppMgrVt&&!g_oeAppMgrHooked)) oeTakeoverAttempt();
    if(!g_oeHooked)return;
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    pthread_mutex_unlock(&g_oeMu);
}

// Run the first OE takeover attempt asynchronously on PluginApp's thread so create() returns immediately and never
// stalls HmiMain3D startup or boot.sh launch.
class OeStart : public bmw::Runnable {
public:
    void run() { if(!entry.stopping) oeDeferredTick(); }
};
static OeStart g_oeStart;

bmw::IPluginApp* create(bmw::IDispatcher& d,const char* name,const bmw::Bundle& p,const bmw::Bundle& c) {
    if(created)return 0;
    g_stopping=0;
    g_startTime=time(0);
    unlink(kHmiDown);
    slotFind();
    bool serviceStarted=false;
    g_slotProven=g_slot&&slotHas(g_slot,kSlotProven);   // looked at once; a proven slot: no check, no notice
    // First boot of an unproven version: hold plugin load for 20 s (keeping BMW's splash screen up) while boot.sh
    // and native_service start in the background, so MARKER HMIReady has already fired when iDrive appears and the
    // stability notice comes up right away instead of ~25 s later. Proven versions never wait here.
    if(g_slot&&!g_slotProven){
        noticeSet("checking",mono_s()+140);
        pthread_attr_t at; pthread_t th;
        pthread_attr_init(&at); pthread_attr_setdetachstate(&at,PTHREAD_CREATE_DETACHED);
        if(pthread_create(&th,&at,autostartThread,0)==0)serviceStarted=true;
        pthread_attr_destroy(&at);
        plog("unproven slot: holding splash 20 s for notice startup",20);
        sleep(20);
    }
    bmw::PluginApp* app=new bmw::PluginApp(d,bmw::BasicString<char>(name),p,c);
    entry.app=app;entry.stopping=false;entry.polling=false;entry.checker.e=&entry;entry.checker.pending=false;entry.verifier.e=&entry;entry.verifier.pending=false;
    entry.focusMask=entry.visibleMask=0;
    entry.backAdvanced.app=app;entry.backAbout.app=app;
    entry.target.app=app;entry.target.e=&entry;entry.target.active=false;
    bmw::ActionDelegate onSettings={&entry,&Entry::settingsFocus};
    bmw::ActionDelegate onAdvanced={&entry,&Entry::advancedFocus};
    bmw::ActionDelegate onReset={&entry,&Entry::resetFocus};
    app->addHandler(kSettingsState,kFocus,onSettings);
    app->addHandler(kAdvancedState,kFocus,onAdvanced);
    app->addHandler(kResetState,kFocus,onReset);
    for(int i=0;i<kBoxCount;++i){
        bmw::ActionDelegate onBox={&entry.boxSlots[i],&Entry::boxAction};
        app->addHandler(kBoxes[i].action,onBox);
    }
    bmw::ActionDelegate onListen={&entry,&Entry::listenAction};
    bmw::ActionDelegate onYes={&entry,&Entry::resetYes};
    bmw::ActionDelegate onNo={&entry,&Entry::resetNo};
    app->addHandler(kListenAction,onListen);
    bmw::ActionDelegate onOpenApp={&entry,&Entry::openAppAction};
    app->addHandler(kOpenAppAction,onOpenApp);
    bmw::ActionDelegate onTui={&entry,&Entry::tuiAction};
    app->addHandler(kTuiAction,onTui);
    app->addHandler(kResetYes,onYes);
    app->addHandler(kResetNo,onNo);
    {
        int k=0;
        for(int c=0;c<kChoiceCount;++c)
            for(int i=0;i<kChoices[c].n;++i,++k){
                bmw::ActionDelegate onChoice={&entry.choiceSlots[k],&Entry::choiceAction};
                app->addHandler(kChoices[c].firstAction+i,onChoice);
            }
    }
    bmw::ActionDelegate onRebootNo={&entry,&Entry::rebootNo};
    app->addHandler(kRebootNo,onRebootNo);
    bmw::ActionDelegate onGain={&entry,&Entry::gainAction};
    app->addHandler(kGainAction,onGain);
    bmw::ActionDelegate onGainChange={&entry,&Entry::gainChangeAction};
    app->addHandler(kGainChangeAction,onGainChange);
    bmw::ActionDelegate onAbout={&entry,&Entry::aboutFocus};
    app->addHandler(kAboutState,kFocus,onAbout);
    bmw::ActionDelegate onSlotNo={&entry,&Entry::slotNo};
    app->addHandler(kSlotNo,onSlotNo);
    bmw::ActionDelegate onLogging={&entry,&Entry::loggingFocus};
    app->addHandler(kLogState,kFocus,onLogging);
    for(unsigned i=0;i<kHoldCount;++i){
        bmw::ActionDelegate onHold={&entry.slots[i],&Entry::holdFocus};
        bmw::ActionDelegate onHoldVisible={&entry.slots[i],&Entry::holdVisibility};
        app->addHandler(kHoldState+i,kFocus,onHold);
        app->addHandler(kHoldState+i,kVisible,onHoldVisible);  // type 11 = VISIBLE, as BMW's ActiveSeating registers it
    }
    g_sysApp=app;
    bmw::ActionDelegate onSysAsk={&g_sysHandlerObject,&sysAskFocus};
    bmw::ActionDelegate onSysGo={&g_sysHandlerObject,&sysGoFocus};
    app->addHandler(kSysAskState,kFocus,onSysAsk);
    app->addHandler(kSysGoState,kFocus,onSysGo);
    bmw::ActionDelegate onSlotAsk={&g_sysHandlerObject,&slotAskFocus};
    app->addHandler(kSlotAskState,kFocus,onSlotAsk);
    created=true;
    touch(kHidden);   // nothing is shown before the page is opened
    unlink(kShowRequest);                       // a request left from before this HMI start
    plog("app start at create",app->start()?1:0);
    app->post(&g_oeStart,200);   // run OE takeover off the plugin-load thread so HmiMain3D & boot.sh start without delay
    entry.target.active=true;app->post(&entry.target,5000);   // show requests (Start at boot) before the page is opened
    g_cds.registered=false;g_cds.app=app;app->post(&g_cds,3000);
    {
        pthread_attr_t at; pthread_t th;
        pthread_attr_init(&at); pthread_attr_setdetachstate(&at,PTHREAD_CREATE_DETACHED);
        if(!serviceStarted)pthread_create(&th,&at,autostartThread,0);
        plog("loaded from slot",g_slot);
        if(g_slot&&!g_slotProven)pthread_create(&th,&at,provenThread,0);
        else if(g_slot)plog("slot proven before, no mark",0);
        pthread_attr_destroy(&at);
    }
    return reinterpret_cast<bmw::IPluginApp*>(app);
}
void destroy(bmw::IPluginApp* p) {
    if(!created)return;
    plog("destroy()",0);
    g_stopping=1;
    entry.stopping=true;
    oeRestoreVtables();
    touch(kHidden);
    touch(kHmiDown);
    g_cds.unsubscribe();
    g_cds.app=0;
    entry.checker.e=0;entry.verifier.e=0;entry.redirectCheck.e=0;entry.keyWatch.e=0;
    entry.backAdvanced.app=0;entry.backAbout.app=0;entry.target.active=false;entry.target.app=0;g_sysApp=0;
    bmw::PluginApp* app=reinterpret_cast<bmw::PluginApp*>(p);
    // BMW's PluginApp::~PluginApp() only calls deactivate() in state 2 (active) and skips stop(); call stop()
    // explicitly so PluginAppHandler drains and dispatcher->unregister() always runs (no-op if already stopped).
    app->stop();
    delete app;
    entry.app=0;
    created=false;
}
}
struct PluginAppInfo {
    uint16_t major,minor;const char* name;const char* vendor;
    bmw::IPluginApp*(*create)(bmw::IDispatcher&,const char*,const bmw::Bundle&,const bmw::Bundle&);
    void(*destroy)(bmw::IPluginApp*);
};
typedef char InfoSize[(sizeof(PluginAppInfo)==20)?1:-1];
extern "C" { PluginAppInfo pluginAppInfo={1,0,"NbtAndroidAuto","NBT-Project",create,destroy}; }

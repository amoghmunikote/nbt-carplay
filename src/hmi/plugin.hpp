// The iDrive plugin's shared declarations, as its .cpp files use them.
#ifndef PLUGIN_HPP
#define PLUGIN_HPP

// libNbtAppleCarplayMain.so - the "CarPlay" app (HMI plugin; its place in iDrive: the XML's
// applicationType). Since 2026-12-06 (user) it is in a slot, NbtAppleCarplayRT/slot-a or slot-b, and loaded by the
// loader libNbtAppleCarplay.so that iDrive loads (cp_loader.c: which slot, the "unproven" mark, the stick).
//
// The picture is not drawn by this page: nbt_decoder shows the car's video window in front of the HMI. This plugin
//   - the main page is the hold state 13 (user 2026-12-04: the entry and start at boot open it directly; the menu page
//     10 and the status page 14 are gone, see "the pages" below), iDrive's TerminalUI page type, always in full screen
//     (user 2026-12-04: one look for every status), the picture flag cleared (/fs/ram3/nbt-cp-hidden removed): the
//     picture while a session runs, else the connection status (from /fs/ram3/nbt-cp-state, written by native_service
//     at least every 2 s) and "Press OPTION for ... Settings" under it. Its focus creates /fs/ram3/nbt-cp-request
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
// ABI as in the earlier image test plugin (vehicle-tested PluginApp ctor, addHandler(state,1,...) focus events, post()).
// Checked in this car's libraries: PluginApp::triggerEvent(unsigned), updateModel(unsigned, TextID const&),
// TextID(unsigned) = ID(id, 0x28) (libCoreFramework.A.so); focusEvent/parentId are known to this HmiMain3D.
#include "../common/nbt_paths.h"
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
}  // namespace

namespace plug __attribute__((visibility("hidden"))) {

}  // namespace plug
#include "plugin_entry.hpp"
namespace plug __attribute__((visibility("hidden"))) {
bool showTooEarly();
void callScreenStep(Entry* e,long long now,bool running);
void oeDeferredTick();
void oeSyncRowLabel(int kind);
void oeProcessLeaveBack(Entry* e);

// --- "Restart system" (moved from the NbtReboot plugin, 2026-11-12) ---------------------------------------------------
// Page 33 asks ("Reboot head unit now?", grey as page 44's question), Yes leads to the inert page 34, No back to page 42. When page 34 gets the focus,
// nbt_reset from the package sends UDS 11 01 (hardReset) to the head unit's own diagnostic server (127.0.0.1:6801,
// src/hmi/reboot/hsfz.h; through the car's gateway until 2026-12-07), the same request as Tool32's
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
const char* const kSysRc=NBT_RAM_REBOOT_RC;
extern long g_sysAsk, g_sysLastRun;
extern bmw::PluginApp* g_sysApp;
void sysShow(unsigned text);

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
extern int g_sysHandlerObject;
bool sysAskFocus(void*,const bmw::Parcel& p);
bool slotAskFocus(void*,const bmw::Parcel& p);
bool sysGoFocus(void*,const bmw::Parcel& p);
extern Entry entry;
extern bool created;
extern sigjmp_buf g_oeJump;
void oeSegvGuard(int);
extern pthread_mutex_t g_oeMu;

struct OeMap { unsigned long long start,end; int x,w; };
int oeMaps(OeMap* out,int omax);
int oeInMaps(const OeMap* m,int n,unsigned long a,int needExec);
int oeInRodata(const OeMap* m,int n,unsigned long a);
unsigned long oeFindStr(const OeMap* m,int n,const char* s);
int oeIsFunc(unsigned long f);
unsigned long oeFuncByPushRef(const OeMap* m,int n,unsigned long imm);
unsigned long oeVtableByRtti(const OeMap* m,int n,unsigned long nameAddr);
long oeBaseOffset(const OeMap* m,int n,unsigned long ti,const char* want,long off,int depth, long parentEnd,long* end);
int oeCmdIdByTrace(const OeMap* m,int n,const char* fmt,int* sites);
unsigned long oeClassTi(const OeMap* m,int n,unsigned long x);
unsigned long oeThunkTarget(const OeMap* m,int n,unsigned long thk);
int oeCopyVtable(const OeMap* m,int n,unsigned long origVt,unsigned long* dst,int maxSlots);
int oeFindSlot(const unsigned long* vtSlots,int cnt,unsigned long target,int fallback);
extern unsigned long g_oeSelVt, g_oeSelTi;
extern unsigned long g_oeSvcVt, g_oeSvcTi;
extern unsigned long g_oeAppMgrVt;
extern unsigned long g_oeAdd, g_oeRowVis, g_oeRowVisCmd, g_oeSetVal;
extern long g_oeSelBase, g_oeSelEnd, g_oeSelProvOff, g_oeSelConnOff, g_oeSelCtxOff;
extern long g_oeSvcBspOff, g_oeSvcProvOff, g_oeSvcCtxOff;
extern int g_oeCmdId;
extern unsigned long g_oeSelObj, g_oeSvcObj, g_oeModelQ, g_oeAppMgrObj;
extern unsigned long g_oeHoldHmiId;
extern unsigned long g_oeTitleHandles[2];
extern bool g_oeHooked;
extern bool g_oeAppMgrHooked;
extern bool g_oeRegistered;
extern int g_oeAppliedTitleKind;
extern bool g_oeGiveUp;
extern int g_oeRetries;
extern long long g_oeNextTryMs;
extern volatile int g_oeLeaveBack;
extern long long g_oeLeaveBackAtMs;
extern long long g_oeSrcChangeMs;
extern int g_oeMacroSavedHold;
extern int g_oeAudioCmdSlot;
extern unsigned long g_oeGetAudioCmdFn;
extern unsigned long g_oeGetAudioDevFn, g_oeGetActiveSrcFn, g_oeIsMmSrcFn;
extern unsigned long g_oeSvcVtNew[2+64];
extern unsigned long g_oeSvcBspVtNew[2+32];
extern unsigned long g_oeSvcProvVtNew[2+16];
extern unsigned long g_oeSelVtNew[2+128];
extern unsigned long g_oeSelProvVtNew[2+16];
extern unsigned long g_oeSelConnVtNew[2+8];
extern unsigned long g_oeAppMgrVtNew[2+16];
extern unsigned long g_oeSvcVtOrig, g_oeSvcBspVtOrig, g_oeSvcProvVtOrig;
extern unsigned long g_oeSelVtOrig, g_oeSelProvVtOrig, g_oeSelConnVtOrig, g_oeAppMgrVtOrig;
extern unsigned long g_oeOrigGetBestState;
extern unsigned long g_oeOrigGetBestStateImpl;
extern unsigned long g_oeOrigOnConn0, g_oeOrigOnConn1;
extern unsigned long g_oeOrigGetActiveApp;
extern unsigned long g_oeOrigActivateMacroApp;
unsigned long oeModelIn(const OeMap* m,int n,unsigned long x,int words,long* at);
int oeResolve();

// SHmiResourceHandle returned by value from IHmiResourceProvider::getTextHandle (i386 SysV ABI: hidden sret + ret $4)
struct OeResHandle { uint32_t raw; };
void oeResolvePluginIdsLocked();
void oeApplyRowLabelLocked(int kind);
void oeEnsureDeferredLocked();
void oeProcessLeaveBack(Entry* e);
void oeHookOnConn0(void* selfSel);
void oeHookOnConn0Thunk(void* selfConn);
void oeHookOnConn1(void* selfSel);
void oeHookOnConn1Thunk(void* selfConn);
void oeHookRequestBestState(void* self,unsigned  ,int requestFocus,int forceStateChange);
void oeHookRequestBestStateBsp(void* selfBsp,unsigned userParam,int requestFocus,int forceStateChange);
unsigned long oeHookGetBestState(void* selfBsp,unsigned userParam,int ignoreZone,int trace);
unsigned long oeHookGetBestStateImpl(void* self,unsigned userParam);
unsigned long oeHookGetBestStateImplBsp(void* selfBsp,unsigned userParam);
void oeHookSvcProvChanged(void*);
void oeHookSvcProvChangedThunk(void* selfProv);
void oeHookSelProvChanged(void*);
void oeHookSelProvChangedThunk(void* selfProv);
void oeHookAppMgrLocked(const OeMap* maps,int nmaps);
void oeRestoreVtables();
void oeSyncRowLabel(int kind);
void oeDeferredTick();
bmw::IPluginApp* create(bmw::IDispatcher& d,const char* name,const bmw::Bundle& p,const bmw::Bundle& c);
void destroy(bmw::IPluginApp* p);
struct PluginAppInfo {
    uint16_t major,minor;const char* name;const char* vendor;
    bmw::IPluginApp*(*create)(bmw::IDispatcher&,const char*,const bmw::Bundle&,const bmw::Bundle&);
    void(*destroy)(bmw::IPluginApp*);
};
typedef char InfoSize[(sizeof(PluginAppInfo)==20)?1:-1];

}  // namespace plug

#endif

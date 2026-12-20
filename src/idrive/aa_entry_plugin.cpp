// libNbtAndroidAuto.so - the "Android Auto" entry under Multimedia (HMI plugin, in the installed package).
//
// The picture is not drawn by this page: nbt_hwvideo shows the hardware video window in front of the HMI (the very
// first version used a WAL sprite, see experiments/wal-overlay; some comments below still say so). This page
//   - starts the connection: opening it creates /fs/ram3/nbt-aa-request (native_service waits for it with gate.mode)
//   - shows the connection status (from /fs/ram3/nbt-aa-state, written by native_service at least every 2 s):
//       no phone / phone found, starting / replug needed / device without Android Auto / several devices / service down
//   - brings Android Auto to the front as soon as it runs: iDrive is moved to the inert hold state 13 (focusEvent 52),
//     where controller turns / pushes / tilts do nothing in iDrive (nbt_knob forwards them to the phone), and the overlay
//     is shown (/fs/ram3/nbt-aa-hidden removed). Same idea as the NBT-AAD reference rhmiapp state 13 and iDrive's own
//     (the former CarPlay state is gone).
//   - BACK (or a tilt iDrive treats as back) pops iDrive from 13 to the entry page 10: while Android Auto runs the press
//     belonged to the phone, so iDrive is put straight back on 13 (the presenter waits 300 ms before hiding: no blink).
//   - MENU / MEDIA / NAV / COM / MAP / OPTION leave the page the iDrive way: the overlay hides, the session keeps running
//     in the background. Multimedia -> Android Auto then brings the running session to the front at once.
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
#include <sys/mman.h>
#include <sys/procfs.h>
#include <spawn.h>
#include <signal.h>
#include <setjmp.h>
#include <pthread.h>
#include <new>
#include "nbt_common.h"
extern char** environ;
namespace bmw {
class IDispatcher; class Bundle; class IPluginApp;
class Parcel { public: bool readBool(bool&) const; };
template<class R,class A1,class A2,class A3,class A4> struct Delegate {
    void* object;
    R (*stub)(void*,A1);
};
typedef Delegate<bool,const Parcel&,void,void,void> ActionDelegate;
// car data (CDS) change handler, as in valinet's fork (car-tested there): the property's new value as JSON text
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
    void addHandler(unsigned,unsigned,const ActionDelegate&);
    // this car's libAppFramework.A.so (valinet 2026-11-17): start() = state 0/4 -> 1 + PluginAppHandler::start() (the
    // queue of post()ed runnables is served from then on); the HMI calls it itself only when the page is first opened.
    bool start();
    void cdsAddPropertyChangedEventHandler(BasicString<char>&,unsigned,const CdsDelegate&);
private:
    uint32_t opaque_[1024];
};
}
namespace {
const char* const kRequest=NBT_RAM_REQUEST;
const char* const kHidden=NBT_RAM_HIDDEN;
const char* const kState=NBT_RAM_STATE;
const char* const kLeave=NBT_RAM_LEAVE;
const unsigned kEntryState=10, kHoldState=13, kEvHold=52, kFocus=1, kVisible=11, kStatusModel=4;
const unsigned kRestartState=32;                     // "Android Auto neu starten" -> inert page 32, back to 10
// Why iDrive "ignored" focus events for the rest of a drive (found by valinet, his car 2026-11-18, HmiMain3D
// CFocusEvent::perform): every focus event of the page file counts how often it was performed and refuses from the
// 12th time on ("FocusEvent counter > 10"; never reset before the next start of the HMI). So the page file has a pool
// of events, as in valinet's fork: 200..599 into the deepest hold state (20), 180..199 back to page 10. Each is used 10
// times, then the next; an ignored one (noticed after 0.7 s) is given up at once.
// Car 2026-11-24: with the back events as 700..719 behind 500 pool events, 700 did nothing (the page stayed until
// BACK) while 200 worked; whether iDrive limits the number of events or their ids is not known, so the back events
// come first with ids below the pool and the file stays well under 500 events.
const unsigned kEvPoolFirst=200, kEvPoolCount=400, kEvPoolUses=10, kEvBackFirst=180, kEvBackCount=20;
// text ids in NbtAndroidAuto_ALL_Texts.zip (make_aa_entry_resources.py)
enum { kTxtConnectUsb=2, kTxtNoPhone=3, kTxtStarting=4, kTxtRunning=5, kTxtReplug=6, kTxtUnsupported=7,
       kTxtServiceDown=8, kTxtSeveral=9,
       kTxtRestartFirst=14 };   // another kind of phone had the picture in this start of the head unit (native_service)
void touch(const char* path) { int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644); if(fd>=0)close(fd); }
// --- automatic start of the Android Auto service (boot.sh of the persistent package), like the NBT-AAD reference:
// QNX spawn() into a new process group, no zombie, stdin/out/err /dev/null. Rate-limited to one start per 30 s.
const char* const kBoot=NBT_PKG_DIR "/boot.sh";
long g_lastLaunch=0;
long mono_s() { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long)t.tv_sec; }
void launchService() {
    long t=mono_s();
    if(g_lastLaunch&&t-g_lastLaunch<30)return;
    g_lastLaunch=t;
    if(access(kBoot,R_OK)!=0)return;
    int nul=open("/dev/null",O_RDWR);
    if(nul<0)return;
    int fdmap[3]={nul,nul,nul};
    struct inheritance inh;
    memset(&inh,0,sizeof(inh));
    inh.flags=SPAWN_SETGROUP|SPAWN_SETSIGDEF|SPAWN_SETSIGMASK|SPAWN_NOZOMBIE;
    inh.pgroup=SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    char* argv[]={(char*)"/bin/sh",(char*)kBoot,0};
    char* envp[]={(char*)"PATH=/bin:/usr/bin:/sbin:/usr/sbin:/opt/sys/bin",0};
    spawn("/bin/sh",3,fdmap,&inh,argv,envp);
    close(nul);
}
const char* const kPkg=NBT_PKG_DIR;
long g_lastMode=0;
// restart of the Android Auto service (not the head unit): stop native_service, wait for its lock to go, run boot.sh
// (restart button, user request 2026-11-08: recovery when Android Auto shows "connected" but the picture does not come)
void restartService() {
    long t=mono_s();
    if(t<60||(g_lastMode&&t-g_lastMode<10))return;     // not right after boot (restored state) or in a burst
    g_lastMode=t;
    int nul=open("/dev/null",O_RDWR);
    if(nul<0)return;
    int fdmap[3]={nul,nul,nul};
    struct inheritance inh;
    memset(&inh,0,sizeof(inh));
    inh.flags=SPAWN_SETGROUP|SPAWN_SETSIGDEF|SPAWN_SETSIGMASK|SPAWN_NOZOMBIE;
    inh.pgroup=SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    char cmd[512];
    snprintf(cmd,sizeof(cmd),"cd %s || exit 1; "
             "slay -f -Q -s TERM native_service; i=0; while test -e /fs/ram3/nbt-aa-native/service.lock -a $i -lt 20; "
             "do sleep 1; i=$((i+1)); done; slay -f -Q -s KILL native_service; rm -f /fs/ram3/nbt-aa-native/service.lock; "
             "sh %s",kPkg,kBoot);
    char* argv[]={(char*)"/bin/sh",(char*)"-c",cmd,0};
    // restart.sh of the package (2026-11-09) does the same after a diagnostic snapshot; the inline command is the fallback
    const char* const script=NBT_PKG_DIR "/restart.sh";
    char* argvScript[]={(char*)"/bin/sh",(char*)script,(char*)"",0};
    char* envp[]={(char*)"PATH=/bin:/usr/bin:/sbin:/usr/sbin:/opt/sys/bin",0};
    spawn("/bin/sh",3,fdmap,&inh,access(script,R_OK)==0?argvScript:argv,envp);
    close(nul);
}
// started once from create(): factory-time posts did not run on this HMI (2026-11-06), so a detached thread waits
void* autostartThread(void*) { sleep(15); launchService(); return 0; }
long now_s() { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long)t.tv_sec; }
// small diagnostic log (car 2026-11-07: after a while MENU no longer left Android Auto); bounded to 64 KB
void plog(const char* what,int a=0) {
    const char* const path=NBT_RAM_PLUGIN_LOG;
    struct stat st;
    int flags=O_WRONLY|O_CREAT|O_APPEND;
    if(stat(path,&st)==0&&st.st_size>65536)flags=O_WRONLY|O_CREAT|O_TRUNC;
    int fd=open(path,flags,0644);
    if(fd<0)return;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    char line[96]; int n=snprintf(line,sizeof(line),"%ld.%03ld %s %d\n",(long)t.tv_sec,t.tv_nsec/1000000,what,a);
    if(n>0)write(fd,line,(size_t)n);
    close(fd);
}
// reads native_service's public status; returns the text to show, *running = Android Auto session active
unsigned readStatus(bool* running) {
    *running=false;
    struct stat st;
    if(stat(kState,&st)!=0||time(0)-st.st_mtime>8) return kTxtServiceDown;   // rewritten every 2 s while alive
    char buf[160]; int fd=open(kState,O_RDONLY); if(fd<0) return kTxtServiceDown;
    ssize_t n=read(fd,buf,sizeof(buf)-1); close(fd); if(n<=0) return kTxtServiceDown; buf[n]=0;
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
class Entry;
// --- car data (ported from valinet's fork, car-tested there on an F30; PolyForm NC / GPLv3 as in NOTICE.md) ----------
// CDS properties are subscribed 3 s after create(); every change goes to the plugin log and to a RAM file.
// Car (valinet 2026-11-17): '{"PDCStatus":1}' = parking assistant on screen, 2 = off; controls.headlights '{"headlights":N}'.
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
// Night mode: this NBT has no day/night car data, so the headlights stand in. The session (aa_video_capture, car_night)
// reads /fs/ram3/nbt-aa-headlights: headlights on = night, and tells the phone (Android Auto's night mode: dark maps).
// Gear (valinet ddd808a): the decoder (camera_coming) hides our picture at once when reverse (2) is engaged.
volatile int g_gear=-1;   // the last driving.gear number (pdc_state.hpp), -1 not known yet
bool onGear(void*,const bmw::BasicString<unsigned short>& v){
    cdsLog("driving.gear",NBT_RAM_GEAR,v);
    char text[160];cdsText(v,text,sizeof(text));
    const int g=carNumber(text);
    if(g>=0)g_gear=g;
    return true;
}
bool onHeadlights(void*,const bmw::BasicString<unsigned short>& v){cdsLog("controls.headlights",NBT_RAM_HEADLIGHTS,v);return true;}
// Parking assistant over Android Auto (valinet, car 2026-11-19..28):
// - on: the Checker could see the hold page still visible under it and take the focus back, so the picture covered the
//   parking assistant. Now the picture is hidden at once and nothing is held while it is on (Entry::hold).
// - "was Android Auto on screen": iDrive took the focus from our page ~0.9 s BEFORE PDCStatus became 1, so the hidden flag
//   alone said no. Our page losing the focus with the picture shown less than 3 s before counts too.
// - off with its button: iDrive stays on its inactive parking screen (on other pages it returns) and ignores focus
//   events there; only a key of the controller gets it off. ShowPoll: MENU (/fs/ram3/nbt-aa-hmi-key 01, sent by
//   nbt_knob as the controller would), the hold 900 ms later, once more 1.5 s later if needed.
bool g_pdcFromAa=false;        // the parking assistant came up over the Android Auto picture
volatile bool g_pdcBack=false; // the parking assistant went off over Android Auto (ShowPoll: MENU, then the hold)
bool g_pdcActive=false;        // parking assistant on: never hold, picture hidden
long long g_pdcOffMs=-100000;  // when it last went off over Android Auto
long long g_aaLeftMs=-100000;  // our page last lost the focus with the picture shown
const char* const kShowRequest=NBT_RAM_SHOW;   // any program: bring Android Auto to the front
long long g_driverLeftMs=-100000; // the driver left Android Auto with an iDrive key (Checker: leave key)
// iDrive's call screens (valinet 2026-11-20 / 2026-12-01, car-tested there with CarPlay; not tested on this car): during a
// call iDrive takes the screen from Android Auto. nbt_knob keeps /fs/ram3/nbt-aa-call while a call connection (090 / 093 in
// the 100E table) is up. A call that starts with Android Auto on screen, or left less than 3 s before, is "over Android
// Auto" until 6 s after it ends. Meanwhile our page losing the focus for 2.5 s without an iDrive key is one of iDrive's call
// screens; iDrive ignores our focus events while its call screen is up, but a hard key gets it off: MENU (nbt_knob sends it,
// /fs/ram3/nbt-aa-hmi-key 01), the show request follows 900 ms later; at most every 3 s. An iDrive key (the driver chose
// iDrive) ends it for that call. 2.5 s because a MENU after 1 s (0.8 s after the call connection) came while iDrive was
// still bringing its call screen up and was undone (valinet, car 2026-12-01).
const char* const kCall=NBT_RAM_CALL;
const long long kCallMenuAfterMs=2500;
long long g_callStartMs=0,g_callEndMs=0,g_callShowMs=-100000,g_callShowAtMs=0,g_lostSinceMs=0;
bool g_callUp=false,g_callOverAa=false;
long long g_pdcOnMs=0;        // when the parking assistant last came on
// the parking assistant on (CDS PDCStatus 1, or iDrive opening its display, which can come first: pdc_state.hpp)
void pdcOn(const char* why){
    if(!g_pdcActive){
        g_pdcFromAa=access(kHidden,F_OK)!=0||nbt_now_ms()-g_aaLeftMs<3000||nbt_now_ms()-g_pdcOffMs<3000;
        g_pdcOnMs=nbt_now_ms();
        plog(why,g_pdcFromAa?1:0);
    }
    g_pdcActive=true;
    touch(kHidden);
}
// the value nbt_decoder sees (camera_coming, every 20 ms), ahead of the car's: 1 = on, the picture goes at once; 2 = off
void pdcFile(int st){
    const int fd=open(NBT_RAM_PDC,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    char t[32];const int n=snprintf(t,sizeof t,"{\"PDCStatus\":%d}\n",st);
    write(fd,t,(size_t)n);close(fd);
}
// one of our pages got the focus while the parking assistant still counts as on and the gear is not R (valinet's car
// 2026-12-13: R, N, P and no off came; the picture and the keys stayed blocked until the engine went off): over. Matters
// more now that the park display hook can turn it on before the car does (pdc_state.hpp). Called from the entry page's
// focus too, not only the hold states' as in valinet's fork: here Multimedia -> Android Auto lands on page 10 first, and
// hold() refuses while the parking assistant is on, so a hold state would never get the focus.
void pdcEndIfStuck(){
    if(!pdcOverOnOurFocus(g_pdcActive,g_gear,nbt_now_ms()-g_pdcOnMs))return;
    g_pdcActive=false;g_pdcFromAa=false;g_pdcBack=false;
    pdcFile(2);
    plog("pdc: our page focused, gear not R, no off came: taken as off; gear",g_gear);
}
bool onPdc(void*,const bmw::BasicString<unsigned short>& v){
    cdsLog("sensors.PDCStatus",NBT_RAM_PDC,v);
    char text[160];cdsText(v,text,sizeof(text));
    const int st=carNumber(text);
    if(st==1)pdcOn("parking assistant on, Android Auto was on screen");
    else if(st==2){
        g_pdcActive=false;
        if(g_pdcFromAa){
            g_pdcFromAa=false;
            g_pdcOffMs=nbt_now_ms();
            unlink(kLeave);
            // Three ways back (car 2026-11-30: MENU and the hold after PDC made the head unit reset, watchdog error in the stock
            // Connectivity process, 0.1 to 0.5 s after the hold, twice):
            //   default      like NBT-AAD (Sq00ky): the picture window comes back by itself when the parking assistant ends, as an
            //                overlay, and nothing is sent to iDrive (no MENU, no hold). The phone gets the screen back (the session
            //                follows the hidden flag), the controller drives Android Auto again. Whatever iDrive does next with its
            //                own focus (Checker) still wins: leave the page and the picture goes away.
            //   pdc-passive  the picture stays hidden, nothing is sent; Menu -> Multimedia -> Android Auto brings it back
            //   pdc-menu     the old return: MENU for iDrive, then the hold (resets seen on one car)
            const char* const kDir=NBT_PKG_DIR "/";
            char f[160];
            snprintf(f,sizeof(f),"%spdc-menu",kDir);
            if(access(f,F_OK)==0){
                g_pdcBack=true;                               // ShowPoll: MENU, then the hold
                plog("parking assistant off: back to Android Auto (file pdc-menu: MENU, then the hold)",0);
            } else {
                snprintf(f,sizeof(f),"%spdc-passive",kDir);
                if(access(f,F_OK)==0)plog("parking assistant off: passive (file pdc-passive), nothing sent",0);
                else{
                    unlink(kHidden);                          // the picture window comes back over whatever iDrive shows
                    plog("parking assistant off: picture back as an overlay, nothing sent to iDrive",0);
                }
            }
        }
    }
    return true;
}
// --- park display hook (valinet/nbt-aacp 8e26d43 by ghreyy59, hook code from valinet's OE takeover) -------------------
// Why (car-docs PDC-CRASH.md, valinet ddd808a / docs DECODER.md "Reverse and the head unit reset"): our picture has to be
// silent for ~0.25 s before the camera's stream starts, or the window server asserts on window 1024 when the camera
// closes and the head unit resets. CDS driving.gear can say R only after iDrive has opened its park display (valinet's
// car: 0.37 s later), and PDCStatus 1 comes later still (~0.9 s on this car). iDrive opens that display through
// CHmiApplicationManager::activateMacroApplication(int macroApp, bool open), vtable slot 6, macroApp 10 = parking
// assistant / camera. We swap the live singleton's vtable pointer for a copy in our .data whose slot 6 is ours; it marks
// the parking assistant on (hidden flag, /fs/ram3/nbt-aa-pdc = 1 for nbt_decoder) and always calls iDrive's own method.
// No BMW binary is changed on disk. Everything is found at runtime by RTTI name and code pattern (no build addresses);
// any failure just leaves the hook out (logged). destroy() puts the original vtable back.
// Not taken from valinet: the return to the hold page on close (needs their OE takeover); ours returns on PDCStatus 2.
struct PhMap { unsigned long long start,end; int x,w; };
sigjmp_buf g_phJump;
void phSegvGuard(int) { siglongjmp(g_phJump,1); }
pthread_mutex_t g_phMu=PTHREAD_MUTEX_INITIALIZER;
unsigned long g_phMgrObj=0,g_phMgrVtOrig=0,g_phOrigActivate=0;
unsigned long g_phMgrVtNew[2+16];   // [0] offset_to_top, [1] type_info*, [2..] slots
bool g_phHooked=false,g_phGiveUp=false;
int phMaps(PhMap* out,int omax){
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
int phInMaps(const PhMap* m,int n,unsigned long a,int needExec){
    for(int i=0;i<n;++i) if(a>=m[i].start&&a<m[i].end&&(!needExec||m[i].x))return 1;
    return 0;
}
int phInRodata(const PhMap* m,int n,unsigned long a){
    for(int i=0;i<n;++i) if(a>=m[i].start&&a<m[i].end) return !m[i].w;
    return 0;
}
int phIsFunc(unsigned long f){
    return f&&*(unsigned char*)f==0x55&&*(unsigned char*)(f+1)==0x89&&*(unsigned char*)(f+2)==0xe5;
}
const unsigned char* phFindBytes(const unsigned char* s,const unsigned char* e,const unsigned char* pat,size_t L){
    if(!L||s+L>e)return 0;
    const unsigned char* p=s;
    while(p+L<=e){
        const unsigned char* hit=(const unsigned char*)memchr(p,pat[0],(size_t)(e-L-p+1));
        if(!hit)return 0;
        if(L==1||memcmp(hit+1,pat+1,L-1)==0)return hit;
        p=hit+1;
    }
    return 0;
}
// a NUL-terminated string in a read-only map, HmiMain3D's own image (< 0x10000000) first
unsigned long phFindStr(const PhMap* m,int n,const char* s){
    const size_t L=strlen(s)+1;
    for(int pass=0;pass<2;++pass)
        for(int i=0;i<n;++i){
            if(m[i].w||(pass==0)!=(m[i].start<0x10000000ULL))continue;
            const unsigned char* hit=phFindBytes((const unsigned char*)(unsigned long)m[i].start,
                                                 (const unsigned char*)(unsigned long)m[i].end,(const unsigned char*)s,L);
            if(hit)return (unsigned long)hit;
        }
    return 0;
}
int phVtableValid(const PhMap* m,int n,unsigned long vt){
    if(!vt||!phInRodata(m,n,vt)||!phInRodata(m,n,vt-8))return 0;
    if(*(int*)(vt-8)!=0)return 0;   // primary vtable: offset_to_top 0
    const unsigned long f=*(unsigned int*)vt;
    return phInMaps(m,n,f,1)&&phInMaps(m,n,f+2,1)&&phIsFunc(f);
}
// Itanium C++ ABI RTTI: mangled name -> type_info (its word +4 points at the name) -> vtable (word -4 is the type_info)
unsigned long phVtableForTi(const PhMap* m,int n,unsigned long ti){
    for(int pass=0;pass<2;++pass)
        for(int i=0;i<n;++i){
            if(m[i].w||(pass==0)!=(m[i].start<0x10000000ULL))continue;
            const unsigned int* p=(const unsigned int*)(unsigned long)((m[i].start+3ULL)&~3ULL);
            const unsigned int* e=(const unsigned int*)(unsigned long)(m[i].end&~3ULL);
            for(;p<e;++p) if(*p==(unsigned int)ti&&phVtableValid(m,n,(unsigned long)p+4))return (unsigned long)p+4;
        }
    return 0;
}
unsigned long phVtableByRtti(const PhMap* m,int n,unsigned long nameAddr){
    for(int pass=0;pass<2;++pass)
        for(int i=0;i<n;++i){
            if(m[i].w||(pass==0)!=(m[i].start<0x10000000ULL))continue;
            const unsigned int* p=(const unsigned int*)(unsigned long)((m[i].start+3ULL)&~3ULL);
            const unsigned int* e=(const unsigned int*)(unsigned long)(m[i].end&~3ULL);
            for(;p<e;++p){
                if(*p!=(unsigned int)nameAddr||!phInRodata(m,n,(unsigned long)p-4))continue;
                const unsigned long vt=phVtableForTi(m,n,(unsigned long)p-4);
                if(vt)return vt;
            }
        }
    return 0;
}
// the vtable with its 2-word header into dst; the number of slots
int phCopyVtable(const PhMap* m,int n,unsigned long vt,unsigned long* dst,int maxSlots){
    if(!phInRodata(m,n,vt-8)||!phInRodata(m,n,vt))return 0;
    dst[0]=*(unsigned int*)(vt-8);
    dst[1]=*(unsigned int*)(vt-4);
    int cnt=0;
    for(;cnt<maxSlots;++cnt){
        if(!phInRodata(m,n,vt+4*(unsigned long)cnt+3))break;
        const unsigned long f=*(unsigned int*)(vt+4*(unsigned long)cnt);
        if(!phInMaps(m,n,f,1))break;
        dst[2+cnt]=f;
    }
    return cnt;
}
// iDrive's thread: the park display (macroApp 10) opening hides our picture now, before the camera's stream starts
void phActivateMacroApplication(void* self,int macroApp,bool open){
    if(parkDisplayOpening(macroApp,open)){
        if(!g_pdcActive)pdcFile(1);
        pdcOn("pdc: iDrive opens the park display, picture hidden at once");
    }
    if(g_phOrigActivate)((void(*)(void*,int,bool))g_phOrigActivate)(self,macroApp,open);
}
// 1: hooked, 0: try again later (singleton not made yet), -1: give up
int phInstall(){
    static PhMap maps[1024];
    pthread_mutex_lock(&g_phMu);
    if(g_phHooked){pthread_mutex_unlock(&g_phMu);return 1;}
    const long long t0=nbt_now_ms();
    // volatile: read after a longjmp from the SIGSEGV guard
    volatile const int n=phMaps(maps,1024);
    if(!n){pthread_mutex_unlock(&g_phMu);plog("park hook: no memory map");return -1;}
    volatile int res=-1,sites=0;
    volatile unsigned long vt=0,obj=0;
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=phSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_phJump,1)==0){
        const unsigned long name=phFindStr(maps,n,"22CHmiApplicationManager");
        vt=name?phVtableByRtti(maps,n,name):0;
        // the Meyers singleton in .bss is set up by `movl $vt, addr` (c7 05 <addr> <vt>): exactly one such site
        for(int pass=0;vt&&pass<2&&!sites;++pass)
            for(int i=0;i<n;++i){
                if(!maps[i].x||(pass==0)!=(maps[i].start<0x10000000ULL))continue;
                const unsigned char* p=(const unsigned char*)(unsigned long)maps[i].start;
                const unsigned char* e=(const unsigned char*)(unsigned long)maps[i].end;
                while(p+10<=e){
                    const unsigned char* hit=(const unsigned char*)memchr(p,0xc7,(size_t)(e-10-p+1));
                    if(!hit)break;
                    if(hit[1]==0x05&&*(const unsigned int*)(hit+6)==(unsigned int)vt){
                        const unsigned long a=*(const unsigned int*)(hit+2);
                        if(a!=obj){obj=a;++sites;}
                    }
                    p=hit+1;
                }
            }
        int writable=0;
        for(int i=0;obj&&i<n;++i) if(maps[i].w&&obj>=maps[i].start&&obj+0x20<=maps[i].end){writable=1;break;}
        if(!vt||sites!=1||!writable)res=-1;
        else if(*(volatile unsigned int*)obj!=(unsigned int)vt)res=0;   // the singleton is made on first use
        else{
            const int slots=phCopyVtable(maps,n,vt,g_phMgrVtNew,16);
            if(slots>=7&&phIsFunc(g_phMgrVtNew[2+6])){
                g_phOrigActivate=g_phMgrVtNew[2+6];
                g_phMgrVtNew[2+6]=(unsigned long)&phActivateMacroApplication;
                g_phMgrObj=obj;g_phMgrVtOrig=vt;
                *(volatile unsigned int*)obj=(unsigned int)(unsigned long)&g_phMgrVtNew[2];
                g_phHooked=true;
                res=1;
            }
        }
    } else res=-1;
    sigaction(SIGSEGV,&old,NULL);
    pthread_mutex_unlock(&g_phMu);
    char msg[96];
    snprintf(msg,sizeof msg,"park hook: vt %lx sites %d obj %lx -> %s, ms",vt,sites,obj,
             res>0?"hooked":res==0?"not made yet":"FAIL");
    plog(msg,(int)(nbt_now_ms()-t0));
    return res;
}
void phRestore(){
    pthread_mutex_lock(&g_phMu);
    if(g_phHooked){
        struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=phSegvGuard; sigaction(SIGSEGV,&sa,&old);
        if(sigsetjmp(g_phJump,1)==0){
            if(*(volatile unsigned int*)g_phMgrObj==(unsigned int)(unsigned long)&g_phMgrVtNew[2])
                *(volatile unsigned int*)g_phMgrObj=(unsigned int)g_phMgrVtOrig;
            plog("park hook: original vtable back");
        } else plog("park hook: fault while putting the vtable back");
        sigaction(SIGSEGV,&old,NULL);
        g_phHooked=false;
    }
    pthread_mutex_unlock(&g_phMu);
}
// HMI thread: from 4 s after create(), every 2 s until hooked, at most 30 tries; package file park-hook.off leaves it out
class ParkHookInstall : public bmw::Runnable {
public:
    bmw::PluginApp* app; int tries;
    ParkHookInstall():app(0),tries(0) {}
    void run() {
        if(!app||g_phHooked||g_phGiveUp)return;
        if(access(NBT_PKG_DIR "/park-hook.off",F_OK)==0){g_phGiveUp=true;plog("park hook: off (package file park-hook.off)");return;}
        const int r=phInstall();
        if(r<0||++tries>=30){g_phGiveUp=true;if(r==0)plog("park hook: singleton never made, given up");return;}
        if(r==0)app->post(this,2000);
    }
};
ParkHookInstall g_parkHook;
class CdsSubscribe : public bmw::Runnable {
public:
    bmw::PluginApp* app;
    CdsSubscribe():app(0) {}
    void run() {
        if(!app)return;
        bmw::BasicString<char> g("driving.gear"),p("sensors.PDCStatus"),d("controls.headlights");
        bmw::CdsDelegate dg={app,&onGear},dp={app,&onPdc},dd={app,&onHeadlights};
        app->cdsAddPropertyChangedEventHandler(g,0,dg);
        app->cdsAddPropertyChangedEventHandler(p,0,dp);
        app->cdsAddPropertyChangedEventHandler(d,0,dd);
        plog("CDS handlers for driving.gear, sensors.PDCStatus and controls.headlights registered",0);
    }
};
CdsSubscribe g_cds;
// HMI thread, every 250 ms from 5 s after create() (so it also serves a show request before the page was ever opened):
//   - show request: a program creates /fs/ram3/nbt-aa-show (nbt_knob: "Hold BACK to show"); while a session runs the hold
//     focus event brings the picture to the front from wherever iDrive is (valinet's car 2026-11-17: yes, at once);
//     not taken after 1.5 s: once more with the next pool event
//   - after the parking assistant (g_pdcBack): MENU for iDrive, then the hold
class ShowPoll : public bmw::Runnable {
public:
    bmw::PluginApp* app; Entry* e; bool active;
    int pdcStep; long long pdcAtMs, retryAtMs;
    ShowPoll():app(0),e(0),active(false),pdcStep(0),pdcAtMs(0),retryAtMs(0) {}
    void run();
};
ShowPoll g_show;
// --- hold states (car 2026-11-07, second design) ---------------------------------------------------------------------
// Problem: every tilt LEFT acted as BACK and every tilt RIGHT opened the split screen; each was undone with a focus event
// (triggerEvent 52). After a few dozen of them the HMI stopped honouring the event (picture gone until a reboot).
// Now: kHoldCount nested inert states (13 .. 13+N-1, each the parent of the next, focus event 52 targets the deepest).
// BACK / tilt left only climbs one level and stays on a hold state: no event. Only when the entry page (10) is reached
// one event goes out. Side panels / popups: at most one re-hold per 1.5 s. Never more than 10 events per minute, and no
// periodic re-hold any more. The split screen itself is best switched off in iDrive (OPTION -> split screen).
const unsigned kHoldCount=8;
// Decides, shortly after a hold state lost focus, what happened:
//   another hold state has the focus (BACK climbed a level)         -> nothing
//   a hard key was pressed (flag from nbt_knob)                      -> hide
//   a hold state is still visible (side panel / popup)              -> one re-hold (rate-limited), else wait
//   entry page focused (all hold levels used up)                    -> one re-hold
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
struct HoldSlot { Entry* e; unsigned idx; };
// sends a focus event back to page 10 after a button page
class BackToEntry : public bmw::Runnable {
public:
    bmw::PluginApp* app; unsigned uses;
    BackToEntry():app(0),uses(0) {}
    void run() { if(app){plog("back to page 10");app->triggerEvent(kEvBackFirst+uses++/kEvPoolUses%kEvBackCount);} }
};
// 0.7 s after a hold event sent from the entry page: still on the entry page -> the event was ignored
class Quick : public bmw::Runnable {
public:
    Entry* e; bool pending;
    Quick():e(0),pending(false) {}
    void run();
};
class Entry : public bmw::Runnable {
public:
    bmw::PluginApp* app;
    bool stopping, polling, entryFocused, running;
    unsigned focusMask, visibleMask;
    unsigned shownText; int shownMode; long window; unsigned holds, ignoredHolds; long lastSideHold, lastAutoHold; long long lastSideHoldMs, lastHoldMs, lastFocusMs;
    Checker checker;
    Verifier verifier;
    Quick quick;
    unsigned evIdx, evUses;   // the pool event in use and how often it was sent (kept for the whole HMI run)
    long long entrySinceMs;   // when the entry page last got the focus
    // Car 2026-11-11: BACK / tilt left in Android Auto shows the entry page for a moment before iDrive is put back on a
    // hold state. A push meant for the phone then pressed "Android Auto neu starten" (or a picture mode, which restarts
    // too): the session ended and the phone had to be replugged - the "crash" of that evening. While Android Auto runs,
    // a button pressed within 4 s after the entry page appeared is not carried out.
    bool accidental() { readStatus(&running); return running&&nbt_now_ms()-entrySinceMs<4000; }
    BackToEntry back;
    HoldSlot slots[kHoldCount];
    Entry():app(0),stopping(false),polling(false),entryFocused(false),running(false),focusMask(0),visibleMask(0),
            shownText(0),shownMode(0),window(0),holds(0),ignoredHolds(0),lastSideHold(0),lastAutoHold(0),lastSideHoldMs(-100000),lastHoldMs(-100000),lastFocusMs(0),evIdx(kEvPoolCount-1),evUses(kEvPoolUses),entrySinceMs(0) {
        checker.e=this; verifier.e=this; quick.e=this;
        for(unsigned i=0;i<kHoldCount;++i){slots[i].e=this;slots[i].idx=i;}
    }
    bool holdFocused() const { return focusMask!=0; }
    bool holdVisible() const { return visibleMask!=0; }
    void check(unsigned delay) { if(!checker.pending&&!stopping&&app){checker.pending=true;app->post(&checker,delay);} }
    // 5 s (car 2026-11-08: with the focus in the split screen iDrive gave it back only after ~4.4 s; 2.5 s hid the picture
    // in between)
    void verify() { if(!verifier.pending&&!stopping&&app){verifier.pending=true;app->post(&verifier,5000);} }
    void hold(const char* why) {
        // review 2026-11-09: on every entry with Android Auto running the checker (+30 ms) and the status poll (+50 ms)
        // each sent the event, 50 ms apart and in the middle of iDrive's page transition; in the log of 2026-11-09 the
        // first ignored event was exactly such a pair. One event per second at most.
        if(g_pdcActive){plog("hold skipped: parking assistant on");touch(kHidden);return;}
        const long long tm=nbt_now_ms();
        // too early: look again when the pause is over (a skipped hold used to leave the entry page up for 10 s)
        if(tm-lastHoldMs<400){plog("hold postponed (one was just sent)");check((unsigned)(420-(tm-lastHoldMs)));return;}
        lastHoldMs=tm;lastAutoHold=now_s();
        long t=now_s();
        if(t-window>=60){window=t;holds=0;}
        // at level 0 every BACK / tilt left needs one event, so the guard is wider than the old 10 per minute
        if(++holds>40){plog("hold refused by loop guard (40/min)");touch(kHidden);return;}
        if(evUses>=kEvPoolUses){evIdx=(evIdx+1)%kEvPoolCount;evUses=0;}
        ++evUses;
        const unsigned ev=kEvPoolFirst+evIdx;
        plog(why,(int)holds);
        plog("  focus event",(int)ev);
        plog("  ms since the last focus change",(int)(tm-lastFocusMs>100000?100000:tm-lastFocusMs));
        app->triggerEvent(ev);
        verify();
        if(!quick.pending&&!stopping){quick.pending=true;app->post(&quick,700);}
    }
    // HMI thread, every 500 ms while our page has focus: status text; a slow retry (every 10 s) when the entry page shows
    // while Android Auto runs and the last hold attempt did not take
    void run() {
        if(stopping||!app){polling=false;return;}
        if(!entryFocused&&!holdFocused()){polling=false;return;}
        unsigned text=readStatus(&running);
        if(text!=shownText){bmw::TextID tx(text);app->updateModel(kStatusModel,tx);shownText=text;}
        long t=now_s();
        if(running&&entryFocused&&!holdFocused()&&t-lastAutoHold>=3){lastAutoHold=t;hold("hold (entry page, retry)");}
        app->post(this,500);
    }
    void startPolling(unsigned delay) { if(!polling&&!stopping){polling=true;app->post(this,delay);} }
    static bool entryFocus(void* self,const bmw::Parcel& p) {
        Entry* e=static_cast<Entry*>(self);
        bool focused=false;p.readBool(focused);
        e->entryFocused=focused;e->lastFocusMs=nbt_now_ms();
        if(focused)e->entrySinceMs=e->lastFocusMs;
        plog("entry focus",focused);
        if(focused&&!e->stopping){
            pdcEndIfStuck();                   // else hold() refuses while the parking assistant counts as on
            unlink(kLeave);                    // the driver came back on purpose
            touch(kRequest);
            if(readStatus(&e->running)==kTxtServiceDown)launchService();   // service not running: start it now
            e->startPolling(50);if(e->running)e->check(30);
        }
        return true;
    }
    static bool restartFocus(void* self,const bmw::Parcel& p) {
        Entry* e=static_cast<Entry*>(self);
        bool focused=false;p.readBool(focused);
        plog("restart page focus",focused);
        if(focused&&!e->stopping){
            if(e->accidental()){plog("restart button ignored (pressed right after BACK)");e->app->post(&e->back,400);return true;}
            restartService();
            e->holds=0;e->window=now_s();e->lastSideHoldMs=-100000;   // fresh loop guard for the new session
            e->app->post(&e->back,400);
        }
        return true;
    }
    static bool holdFocus(void* self,const bmw::Parcel& p) {
        HoldSlot* s=static_cast<HoldSlot*>(self); Entry* e=s->e;
        bool focused=false;p.readBool(focused);
        if(focused)e->focusMask|=1u<<s->idx; else e->focusMask&=~(1u<<s->idx);
        e->lastFocusMs=nbt_now_ms();
        plog(focused?"hold focus 1, level":"hold focus 0, level",(int)s->idx);
        if(focused){pdcEndIfStuck();unlink(kLeave);if(!g_pdcActive)unlink(kHidden);e->ignoredHolds=0;e->startPolling(500);}
        else{
            if(access(kHidden,F_OK)!=0)g_aaLeftMs=nbt_now_ms();   // lost the focus with the picture on screen (see onPdc)
            e->check(150);
        }            // decide after the HMI has finished its transition (see Checker)
        return true;
    }
    static bool holdVisibility(void* self,const bmw::Parcel& p) {
        HoldSlot* s=static_cast<HoldSlot*>(self); Entry* e=s->e;
        bool visible=false;p.readBool(visible);
        if(visible)e->visibleMask|=1u<<s->idx; else e->visibleMask&=~(1u<<s->idx);
        return true;
    }
};
void Checker::run() {
    pending=false;
    if(!e||e->stopping||!e->app||e->holdFocused())return;    // BACK only climbed one hold level: nothing to do
    readStatus(&e->running);
    if(unlink(kLeave)==0){plog("check: leave key");g_driverLeftMs=nbt_now_ms();touch(kHidden);return;}
    if(e->running&&e->holdVisible()){
        // tilt right puts the iDrive focus into the split screen: taken back at once, so a normal tilt right is not noticed
        // in Android Auto; a second tilt within 1.5 s still reaches the split screen menu (user request 2026-11-08: not
        // aggressive, the HMI stopped honouring a flood of these events before)
        long long tm=nbt_now_ms();
        if(tm-e->lastSideHoldMs>=1500){e->lastSideHoldMs=tm;e->hold("check: side panel/popup -> hold");}
        else plog("check: side panel/popup, waiting");
        return;
    }
    if(e->running&&e->entryFocused){e->hold("check: entry page reached -> hold");return;}
    plog("check: page left");
    touch(kHidden);                                        // the page was left: hide the picture
}
void Quick::run() {
    pending=false;
    if(!e||e->stopping||!e->app||e->holdFocused())return;
    readStatus(&e->running);
    if(!e->running||!e->entryFocused)return;               // left the page, or the focus is in a side panel
    plog("hold event ignored -> next pool event",(int)(kEvPoolFirst+e->evIdx));
    e->evUses=kEvPoolUses;
    e->lastHoldMs=-100000;
    e->hold("hold (retry after an ignored event)");
}
void ShowPoll::run() {
    if(!app||!e||e->stopping){active=false;return;}
    bool running=false;
    readStatus(&running);
    const long long now=nbt_now_ms();
    if(g_pdcBack){   // after the parking assistant (see g_pdcFromAa): MENU for iDrive (nbt_knob), then the hold
        g_pdcBack=false;
        if(running&&!e->holdFocused()){
            int fd=open(NBT_RAM_HMI_KEY,O_WRONLY|O_CREAT|O_TRUNC,0644);
            if(fd>=0){write(fd,"01\n",3);close(fd);}
            plog("parking assistant off: MENU for iDrive (nbt_knob)",0);
            pdcStep=1;pdcAtMs=now+900;
        }
    }
    if(pdcStep&&now>=pdcAtMs){
        if(e->holdFocused()||!running||g_pdcActive){plog("parking assistant off: done, step",pdcStep);pdcStep=0;}
        else{
            e->hold(pdcStep==1?"after MENU -> hold":"after MENU -> hold again");
            pdcStep=pdcStep==1?2:0;pdcAtMs=now+1500;
        }
    }
    {   // iDrive's call screens (see kCall)
        const bool up=access(kCall,F_OK)==0;
        if(up!=g_callUp){
            g_callUp=up;
            plog(up?"call: connection up":"call: connection gone",0);
            if(up){
                g_callStartMs=now;
                g_callOverAa=running&&(access(kHidden,F_OK)!=0||now-g_aaLeftMs<3000);
                if(g_callOverAa)plog("call over Android Auto: iDrive's call screens are sent back until 6 s after it",0);
            }
            else g_callEndMs=now;
        }
        if(running&&!e->holdFocused()){if(!g_lostSinceMs)g_lostSinceMs=now;}
        else g_lostSinceMs=0;
        if(g_callShowAtMs&&now>=g_callShowAtMs){g_callShowAtMs=0;touch(kShowRequest);plog("call screen: show request after the MENU",0);}
        if(g_callOverAa){
            if(g_driverLeftMs>g_callStartMs){g_callOverAa=false;g_callShowAtMs=0;plog("call screen: the driver chose iDrive",0);}
            else if(!g_callUp&&now-g_callEndMs>6000){g_callOverAa=false;plog("call screens: over",0);}
            else if(running&&!g_pdcActive&&g_lostSinceMs&&now-g_lostSinceMs>=kCallMenuAfterMs&&now-g_callShowMs>=3000){
                g_callShowMs=now;
                touch(kHidden);   // the call screen is on screen
                unlink(kLeave);
                int fd=open(NBT_RAM_HMI_KEY,O_WRONLY|O_CREAT|O_TRUNC,0644);
                if(fd>=0){write(fd,"01\n",3);close(fd);}
                g_callShowAtMs=now+900;
                plog("call screen over Android Auto -> MENU to iDrive",0);
            }
        }
    }
    if(access(kShowRequest,F_OK)==0&&unlink(kShowRequest)==0){
        unlink(kLeave);                    // an iDrive key from before this request (written also while hidden)
        if(!running)plog("show request ignored: no session running",0);
        else if(e->holdFocused()){
            if(!g_pdcActive&&unlink(kHidden)==0)plog("show request: page still focused, picture shown again",0);
            else plog("show request: already on screen",0);
        }
        else{e->hold("show request");retryAtMs=now+1500;}
    }
    if(retryAtMs&&now>=retryAtMs){
        retryAtMs=0;
        // not taken: the driver may have left with an iDrive key in between (no retry then), else the next pool event
        if(access(kLeave,F_OK)!=0&&running&&!e->holdFocused()&&!g_pdcActive){
            e->evUses=kEvPoolUses;e->lastHoldMs=-100000;
            e->hold("show request not taken -> next focus event");
        }
    }
    app->post(this,250);
}
void Verifier::run() {
    pending=false;
    if(!e||e->stopping||!e->app||e->holdFocused())return;
    plog("verify: no hold state focused -> hide");
    ++e->ignoredHolds;
    touch(kHidden);
}
// --- "NBT neu starten" (taken from valinet's fork, https://github.com/valinet/nbt-android-auto, PolyForm NC) ----------
// Page 33 asks, its only button leads to the inert page 34. When page 34 gets the focus, nbt_reset from the package
// sends UDS 11 01 (hardReset) to the head unit through the gateway's HSFZ port, the same request as Tool32's
// STEUERGERAETE_RESET. No HMI process is touched.
// Guards (the HMI may restore the last page after a reboot, which must never restart the head unit again):
//   - nothing within the first 30 s after boot (a mistake here would be a reboot loop)
//   - only when page 33 got the focus less than 2 minutes before (the driver opened it and pushed the button)
//   - at most one start per 30 s (lifted again when the attempt failed)
// Page 34 says why nothing happens: a guard's reason, or nbt_reset's result. nbt_reset runs through /bin/sh, which
// writes its exit code to /fs/ram3/nbt-reboot.rc; a Runnable on the HMI thread polls that file every 500 ms for 20 s.
// The gateway address comes from the file "gateway" in the package (one line, e.g. 169.254.102.32); without it
// nbt_reset tries the HSFZ broadcast. nbt_reset's output: /fs/ram3/nbt-reboot.log.
const unsigned kSysAskState=33, kSysGoState=34, kSysModel=85;
enum { kTxtSysRestarting=24, kTxtSysTooEarly=25, kTxtSysRunning=26, kTxtSysOpenAgain=27, kTxtSysNoGateway=28,
       kTxtSysRefused=29, kTxtSysNoAnswer=30 };
const char* const kSysRc="/fs/ram3/nbt-reboot.rc";
const char* const kSysLog="/fs/ram3/nbt-reboot.log";
const char* const kSysTool=NBT_PKG_DIR "/nbt_reset";
// ponytail: the gateway address is a file written once (by the installer, which can send the HSFZ broadcast, or by
// hand); a car whose gateway address changes needs the file rewritten. Finding it from the head unit is open.
const char* const kSysGatewayFile=NBT_PKG_DIR "/gateway";
const long kSysBootGuard=30, kSysAskWindow=120, kSysRepeatGuard=30;
long g_sysAsk=-100000, g_sysLastRun=-100000;
bmw::PluginApp* g_sysApp=0;
void sysShow(unsigned text) { if(g_sysApp){bmw::TextID tx(text);g_sysApp->updateModel(kSysModel,tx);} }

// first line of the gateway file, digits and dots only; empty if missing
void sysGateway(char* out,size_t size) {
    out[0]=0;
    int fd=open(kSysGatewayFile,O_RDONLY);
    if(fd<0)return;
    char buf[32]; ssize_t n=read(fd,buf,sizeof(buf)-1); close(fd);
    if(n<=0)return;
    size_t i=0;
    while(i<(size_t)n&&i+1<size&&((buf[i]>='0'&&buf[i]<='9')||buf[i]=='.')){out[i]=buf[i];++i;}
    out[i]=0;
}

bool sysRunReset() {
    char gw[20]; sysGateway(gw,sizeof(gw));
    int out=open(kSysLog,O_WRONLY|O_CREAT|O_APPEND,0644);
    int nul=open("/dev/null",O_RDWR);
    if(nul<0){if(out>=0)close(out);return false;}
    int fdmap[3]={nul,out>=0?out:nul,out>=0?out:nul};
    struct inheritance inh;
    memset(&inh,0,sizeof(inh));
    inh.flags=SPAWN_SETGROUP|SPAWN_SETSIGDEF|SPAWN_SETSIGMASK|SPAWN_NOZOMBIE;
    inh.pgroup=SPAWN_NEWPGROUP;
    sigfillset(&inh.sigdefault);
    sigemptyset(&inh.sigmask);
    // through /bin/sh only to get the exit code into kSysRc (gw: digits and dots only, see sysGateway)
    char cmd[256];
    snprintf(cmd,sizeof(cmd),"%s %s; echo $? > %s",kSysTool,gw,kSysRc);
    char* argv[]={(char*)"/bin/sh",(char*)"-c",cmd,0};
    // the HMI's own environment: its LD_LIBRARY_PATH finds libsocket.so.3 (valinet's car 2026-11-12: with PATH only,
    // the loader failed with "Could not load library libsocket.so.3")
    bool ok=spawn("/bin/sh",3,fdmap,&inh,argv,environ)>=0;
    close(nul);
    if(out>=0)close(out);
    return ok;
}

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
        if(rc==0){plog("system restart: reset accepted",0);return;}     // the head unit restarts: "Restarting ..." stays
        plog("system restart failed, nbt_reset exit",rc);
        sysShow(rc==2?kTxtSysRefused:rc==3?kTxtSysNoAnswer:kTxtSysNoGateway);
        g_sysLastRun=-100000;                                          // failed: a new attempt is allowed at once
    }
};
SysPoll g_sysPoll;

int g_sysHandlerObject=0;   // a null delegate object makes the HMI skip the handler (valinet's car 2026-11-12)
bool sysAskFocus(void*,const bmw::Parcel& p) {
    bool focused=false;p.readBool(focused);
    if(focused){g_sysAsk=mono_s();plog("system restart page focus",1);}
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
    plog("system restart requested, running nbt_reset",0);
    sysShow(kTxtSysRestarting);
    unlink(kSysRc);
    if(!sysRunReset()){plog("system restart: could not start nbt_reset",0);sysShow(kTxtSysNoGateway);g_sysLastRun=-100000;return true;}
    g_sysPoll.start();
    return true;
}

Entry entry;
bool created=false;
bmw::IPluginApp* create(bmw::IDispatcher& d,const char* name,const bmw::Bundle& p,const bmw::Bundle& c) {
    if(created)return 0;
    bmw::PluginApp* app=new bmw::PluginApp(d,bmw::BasicString<char>(name),p,c);
    entry.app=app;entry.stopping=false;entry.polling=false;entry.checker.e=&entry;entry.checker.pending=false;entry.verifier.e=&entry;entry.verifier.pending=false;entry.quick.e=&entry;entry.quick.pending=false;
    entry.focusMask=entry.visibleMask=0;
    bmw::ActionDelegate onEntry={&entry,&Entry::entryFocus};
    app->addHandler(kEntryState,kFocus,onEntry);
    entry.back.app=app;entry.shownMode=0;
    bmw::ActionDelegate onRestart={&entry,&Entry::restartFocus};
    app->addHandler(kRestartState,kFocus,onRestart);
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
    created=true;
    touch(kHidden);   // nothing is shown before the page is opened
    unlink(kShowRequest);                         // a request left from before this HMI start
    plog("app start at create",app->start()?1:0); // valinet: nothing post()ed runs before the page was first opened otherwise
    g_show.app=app;g_show.e=&entry;g_show.active=true;g_show.pdcStep=0;g_show.retryAtMs=0;app->post(&g_show,5000);
    g_cds.app=app;app->post(&g_cds,3000);
    g_parkHook.app=app;g_parkHook.tries=0;g_phGiveUp=false;app->post(&g_parkHook,4000);
    {
        pthread_attr_t at; pthread_t th;
        pthread_attr_init(&at); pthread_attr_setdetachstate(&at,PTHREAD_CREATE_DETACHED);
        pthread_create(&th,&at,autostartThread,0);
        pthread_attr_destroy(&at);
    }
    return reinterpret_cast<bmw::IPluginApp*>(app);
}
void destroy(bmw::IPluginApp* p) {
    if(!created)return;
    entry.stopping=true;
    touch(kHidden);
    g_parkHook.app=0;
    phRestore();   // before this library can go: iDrive must not call into it any more
    entry.checker.e=0;entry.verifier.e=0;entry.quick.e=0;entry.back.app=0;g_sysApp=0;g_show.e=0;g_show.app=0;g_show.active=false;g_cds.app=0;
    delete reinterpret_cast<bmw::PluginApp*>(p);   // native handler drops the queued runnable (entry is static)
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

// iDrive plugin: buttons iDrive must not see while CarPlay is on screen: the steering wheel's voice button (Siri) and
// the controller's RADIO button (CarPlay's Now Playing). Not car-tested.
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// HmiMain3D's handler of MOST PTTButton1 (onPTTButtonStatus(this): it reads the button's state itself, turns it into
// its PTT key and times the long press) is registered on the device object as a delegate {object, function, adjustment}.
// We put ours in place of the function in that delegate: while nbt_knob says the next press is Siri's (NBT_RAM_PTT_SIRI,
// rewritten by it, so a dead nbt_knob gives the button back), ours does nothing, so iDrive's voice control does not
// start, and nbt_knob, which sees the button on MOST, sends Siri's key. A press iDrive already has (its long press
// timer at +0x54 running, or fired: +0x5c) always reaches it to the end. Found by the name string its own assert
// pushes, and only used if it tests those two fields as analyzed (firmware 003_009_004); no file of BMW's is changed.

// The controller's buttons arrive in CHmiCCSController::onCCSPushButton(this, update), registered the same way. It
// reads the button from its proxy (this+0x94, +0x7ec): state +0x88 (0 released), group +0x90, number +0x94. RADIO is
// group 0, number 8 (ccs_decoder's "COM"). Swallowed from press to release while NBT_RAM_RADIO_OURS is fresh.
typedef void (*PttFn)(void*);
typedef void (*CcsFn)(void*,void*);

struct Delegate { unsigned long orig; unsigned long hook; unsigned long* slot[4]; int slots; int result; };
static Delegate g_ptt, g_ccs;

// nbt_knob rewrites these while the button is ours, so a dead nbt_knob gives it back
static bool flagFresh(const char* path){
    struct stat st;
    const long long age=stat(path,&st)==0?(long long)(time(0)-st.st_mtime):-1;
    return age>=0&&age<=3;
}

static void pttHook(void* self){
    const unsigned char* const s=(const unsigned char*)self;
    if(flagFresh(NBT_RAM_PTT_SIRI)&&*(const unsigned*)(s+0x54)==0&&!s[0x5c])return;
    ((PttFn)g_ptt.orig)(self);
}

static void ccsHook(void* self,void* update){
    static bool held=false, ours=false;
    static int logged=0;
    const unsigned char* const c=*(const unsigned char* const*)((const unsigned char*)self+0x94);
    if(c){
        const unsigned state=*(const unsigned*)(c+0x7ec+0x88);
        const unsigned group=*(const unsigned*)(c+0x7ec+0x90), number=*(const unsigned*)(c+0x7ec+0x94);
        if(group==0&&number==8){
            if(state==1||(state==2&&!held)){ held=true; ours=flagFresh(NBT_RAM_RADIO_OURS); }
            const bool keep=held&&ours;
            if(!state)held=false;
            if(logged<30){ ++logged; plog(keep?"radio button: kept from iDrive, state":"radio button: iDrive's, state",(int)state); }
            if(keep)return;
        }
    }
    ((CcsFn)g_ccs.orig)(self,update);
}

static bool hasBytes(const unsigned char* p,int n,const char* four){
    for(int i=0;i<n;++i)if(!memcmp(p+i,four,4))return true;
    return false;
}

// 1 installed, 0 not yet (the delegate is not there), -1 never (not the handler we know)
static int hookInstall(Delegate& d,const char* name,const char* check1,const char* check2){
    static OeMap maps[1024];
    const int n=oeMaps(maps,1024);
    if(!n)return 0;
    const unsigned long str=oeFindStr(maps,n,name);
    const unsigned long fn=str?oeFuncByPushRef(maps,n,str):0;
    if(!fn||!oeInMaps(maps,n,fn+0x1ff,1))return -1;
    if(!hasBytes((const unsigned char*)fn,0x200,check1)||!hasBytes((const unsigned char*)fn,0x200,check2))return -1;
    d.orig=fn;
    for(int m=0;m<n&&d.slots<4;++m){
        if(!maps[m].w)continue;
        unsigned long* p=(unsigned long*)(unsigned long)maps[m].start;
        unsigned long* const end=(unsigned long*)(unsigned long)maps[m].end;
        for(p+=1;p+1<end&&d.slots<4;++p){
            if(*p!=fn||p[1]!=0)continue;          // the function, no this-adjustment
            const unsigned long obj=p[-1];        // before it, the handler's object: writable, with a vtable
            if((obj&3)||!oeInMaps(maps,n,obj,0)||!oeInRodata(maps,n,*(const unsigned long*)obj))continue;
            *p=d.hook;
            d.slot[d.slots++]=p;
        }
    }
    return d.slots?1:0;
}

static void hookRestore(Delegate& d,const char* flag){
    for(int i=0;i<d.slots;++i)
        if(*d.slot[i]==d.hook)*d.slot[i]=d.orig;
    d.slots=0;
    unlink(flag);
}

void pttRestore(){
    pthread_mutex_lock(&g_oeMu);
    hookRestore(g_ptt,NBT_RAM_PTT_HOOK);
    hookRestore(g_ccs,NBT_RAM_RADIO_HOOK);
    pthread_mutex_unlock(&g_oeMu);
}

static void hookTry(Delegate& d,const char* name,const char* check1,const char* check2,const char* flag,
                    const char* what,bool last){
    if(d.result)return;
    pthread_mutex_lock(&g_oeMu);
    int r=0;
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_oeJump,1)==0)r=hookInstall(d,name,check1,check2);
    else r=-1;                               // a fault while looking
    sigaction(SIGSEGV,&old,NULL);
    pthread_mutex_unlock(&g_oeMu);
    char msg[96];
    if(r>0){
        const int fd=open(flag,O_WRONLY|O_CREAT,0644);   // nbt_knob: the button may be CarPlay's
        if(fd>=0)close(fd);
        snprintf(msg,sizeof msg,"%s button: handler hooked, places",what);
        plog(msg,d.slots);
    } else if(r<0||last){
        snprintf(msg,sizeof msg,"%s button: %s, the button stays iDrive's",what,
                 r<0?"not the handler we know":"handler not found registered");
        plog(msg,0);
    }
    d.result=r;
}

// from the 250 ms poll, on the HMI's thread: every 2 s until installed, at most 20 times
void pttTick(){
    static int tries=0;
    static long long next=0;
    const long long now=now_ms();
    if(tries>=20||(next&&now<next))return;
    next=now+2000;
    if(!tries++){                            // an earlier HMI's
        unlink(NBT_RAM_PTT_HOOK);
        unlink(NBT_RAM_RADIO_HOOK);
        g_ptt.hook=(unsigned long)&pttHook;
        g_ccs.hook=(unsigned long)&ccsHook;
    }
    hookTry(g_ptt,"onPTTButtonStatus",
            "\x83\x7b\x54\x00",      // cmpl $0,0x54(%ebx)
            "\x80\x7b\x5c\x00",      // cmpb $0,0x5c(%ebx)
            NBT_RAM_PTT_HOOK,"voice",tries>=20);
    hookTry(g_ccs,"CCS button pressed: uKeyCode=%d",   // its own trace text; its name is in the image twice
            "\x8b\x83\x94\x00",      // mov 0x94(%ebx),%eax
            "\x05\xec\x07\x00",      // add $0x7ec,%eax
            NBT_RAM_RADIO_HOOK,"radio",tries>=20);
}

}  // namespace plug

// iDrive plugin: the steering wheel's voice button is Siri's while CarPlay is on screen (not car-tested)
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// HmiMain3D's handler of MOST PTTButton1 (onPTTButtonStatus(this): it reads the button's state itself, turns it into
// its PTT key and times the long press) is registered on the device object as a delegate {object, function, adjustment}.
// We put ours in place of the function in that delegate: while nbt_knob says the next press is Siri's (NBT_RAM_PTT_SIRI,
// rewritten by it, so a dead nbt_knob gives the button back), ours does nothing, so iDrive's voice control does not
// start, and nbt_knob, which sees the button on MOST, sends Siri's key. A press iDrive already has (its long press
// timer at +0x54 running, or fired: +0x5c) always reaches it to the end. Found by the name string its own assert
// pushes, and only used if it tests those two fields as analyzed (firmware 003_009_004); no file of BMW's is changed.

typedef void (*PttFn)(void*);
static PttFn g_pttOrig=0;
static unsigned long* g_pttSlot[4];
static int g_pttSlots=0;

static void pttHook(void* self){
    struct stat st;
    const unsigned char* const s=(const unsigned char*)self;
    const long long age=stat(NBT_RAM_PTT_SIRI,&st)==0?(long long)(time(0)-st.st_mtime):-1;
    if(age>=0&&age<=3&&*(const unsigned*)(s+0x54)==0&&!s[0x5c])return;
    g_pttOrig(self);
}

static bool hasBytes(const unsigned char* p,int n,const char* four){
    for(int i=0;i<n;++i)if(!memcmp(p+i,four,4))return true;
    return false;
}

// 1 installed, 0 not yet (the delegate is not there), -1 never (not the handler we know)
static int pttInstall(){
    static OeMap maps[1024];
    const int n=oeMaps(maps,1024);
    if(!n)return 0;
    const unsigned long str=oeFindStr(maps,n,"onPTTButtonStatus");
    const unsigned long fn=str?oeFuncByPushRef(maps,n,str):0;
    if(!fn||!oeInMaps(maps,n,fn+0x1ff,1))return -1;
    if(!hasBytes((const unsigned char*)fn,0x200,"\x83\x7b\x54\x00")||   // cmpl $0,0x54(%ebx)
       !hasBytes((const unsigned char*)fn,0x200,"\x80\x7b\x5c\x00"))    // cmpb $0,0x5c(%ebx)
        return -1;
    g_pttOrig=(PttFn)fn;
    for(int m=0;m<n&&g_pttSlots<4;++m){
        if(!maps[m].w)continue;
        unsigned long* p=(unsigned long*)(unsigned long)maps[m].start;
        unsigned long* const end=(unsigned long*)(unsigned long)maps[m].end;
        for(p+=1;p+1<end&&g_pttSlots<4;++p){
            if(*p!=fn||p[1]!=0)continue;          // the function, no this-adjustment
            const unsigned long obj=p[-1];        // before it, the handler's object: writable, with a vtable
            if((obj&3)||!oeInMaps(maps,n,obj,0)||!oeInRodata(maps,n,*(const unsigned long*)obj))continue;
            *p=(unsigned long)&pttHook;
            g_pttSlot[g_pttSlots++]=p;
        }
    }
    return g_pttSlots?1:0;
}

void pttRestore(){
    pthread_mutex_lock(&g_oeMu);
    for(int i=0;i<g_pttSlots;++i)
        if(*g_pttSlot[i]==(unsigned long)&pttHook)*g_pttSlot[i]=(unsigned long)g_pttOrig;
    g_pttSlots=0;
    unlink(NBT_RAM_PTT_HOOK);
    pthread_mutex_unlock(&g_oeMu);
}

// from the 250 ms poll, on the HMI's thread: every 2 s until installed, at most 20 times
void pttTick(){
    static int tries=0;
    static long long next=0;
    const long long now=now_ms();
    if(tries>=20||(next&&now<next))return;
    next=now+2000;
    if(!tries++)unlink(NBT_RAM_PTT_HOOK);   // an earlier HMI's
    pthread_mutex_lock(&g_oeMu);
    int r=0;
    struct sigaction sa,old; memset(&sa,0,sizeof sa); sa.sa_handler=oeSegvGuard; sigaction(SIGSEGV,&sa,&old);
    if(sigsetjmp(g_oeJump,1)==0)r=pttInstall();
    else { r=-1; plog("voice button: fault while installing",0); }
    sigaction(SIGSEGV,&old,NULL);
    pthread_mutex_unlock(&g_oeMu);
    if(r>0){
        const int fd=open(NBT_RAM_PTT_HOOK,O_WRONLY|O_CREAT,0644);   // nbt_knob: a short press may be Siri's
        if(fd>=0)close(fd);
        plog("voice button: handler hooked, places",g_pttSlots);
    } else if(r<0||tries>=20)
        plog(r<0?"voice button: not the handler we know, the button stays iDrive's":"voice button: handler not found registered, the button stays iDrive's",0);
    if(r)tries=20;
}

}  // namespace plug

// iDrive plugin: the System page: questions and actions
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

static const char* const kSysLog=NBT_RAM_REBOOT_LOG;

static const long kSysBootGuard=30, kSysAskWindow=120, kSysRepeatGuard=30;

long g_sysAsk=-100000, g_sysLastRun=-100000;

bmw::PluginApp* g_sysApp=0;

void sysShow(unsigned text) { if(g_sysApp){bmw::TextID tx(text);g_sysApp->updateModel(kSysModel,tx);} }

// a program of the slot through /bin/sh, its exit code into rc; stdout and stderr appended to log. The HMI's own
// environment: its LD_LIBRARY_PATH finds libsocket.so.3 (car 2026-11-12: with PATH only, the loader failed with
// "Could not load library libsocket.so.3")
static bool runSlotProgram(const char* name,const char* args,const char* log,const char* rc) {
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

static bool sysRunReset() { return runSlotProgram("nbt_reset","",kSysLog,kSysRc); }

static SysPoll g_sysPoll;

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

}  // namespace plug

// iDrive plugin: the two program slots and the one in use
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// The slot this plugin was loaded from (user 2026-12-06): the loader writes it to /fs/ram3/nbt-cp-slot-info
// ("running=a", cp_loader.c). boot.sh, nbt_reset and the other programs of this version are in that slot's folder; the
// settings stay in kPkgDir, shared by both slots. Not loaded from a slot (no such line): kPkgDir, as before.
static const char* const kSlotInfo=NBT_RAM_SLOT_INFO;

char g_slot=0;

static char g_slotDir[128];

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

// the slot file: the one the loader starts ("a" / "b", a when missing or unreadable, as cp_loader.c reads it)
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

}  // namespace plug

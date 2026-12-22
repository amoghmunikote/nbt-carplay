// iDrive plugin: the settings pages' values
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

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

}  // namespace plug

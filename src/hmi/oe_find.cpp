// iDrive plugin: finding the HMI's own classes and functions in memory
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// --- Online Entertainment (OE) service takeover -----------------------------------------------------------------------
// Takes over BMW's Online Entertainment row in Multimedia (command id 4, audio source f3) so it becomes
// "CarPlay" (translated via text id kTxtTitleAny = 1), opens our hold state (remote id 13, global HmiId
// resolved dynamically from CRemoteApplicationIds), keeps native command id 4 so updateSelectionMark ticks it when f3
// is active, and handles MEDIA presses via our replaced CMultimediaOEService::requestBestState. Works identically
// whether OE is provisioned or not. No BMW binary is modified on disk; only vtable pointers in writable heap objects
// are swapped to replacement vtables in our .data section. All addresses and offsets are resolved at runtime by name
// strings and Itanium C++ ABI RTTI (no hardcoded build addresses).
sigjmp_buf g_oeJump;

void oeSegvGuard(int) { siglongjmp(g_oeJump,1); }

pthread_mutex_t g_oeMu=PTHREAD_MUTEX_INITIALIZER;

// One procfs list for the three scans (they all run under g_oeMu), not a static 96 KB in each: 192 KB less of
// HmiMain3D's RAM for good. Not mapped per call: the scans read every mapping in the list, and one freed after the
// list was taken would fault. got is the process's whole count, which can be more than the list holds: only the
// entries filled are read.
int oeMaps(OeMap* out,int omax){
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

int oeInMaps(const OeMap* m,int n,unsigned long a,int needExec){
    for(int i=0;i<n;++i) if(a>=m[i].start&&a<m[i].end&&(!needExec||m[i].x))return 1;
    return 0;
}

int oeInRodata(const OeMap* m,int n,unsigned long a){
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

unsigned long oeFindStr(const OeMap* m,int n,const char* s){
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

int oeIsFunc(unsigned long f){
    return f&&*(unsigned char*)f==0x55&&*(unsigned char*)(f+1)==0x89&&*(unsigned char*)(f+2)==0xe5;
}

// find `68 <imm>` (push imm32) in executable maps; walk back to the nearest 55 89 e5; returns the function entry or 0
unsigned long oeFuncByPushRef(const OeMap* m,int n,unsigned long imm){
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
unsigned long oeVtableByRtti(const OeMap* m,int n,unsigned long nameAddr){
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
long oeBaseOffset(const OeMap* m,int n,unsigned long ti,const char* want,long off,int depth,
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
int oeCmdIdByTrace(const OeMap* m,int n,const char* fmt,int* sites){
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

unsigned long oeClassTi(const OeMap* m,int n,unsigned long x){
    if(!oeInMaps(m,n,x,0)||!oeInMaps(m,n,x+3,0))return 0;
    const unsigned long vt=*(volatile unsigned int*)x;
    if(!oeInRodata(m,n,vt)||!oeInRodata(m,n,vt-4))return 0;
    const unsigned long ti=*(unsigned int*)(vt-4);
    return oeTiName(m,n,ti)?ti:0;
}

// Decode an x86 GCC non-virtual this-adjustment thunk (`addl $imm, 4(%esp)` + jmp/fallthrough) to its target function.
unsigned long oeThunkTarget(const OeMap* m,int n,unsigned long thk){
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
int oeCopyVtable(const OeMap* m,int n,unsigned long origVt,unsigned long* dst,int maxSlots){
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

int oeFindSlot(const unsigned long* vtSlots,int cnt,unsigned long target,int fallback){
    if(target){
        for(int i=0;i<cnt;++i) if(vtSlots[i]==target)return i;
    }
    return (fallback>=0&&fallback<cnt)?fallback:-1;
}

}  // namespace plug

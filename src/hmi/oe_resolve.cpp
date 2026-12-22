// iDrive plugin: what the menu takeover needs, looked up once
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// Resolved build-independent symbols, RTTI offsets, live heap objects, and replacement vtables
unsigned long g_oeSelVt=0,g_oeSelTi=0;

unsigned long g_oeSvcVt=0,g_oeSvcTi=0;

static unsigned long g_oeBtnVt=0,g_oeBtnTi=0;

unsigned long g_oeAppMgrVt=0;

unsigned long g_oeAdd=0,g_oeRowVis=0,g_oeRowVisCmd=0,g_oeSetVal=0;

long g_oeSelBase=-1,g_oeSelEnd=-1,g_oeSelProvOff=-1,g_oeSelConnOff=-1,g_oeSelCtxOff=-1;

long g_oeSvcBspOff=-1,g_oeSvcProvOff=-1,g_oeSvcCtxOff=-1;

int g_oeCmdId=-1;

unsigned long g_oeSelObj=0,g_oeSvcObj=0,g_oeModelQ=0,g_oeAppMgrObj=0;

unsigned long g_oeHoldHmiId=0;       // global HmiId for our hold state 13 (e.g., 70001)

unsigned long g_oeTitleHandles[2]={0,0}; // SHmiResourceHandle for Any(1), Apple CarPlay(57)

bool g_oeHooked=false;

bool g_oeAppMgrHooked=false;

bool g_oeRegistered=false;

int g_oeAppliedTitleKind=-1;         // -1 = not yet applied; 0 = Any, 1 = Apple CarPlay

bool g_oeGiveUp=false;

int g_oeRetries=0;

long long g_oeNextTryMs=0;

volatile int g_oeLeaveBack=0;

long long g_oeLeaveBackAtMs=0;

long long g_oeSrcChangeMs=0;   // last onAudioSourceConnected/Disconnected on tHMI_Main (guards oeHookRequestBestState)

int g_oeMacroSavedHold=0;

int g_oeAudioCmdSlot=-1;

unsigned long g_oeGetAudioCmdFn=0;

unsigned long g_oeGetAudioDevFn=0,g_oeGetActiveSrcFn=0,g_oeIsMmSrcFn=0;

// Replacement vtables in writable .data (each starts with [0]=offset_to_top, [1]=type_info*, [2..]=slots)
unsigned long g_oeSvcVtNew[2+64];

unsigned long g_oeSvcBspVtNew[2+32];

unsigned long g_oeSvcProvVtNew[2+16];

unsigned long g_oeSelVtNew[2+128];

unsigned long g_oeSelProvVtNew[2+16];

unsigned long g_oeSelConnVtNew[2+8];

unsigned long g_oeAppMgrVtNew[2+16];

unsigned long g_oeSvcVtOrig=0,g_oeSvcBspVtOrig=0,g_oeSvcProvVtOrig=0;

unsigned long g_oeSelVtOrig=0,g_oeSelProvVtOrig=0,g_oeSelConnVtOrig=0,g_oeAppMgrVtOrig=0;

unsigned long g_oeOrigGetBestState=0;

unsigned long g_oeOrigGetBestStateImpl=0;

unsigned long g_oeOrigOnConn0=0,g_oeOrigOnConn1=0;

unsigned long g_oeOrigGetActiveApp=0;

unsigned long g_oeOrigActivateMacroApp=0;

static int oeIsTableModel(const OeMap* m,int n,unsigned long x){
    if(!oeClassTi(m,n,x))return 0;
    for(unsigned long a=*(volatile unsigned int*)x;oeInRodata(m,n,a)&&oeInRodata(m,n,a+3);a+=4){
        const unsigned long f=*(unsigned int*)a;
        if(f==g_oeRowVis)return 1;
        if(!oeInMaps(m,n,f,1))return 0;
    }
    return 0;
}

unsigned long oeModelIn(const OeMap* m,int n,unsigned long x,int words,long* at){
    unsigned long model=0; int hits=0;
    for(int i=0;i<words;++i){
        if(!oeInMaps(m,n,x+4*(unsigned long)i,0)||!oeInMaps(m,n,x+4*(unsigned long)i+3,0))break;
        const unsigned long y=*(volatile unsigned int*)(x+4*(unsigned long)i);
        if(y&&y!=model&&oeIsTableModel(m,n,y)){ model=y; *at=4*i; ++hits; }
    }
    return hits==1?model:0;
}

int oeResolve(){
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
void oeResolvePluginIdsLocked(){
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
                if(!strstr(appName,"NbtAppleCarplay"))continue;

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
void oeApplyRowLabelLocked(int kind){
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

}  // namespace plug

// iDrive plugin: installing and removing the hooks
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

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

void oeRestoreVtables(){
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

void oeSyncRowLabel(int kind){
    const int k=kind==1?1:0;
    const int want=g_oeTitleHandles[k]?k:0;
    if(!g_oeHooked||g_oeAppliedTitleKind<0||want==g_oeAppliedTitleKind||!g_oeTitleHandles[want])return;
    pthread_mutex_lock(&g_oeMu);
    oeApplyRowLabelLocked(want);
    pthread_mutex_unlock(&g_oeMu);
}

void oeDeferredTick(){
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

}  // namespace plug

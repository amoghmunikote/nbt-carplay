// iDrive plugin: the HMI functions we stand in front of
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// Deferred registration + row label update (runs once integration has assigned our hold state's global HmiId).
void oeEnsureDeferredLocked(){
    if(!g_oeHooked)return;
    oeResolvePluginIdsLocked();
    if(!g_oeRegistered&&g_oeHoldHmiId&&g_oeSelObj&&g_oeAdd&&g_oeCmdId>=0){
        ((void(*)(unsigned long,int,unsigned long,int))g_oeAdd)(g_oeSelObj+(unsigned long)g_oeSelBase,g_oeCmdId,g_oeHoldHmiId,0);
        if(g_oeModelQ&&g_oeRowVisCmd)
            ((void(*)(unsigned long,int,int))g_oeRowVisCmd)(g_oeModelQ,g_oeCmdId,1);
        g_oeRegistered=true;
        char msg[160];
        snprintf(msg,sizeof msg,"oe register: addMainTableState(cmd=%d, HmiId=%lu) + row visible",g_oeCmdId,g_oeHoldHmiId);
        plog(msg,0);
    }
    const int kind=g_phoneKind==1?1:0;
    const int useKind=g_oeTitleHandles[kind]?kind:0;
    if(g_oeAppliedTitleKind!=useKind&&g_oeTitleHandles[useKind])
        oeApplyRowLabelLocked(useKind);
}

void oeProcessLeaveBack(Entry* e){
    if(!g_oeLeaveBack||!e||e->stopping||!e->app)return;
    g_oeLeaveBack=0;
    if(e->holdFocused()){
        static bmw::Parcel* off=new bmw::Parcel(false);
        e->app->setProperty(kHoldState,kTuiFullscreenProperty,*off);   // full screen keeps BACK from iDrive
        g_backKeyAtMs=now_ms()+300;
    } else {
        g_backKeyAtMs=now_ms();
    }
    e->showUntilMs=0;
    plog("oe hook: MEDIA while on hold page -> normal view + BACK to iDrive",0);
}

// Sync Multimedia's table model Q checkmark on HmiMain3D's own tHMI_Main thread whenever CDevConnectionMaster
// notifies CMultimediaActivitySelection (IDevConnectionMasterListener::onAudioSourceConnected / Disconnected).
// - HmiMain3D's own updateSelectionMark() skips Q->setRowSelected() whenever Multimedia's lastMainState is a media
//   source (e.g. Music collection), relying on mainStateChanged() which never sees our app 16 (CarSharing) hold page.
// - Running on tHMI_Main on actual audio-source changes has zero polling lag, never races with mainStateChanged() when
//   clicking Music collection before MOST leaves F3, ticks CarPlay/AA (cmdId 4) only while F3 is active, and always
//   re-ticks Music collection / CD/DVD / External devices when audio switches back to them (so BACK shows them ticked).
static void oeHookOnConnSync(void* selfSel,const char* why){
    g_oeSrcChangeMs=now_ms();
    if(!selfSel||!g_oeModelQ||g_oeCmdId<0||!g_oeGetAudioCmdFn)return;
    const int audioCmd=((int(*)(void*))g_oeGetAudioCmdFn)(selfSel);
    bool isMM=false;
    if(g_oeSelCtxOff>=0&&g_oeGetAudioDevFn&&g_oeGetActiveSrcFn&&g_oeIsMmSrcFn){
        void* const dev=((void*(*)(unsigned long))g_oeGetAudioDevFn)((unsigned long)selfSel+(unsigned long)g_oeSelCtxOff);
        if(dev){
            const int src=((int(*)(void*,int))g_oeGetActiveSrcFn)(dev,0);
            isMM=(((unsigned char(*)(void*,int))g_oeIsMmSrcFn)(dev,src)!=0);
        }
    } else {
        isMM=(audioCmd==g_oeCmdId)?Entry::onAaSource():(audioCmd>0);
    }
    const unsigned long qVt=*(volatile unsigned int*)g_oeModelQ;
    typedef void (*SetSelFn)(unsigned long,int,bool);
    const SetSelFn setSel=*(const SetSelFn*)(qVt+0x54);
    if(isMM&&audioCmd>0){
        const int targetIdx=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+0x20)))(g_oeModelQ,audioCmd);
        if(targetIdx>=0){
            const int rows=((int(*)(unsigned long))(*(unsigned int*)(qVt+0x40)))(g_oeModelQ);
            for(int r=0;r<rows&&r<64;++r){
                const int cmd=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+0x1c)))(g_oeModelQ,r);
                if(cmd==100||cmd==101)continue;   // skip Sound / Tone (matches updateSelectionMark)
                setSel(g_oeModelQ,r,r==targetIdx);
            }
        }
    } else if(audioCmd==g_oeCmdId){
        const int oeIdx=((int(*)(unsigned long,int))(*(unsigned int*)(qVt+0x20)))(g_oeModelQ,g_oeCmdId);
        if(oeIdx>=0) setSel(g_oeModelQ,oeIdx,false);
    }
    char msg[128];
    snprintf(msg,sizeof msg,"oe checkmark (%s): isMM=%d audioCmd=%d",why,isMM?1:0,audioCmd);
    plog(msg,0);
}

void oeHookOnConn0(void* selfSel){
    if(g_oeOrigOnConn0) ((void(*)(void*))g_oeOrigOnConn0)(selfSel);
    oeHookOnConnSync(selfSel,"conn");
}

void oeHookOnConn0Thunk(void* selfConn){
    oeHookOnConn0((char*)selfConn-g_oeSelConnOff);
}

void oeHookOnConn1(void* selfSel){
    if(g_oeOrigOnConn1) ((void(*)(void*))g_oeOrigOnConn1)(selfSel);
    oeHookOnConnSync(selfSel,"disc");
}

void oeHookOnConn1Thunk(void* selfConn){
    oeHookOnConn1((char*)selfConn-g_oeSelConnOff);
}

// --- Replacement virtual methods for CMultimediaOEService, CMultimediaActivitySelection & CHmiApplicationManager ------
// Hook CHmiApplicationManager::activateMacroApplication(int macroApp, bool open) (slot 6) so that if our hold page
// (CarPlay) was on screen when PDC / SideView / NightVision opened, closing it always returns directly
// to our hold page regardless of which audio source is active. All other screens keep stock BMW behavior.
// Note: on close (open == false), CMacroKeysController already verifies PDC is active (curApp == 10 or state 0x8cab)
// before calling activateMacroApplication, and curApp is not always 10 when state 0x8cab is active, so we do NOT gate
// close on inMacro.
static void oeHookActivateMacroApplication(void* self,int macroApp,bool open){
    const int curApp=g_oeOrigGetActiveApp?((int(*)(void*))g_oeOrigGetActiveApp)(self):-1;
    const bool inMacro=(curApp==10||curApp==11||curApp==12);
    if(open){
        if(!inMacro){
            g_oeMacroSavedHold=parkSavedHold(g_oeMacroSavedHold,entry.holdFocused(),g_pdcActive);
            char msg[160];
            snprintf(msg,sizeof msg,"oe hook: activateMacroApplication(app=%d, open=1) curApp=%d holdFocused=%d",
                     macroApp,curApp,g_oeMacroSavedHold);
            plog(msg,0);
        }
        // the park display can open before CDS says R (car: 0.37 s): the picture goes now, not with the gear,
        // so the camera's picture never starts under ours (pdc_state.hpp, see "Reverse and the head unit
        // reset"); PDCStatus 1 from the car follows and changes nothing more
        if(parkDisplayOpening(macroApp,open)){
            if(!g_pdcActive)pdcFile(1);
            pdcOn("parking assistant: iDrive opens its display, picture hidden at once, CarPlay was on screen");
        }
        if(g_oeOrigActivateMacroApp)
            ((void(*)(void*,int,bool))g_oeOrigActivateMacroApp)(self,macroApp,open);
        return;
    }
    const bool returnToHold=(g_oeMacroSavedHold!=0);
    g_oeMacroSavedHold=0;
    {
        char msg[160];
        snprintf(msg,sizeof msg,"oe hook: activateMacroApplication(app=%d, open=0) curApp=%d savedHold=%d",
                 macroApp,curApp,returnToHold?1:0);
        plog(msg,0);
    }
    if(returnToHold){
        pthread_mutex_lock(&g_oeMu);
        oeEnsureDeferredLocked();
        const unsigned long holdId=g_oeHoldHmiId;
        const unsigned long svcObj=g_oeSvcObj;
        const long ctxOff=g_oeSvcCtxOff;
        pthread_mutex_unlock(&g_oeMu);
        if(holdId&&svcObj&&ctxOff>=0){
            g_pdcActive=false;
            g_pdcFromCp=false;
            g_pdcBack=false;
            g_pdcReturnUntil=0;
            const unsigned long ctx=svcObj+(unsigned long)ctxOff;
            const unsigned long ctxVt=*(unsigned int*)ctx;
            void* const sm=((void*(*)(unsigned long,int))(*(unsigned int*)(ctxVt+16)))(ctx,10);
            if(sm){
                const unsigned long smVt=*(unsigned int*)sm;
                ((void(*)(void*,unsigned long))(*(unsigned int*)(smVt+52)))(sm,holdId);
                plog("oe hook: PDC close -> switched directly to hold HmiId",(int)holdId);
                return;
            }
        }
    }
    if(g_oeOrigActivateMacroApp)
        ((void(*)(void*,int,bool))g_oeOrigActivateMacroApp)(self,macroApp,open);
}

void oeHookRequestBestState(void* self,unsigned /*userParam*/,int requestFocus,int forceStateChange){
    // Pressing MEDIA while already on our hold page (CarPlay / AA) invokes requestBestState(..., force=1) because
    // HmiMain3D sees f3 as the active audio source. Re-opening holdId would leave us on the TerminalUI screen while
    // nbt_knob has hidden the picture; instead exit fullscreen and send BACK in iDrive to return to Multimedia.
    // Ignore non-MEDIA row clicks (force=0, which HmiMain3D can fire twice ~5 ms apart), focus transitions that just
    // happened (<600 ms, e.g. PDC return), and MEDIA presses redirected to the phone (fresh kRedirect).
    if(entry.holdFocused()){
        const long long now=now_ms();
        if(!forceStateChange||now-entry.lastFocusMs<600){
            plog("oe hook: requestBestState while hold focused (non-MEDIA/recent), ignored",forceStateChange?1:0);
            return;
        }
        // Switching audio from Radio/HDD to F3 while already on CarPlay / AA makes HmiMain3D invoke
        // requestBestState(..., force=1) ~4 ms after onAudioSourceConnected(F3); do not mistake that for a MEDIA press.
        if(now-g_oeSrcChangeMs<1500){
            plog("oe hook: requestBestState while hold focused (audio source just changed), ignored",(int)(now-g_oeSrcChangeMs));
            return;
        }
        struct stat st;
        const bool redirected=(stat(kRedirect,&st)==0&&time(0)-st.st_mtime<=3);
        if(redirected){
            plog("oe hook: requestBestState while hold focused (redirected MEDIA), ignored",0);
            return;
        }
        if(now-g_oeLeaveBackAtMs>=1000){
            g_oeLeaveBackAtMs=now;
            g_oeLeaveBack=1;
            plog("oe hook: MEDIA while hold focused -> BACK to Multimedia",1);
        }
        return;
    }

    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    const unsigned long selObj=g_oeSelObj;
    const unsigned long addFn=g_oeAdd;
    const long selBase=g_oeSelBase;
    const long ctxOff=g_oeSvcCtxOff;
    const int cmdId=g_oeCmdId;
    pthread_mutex_unlock(&g_oeMu);

    char msg[160];
    snprintf(msg,sizeof msg,"oe hook: requestBestState(focus=%d, force=%d) -> HmiId %lu",
             requestFocus?1:0,forceStateChange?1:0,holdId);
    plog(msg,0);
    if(!holdId)return;
    if(selObj&&addFn&&selBase>=0&&cmdId>=0)
        ((void(*)(unsigned long,int,unsigned long,int))addFn)(selObj+(unsigned long)selBase,cmdId,holdId,0);
    // Navigate via IHmiStateManager, identical to CEntertainmentOEServiceAbstract::requestBestState:
    //   sm = (self + ctxOff)->vt[4](10);
    //   force ? sm->vt[13](holdId) : sm->vt[11](holdId, requestFocus);
    if(self&&ctxOff>=0){
        const unsigned long ctx=(unsigned long)self+(unsigned long)ctxOff;
        const unsigned long ctxVt=*(unsigned int*)ctx;
        void* const sm=((void*(*)(unsigned long,int))(*(unsigned int*)(ctxVt+16)))(ctx,10);
        if(sm){
            const unsigned long smVt=*(unsigned int*)sm;
            if(forceStateChange)
                ((void(*)(void*,unsigned long))(*(unsigned int*)(smVt+52)))(sm,holdId);
            else
                ((void(*)(void*,unsigned long,int))(*(unsigned int*)(smVt+44)))(sm,holdId,requestFocus?1:0);
        }
    }
}

void oeHookRequestBestStateBsp(void* selfBsp,unsigned userParam,int requestFocus,int forceStateChange){
    oeHookRequestBestState((char*)selfBsp-g_oeSvcBspOff,userParam,requestFocus,forceStateChange);
}

unsigned long oeHookGetBestState(void* selfBsp,unsigned userParam,int ignoreZone,int trace){
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    pthread_mutex_unlock(&g_oeMu);
    if(holdId)return holdId;
    if(g_oeOrigGetBestState)
        return ((unsigned long(*)(void*,unsigned,int,int))g_oeOrigGetBestState)(selfBsp,userParam,ignoreZone,trace);
    return 0;
}

unsigned long oeHookGetBestStateImpl(void* self,unsigned userParam){
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    pthread_mutex_unlock(&g_oeMu);
    if(holdId)return holdId;
    if(g_oeOrigGetBestStateImpl)
        return ((unsigned long(*)(void*,unsigned))g_oeOrigGetBestStateImpl)(self,userParam);
    return 0;
}

unsigned long oeHookGetBestStateImplBsp(void* selfBsp,unsigned userParam){
    return oeHookGetBestStateImpl((char*)selfBsp-g_oeSvcBspOff,userParam);
}

void oeHookSvcProvChanged(void*){
    plog("oe hook: CMultimediaOEService::onProvisioningChanged suppressed",0);
}

void oeHookSvcProvChangedThunk(void* selfProv){
    oeHookSvcProvChanged((char*)selfProv-g_oeSvcProvOff);
}

void oeHookSelProvChanged(void*){
    pthread_mutex_lock(&g_oeMu);
    oeEnsureDeferredLocked();
    const unsigned long holdId=g_oeHoldHmiId;
    const unsigned long selObj=g_oeSelObj;
    const unsigned long modelQ=g_oeModelQ;
    const unsigned long addFn=g_oeAdd;
    const unsigned long visCmd=g_oeRowVisCmd;
    const long selBase=g_oeSelBase;
    const int cmdId=g_oeCmdId;
    pthread_mutex_unlock(&g_oeMu);

    plog("oe hook: CMultimediaActivitySelection::onProvisioningChanged -> provisioned branch",0);
    if(selObj&&addFn&&selBase>=0&&cmdId>=0&&holdId)
        ((void(*)(unsigned long,int,unsigned long,int))addFn)(selObj+(unsigned long)selBase,cmdId,holdId,0);
    if(modelQ&&visCmd&&cmdId>=0)
        ((void(*)(unsigned long,int,int))visCmd)(modelQ,cmdId,1);
}

void oeHookSelProvChangedThunk(void* selfProv){
    oeHookSelProvChanged((char*)selfProv-g_oeSelProvOff);
}

// Hook live CHmiApplicationManager singleton (Meyers singleton in .bss, initialized via `movl $vt, addr` = c7 05 addr vt)
// so activateMacroApplication returns to our hold page after PDC when CarPlay was on screen.
// Safe to call under g_oeMu + SIGSEGV guard.
void oeHookAppMgrLocked(const OeMap* maps,int nmaps){
    if(g_oeAppMgrHooked||!g_oeAppMgrVt)return;
    const unsigned int wantVt=(unsigned int)g_oeAppMgrVt;
    unsigned long mgrObj=0; int hits=0;
    for(int pass=0;pass<2&&hits==0;++pass){
        for(int m=0;m<nmaps;++m){
            if(!maps[m].x)continue;
            const int mainImg=(maps[m].start<0x10000000ULL);
            if((pass==0)!=mainImg)continue;
            const unsigned char* s=(const unsigned char*)(unsigned long)maps[m].start;
            const unsigned char* e=(const unsigned char*)(unsigned long)maps[m].end;
            const unsigned char* p=s;
            while(p+10<=e){
                const unsigned char* hit=(const unsigned char*)memchr(p,0xc7,(size_t)(e-10-p+1));
                if(!hit)break;
                if(hit[1]==0x05&&*(const unsigned int*)(hit+6)==wantVt){
                    const unsigned long addr=*(const unsigned int*)(hit+2);
                    if(addr!=mgrObj){ mgrObj=addr; ++hits; }
                }
                p=hit+1;
            }
        }
    }
    char msg[160];
    if(hits!=1||!mgrObj){
        snprintf(msg,sizeof msg,"oe appMgr: %d singleton site(s) for vt=0x%lx",hits,g_oeAppMgrVt);
        plog(msg,0);
        return;
    }
    int writable=0;
    for(int m=0;m<nmaps;++m){
        if(maps[m].w&&mgrObj>=maps[m].start&&mgrObj+0x20<=maps[m].end){ writable=1; break; }
    }
    if(!writable||*(volatile unsigned int*)mgrObj!=(unsigned int)g_oeAppMgrVt){
        snprintf(msg,sizeof msg,"oe appMgr: singleton 0x%lx not ready (w=%d cur=0x%x)",
                 mgrObj,writable,writable?*(volatile unsigned int*)mgrObj:0u);
        plog(msg,0);
        return;
    }
    const int nMgr=oeCopyVtable(maps,nmaps,g_oeAppMgrVt,g_oeAppMgrVtNew,16);
    if(nMgr<7){
        snprintf(msg,sizeof msg,"oe appMgr: unexpected vtable size %d",nMgr);
        plog(msg,0);
        return;
    }
    g_oeOrigGetActiveApp=g_oeAppMgrVtNew[2+3];
    g_oeOrigActivateMacroApp=g_oeAppMgrVtNew[2+6];
    g_oeAppMgrVtNew[2+6]=(unsigned long)&oeHookActivateMacroApplication;
    g_oeAppMgrObj=mgrObj;
    g_oeAppMgrVtOrig=g_oeAppMgrVt;
    *(volatile unsigned int*)mgrObj=(unsigned int)(unsigned long)&g_oeAppMgrVtNew[2];
    g_oeAppMgrHooked=true;
    snprintf(msg,sizeof msg,"oe appMgr: hooked obj=0x%lx (slots=%d, getActive=0x%lx, activateMacro=0x%lx)",
             mgrObj,nMgr,g_oeOrigGetActiveApp,g_oeOrigActivateMacroApp);
    plog(msg,0);
}

}  // namespace plug

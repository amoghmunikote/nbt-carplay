// iDrive plugin: calls: iDrive's call screen
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

long long g_phoneBackAtMs=0;

// TEL on the controller ("TEL to CarPlay when BT off") in the CarPlay-only call mode: nbt_carplay asks the iPhone for
// its Phone app, and iDrive jumps to its Telephone menu (the key cannot be blocked). PHONE without a call there (the
// cluster's phone list, nbt_knob 2026-12-03): "5" with CarPlay in front, iDrive's jump taken off the same way. CarPlay hidden ("3" from nbt_knob): CarPlay to the front after the jump (MENU, then the show
// request, as for "1"). CarPlay in front ("5"): BACK as soon as our page loses the focus (iDrive's history goes
// straight back to CarPlay); not back 1.5 s later: MENU and the show request. Given up 3.5 s after the press.
long long g_phoneJumpFromMs=0,g_phoneJumpVerifyAtMs=0;

bool g_phoneJumpDone=false;

// the last PHONE / TEL press with CarPlay in front ("5"): a call starting within 3 s of it started in CarPlay, even
// while iDrive's jump has the screen (car 2026-12-03: a call dialled with PHONE from the cluster's list started during
// the jump, was taken as started in iDrive, and BACK went "back to iDrive" after it)
long long g_phoneCpPressMs=-100000;

// The screen around the iPhone's calls in the CarPlay-only call mode: ONE state per call (user 2026-12-03: the hooks
// before, each added for one case, clashed with each other and with iDrive's own reactions; the result depended on
// timing). Decided once at the call's start: where the driver was (originCp: CarPlay on screen, or iDrive).
//   During the call the call screen is CarPlay's (nbt_carplay brings it to the front at the ring). When our page loses
//   the focus without an iDrive key of the driver's: BACK if a PHONE press caused it (iDrive's jump to its Telephone
//   menu / Bluetooth page; BACK keeps iDrive's history as it was), the show request otherwise. An iDrive key of the
//   driver's (g_driverLeftMs, the leave flag): their choice, nothing more for this call except taking a PHONE jump off
//   again (BACK 1.2 s after the press, CarPlay not in front).
//   After the call (no /fs/ram3/nbt-cp-phonecall for 1 s): started in CarPlay: CarPlay stays (iDrive takes the screen
//   when our 090 ends: the show request, for 4 s). Started in iDrive: back to that screen, iDrive's own return left
//   alone; 1.2 s after the end, if a PHONE press hung up (its jump page is on top), BACK; then, if CarPlay is still in
//   front, BACK once more. The driver chose a screen: nothing.
// Every step logged ("call screen: ..."). BACK from our page: the hold state's full screen keeps BACK from iDrive, so
// the normal view first, the key 300 ms later. No 4 s focus grab of the show request during a call (its Checker would
// take the focus back on its own and put the jump page into iDrive's history). CAR-INPUT(phone-key-jump). Not
// car-tested.
static const char* const kPhoneCallFlag=NBT_RAM_PHONECALL;

CallScreen g_cs={false,false,false,false,0,0,0,0,0,0,0};

long long g_backKeyAtMs=0,g_ownBackMs=-100000;

static bool telModeOff() {   // /fs/ram3/nbt-cp-bt-mode "off" (boot.sh): the CarPlay-only call mode this boot
    char b[8]={0};
    const int fd=open(NBT_RAM_BT_MODE,O_RDONLY);
    if(fd<0)return false;
    const int n=read(fd,b,sizeof(b)-1);
    close(fd);
    return n>=3&&!strncmp(b,"off",3);
}

long long g_callStartMs=0,g_callEndMs=0,g_callShowMs=-100000,g_driverLeftMs=-100000,g_callShowAtMs=0,g_lostSinceMs=0;

bool g_callUp=false,g_callOverCp=false;

bool onCallInfo(void*,const bmw::BasicString<unsigned short>&){
    plog("CDS communication.currentCallInfo changed",0);
    return true;
}

// Decoder mode at boot (car 2026-11-20): shown before about 34-40 s of uptime, nbt_decoder's window stalls for good
// (boot timing). Only nbt_knob's "start at boot" waited; NAV at 33.5 s brought the picture up at 34.6 s and
// iDrive's own screen stayed. Every show request now waits until decoder.showdelay (default 40) s of uptime: the request
// file stays and is taken by the first poll after that.
bool showTooEarly() {
    if(access(NBT_RAM_NATIVE_DECODER_MODE,F_OK)!=0)return false;
    static long minUp=-1;
    if(minUp<0){
        minUp=40;
        if(FILE* d=fopen(NBT_SET_DECODER_SHOWDELAY,"r")){
            long v;
            if(fscanf(d,"%ld",&v)==1&&v>=0&&v<=300)minUp=v;
            fclose(d);
        }
    }
    if(now_s()>=minUp)return false;
    static bool told=false;
    if(!told){told=true;plog("show request held until this many s of uptime (decoder mode)",(int)minUp);}
    return true;
}

// see CallScreen
static void csBack(Entry* e,long long now,const char* why) {
    if(e->holdFocused()){
        static bmw::Parcel* off=new bmw::Parcel(false);
        e->app->setProperty(kHoldState,kTuiFullscreenProperty,*off);   // full screen keeps BACK from iDrive
        g_backKeyAtMs=now+300;
    } else g_backKeyAtMs=now;
    e->showUntilMs=0;
    g_cs.actMs=now;
    plog(why,0);
}

void callScreenStep(Entry* e,long long now,bool running) {
    const bool call=access(kPhoneCallFlag,F_OK)==0;
    const bool focused=e->holdFocused();
    if(call&&!g_cs.on){
        if(!running||!telModeOff())return;
        g_cs=CallScreen();
        const bool cpPress=!focused&&now-g_phoneCpPressMs<3000;   // iDrive's PHONE jump over CarPlay, see g_phoneCpPressMs
        g_cs.on=true;g_cs.originCp=focused||cpPress;g_cs.cpShown=g_cs.originCp;g_cs.startMs=now;
        if(cpPress)plog("call screen: iDrive has the screen, but PHONE was pressed over CarPlay just before",0);
        unlink(kLeave);   // an iDrive key from before the call is not a choice made during it
        plog(focused?"call screen: call started in CarPlay (CarPlay stays after it)":
                     "call screen: call started in iDrive (back to that screen after it)",0);
    }
    if(!g_cs.on)return;
    if(!g_cs.driver&&(g_driverLeftMs>g_cs.startMs||(!focused&&access(kLeave,F_OK)==0))){
        g_cs.driver=true;
        plog("call screen: the driver chose another screen: left as it is (PHONE jumps still taken off)",0);
    }
    if(focused&&!g_cs.driver)g_cs.cpShown=true;
    if(g_backKeyAtMs)return;   // a BACK of ours on its way: judge after it
    const bool phoneRecent=g_cs.phoneMs&&now-g_cs.phoneMs<2500;
    if(call){
        g_cs.noCallMs=0;
        if(g_cs.driver||!g_cs.cpShown){   // CarPlay not the call's screen: only a PHONE jump taken off again
            if(g_cs.phoneMs&&now-g_cs.phoneMs>=1200){
                g_cs.phoneMs=0;
                if(running&&!focused&&!g_pdcActive)csBack(e,now,"call screen: PHONE jump taken off (BACK)");
            }
            return;
        }
        if(running&&!focused&&!g_pdcActive){
            if(!g_cs.lostMs)g_cs.lostMs=now;
            if(now-g_cs.lostMs>=300&&now-g_cs.actMs>=1500){
                if(phoneRecent){g_cs.phoneMs=0;csBack(e,now,"call screen: PHONE jump over CarPlay: BACK to CarPlay");}
                else{g_cs.actMs=now;touch(kShowRequest);plog("call screen: iDrive took the screen during the call: CarPlay back",0);}
            }
        } else g_cs.lostMs=0;
        return;
    }
    // the call is over
    if(!g_cs.noCallMs){g_cs.noCallMs=now;return;}
    if(now-g_cs.noCallMs<1000)return;
    if(!g_cs.endMs){
        g_cs.endMs=now;g_cs.endStep=0;g_cs.lostMs=0;
        plog(g_cs.driver?"call screen: call over, the driver's screen left as it is":
             g_cs.originCp?"call screen: call over, CarPlay stays":"call screen: call over, back to the screen in iDrive",0);
    }
    const long long age=now-g_cs.endMs;
    if(g_cs.driver){
        if(g_cs.phoneMs&&now-g_cs.phoneMs>=1200){
            g_cs.phoneMs=0;
            if(running&&!focused&&!g_pdcActive)csBack(e,now,"call screen: PHONE jump taken off (BACK)");
        }
        if(age>=3000)g_cs.on=false;
        return;
    }
    if(g_cs.originCp){   // CarPlay stays: iDrive's return when our 090 ended (or a PHONE jump) undone
        if(running&&!focused&&!g_pdcActive&&now-g_cs.actMs>=1500){
            if(phoneRecent){g_cs.phoneMs=0;csBack(e,now,"call screen: PHONE jump at the hang-up: BACK to CarPlay");}
            else{g_cs.actMs=now;touch(kShowRequest);plog("call screen: iDrive took the screen at the call's end: CarPlay back",0);}
        }
        if(age>=4000){g_cs.on=false;plog(focused?"call screen: done, CarPlay in front":"call screen: done",0);}
        return;
    }
    // started in iDrive: back to that screen
    if(g_cs.endStep==0&&age>=1200){
        g_cs.endStep=1;
        if(g_cs.phoneMs&&g_cs.phoneMs>g_cs.startMs&&now-g_cs.phoneMs<5000&&running&&!focused&&!g_pdcActive){
            g_cs.phoneMs=0;
            csBack(e,now,"call screen: hung up with PHONE: its jump page taken off (BACK)");
            return;
        }
    }
    if(g_cs.endStep==1&&now-g_cs.actMs>=1200){
        g_cs.endStep=2;
        if(running&&focused&&!g_pdcActive)csBack(e,now,"call screen: CarPlay still in front: BACK to the screen in iDrive");
        else plog("call screen: iDrive is back on its screen",0);
    }
    if(g_cs.endStep==2&&now-g_cs.actMs>=1500)g_cs.on=false;
}

}  // namespace plug

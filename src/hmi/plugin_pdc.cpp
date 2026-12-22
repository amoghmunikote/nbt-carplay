// iDrive plugin: the parking camera: give the screen back and return
#include "plugin.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// Parking assistant over CarPlay (car 2026-11-19, decoder mode):
// - on: the Checker sometimes saw the hold page still visible under it and took the focus back, so the picture covered
//   the parking assistant. Now the picture is hidden at once and nothing is held while it is on.
// - "was CarPlay on screen": iDrive took the focus from our page ~0.9 s BEFORE PDCStatus became 1, so the hidden flag
//   alone said no. Our page losing the focus with the picture shown less than 3 s before counts too.
// - off with its button: iDrive returns to the application it saved when the parking screen opened (HmiMain3D,
//   the parking analysis). As applicationType "Multimedia" that was application 1, whose return is the screen of the
//   current audio source; ours (f6) has none, so iDrive stayed on its inactive parking screen, took no focus event of
//   ours, and only a controller key got it off (until 2026-12-04: MENU from nbt_knob, then the hold; until 2026-11-28
//   NAV). Since 2026-12-04 the plugin is applicationType "OnlineServices" (application 7, the ConnectedDrive menu, car
//   2026-12-04: the parking screen saves 7 and iDrive comes back into our app by itself). It opened our page 10 then
//   (the entry's page) and the plugin held from there; since 2026-12-04 (later) the entry's page is the hold state 13
//   itself, so iDrive's return is the picture (holdFocus). Already back on the hold page (its focus before the parking
//   assistant's off): the picture again. Since 2026-12-06 applicationType "CarSharing" (application 16; no menu entry,
//   ConnectedDrive left alone): whether iDrive returns into application 16 the same way is to be tried in the car.
bool g_pdcFromCp=false;       // the parking assistant came up over the CarPlay picture

volatile bool g_pdcBack=false; // the parking assistant went off over CarPlay (TargetPoll: see above)

long long g_pdcReturnUntil=0;  // after the parking assistant's off: iDrive's return expected until then (logged)

bool g_pdcActive=false;       // parking assistant on: never hold, picture hidden

// The display coming on (user 2026-12-03): with the car unlocked, the NBT starts with its display off; CarPlay /
// CarPlay connects and is shown, and when the driver presses START, the display comes on, the picture shows for a
// second, then iDrive puts its own pages in front. CDS driving.keyPosition (the key / terminal state) and hmi.display
// (the display's state) are watched: their values are not known yet, so every value goes to the plugin log
// ("CDS driving.keyPosition = ...") and ANY change of either opens a 12 s window (g_powerChangeMs). In it, if our page
// lost the focus while the picture was the last thing the driver had (shown or focused after their last iDrive key),
// the show request brings it back, at most 3 times, 2 s apart (TargetPoll::run). Not car-tested.
long long g_powerChangeMs=0,g_lastWantMs=0,g_powerShowMs=0;

int g_powerShows=0;

static void powerValue(const char* name,const char* file,const bmw::BasicString<unsigned short>& v,char* last,size_t size) {
    char text[160];cdsText(v,text,sizeof(text));
    const bool first=!last[0];
    const bool changed=!first&&strcmp(text,last)!=0;
    snprintf(last,size,"%s",text[0]?text:"(empty)");
    cdsLog(name,file,v);
    if(changed){g_powerChangeMs=now_ms();g_powerShows=0;plog("display / key state changed: the picture is kept in front for 12 s",0);}
}

bool onKeyPosition(void*,const bmw::BasicString<unsigned short>& v){
    static char last[160]="";powerValue("driving.keyPosition",NBT_RAM_KEYPOSITION,v,last,sizeof(last));return true;}

bool onHmiDisplay(void*,const bmw::BasicString<unsigned short>& v){
    static char last[160]="";powerValue("hmi.display",NBT_RAM_HMIDISPLAY,v,last,sizeof(last));return true;}

static long long g_pdcOffMs=-100000; // when it last went off over CarPlay

long long g_cpLeftMs=-100000; // our page last lost the focus with the picture shown

long long g_pdcOnMs=0;        // when it last came on

static const char* const kPdcFile=NBT_RAM_PDC;   // CDS sensors.PDCStatus as text; nbt_decoder reads it every 20 ms

// the parking assistant on (CDS PDCStatus 1, or iDrive opening its display, which can come first: pdc_state.hpp)
void pdcOn(const char* why){
    if(!g_pdcActive){
        g_pdcFromCp=access(kHidden,F_OK)!=0||now_ms()-g_cpLeftMs<3000||now_ms()-g_pdcOffMs<3000;
        g_pdcOnMs=now_ms();
        plog(why,g_pdcFromCp?1:0);
    }
    g_pdcActive=true;
    touch(kHidden);
}

// the value nbt_decoder sees, ahead of the car's (1 = on: the picture goes at once; 2 = off)
void pdcFile(int st){
    const int fd=open(kPdcFile,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd<0)return;
    char t[32];const int n=snprintf(t,sizeof t,"{\"PDCStatus\":%d}\n",st);
    write(fd,t,(size_t)n);close(fd);
}

bool onPdc(void*,const bmw::BasicString<unsigned short>& v){
    cdsLog("sensors.PDCStatus",kPdcFile,v);
    char text[160];cdsText(v,text,sizeof(text));
    const int st=carNumber(text);
    if(st==1)pdcOn("parking assistant on, CarPlay was on screen");
    else if(st==2){
        g_pdcActive=false;
        if(g_pdcFromCp){
            g_pdcFromCp=false;
            g_pdcOffMs=now_ms();
            unlink(kLeave);
            g_pdcBack=true;                                   // TargetPoll: iDrive's own return, then CarPlay
            plog("parking assistant off: back to CarPlay",0);
        }
    }
    return true;
}

}  // namespace plug

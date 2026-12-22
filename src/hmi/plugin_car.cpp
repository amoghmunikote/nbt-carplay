// iDrive plugin: the car's values: gear, headlights, trip computer
#include "plugin.hpp"
#include "vehicle_feed.hpp"

namespace plug __attribute__((visibility("hidden"))) {

// Early start: car log of 2026-11-17 - nothing post()ed ran before the page was first opened (the HMI calls
// PluginApp::start() only then), so the show request did nothing at boot. create() now calls start() itself (a later
// start() from the HMI finds state 1 and just returns true; init()/onInit still come from the HMI as before).
// Car data: CDS properties driving.gear and sensors.PDCStatus (names from NBT-AAD's EVO app), subscribed 3 s after
// create; every change goes to the plugin log and to /fs/ram3/nbt-cp-gear / nbt-cp-pdc. Car 2026-11-17: both exist on
// this NBT; '{"PDCStatus":1}' = parking assistant on screen, 2 = off; gear read '{"gear":15}' in P.
// Back after parking (after the parking assistant iDrive returned to its last screen, not to our picture
// Auto): when PDCStatus becomes 1 while the picture is on screen (no nbt-cp-hidden yet: the PDC value comes ~150 ms
// before the page loses focus), its end (2) creates the show request, so CarPlay comes back.
void cdsText(const bmw::BasicString<unsigned short>& v,char* out,size_t size) {
    const unsigned short* p=*reinterpret_cast<const unsigned short* const*>(&v);   // data_ = the UTF-16 text itself
    size_t n=0;
    while(p&&p[n]&&n<size-1){out[n]=p[n]<0x80?(char)p[n]:'?';++n;}
    out[n]=0;
}

void cdsLog(const char* name,const char* file,const bmw::BasicString<unsigned short>& v) {
    char text[160];cdsText(v,text,sizeof(text));
    char line[200];snprintf(line,sizeof(line),"CDS %s = '%s'",name,text);
    plog(line,0);
    int fd=open(file,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){size_t l=strlen(text);text[l]='\n';write(fd,text,l+1);close(fd);}
}

volatile int g_gear=-1;   // the last driving.gear number (pdc_state.hpp), -1 not known yet

// for CarPlay's location, only with car-gps-on (g_gpsOn, CdsSubscribe): vehicle_feed.hpp
bool g_gpsOn=false;
static vfeed::Feed g_vehicle;

static void wholeFile(const char* tmp,const char* path,const char* text,size_t n){
    const int fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){write(fd,text,n);close(fd);rename(tmp,path);}
}

static void vehicleFile(){
    char b[800];const size_t n=vfeed::text(g_vehicle,b,sizeof(b));
    wholeFile(NBT_RAM_VEHICLE_NEW,NBT_RAM_VEHICLE,b,n);
}

bool onGear(void*,const bmw::BasicString<unsigned short>& v){
    cdsLog("driving.gear",NBT_RAM_GEAR,v);
    char text[160];cdsText(v,text,sizeof(text));
    const int g=carNumber(text);
    if(g>=0)g_gear=g;
    if(g_gpsOn){vfeed::gear(g_vehicle,g,now_ms());vehicleFile();}
    return true;
}

// Night mode (Waze stayed white at night): the core advertises the NIGHT_MODE sensor but nothing fed it,
// so the phone always got day. NBT-AAD's vehicle.dayNightChangeOver answers '{"error":400}' on this NBT: HmiMain3D's CDS
// table has no day/night property (seen in the car). controls.headlights ('{"headlights":%d}') is used instead and goes
// to /fs/ram3/nbt-cp-headlights, read by the session: headlights on = night.
bool onHeadlights(void*,const bmw::BasicString<unsigned short>& v){cdsLog("controls.headlights",NBT_RAM_HEADLIGHTS,v);return true;}

static char g_trip[kTrips][160];

static bool g_tripLogged[kTrips];

// the number after "key": in a CDS value, false without one
static bool cdsNum(const char* t,const char* key,double* v){
    char k[32];const int n=snprintf(k,sizeof(k),"\"%s\":",key);
    const char* p=strstr(t,k);
    char* e;
    if(!p)return false;
    *v=strtod(p+n,&e);
    return e!=p+n;
}

template<int I> bool onTrip(void*,const bmw::BasicString<unsigned short>& v){
    cdsText(v,g_trip[I],sizeof(g_trip[I]));
    if(!g_tripLogged[I]){
        g_tripLogged[I]=true;
        char line[220];snprintf(line,sizeof(line),"CDS %s = '%s' (first value)",kTripNames[I],g_trip[I]);
        plog(line,0);
    }
    char buf[kTrips*200];size_t n=0;
    for(int i=0;i<kTrips;++i)
        if(g_trip[i][0])n+=snprintf(buf+n,sizeof(buf)-n,"%s %s\n",kTripNames[i],g_trip[i]);
    int fd=open(NBT_RAM_TRIP_NEW,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(fd>=0){write(fd,buf,n);close(fd);rename(NBT_RAM_TRIP_NEW,NBT_RAM_TRIP);}
    if(g_gpsOn&&!strcmp(kTripNames[I],"driving.speedActual")){
        double s;
        if(cdsNum(g_trip[I],"speedActual",&s)&&vfeed::speed(g_vehicle,s,now_ms()))vehicleFile();
    }
    return true;
}

bool (*const kTripFns[kTrips])(void*,const bmw::BasicString<unsigned short>&)={&onTrip<0>,&onTrip<1>,&onTrip<2>,
    &onTrip<3>,&onTrip<4>,&onTrip<5>,&onTrip<6>,&onTrip<7>};

// The car's GPS (Advanced "Use the car's GPS in CarPlay", car-gps-on; Rainer Tok's work, through valinet/nbt-aacp): only
// with the flag at the subscription (nbt-cp-boot.sh decides NBT_CAR_GPS=1 at the same boot), CDS navigation.GPSPosition
// and navigation.GPSExtendedInfo, with driving.speedActual from the trip computer, become one line in NBT_RAM_GPS at each
// change (gpsLine), which nbt_carplay gives the iPhone (cp_loc_feed.c; it also gets the speeds, the gear and when the line
// was written: NBT_RAM_VEHICLE, vehicle_feed.hpp). Never logged. His findings, not checked here: the position comes in
// degrees or, on some NBT software, in WGS84 32-bit units (degrees x 2^32 / 360); the heading counts counter-clockwise.
const char* const kGpsNames[2]={"navigation.GPSPosition","navigation.GPSExtendedInfo"};
static char g_gps[2][160];
// the trip computer's speed, '{"speedActual":50,...}'
static const char* speedText(){
    for(int i=0;i<kTrips;++i)
        if(!strcmp(kTripNames[i],"driving.speedActual"))return g_trip[i];
    return "";
}
static long gpsRound(double x){return (long)(x<0?x-0.5:x+0.5);}
// "latE7 lonE7 speed(mm/s, -1 unknown) bearingE6 hasBearing altitude(cm) hasAltitude", false without a position (none,
// out of range or 0 / 0)
static bool gpsLine(const char* pos,const char* ext,const char* speed,char* out,size_t size){
    double la=0,lo=0,s=0,h=0,a=0;
    if(!cdsNum(pos,"latitude",&la)||!cdsNum(pos,"longitude",&lo))return false;
    if(la>360||la<-360)la*=360/4294967296.0;
    if(lo>360||lo<-360)lo*=360/4294967296.0;
    if(!(la>=-90&&la<=90&&lo>=-180&&lo<=180)||(la>-0.001&&la<0.001&&lo>-0.001&&lo<0.001))return false;
    const bool hs=cdsNum(speed,"speedActual",&s)&&s>=0&&s<=400,hh=cdsNum(ext,"heading",&h)&&h>=0&&h<=360,
               ha=cdsNum(ext,"altitude",&a)&&a>-500&&a<9000;
    snprintf(out,size,"%ld %ld %ld %ld %d %ld %d\n",gpsRound(la*1e7),gpsRound(lo*1e7),hs?gpsRound(s/0.0036):-1L,
             hh&&h>0?gpsRound((360-h)*1e6):0L,hh?1:0,ha?gpsRound(a*100):0L,ha?1:0);
    return true;
}
template<int I> static bool onGps(void*,const bmw::BasicString<unsigned short>& v){
    cdsText(v,g_gps[I],sizeof(g_gps[I]));
    char line[96];
    const int fd=gpsLine(g_gps[0],g_gps[1],speedText(),line,sizeof(line))?open(NBT_RAM_GPS_NEW,O_WRONLY|O_CREAT|O_TRUNC,0644):-1;
    if(fd>=0){write(fd,line,strlen(line));close(fd);rename(NBT_RAM_GPS_NEW,NBT_RAM_GPS);   // whole, as onTrip
        vfeed::gps(g_vehicle,now_ms());vehicleFile();}
    return true;
}
bool (*const kGpsFns[2])(void*,const bmw::BasicString<unsigned short>&)={&onGps<0>,&onGps<1>};
// once, 30 s after the subscription: which of the car data the location uses answered (names only, never a position)
void CdsGpsReport::run(){
    if(g_stopping)return;
    char t[240];
    snprintf(t,sizeof(t),"car GPS: navigation.GPSPosition %s, navigation.GPSExtendedInfo %s, driving.speedActual %s, driving.gear %s",
             g_gps[0][0]?"available":"NOT available",g_gps[1][0]?"available":"NOT available",
             speedText()[0]?"available":"NOT available",g_gear>=0?"available":"NOT available");
    plog(t,0);
}
CdsGpsReport g_gpsReport;

CdsSubscribe g_cds;

}  // namespace plug

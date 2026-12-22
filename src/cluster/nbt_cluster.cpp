// nbt_cluster - CarPlay turn-by-turn in the 6WB instrument cluster (version 2, 2026-11-08).
//
// The cluster draws the navigation graphics itself: the NBT remote-controls a graphics terminal in it over MOST
// (device 0x0101, FBlock 0x82 "HUDTerminal", inst 00; see docs/CLUSTER-HUDTERMINAL.md). Car-verified commands
// (OpType 6 StartResultAck, tx 4, payload = instance u16 + parameters):
//   204 [inst][0|1]                  visibility (0x17 = whole guidance area)
//   210 [inst][01 Latin-1 text 00]    text: 0x1A street (top line, right-aligned, ~15 chars), 0x1B distance (big,
//                                    ~5 chars), 0x1C unit (small, ~3 chars); a street outside Latin-1 as
//                                    [00 UTF-16BE text 00 00] (cluster_text.hpp)
//   21D [inst][item][03 filled | 02 line][n][n x (x i16, y i16)]   polygon / polyline (0x1F: junction-view plane, in
//                                    perspective, about 233 x 206, visible from y ~70 down)
//   21B [inst][colour 0..19]         colour of the following items
//   220 [inst]                       remove all items
//   227 [0x35][i32 value][i8 2]      distance bar
// Display logic (user, 2026-11-08, revised): bottom = the CURRENT step (CarPlay step 0) as the big arrow, its distance as the
// bar (full from 1 km on, empty at the maneuver; no number). Top line = the FOLLOWING step (CarPlay step 1): its street in
// 0x1A (the phone sends no distance for it, so 0x1B/0x1C stay empty).
// The iDrive navigation has priority: a HUDTerminal result that matches none of our own recent commands means the NBT
// draws a route itself; then nothing is sent until 20 s after its last activity.
// Reads /fs/ram3/nbt-cp-native/nav.state (written by the CarPlay session from the phone's navigation status, or by the Waze
// reader off the CarPlay picture: src=screen). Shows nothing while the package has cluster-nav-off ("Show directions in
// cluster / HUD" unticked). Always (owner 2026-12-21, options until then): the lane row, a road's street name over its
// number, the Waze reader's guidance. The phone map's speed limit sign and alert badge (/fs/ram3/nbt-cp-speedlimit,
// nbt_decoder's) show only with decoder.speedlimit (its word: both, cluster or hud) and while the Waze reader guides
// (status=1, src=screen): none with Apple Maps or Google Maps, whose own guidance is all they get (owner 2026-12-15).
// One drawing path (2026-12-21): every arrow is the navigation's own shape (gv_shapes.hpp), read from the head unit's
// files or the copy built in; where neither is there, no arrow is drawn, the distance, street, bar and sign stay.
// usage: nbt_cluster [--seconds N]      Needs LD_LIBRARY_PATH=/opt/sys/lib:/lib:/usr/lib (DSI library).
#include "../common/nbt_paths.h"
#include "most/client.hpp"
#include "cluster_text.hpp"
#include "cluster_arrows.hpp"
#include "cluster_detect.hpp"
#include "gv_shapes.hpp"
#include "cluster_scene.hpp"
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace {
volatile sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }
long long nowMs() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

const uint16_t kKombi = 0x0101;
const uint8_t kFb = 0x82;
const unsigned kIconA = 0x18, kIconB = 0x19;         // RoadIcon bitmap areas, 305 x 44 (the top line)
const unsigned kLanes = 0x23, kLanesAlt = 0x24;     // flat strip at the bottom, 283 x 40: lane row
const unsigned kArea = 0x17, kStreet = 0x1a, kDist = 0x1b, kUnit = 0x1c, kDraw = 0x1f, kOther = 0x20, kBar = 0x35;
const unsigned kSymbol = 0x1d, kSymbolAlt = 0x1e;   // flat strip under the top row, 145 x 44 (HUD 176 x 36): BMW's small
                                                     // manoeuvre symbol (kGvView)
const unsigned kGvArrow = 0x21;                      // BMW's guiding arrow (the KOMBI's GuidingArrow111_A), the same
                                                     // rectangle as 0x1F (its guiding icon): BMW's near views' light parts
// 6WA (extended black-panel cluster, car 2026-12-09): flat 2D arrow double-buffer (0x05/0x06, ~48..124 x 37..107),
// big distance (0x03), small unit (0x04), overall container (0x01); no street, road shield, lanes or distance bar.
struct ClusterLayout {
    unsigned area, dist, unit, drawA, drawB, street, bar;
    unsigned dec, lane;   // the first of the guiding arrow's and the lane row's pairs (0: not known)
};
const ClusterLayout k6wa = { 0x01, 0x03, 0x04, 0x05, 0x06, 0, 0, 0, 0 };
// A 6WA whose BMW navigation uses other areas (F11 / F15 with the colour windscreen HUD; also an F10 2012's cluster,
// BMW's own trace, bartekbilin, discussion 40, 2026-12-15): the arrow in 0x04/0x05 (filled polygons only), street
// 0x0C, distance 0x10, unit 0x0D, bar 0x13 (SFGtoha's F15, captured with an iDrive route active, PR 10). Distance, unit
// and bar show only while the sub-containers kHudSubs are visible (Rainer's F11, discussion 56, 2026-12-14). Both cars
// answer C04 on 0x15 / 0x16 with 286 x 150; nothing asks it here: --f15-hud (cluster-f15-hud) is the switch, on a 6WA.
// These are BMW's 6WA controller's (CIcHudComm_TF1_3) instances in the order it creates them (0x850c388; the trace's
// 22B answers): 04/05 GuidingIcon, 08/09 DecreasingArrow (its guiding arrow, 0x8513ac3 / 0x851433f), 0A/0B
// LaneGuidance (its lane row, frame 1 only, 0x8513fe2). k6wa's numbering does not follow that order: its arrow's and
// lane row's pairs are not known.
const ClusterLayout kF15Hud = { 0x01, 0x10, 0x0D, 0x04, 0x05, 0x0C, 0x13, 0x08, 0x0A };
// A plain 6WA (k6wa), car 2026-12-18 (--fill, --text, --boxes): BMW's own pictures (gv_shapes.hpp, views 1201 / 1401 /
// 1204 / 1206 and its lane row) fill x -1..225, y 0..160, which is the pair 0x09 / 0x0A (the drawable area under the
// navigation's whole field), not 0x05 / 0x06 (about 145 x 120, the near views and the lane row cut off). The lane row
// goes below the cluster's band at y 128..133; right of x 142 above it BMW never draws. 0x16 is the distance bar, 0x02
// a text line of 18 capitals ("ABCDEFGHIJKLMNOPQR"). Its palette: 0x04 white, 0x0A black, 0x0B red.
// 0x16: BMW's bar again (owner 2026-12-18) once the strips over the big area turned out to be other areas left on, switched
// off at each show now; for a day it was drawn by us into the big area instead
const unsigned k6waWideA = 0x09, k6waWideB = 0x0A, k6waWideBar = 0x16, k6waStreet = 0x02;
const int k6waStreetCols = 18;
const uint8_t k6waWhite = 0x04, k6waBlack = 0x0A, k6waRed = 0x0B;
bool g_plain6wa = false;  // a 6WA with the plain layout (k6wa): BMW's pictures as made for its wide area 0x09 / 0x0A
bool g_wide6wa = false;   // ... drawn into that area (not with hud-6wa-05: scaled into 0x05 / 0x06 there)
const unsigned kHudSubs[] = { 0x09, 0x0A, 0x0B, 0x0F, 0x11, 0x13, 0x14 };
bool g_6wa = false, g_fastTx = false;
// hud-6wa-05 (below): the 6WA's picture, made for the wide area, is scaled by g_hudScale about k6waCx / k6waCy (the
// middle of BMW's arrow there, x 60..115) onto the HUD's centre g_hudCx / g_hudCy; the file's line S,CX,CY sets them.
// With 0.63, 60, 51 BMW's far arrow comes to x 44..78: BMW's own HUD arrow lay at x 43..75 (F34 trace, below)
double g_hudScale = 0.63, g_hudCx = 60, g_hudCy = 51;
const double k6waCx = 86, k6waCy = 72;
bool g_xf = false;                                   // polyline(): map the 6WA cluster geometry onto the HUD surface
volatile int g_probeFktDone = 0, g_probeFktHasC01 = 0, g_probeC04 = -1, g_probeC04Op = -1;
volatile int g_probe15 = -1;                         // C04 on 0x15 (cdetect::colourLayout): -2 asked, 0 / 1 its answer
// A 6WB's HUD without hud.on (owner 2026-12-21: used whenever it is there): its terminal 82/02 is asked for its guidance
// area's size at the start; once it answers, the mirror is on as with an empty hud.on (cluster and HUD)
volatile int g_hudProbe = 0, g_hudFound = 0;
volatile long long g_probeC04T = -1;                 // when the C04 answer came (ms), for the log
uint8_t g_probeFktRaw[64]; size_t g_probeFktLen = 0;   // the FktIDs answer as it came, for the log
const uint8_t kColour = 0x02;                        // white in the palette test
const uint8_t kArrow = 0x04;                         // the 6WB's own arrow and lanes, cluster and HUD: 4, BMW's arrow,
                                                     // white by day, in Sport and Eco Pro, orange in Comfort at night, on
                                                     // every coding (KOMBI tables; PCichowczyc, discussion 47, F11 6WB + HUD)
const uint8_t kHudSignRing = kArrow, kHudSignDigits = 0x07;   // its speed sign: ring and alert in the route colour,
                                                     // the number in 7, white by day and at night (PCichowczyc's F11, not
                                                     // seen on the owner's F10); kHudSignDigits = kArrow: one colour
const uint8_t kLine = 0x06;                          // outline width (219): 0x16 was far too thick (car 2026-11-08)
// BMW's own guidance shapes on a 6WB and its HUD (gv_shapes.hpp): read at the start from the head unit's navigation, the
// first folder under kGvRoot whose bin has them, else the copy built in; the cluster's view kGvView, the HUD's kGvView +
// 1000. Without them, or with a file that fails a check, no arrow (gvCompass ...: a display not loaded has no items).
const char* const kGvRoot = "/fs/sda0/opt/nav";
const int kGvView = 2201;                            // the direction arrow as an outline in 0x1F, the small manoeuvre
                                                     // symbol in kSymbol, the lanes in 0x23 (BMW's 2401: big symbol, bar)
// A 6WA gets view 1201 (attachView 0x848ccb6: display classes 3 to 6 are the FPK's and the HUDs', any other gets 1xxx;
// the colour HUD's 6201 has the same arrow and symbol): the direction arrow and the small symbol, both into the hidden
// area of the arrow pair (bartekbilin's F10, BMW's trace at t 139.902). With hud-6wa-05 the same view, scaled: BMW
// draws its HUD's views into 05/06 there (Tobias-vdp-mlm's F31, BainHAMMER's F34).
const int kGvView6wa = 1201;
gv::Display g_gv[2];                                 // the cluster's, the HUD's (ok: loaded)
// BMW's near views (gv::viewOf), by kind: the big symbol x401, the U-turn x204, the destination reached x206 (in the
// display's class: 2xxx cluster, 3xxx HUD, 1xxx 6WA)
const int kGvNear[4] = { 0, 401, 204, 206 };
gv::Display g_gvNear[2][4];
bool g_gvRaw = false;                                // forHud(): BMW's HUD shapes come at the HUD's own size
// per terminal (cluster, HUD) and area, the 21B, 218 and 219 last sent with BMW's shapes, + 1 (0: not known): like
// BMW's controller (0x8509149 ...) they go out only when they change. Forgotten when anything else sets them (colour(),
// lineWidth()) and at each show (the iDrive navigation draws into the same areas).
int g_gvSet[2][0x40][3];
void gvForget(unsigned inst) { for (int t = 0; inst < 0x40 && t < 2; ++t) memset(g_gvSet[t][inst], 0, sizeof(g_gvSet[t][inst])); }
const char* const kNav = NBT_RAM_NATIVE_NAV_STATE;
const char* const kCpState = NBT_RAM_STATE;
const char* const kNavOff = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/cluster-nav-off";
// A plain 6WA's drawing (g_wide6wa), tried live in the car (owner 2026-12-19: the arrows too far left, over the car's own
// sign column, and a little big; where the speed sign and the alert go), from nbt_remote's Cluster page:
//   cluster-6wa-tune (kept, in the package folder), any of "dx=N dy=N scale=P" (the picture, ours or BMW's, in 0x09 /
//     0x0A moved by dx, dy and scaled P % about x 71, y 80, the middle of BMW's pictures; not the lane row), "sign=X,Y,R" and "alert=X,Y,R"
//     (their centres and radii; R 0 hides it). Without the file (the page's "Revert to defaults" removes it): the built-in
//     values below, the only place they are written. A change draws everything again.
//   /fs/ram3/nbt-cluster-layout: the values in use, written here when they change (and at the start), for the page.
//   /fs/ram3/nbt-cluster-demo (RAM: gone after a restart): "mode=demo" our scenes, 6 s each, instead of the phone's; or
//     "mode=manual" and type= exitno= angle= (a roundabout's, empty: none) dist= ("200 m", "1.2 km", "0.3 mi", "500 ft",
//     "100 yd") street= lanes= ("1o,1h") speed= alert=, shown as they are; or "mode=colours": the 32 palette numbers as
//     squares in the picture's area (paletteSquares), no texts. No file: the phone's guidance.
// Both are read every 100 ms while the demo file says demo or manual, else every 2 s.
const char* const kTuneFile = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/cluster-6wa-tune";
const char* const kLayoutFile = "/fs/ram3/nbt-cluster-layout";
const char* const kDemoFile = "/fs/ram3/nbt-cluster-demo";
struct Tune6wa { double dx, dy, scale, signX, signY, signR, alertX, alertY, alertR; unsigned version; std::string text; };
// owner 2026-12-21 (tuned on the Cluster page): the picture 13 right and 80 %, the sign under the alert, both radius 28
const Tune6wa kTuneDefault = { 13, 0, 0.8, 168, 96, 28, 168, 49, 28, 0, "" };
Tune6wa g_tune = kTuneDefault;
bool g_tuneXf = false;   // polyline(): the tune's move and scale (our and BMW's drawing in a plain 6WA's area, not the badges)
double g_tuneExtra = 1;  // ... times this: a sharp turn's near view at 95 % (owner 2026-12-19: a little big)
void writeLayout(bool saved) {
    char b[200];
    const int n = snprintf(b, sizeof(b), "dx=%g\ndy=%g\nscale=%g\nsign=%g,%g,%g\nalert=%g,%g,%g\nsaved=%d\n", g_tune.dx,
                           g_tune.dy, g_tune.scale * 100, g_tune.signX, g_tune.signY, g_tune.signR, g_tune.alertX,
                           g_tune.alertY, g_tune.alertR, saved ? 1 : 0);
    const std::string tmp = std::string(kLayoutFile) + ".tmp";
    if (FILE* f = fopen(tmp.c_str(), "w")) {
        const bool ok = fwrite(b, 1, (size_t)n, f) == (size_t)n;
        if (fclose(f) == 0 && ok) rename(tmp.c_str(), kLayoutFile);
    }
}
void readTune() {
    static bool written = false;
    char b[256] = "";
    FILE* f = fopen(kTuneFile, "r");
    if (f) { const size_t n = fread(b, 1, sizeof(b) - 1, f); b[n] = 0; fclose(f); }
    if (written && g_tune.text == b) return;
    Tune6wa t = kTuneDefault;
    t.version = g_tune.version + 1;
    t.text = b;
    double v1, v2, v3;
    const char* p;
    if ((p = strstr(b, "dx=")) != 0) t.dx = atof(p + 3);
    if ((p = strstr(b, "dy=")) != 0) t.dy = atof(p + 3);
    if ((p = strstr(b, "scale=")) != 0 && atof(p + 6) >= 30 && atof(p + 6) <= 150) t.scale = atof(p + 6) / 100.0;
    if ((p = strstr(b, "sign=")) != 0 && sscanf(p + 5, "%lf,%lf,%lf", &v1, &v2, &v3) == 3) { t.signX = v1; t.signY = v2; t.signR = v3; }
    if ((p = strstr(b, "alert=")) != 0 && sscanf(p + 6, "%lf,%lf,%lf", &v1, &v2, &v3) == 3) { t.alertX = v1; t.alertY = v2; t.alertR = v3; }
    g_tune = t;
    writeLayout(f != 0);
    written = true;
    printf("[cluster] 6WA layout: dx %.0f dy %.0f scale %.0f %%, sign %.0f,%.0f r %.0f, alert %.0f,%.0f r %.0f%s\n", t.dx, t.dy,
           t.scale * 100, t.signX, t.signY, t.signR, t.alertX, t.alertY, t.alertR, f ? "" : " (built in)");
}
// the Cluster page's demo (kDemoFile): mode 0 none (the phone's), 1 our scenes, 2 exactly what the page set
struct Demo { int mode, type, exitNo, unit, limit, angle; bool alert, hasAngle; long long dist; std::string distText, street, lanes, text; };
Demo g_demo = { 0, 0, 0, 0, 0, 0, false, false, -1, "", "", "", "" };
void readDemo() {
    char b[600] = "";
    if (FILE* f = fopen(kDemoFile, "r")) { const size_t n = fread(b, 1, sizeof(b) - 1, f); b[n] = 0; fclose(f); }
    if (g_demo.text == b) return;
    Demo d = { 0, 0, 0, 0, 0, 0, false, false, -1, "", "", "", b };
    for (char* line = b; line && *line;) {
        char* end = strchr(line, '\n');
        if (end) *end = 0;
        const char* v = strchr(line, '=');
        if (v) {
            const std::string key(line, v - line);
            ++v;
            if (key == "mode") d.mode = !strcmp(v, "demo") ? 1 : !strcmp(v, "manual") ? 2 : !strcmp(v, "colours") ? 3 : 0;
            else if (key == "type") d.type = atoi(v);
            else if (key == "exitno") d.exitNo = atoi(v);
            else if (key == "street") d.street = v;
            else if (key == "lanes") d.lanes = v;
            else if (key == "speed") d.limit = atoi(v);
            else if (key == "alert") d.alert = atoi(v) != 0;
            else if (key == "angle") { d.hasAngle = *v != 0; d.angle = atoi(v); }   // a roundabout's, as nav.state's; empty: none
            else if (key == "dist") {   // "200 m", "1.2 km", "0,3 mi", "500 ft", "100 yd": the number as written, its unit
                std::string num;
                const char* u = v;
                while (*u == ' ') ++u;
                while ((*u >= '0' && *u <= '9') || *u == '.' || *u == ',') { num += *u == ',' ? '.' : *u; ++u; }
                while (*u == ' ') ++u;
                const double x = atof(num.c_str());
                static const struct { const char* name; int unit; double m; } kUnits[] = {
                    {"km", 3, 1000}, {"mi", 5, 1609.344}, {"ft", 6, 0.3048}, {"yd", 7, 0.9144}, {"m", 1, 1} };
                for (size_t i = 0; i < sizeof(kUnits) / sizeof(kUnits[0]) && !num.empty(); ++i)
                    if (!strcmp(u, kUnits[i].name)) { d.unit = kUnits[i].unit; d.dist = (long long)(x * kUnits[i].m + 0.5); d.distText = num; break; }
            }
        }
        line = end ? end + 1 : 0;
    }
    printf("[cluster] demo: %s\n", d.mode == 1 ? "our scenes" : d.mode == 2 ? "as the page sets it" : "off, the phone's guidance");
    g_demo = d;
}
const char* const kSpeedFlag = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/decoder.speedlimit";
const char* const kSpeedFile = "/fs/ram3/nbt-cp-speedlimit";
// A 6WA whose HUD shows the cluster's own 05/06 (BainHAMMER's F34, mmsa-tech's F25 X3, discussions 67 / 69): with iDrive's
// HUD navigation on, BMW draws its arrow there at HUD size (F34 trace: the cluster's arrow x 0.59, x 43..75, y 23..68).
// hud-6wa-05 (set by hand, for HUD navigation kept on) draws the plain 6WA's picture there at the HUD's size (g_xf), by
// its line S,CX,CY if any. Until 2026-12-21 our own arrows; BMW's shapes there are not car-tested.
const char* const k6waHud05Flag = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/hud-6wa-05";
bool g_hud05 = false;
// guidance-active (set by hand; BainHAMMER's F34 6WA + HUD with BMW's navigation off, discussion 69): the cluster
// opens its guidance area, and the HUD's, only on NavStd's RG_GuidanceActive, 52/00 fkt 276 Status 01 to the cluster,
// and closes them on 00. BMW's navigation sends it once at each change (01 at a route's start, 00 at its end); in his
// car one 01 held across demo runs and iDrive's HUD setting till the 00. So 01 at our show, 00 at our hide unless
// iDrive's navigation took over.
const char* const kGuidanceFlag = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/guidance-active";
bool g_guidanceSent = false;

nbt::most::Client g_most;

// ---- own commands vs. the iDrive navigation's ----------------------------------------------------------------------
struct Pending { uint16_t fkt; uint8_t inst0, inst1; long long t; bool used; };
const unsigned kPend = 256;                          // 128 before the HUD mirror (every command can be sent twice now)
Pending g_pend[kPend];
unsigned g_pendNext = 0;
pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
volatile long long g_bmwUntil = 0;
volatile unsigned g_bmwResults = 0;

bool g_probe = false;                                // --bmp: log every HUDTerminal answer
void put16(std::vector<uint8_t>& b, int v) { b.push_back((uint8_t)((v >> 8) & 0xff)); b.push_back((uint8_t)(v & 0xff)); }
// ---- a 6WB's HUD (the mirror, 2026-11-29) --------------------------------------------------------------------------------
// docs/CLUSTER-HUDTERMINAL.md: besides the cluster terminal 82/00 there is an 82/02, "probably the head-up display".
// Assumption tested here: the HUD terminal uses the same instance numbers as the cluster (0x17 area, 0x1A-0x1C texts,
// 0x1F drawing plane, 0x35 bar). With the flag file hud.on in the package folder every command goes to 82/<inst> as
// well, same payload. Optional first line of hud.on: "<device hex> <instance hex> <bitmaps 0|1>", default
// "0101 02 0" (bitmaps = the top-line picture in the HUD's 0x18 / 0x19 too: road shield, speed sign with BMW's red ring
// and white disc, alert, made for the HUD's own size, and then no polygon sign; off: 5 KB each over the asynchronous
// channel, never tried on a HUD before 2026-12-17). Without hud.on the mirror comes on by itself, with these defaults,
// once the HUD's terminal answers (g_hudProbe; a row in the menu until 2026-12-21).
// Answers of the HUD terminal count as our own (one Pending entry per copy); its errors are logged.
// Car 2026-11-29 (superfun2k26's F11): confirmed, the HUD shows the guidance with the cluster's instance numbers.
// Fourth word of hud.on = where the guidance goes (2026-11-29, user: not three times - NBT, cluster and HUD):
//   both  cluster and HUD (as before)
//   hud   HUD only, the cluster stays free
//   auto  the HUD's own state word (C01 bit 0x4000, see g_hudPower): HUD switched on -> HUD only, switched off by its
//         button -> cluster. Until that word is known: HUD once the terminal has answered, the cluster only when it is
//         really gone (see kHudLostMs; until 2026-12-06 it followed the answers' timing and switched every few
//         seconds). Default without the word: both.
const char* const kHudFlag = "/var/opt/hmi/data/rw/NbtAppleCarplayRT/hud.on";
uint16_t g_hudDev = 0;                               // 0 = mirror off
uint8_t g_hudInst = 2;
bool g_hudBitmaps = false;
enum { kModeBoth, kModeHud, kModeAuto };
int g_hudMode = kModeBoth;
bool g_outCluster = true, g_outHud = true;           // where send() goes right now (main thread)
volatile long long g_hudLastAck = 0, g_hudLastSend = 0;
volatile long long g_hudWaitSince = 0;              // first command to the HUD after its last answer (0 = none waiting)
volatile unsigned g_hudErrStreak = 0, g_hudAcks = 0, g_hudErrs = 0;
// HUD arrow geometry (2026-11-30, car: on the HUD the lower part of every arrow was missing and arrows to the right were
// cut to about a tenth: the HUD shows only the upper left part of the plane 0x1F, roughly 130 x 110 of 221 x 158).
// The HUD copies of the polygons in 0x1F/0x20 are scaled and moved: x' = x * s + dx, y' = y * s + dy.
// hud.on fields 5-7: scale in percent (or "auto"), dx, dy in HUD pixels. auto = from the HUD's ImageGetSize answer for
// 0x1F when it is smaller than the cluster's plane, else fitted for 176 x 116 (hudXf below). Only our speed sign is
// mapped so now (hudSign): BMW's HUD views come at the HUD's own size.
int g_hudPct = -1, g_hudDx = 0, g_hudDy = 0;         // -1 = auto
volatile int g_hudPlaneW = 0, g_hudPlaneH = 0;       // the HUD's 0x1F size (ImageGetSize), 0 = not known yet
volatile int g_hudLaneW = 208, g_hudLaneH = 32;     // the HUD's 0x23 size; until it answers the owner's F10's (2026-12-13):
                                                     // a lane row drawn before the answer stuck out of it (simulator)
volatile int g_hudIconW = 286, g_hudIconH = 42;     // the HUD's 0x18 size (its top-line picture with bitmaps); until it
                                                     // answers the owner's F10's (2026-12-13)
// where an arrow lies in the cluster's plane 0x1F, x 50..182, y 8..148: what the HUD's copy is fitted by (hudXf)
const double kBoxX0 = 50, kBoxY0 = 8, kBoxW = 132, kBoxH = 140;
struct Xf { double s, dx, dy; };
// car 2026-12-01 (HUD10, plane 0x1F of the HUD = 176 x 116): fitted into the whole plane, tall arrows reached the
// distance text above them. The box for the arrows is now the lower 72 % of the plane (top at 28 %), centred; without
// a size answer the same is computed for 176 x 116.
Xf hudXf() {
    Xf x;
    if (g_hudPct > 0) { x.s = g_hudPct / 100.0; x.dx = g_hudDx; x.dy = g_hudDy; return x; }
    int w = g_hudPlaneW, h = g_hudPlaneH;
    if (w < 40 || h < 40) { w = 176; h = 116; }
    const double top = h * 0.28, bw = w - 10, bh = h - 5 - top;
    x.s = bw / kBoxW; if (bh / kBoxH < x.s) x.s = bh / kBoxH;
    x.dx = 5 + (bw - kBoxW * x.s) / 2 - kBoxX0 * x.s;
    x.dy = top - kBoxY0 * x.s;
    return x;
}
void hudConfig() {
    FILE* f = fopen(kHudFlag, "r");
    if (!f) return;
    unsigned dev = kKombi, inst = 2; int bmp = 0, dx = 0, dy = 0;
    char line[120] = "", mode[16] = "both", scale[16] = "auto";
    if (fgets(line, sizeof(line), f)) sscanf(line, "%x %x %d %15s %15s %d %d", &dev, &inst, &bmp, mode, scale, &dx, &dy);
    g_hudPct = atoi(scale) >= 20 && atoi(scale) <= 200 ? atoi(scale) : -1;
    g_hudDx = dx; g_hudDy = dy;
    line[strcspn(line, "\r\n")] = 0;
    fclose(f);
    if (!dev || dev > 0xFFFF || inst > 0xFF || inst == 0) { printf("[hud] hud.on ignored: bad line '%s'\n", line); return; }
    g_hudDev = (uint16_t)dev; g_hudInst = (uint8_t)inst; g_hudBitmaps = bmp != 0;
    g_hudMode = !strcmp(mode, "hud") ? kModeHud : !strcmp(mode, "auto") ? kModeAuto : kModeBoth;
    printf("[hud] mirror ON: commands to 82/%02X at 0x%04X, bitmaps %s, mode %s\n", g_hudInst, g_hudDev,
           g_hudBitmaps ? "on" : "off", g_hudMode == kModeHud ? "hud (cluster free)" : g_hudMode == kModeAuto ?
           "auto (HUD while it answers, else cluster)" : "both");
    if (g_hudPct > 0) printf("[hud] arrows on the HUD: %d %%, moved %d/%d (hud.on)\n", g_hudPct, g_hudDx, g_hudDy);
    else printf("[hud] arrows on the HUD: automatic (lower 72 %% of the HUD's plane, 176 x 116 until it answers)\n");
}
// car 2026-11-30: the HUD terminal answers only about every 1.2 s at the most (114-134 answers a minute for ~3 probes a
// second); with 1 s the guidance jumped between cluster and HUD every ~2 s (flicker in the cluster).
// car 2026-12-01 (HUD auto, 553 answers a minute): the answers come in bursts with gaps of 2.6-2.8 s, so 2.5 s of
// silence still switched every few seconds (118 switches in one log): the cluster flickered and every switch drew the
// HUD's arrows again (parts of them vanished). The timing of the answers says nothing about the HUD being on.
// Auto mode since 2026-12-06 (user: "Sofort-Lösung" until a real HUD state is found):
//   - the HUD counts once it has answered (the size queries at the start): from then on the cluster stays free;
//   - lost only when commands to it stay unanswered for kHudLostMs (20 s, far beyond the bursts' gaps) or kHudErrLost
//     errors come in a row; then the cluster takes over;
//   - back to the HUD after kHudRegainMs (15 s) of answers without a wait longer than kHudGoodWaitMs;
//   - no query every 0.3 s any more (it loaded the slow HUD terminal): one ImageGetSize when nothing went to the HUD
//     for kHudIdleProbeMs (5 s), so the state stays known without guidance as well.
const long long kHudProbeMs = 300, kHudIdleProbeMs = 5000, kHudLostMs = 20000, kHudRegainMs = 15000,
                kHudGoodWaitMs = 6000;
const unsigned kHudErrLost = 3;
// the HUD's area sizes (2026-11-30, the HUD picture was cut compared with the cluster): the first probes ask each area
// once (ImageGetSize), every answer is logged once; afterwards only the guidance area 0x17
const unsigned kHudSizeAreas[] = {0x17, 0x18, 0x19, 0x1D, 0x1F, 0x21, 0x23, 0x35};
const unsigned kHudSizeCount = sizeof(kHudSizeAreas) / sizeof(kHudSizeAreas[0]);
unsigned g_hudSizeIdx = 0;
// auto mode: whether the guidance goes to the HUD only (main thread)
bool g_hudOk = false, g_hudLostOnce = false;
long long g_hudGoodSince = 0;
// The HUD switched on by its button (2026-12-06, car 18:14, found with the [sniff] of build d): function C01 of the HUD
// terminal 82/02 and of the cluster terminal 82/00 carries a status word, 0x5C79 with the HUD on and 0x1C79 with it off
// (twice each with the button; 82/00 0.5-3 s before 82/02). The KOMBI notifies the NBT's navigation (0x2027) of it; the
// tap sees those notifications, and a Get of 82/02 C01 (transmission type 0) asks for it. Bit 0x4000 = HUD on.
// -1 = not known yet (then auto falls back to the answers below).
volatile int g_hudPower = -1;
void hudCheck(long long t) {
    pthread_mutex_lock(&g_mx);                       // 64-bit times, written by the MOST thread as well
    const long long since = g_hudWaitSince;
    pthread_mutex_unlock(&g_mx);
    const long long wait = since ? t - since : 0;
    const int power = g_hudPower;
    if (power >= 0) {
        // the HUD's own state decides; the answers only guard against a terminal that takes no commands
        const bool broken = wait > kHudLostMs || g_hudErrStreak >= kHudErrLost;
        const bool want = power == 1 && !broken;
        if (want != g_hudOk) {
            g_hudOk = want;
            printf("[hud] guidance to the %s (HUD switched %s%s)\n", want ? "HUD" : "cluster", power ? "on" : "off",
                   power && broken ? ", but it takes no commands" : "");
        }
        return;
    }
    if (g_hudOk) {
        const bool silent = wait > kHudLostMs, errors = g_hudErrStreak >= kHudErrLost;
        if (silent || errors) {
            g_hudOk = false; g_hudLostOnce = true; g_hudGoodSince = 0;
            printf("[hud] HUD lost: %s\n", silent ? "commands unanswered for 20 s" : "errors in a row");
        }
        return;
    }
    if (g_hudLastAck && g_hudErrStreak < kHudErrLost && wait < kHudGoodWaitMs) {
        if (!g_hudGoodSince) g_hudGoodSince = t;
    } else g_hudGoodSince = 0;
    if (g_hudGoodSince && (!g_hudLostOnce || t - g_hudGoodSince >= kHudRegainMs)) {
        g_hudOk = true;
        printf("[hud] HUD %s\n", g_hudLostOnce ? "back (answers for 15 s)" : "found (it answers)");
    }
}
// a Get to the HUD terminal on transmission type 0 (car 2026-12-06: on type 4 no answer at all)
void hudGet(uint16_t fkt) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 1; m.varVal = 0;
    m.dst = g_hudDev; m.src = 0; m.fblock = kFb; m.inst = g_hudInst; m.fkt = fkt; m.opType = 1; m.hdrTag = 0xFFFFu;
    g_most.send(m);
    usleep(15000);
}
// RG_GuidanceActive as BainHAMMER sent it in his car (nbt_knob --send 0101,52,00,276,C,0,2,0,ffff,01, discussion 69)
void guidanceActive(bool on) {
    nbt::most::Msg m;
    m.txType = 0; m.varTag = 2; m.varVal = 0;
    m.dst = kKombi; m.src = 0; m.fblock = 0x52; m.inst = 0; m.fkt = 0x276; m.opType = 0xC; m.hdrTag = 0xFFFFu;
    m.data.push_back(on ? 1 : 0);
    g_most.send(m);
    g_guidanceSent = on;
    printf("[cluster] RG_GuidanceActive %d to the cluster (guidance-active)\n", on ? 1 : 0);
}
// track = remember the command so that its answer is not taken for the iDrive navigation drawing (onMsg only looks at
// answers from the cluster's device, so a HUD copy on another device is not tracked: it would only hide iDrive answers)
// The HUD terminal and, after the start-up questions, the cluster (6WA and 6WB) get tx 0 instead of 4: on 4 the MOST
// control channel batches answers up to 3.3 s late (seen on 6WB HUD discussion 47 and 6WA C04 probe), on 0 in ~230 ms;
// a 6WB's cluster on 4 ran behind its HUD on 0 (F10 6WB + HUD, car 2026-12-17; its C04 on 4 answered after 2.0-2.8 s).
// The road sign pictures keep their tx 1.
void sendTo(uint16_t dst, uint8_t inst, uint16_t fkt, const std::vector<uint8_t>& data, uint32_t tx, bool track) {
    const bool hud = dst == g_hudDev && inst == g_hudInst;
    nbt::most::Msg m;
    m.txType = (hud || g_fastTx) && tx == 4 ? 0 : tx; m.varTag = 1; m.varVal = 0;   // HUDTerminal: tx 0 for low lag
    // the HUD takes a line colour (218) only as a Start, as BMW's navigation sends it: as a StartResultAck it answers
    // error 04 and keeps its own line colour (white), every time (car logs 2026-12-18; KOMBI 16E6 0x802F09D4)
    m.dst = dst; m.src = 0; m.fblock = kFb; m.inst = inst; m.fkt = fkt; m.opType = hud && fkt == 0x218 ? 0 : 6; m.hdrTag = 0xFFFFu;
    m.data = data;
    if (track) {
        pthread_mutex_lock(&g_mx);
        Pending& p = g_pend[g_pendNext++ % kPend];
        p.fkt = fkt; p.inst0 = data.size() > 0 ? data[0] : 0; p.inst1 = data.size() > 1 ? data[1] : 0; p.t = nowMs(); p.used = false;
        pthread_mutex_unlock(&g_mx);
    }
    if (hud) {
        g_hudLastSend = nowMs();
        pthread_mutex_lock(&g_mx);
        if (!g_hudWaitSince) g_hudWaitSince = g_hudLastSend;
        pthread_mutex_unlock(&g_mx);
    }
    g_most.send(m);
    usleep(15000);                                   // a few ms between commands, like the NBT's own bursts
}
// the HUD copy of a polygon of ours in 0x1F / 0x20 (the speed sign, hudSign): scaled and moved into the part the HUD
// shows; BMW's HUD shapes come at the HUD's own size (g_gvRaw)
std::vector<uint8_t> forHud(uint16_t fkt, const std::vector<uint8_t>& data) {
    if (fkt != 0x21D || data.size() < 6) return data;
    const unsigned inst = (data[0] << 8) | data[1];
    double s = 1, sy = 1, dx = 0, dy = 0;
    if ((inst == kDraw || inst == kOther) && !g_gvRaw) { Xf x = hudXf(); s = sy = x.s; dx = x.dx; dy = x.dy; }
    else return data;
    std::vector<uint8_t> o(data);
    const size_t n = data[5];
    for (size_t i = 0; i < n && 6 + i * 4 + 3 < o.size(); ++i) {
        const size_t at = 6 + i * 4;
        const int x = (int16_t)((data[at] << 8) | data[at + 1]), y = (int16_t)((data[at + 2] << 8) | data[at + 3]);
        const int nx = (int)floor(x * s + dx + 0.5), ny = (int)floor(y * sy + dy + 0.5);
        o[at] = (uint8_t)((nx >> 8) & 0xFF); o[at + 1] = (uint8_t)(nx & 0xFF);
        o[at + 2] = (uint8_t)((ny >> 8) & 0xFF); o[at + 3] = (uint8_t)(ny & 0xFF);
    }
    return o;
}
// what went to the cluster, for the web page's simulated cluster (cluster_scene.hpp): written to kSceneFile when it changed,
// at most every 100 ms (sceneFlush, main loop); a few KB in RAM, read by nbt_remote only while a page shows Live view
cscene::Scene g_scene;
const char* const kSceneFile = "/fs/ram3/nbt-cluster-scene";
void sceneFlush(long long now) {
    static long long last = 0;
    if (!g_scene.dirty() || now - last < 100) return;
    last = now;
    const std::string j = g_scene.json(g_wide6wa ? "6wa-wide" : g_6wa ? "6wa" : "6wb");
    const std::string tmp = std::string(kSceneFile) + ".tmp";
    if (FILE* f = fopen(tmp.c_str(), "w")) {
        const bool ok = fwrite(j.data(), 1, j.size(), f) == j.size();
        if (fclose(f) == 0 && ok) rename(tmp.c_str(), kSceneFile);
    }
}
void send(uint16_t fkt, const std::vector<uint8_t>& data, uint32_t tx = 4) {
    if (g_outCluster || !g_hudDev) { sendTo(kKombi, 0, fkt, data, tx, true); g_scene.record(fkt, data); }
    // without bitmaps (hud.on) the HUD's road sign areas 0x18 / 0x19 get no picture and are never shown: they keep the
    // iDrive navigation's last street and arrow, a "ghost arrow" (PCichowczyc, discussion 47, F11 6WB + HUD)
    const unsigned at = data.size() >= 3 ? (data[0] << 8) | data[1] : 0;
    const bool sign = fkt == 0xC05 || (fkt == 0x204 && (at == kIconA || at == kIconB) && data[2]);
    if (g_hudDev && g_outHud && (!sign || g_hudBitmaps)) sendTo(g_hudDev, g_hudInst, fkt, forHud(fkt, data), tx, g_hudDev == kKombi);
}
// while one lives, send() reaches one terminal only: the cluster, or with hud = true the HUD mirror (only with hud.on)
struct OneTerminal {
    const bool c, h;
    explicit OneTerminal(bool hud) : c(g_outCluster), h(g_outHud) { g_outCluster = c && !hud; g_outHud = h && hud; }
    ~OneTerminal() { g_outCluster = c; g_outHud = h; }
};
// results of the cluster go to the NBT's own client; we see them on the tap. One that matches none of our commands of
// the last 8 s = the iDrive navigation draws.
// --bench: time from sending an ImageAddBitmap to its answer
volatile unsigned g_benchInst = 0; volatile int g_benchOp = -1; volatile long long g_benchT = 0;
void onMsg(const nbt::most::View& m, nbt::most::MsgClass cls, void*) {
    if (m.fblock == kFb && m.src == kKombi && m.fkt == 0x000 && m.op == 0xC && !g_probeFktDone) {
        g_probeFktHasC01 = cdetect::listsC01(m.data, m.len) ? 1 : 0;   // a 6WA lists C01 too (cluster_detect.hpp)
        g_probeFktLen = m.len < sizeof(g_probeFktRaw) ? m.len : sizeof(g_probeFktRaw);
        memcpy(g_probeFktRaw, m.data, g_probeFktLen);
        g_probeFktDone = 1;
    }
    if (m.fblock == kFb && m.src == kKombi && m.fkt == 0xC04 && cdetect::c04Answer(m.op) >= 0 && g_probeC04 < 0) {
        g_probeC04 = cdetect::c04Answer(m.op);   // ErrorAck (9) too: discussion 38 (cluster_detect.hpp)
        g_probeC04T = nowMs();
    }
    if (g_probe15 == -2 && m.fblock == kFb && m.src == kKombi && m.inst == 0 && m.fkt == 0xC04 &&
        cdetect::colourLayout(m.op, m.data, m.len) >= 0)
        g_probe15 = cdetect::colourLayout(m.op, m.data, m.len);
    if (g_hudProbe && m.fblock == kFb && m.src == kKombi && m.inst == 2 && m.op == 0xD) g_hudFound = 1;
    if (m.fblock == kFb && m.src == kKombi && m.fkt == 0xC04 && g_probeC04Op < 0)   // any answer's op, for the log: two
        g_probeC04Op = m.op;   // 6WA cars (JayJay3071/nbt-android-auto #104, #108) were detected as 6WB with C04(17)=-1
    if (g_benchInst && m.fblock == kFb && m.fkt == 0xC05) {
        if (cls == nbt::most::kTxStatus) printf("[bench] transmit status %u\n", (unsigned)m.varVal);
        else if (m.src == kKombi && m.len >= 2 && (unsigned)((m.data[0] << 8) | m.data[1]) == g_benchInst && g_benchOp < 0) {
            g_benchT = nowMs(); g_benchOp = m.op;
        }
    }
    if (g_probe && m.fblock == kFb && m.src == kKombi && (m.fkt >= 0xC00 || m.fkt == 0x300 || m.op != 0xD)) {
        char hex[100] = ""; size_t o = 0;
        for (size_t i = 0; i < m.len && i < 24; ++i) o += snprintf(hex + o, sizeof(hex) - o, "%02X ", m.data[i]);
        printf("[bmp] answer fkt %03X op %X tx %u len %u: %s\n", m.fkt, m.op, m.txType, (unsigned)m.len, hex);
    }
    if (g_hudDev && m.fblock == kFb && m.fkt == 0xC01 && m.op == 0xC && m.len >= 2 &&
        ((m.src == kKombi && m.inst == 0) || (m.src == g_hudDev && m.inst == g_hudInst))) {
        const unsigned v = (m.data[0] << 8) | m.data[1];
        static unsigned last = 0x10000;
        if (v != last) {
            last = v;
            printf("[hud] state word C01 = %04X from 82/%02X: HUD %s\n", v, m.inst, v & 0x4000 ? "on" : "off");
            fflush(stdout);
        }
        g_hudPower = v & 0x4000 ? 1 : 0;
    }
    if (g_hudDev && m.fblock == kFb && m.inst == g_hudInst && m.src == g_hudDev && m.op == 0xD) {
        pthread_mutex_lock(&g_mx);
        g_hudLastAck = nowMs(); g_hudWaitSince = 0;
        pthread_mutex_unlock(&g_mx);
        g_hudErrStreak = 0; ++g_hudAcks;
        if (m.fkt == 0xC04 && m.len >= 2) {       // ImageGetSize answer: each area once, all bytes
            static unsigned char said[256];
            const unsigned area = m.data[1];
            if (!said[area]) {
                said[area] = 1;
                char hex[64] = ""; size_t o = 0;
                for (size_t i = 0; i < m.len && i < 16; ++i) o += snprintf(hex + o, sizeof(hex) - o, "%02X ", m.data[i]);
                printf("[hud] area 0x%02X size answer (len %u): %s\n", area, (unsigned)m.len, hex);
            }
            // [inst u16][w u16][h u16] (the cluster's 0x17 answered 309 x 330 that way); 7 bytes: one byte more first
            int w = 0, h = 0;
            if (m.len == 6) { w = (m.data[2] << 8) | m.data[3]; h = (m.data[4] << 8) | m.data[5]; }
            else if (m.len >= 7) { w = (m.data[3] << 8) | m.data[4]; h = (m.data[5] << 8) | m.data[6]; }
            if (w >= 8 && w <= 1000 && h >= 8 && h <= 1000) {
                if (area == kDraw && (w != g_hudPlaneW || h != g_hudPlaneH)) {
                    g_hudPlaneW = w; g_hudPlaneH = h;
                    printf("[hud] HUD plane 0x1F: %d x %d\n", w, h);
                }
                if (area == kLanes) { g_hudLaneW = w; g_hudLaneH = h; }
                if (area == kIconA) { g_hudIconW = w; g_hudIconH = h; }
            }
        }
    }
    if (g_hudDev && m.fblock == kFb && m.inst == g_hudInst && m.src == g_hudDev && (m.op == 0x9 || m.op == 0xF)) {
        // only an ErrorAck (9) answers one of our commands; an Error (F) answers a Get or a notification of anyone
        // (car 2026-12-06: Get errors and the NBT's refused C01 notification made "auto" give up the HUD)
        static long long lastHudErr = 0; static unsigned hudErrs = 0;
        ++hudErrs; ++g_hudErrs;
        if (m.op == 0x9) ++g_hudErrStreak;
        const long long te = nowMs();
        if (te - lastHudErr > 1000) {                // at most one line a second
            lastHudErr = te;
            printf("[hud] error from 82/%02X fkt %03X op %X len %u: %02X %02X %02X %02X (errors so far %u)\n", m.inst, m.fkt,
                   m.op, (unsigned)m.len, m.len > 0 ? m.data[0] : 0, m.len > 1 ? m.data[1] : 0, m.len > 2 ? m.data[2] : 0,
                   m.len > 3 ? m.data[3] : 0, hudErrs);
        }
    }
    if (g_6wa && m.fblock == kFb && m.src == kKombi && m.op == 0x9) {
        static long long lastErr = 0;
        const long long te = nowMs();
        if (te - lastErr > 1000) {
            lastErr = te;
            printf("[cluster] 6WA ErrorAck fkt %03X len %u: %02X %02X\n", m.fkt, (unsigned)m.len,
                   m.len > 0 ? m.data[0] : 0, m.len > 1 ? m.data[1] : 0);
        }
    }
    if (m.fblock != kFb || m.src != kKombi || m.op != 0xD) return;
    const long long t = nowMs();
    bool ours = false;
    long long ackMs = -1;
    pthread_mutex_lock(&g_mx);
    for (unsigned i = 0; i < kPend && !ours; ++i) {
        Pending& p = g_pend[i];
        if (!p.used && p.fkt == m.fkt && t - p.t < 8000 && (m.len < 2 || (m.data[0] == p.inst0 && m.data[1] == p.inst1))) {
            p.used = true; ours = true; ackMs = t - p.t;
        }
    }
    pthread_mutex_unlock(&g_mx);
    if (ours && m.fkt == 0x20E && ackMs >= 0)
        printf("%9.3f [cluster] 6WA swap ack in %lld ms\n", t / 1000.0, ackMs);
    if (!ours) {
        // the iDrive navigation draws in bursts (polygons 21D, buffer swaps 20E, cursor C06, bar 227): only several foreign
        // drawing results within 3 s count (car 2026-11-08: single stray results made v2 yield wrongly)
        static long long first = 0; static unsigned count = 0;
        const bool drawing = m.fkt == 0x21D || m.fkt == 0x20E || m.fkt == 0xC06 || m.fkt == 0x227 || m.fkt == 0xC09;
        if (t - first > 3000) { first = t; count = 0; }
        if (drawing) ++count;
        static long long lastLog = 0;
        if (t - lastLog > 1000) {
            lastLog = t;
            printf("[cluster] foreign result fkt %03X len %u: %02X %02X %02X %02X (count %u)\n", m.fkt, (unsigned)m.len,
                   m.len > 0 ? m.data[0] : 0, m.len > 1 ? m.data[1] : 0, m.len > 2 ? m.data[2] : 0, m.len > 3 ? m.data[3] : 0, count);
        }
        if (count >= 4) { g_bmwUntil = t + 20000; ++g_bmwResults; }
    }
}

void visible(unsigned inst, bool on) { std::vector<uint8_t> b; put16(b, inst); b.push_back(on ? 1 : 0); send(0x204, b); }
void swapInst(unsigned oldInst, unsigned newInst) { std::vector<uint8_t> b; put16(b, oldInst); put16(b, newInst); send(0x20E, b); }
void clearInst(unsigned inst) { std::vector<uint8_t> b; put16(b, inst); send(0x220, b); }
// a 6WB draws a line in its 218 colour, not 21B's (16E6 0x800A8070), so ours get both
void colour(unsigned inst, uint8_t c) { std::vector<uint8_t> b; put16(b, inst); b.push_back(c); send(0x21B, b); if (!g_6wa) send(0x218, b); gvForget(inst); }
void lineWidth(unsigned inst, uint8_t w) { std::vector<uint8_t> b; put16(b, inst); b.push_back(w); send(0x219, b); gvForget(inst); }
void bar(int value, unsigned inst = kBar) {
    std::vector<uint8_t> b; put16(b, inst);
    b.push_back(0); b.push_back(0); b.push_back((uint8_t)(value >> 8)); b.push_back((uint8_t)value);   // i32 value
    b.push_back(2); send(0x227, b);
}
void text(unsigned inst, const std::string& iso) {
    std::vector<uint8_t> b; put16(b, inst); b.push_back(1);          // 01: the 6WB shows Latin-1 (car 2026-12-13: š, Ž wrong; cluster_text.hpp)
    for (size_t i = 0; i < iso.size(); ++i) b.push_back((uint8_t)iso[i]);
    b.push_back(0); send(0x210, b);
}
// the street: coding, text and end as ctext::street() made them. One in UTF-16 goes after an empty ISO text, so a
// cluster that refuses UTF-16 shows no street rather than the one before (not car-tested: cluster_text.hpp).
void streetText(unsigned inst, const std::string& coded) {
    static bool said = false;
    if (ctext::wide(coded)) {
        if (!said) { printf("[cluster] street outside Latin-1: sent in UTF-16\n"); said = true; }
        text(inst, "");
    }
    std::vector<uint8_t> b; put16(b, inst); b.insert(b.end(), coded.begin(), coded.end()); send(0x210, b);
}

// colour HUD texts in UTF-16BE, [00][text][00 00] (both cars showed the street so)
void hudText(unsigned inst, const std::vector<unsigned>& cps) {
    std::vector<uint8_t> b; put16(b, inst); b.push_back(0);
    for (size_t i = 0; i < cps.size(); ++i) put16(b, (int)cps[i]);
    put16(b, 0); send(0x210, b);
}
// distance and unit (ASCII) in UTF-16 as SFGtoha's F15 showed them, then in Latin-1 as Rainer's F11 also got them
void hudNumber(unsigned inst, const std::string& ascii) { hudText(inst, ctext::codePoints(ascii)); text(inst, ascii); }
void hudSubs(bool on) { for (size_t i = 0; i < sizeof(kHudSubs) / sizeof(kHudSubs[0]); ++i) visible(kHudSubs[i], on); }
// the distance or its unit as BMW's controller sends them (0x850a0e4): the caller sends only a change; after a send the
// field is made visible if it was hidden; no distance: hidden
void distText(unsigned inst, const std::string& s, const std::string& was, bool utf16) {
    if (s.empty()) { visible(inst, false); return; }
    if (utf16) hudNumber(inst, s); else text(inst, s);
    if (was.empty()) visible(inst, true);
}

// a 6WA layout's drawings emptied: its guiding pair and, where known, its arrow and lane pairs
void clear6wa(const ClusterLayout& layout) {
    clearInst(layout.drawA); clearInst(layout.drawB);
    if (g_wide6wa) { clearInst(k6waWideA); clearInst(k6waWideB); }
    if (layout.dec) { clearInst(layout.dec); clearInst(layout.dec + 1); clearInst(layout.lane); clearInst(layout.lane + 1); }
}
// everything of ours in a 6WA layout but its area (the caller hides that last)
void hide6wa(const ClusterLayout& layout) {
    if (layout.street) {
        hudText(layout.street, std::vector<unsigned>()); hudNumber(layout.dist, ""); hudNumber(layout.unit, "");
        visible(layout.street, false); hudSubs(false);
    }
    visible(layout.dist, false); visible(layout.unit, false);
    if (!layout.street) { text(k6waStreet, ""); visible(k6waStreet, false); }   // a plain 6WA's street line
    if (g_wide6wa) { visible(k6waWideA, false); visible(k6waWideB, false); visible(k6waWideBar, false); }
    clear6wa(layout);
}

// ---- polygons (y grows downwards) --------------------------------------------------------------------------------------
typedef carrow::Pt Pt;
unsigned g_item = 0x80;
unsigned g_inst = kDraw;                             // instance the polygons go to
void polyline(const std::vector<Pt>& p, int type) {
    std::vector<uint8_t> b; put16(b, g_inst); put16(b, g_item++); b.push_back((uint8_t)type); b.push_back((uint8_t)p.size());
    for (size_t i = 0; i < p.size(); ++i) {
        int x = p[i].x, y = p[i].y;
        if (g_tuneXf && (g_inst == k6waWideA || g_inst == k6waWideB)) {   // cluster-6wa-tune (the wide area's only)
            x = (int)floor(71 + (x - 71) * g_tune.scale * g_tuneExtra + g_tune.dx + 0.5);
            y = (int)floor(80 + (y - 80) * g_tune.scale * g_tuneExtra + g_tune.dy + 0.5);
        }
        if (g_xf) {   // the 6WA's picture -> the HUD's surface (hud-6wa-05)
            x = (int)floor((x - k6waCx) * g_hudScale + g_hudCx + 0.5);
            y = (int)floor((y - k6waCy) * g_hudScale + g_hudCy + 0.5);
        }
        put16(b, x); put16(b, y);
    }
    send(0x21D, b);
}
Pt P(double x, double y) { Pt p; p.x = (int)floor(x + 0.5); p.y = (int)floor(y + 0.5); return p; }
void polyline(const carrow::Shape& s) {
    std::vector<Pt> p;
    for (size_t i = 0; i < s.p.size(); ++i) p.push_back(P(s.p[i].x, s.p[i].y));
    polyline(p, s.type);
}
void detectCluster() {
    nbt::most::Msg q;
    q.txType = 0; q.varTag = 1; q.varVal = 0;
    q.dst = kKombi; q.src = 0; q.fblock = kFb; q.inst = 0; q.fkt = 0x000; q.opType = 1; q.hdrTag = 0xFFFFu;
    g_most.send(q);
    std::vector<uint8_t> b; put16(b, kArea); b.push_back(1);
    const long long tq = nowMs();
    send(0xC04, b);
    // a 6WA answers this C04 with op=F 05 only ~3.3 s later; the old 2 s wait gave up before that (cluster_detect.hpp)
    while (cdetect::waiting(g_probeFktDone != 0, g_probeC04, nowMs() - tq) && !g_stop) usleep(cdetect::kStepMs * 1000);
    if (cdetect::is6wa(g_probeFktDone != 0, g_probeFktHasC01 != 0, g_probeC04)) g_6wa = true;
    printf("[cluster] detected %s (FktIDs=%d C01=%d C04(17)=%d, its op %d, after %lld ms)\n",
           g_6wa ? "6WA" : "6WB", g_probeFktDone, g_probeFktHasC01, g_probeC04, g_probeC04Op,
           g_probeC04T < 0 ? -1LL : (long long)(g_probeC04T - tq));
    // its bytes: a 6WA lists C01 as well (C01-C0A or C00-C07), so its C04 answer decides (cluster_detect.hpp)
    printf("[cluster] FktIDs answer, %u bytes:", (unsigned)g_probeFktLen);
    for (size_t i = 0; i < g_probeFktLen; ++i) printf(" %02X", g_probeFktRaw[i]);
    printf("\n");
}
// ---- nav.state's lanes: per lane its shape and whether to take it ------------------------------------------------------
struct Lane { int shape; bool take; };
std::vector<Lane> parseLanes(const std::string& s) {      // "4h,1o,1o"
    std::vector<Lane> v;
    size_t i = 0;
    while (i < s.size()) {
        size_t e = s.find(',', i); if (e == std::string::npos) e = s.size();
        if (e > i) { Lane l; l.shape = atoi(s.c_str() + i); l.take = s[e - 1] == 'h'; v.push_back(l); }
        i = e + 1;
    }
    return v;
}
// ---- BMW's own shapes (kGvView) -------------------------------------------------------------------------------------
// the views still missing, from one navigation folder's bin
void gvFrom(const std::string& bin) {
    for (int k = 0; k < (g_hudDev ? 2 : 1); ++k) {
        if (g_gv[k].ok) continue;
        const int view = g_6wa ? kGvView6wa : kGvView + 1000 * k;
        const char* why = gv::load(bin, view, g_gv[k]);
        printf("[gv] %s, view %d: %s\n", bin.c_str(), view, why ? why : "BMW's shapes");
        for (int v = 1; v < 4 && g_gv[k].ok; ++v) {
            why = gv::load(bin, view / 1000 * 1000 + kGvNear[v], g_gvNear[k][v]);
            printf("[gv] %s, view %d: %s\n", bin.c_str(), view / 1000 * 1000 + kGvNear[v], why ? why : "BMW's shapes");
        }
    }
}
// the head unit's navigation first (the first folder under kGvRoot that has them), then the copy built in from
// local/arrows (gv_shapes.hpp readFile, "builtin/..."; owner 2026-12-21)
void gvLoad() {
    DIR* d = opendir(kGvRoot);
    if (!d) printf("[gv] no %s\n", kGvRoot);
    while (struct dirent* e = d ? readdir(d) : 0)
        if (e->d_name[0] != '.') gvFrom(std::string(kGvRoot) + "/" + e->d_name + "/bin");
    if (d) closedir(d);
    if (!g_gv[0].ok || (g_hudDev && !g_gv[1].ok)) gvFrom("builtin");
    if (!g_gv[0].ok) printf("[gv] none: no arrows, the distance and the street only\n");
}
// a style setter (k: 0 21B, 1 218, 2 219) of the terminal OneTerminal picked, sent when the value changes
void gvSet(unsigned inst, int k, uint16_t fkt, int v) {
    int& c = g_gvSet[g_outHud][inst][k];
    if (c == v + 1) return;
    c = v + 1;
    std::vector<uint8_t> b; put16(b, inst); b.push_back((uint8_t)v); send(fkt, b);
}
// one element's items into its area, emptied first, each after its setters in BMW's order (gv_shapes.hpp). A 6WA's
// controller (CIcHudComm_TF1_3) draws into the hidden area of a pair, emptied after the last swap, from item 0, and
// sends a circle as a one-point line as wide as the circle, in the line colour of its fill (0x85147a5 ... 0x8514d57)
// fixedFrom: the items from it on are not moved by cluster-6wa-tune (the lane row stays where BMW puts it, owner
// 2026-12-19: only the picture is moved)
void gvDraw(unsigned inst, const gv::Items& v, size_t fixedFrom = (size_t)-1) {
    const bool tune = g_tuneXf;
    if (!g_6wa) clearInst(inst);
    g_inst = inst; g_item = g_6wa ? 0 : 0x80;
    g_gvRaw = true;
    for (size_t i = 0; i < v.size(); ++i) {
        const gv::Item& it = v[i];
        if (i == fixedFrom) g_tuneXf = false;
        if (it.kind == gv::kFill) { gvSet(inst, 2, 0x219, 0); gvSet(inst, 0, 0x21B, it.colour); polyline(it.p, 3); continue; }
        // a 6WA draws filled polygons only (car 2026-12-18: a roundabout's big symbol showed its fills alone, its
        // circles as small squares, none of its lines; the far view, fills only, was whole): a line as one band a
        // segment, half its width longer at each end so the joints are covered, a circle as a filled polygon, both in
        // the fill colour of BMW's RGBA (for its four colours the same number as the line's). The circle only where
        // that was seen, the plain layout: in the colour layout's pair BMW's own navigation sends the one-point line
        // (an F10's trace, discussion 40: 219 [0004][08], 21D [0004][0004] 02 01 [0058][000B])
        if (g_6wa && (it.kind == gv::kStroke || (it.kind == gv::kCircle && g_plain6wa)) && !it.p.empty()) {
            gvSet(inst, 2, 0x219, 0); gvSet(inst, 0, 0x21B, gv::fillIndex(it.rgba));
            if (it.kind == gv::kCircle) {
                const double r = it.size / 2.0;
                if (r < 0.75) continue;
                const int n = r < 4 ? 8 : r < 12 ? 16 : 24;
                std::vector<Pt> c;
                for (int k = 0; k < n; ++k)
                    c.push_back(P(it.p[0].x + r * cos(2 * M_PI * k / n), it.p[0].y + r * sin(2 * M_PI * k / n)));
                polyline(c, 3);
                continue;
            }
            const double h = it.size > 1 ? it.size / 2.0 : 0.5;
            for (size_t j = 0; j + 1 < it.p.size(); ++j) {
                const double ax = it.p[j].x, ay = it.p[j].y, bx = it.p[j + 1].x, by = it.p[j + 1].y;
                const double len = sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
                if (len < 0.01) continue;
                const double ux = (bx - ax) / len * h, uy = (by - ay) / len * h;
                polyline(carrow::band(carrow::mk(ax - ux, ay - uy), carrow::mk(bx + ux, by + uy), h));
            }
            continue;
        }
        if (it.kind == gv::kStroke) { gvSet(inst, 1, 0x218, it.colour); gvSet(inst, 2, 0x219, it.size); polyline(it.p, 2); continue; }
        if (g_6wa) { gvSet(inst, 1, 0x218, it.line); gvSet(inst, 2, 0x219, it.size); polyline(it.p, 2); continue; }
        gvSet(inst, 1, 0x218, gv::lineIndex(0)); gvSet(inst, 0, 0x21B, it.colour);   // the viewer gives a circle line colour 0
        std::vector<uint8_t> b; put16(b, inst); put16(b, g_item++); b.push_back(2);
        put16(b, it.p[0].x); put16(b, it.p[0].y); put16(b, it.size); b.resize(b.size() + 8);   // C09, angles 0 and 0
        send(0xC09, b);
    }
    g_inst = kDraw; g_gvRaw = false; g_tuneXf = tune;
}
// the manoeuvre as the view's small symbol
// a roundabout near, in a plain 6WA's wide area (owner 2026-12-19: BMW's near view's red ring "awful"): BMW's far view's
// small roundabout drawn large, ours: three grey arcs of the ring, each ending in an arrowhead, the way round the
// traffic goes (anticlockwise, clockwise where it drives on the left), the exit number in the middle (white, 26 high).
// Ring radius 42 at 86,64 (owner 2026-12-19: 10 px left of 96, which kept it clear of the car's own signs, x 53): clear
// of our sign and alert on the right (x 146) and of the lane row (y 128); the arcs as BMW's (10..100, 135..220, 255..340 degrees), the ring 0.31 of the radius thick
const double kOwnRingX = 86, kOwnRingY = 64, kOwnRingR = 42;
gv::Items ownRing(bool clockwise) {
    gv::Items out;
    const double cx = kOwnRingX, cy = kOwnRingY, R = kOwnRingR, t = R * 0.31, Ri = R - t, Rm = (R + Ri) / 2;
    const double arcs[3][2] = { { 10, 100 }, { 135, 220 }, { 255, 340 } };
    const uint32_t grey = 0xC0C0C0FFu;   // BMW's small symbol's grey
    for (int k = 0; k < 3; ++k) {
        std::vector<carrow::V> band, head;
        const double a0 = arcs[k][0], a1 = arcs[k][1];
        for (int i = 0; i <= 12; ++i) { const double a = (a0 + (a1 - a0) * i / 12) * M_PI / 180; band.push_back(carrow::mk(cx + R * cos(a), cy - R * sin(a))); }
        for (int i = 12; i >= 0; --i) { const double a = (a0 + (a1 - a0) * i / 12) * M_PI / 180; band.push_back(carrow::mk(cx + Ri * cos(a), cy - Ri * sin(a))); }
        const double e = a1 * M_PI / 180, w = t * 0.55, tip = e + t * 1.15 / Rm;
        head.push_back(carrow::mk(cx + (R + w) * cos(e), cy - (R + w) * sin(e)));
        head.push_back(carrow::mk(cx + Rm * cos(tip), cy - Rm * sin(tip)));
        head.push_back(carrow::mk(cx + (Ri - w) * cos(e), cy - (Ri - w) * sin(e)));
        for (int part = 0; part < 2; ++part) {
            const std::vector<carrow::V>& q = part ? head : band;
            gv::Item it; it.kind = gv::kFill; it.rgba = grey; it.colour = gv::fillIndex(grey); it.line = 0; it.size = 0;
            for (size_t i = 0; i < q.size(); ++i)
                it.p.push_back(P(clockwise ? 2 * cx - q[i].x : q[i].x, q[i].y));
            out.push_back(it);
        }
    }
    return out;
}

// a destination on a 6WA: our chequered flag (carrow::flag) in BMW's white, fitted into the box
gv::Items flagItems(double x0, double y0, double x1, double y1, bool poleRight) {
    gv::Items out;
    const std::vector<std::vector<Pt> > v = carrow::flag(x0, y0, x1, y1, poleRight);
    for (size_t i = 0; i < v.size(); ++i) {
        gv::Item it; it.kind = gv::kFill; it.rgba = 0xFFFFFFFFu; it.colour = gv::fillIndex(it.rgba); it.line = 0; it.size = 0;
        it.p = v[i];
        out.push_back(it);
    }
    return out;
}

// a display whose view did not load (no shape files) draws nothing: its items are none
gv::Items gvCompass(const gv::Display& d) { return d.ok ? gv::compass(d) : gv::Items(); }
gv::Items gvSymbolOf(const gv::Display& d, int man, bool hasAngle, long long angle) {
    if (!d.ok) return gv::Items();
    int type; unsigned out;
    gv::fromAa(man, hasAngle, angle, type, out);
    return gv::symbol(d, type, out);
}
// drawn while its strip is hidden (the HUD shows each polygon as it comes)
void gvSymbol(const gv::Display& d, int man, bool hasAngle, long long angle) {
    visible(kSymbol, false); gvDraw(kSymbol, gvSymbolOf(d, man, hasAngle, angle)); visible(kSymbol, true);
}
gv::Items gvLaneItems(const gv::Display& d, const std::vector<Lane>& lanes) {   // a lane to take is BMW's recommended lane
    std::vector<bool> take;
    for (size_t i = 0; i < lanes.size(); ++i) take.push_back(lanes[i].take);
    // a plain 6WA's wide area: the row ends at x 196, where BMW's bar starts and the sign's right edge would be at x 168
    // with radius 28 (owner 2026-12-19); the view's own end lay under the bar. BMW's lanes keep a smallest pitch, so 7 or
    // 8 lanes are wider than x 0..196 (to x 197 / 210, from x -2 / -16 in view 1201): those made smaller to fit, the
    // row's bottom kept
    if (!d.ok) return gv::Items();
    if (!g_plain6wa || d.hud) return gv::lanes(d, take);
    const int end = 196;
    gv::Items v = gv::lanes(d, take, end);
    int x0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t k = 0; k < v[i].p.size(); ++k) {
            const int r = v[i].kind == gv::kCircle ? v[i].size / 2 : v[i].kind == gv::kStroke ? (v[i].size + 1) / 2 : 0;
            x0 = std::min(x0, v[i].p[k].x - r); x1 = std::max(x1, v[i].p[k].x + r); y1 = std::max(y1, v[i].p[k].y + r);
        }
    if (v.empty() || (x0 >= d.laneX0 && x1 <= end)) return v;
    const double f = (double)(end - d.laneX0) / (x1 - x0);
    for (size_t i = 0; i < v.size(); ++i) {
        for (size_t k = 0; k < v[i].p.size(); ++k) {
            v[i].p[k].x = (int)floor(d.laneX0 + (v[i].p[k].x - x0) * f + 0.5);
            v[i].p[k].y = (int)floor(y1 - (y1 - v[i].p[k].y) * f + 0.5);
        }
        v[i].size = (int)floor(v[i].size * f + 0.5);
    }
    return v;
}
void gvLanes(const gv::Display& d, const std::vector<Lane>& lanes) { gvDraw(kLanes, gvLaneItems(d, lanes)); }
// BMW's view kind for the frame (gv::viewOf; far while a loaded display lacks it). A reached destination (DRA) from the
// frame its phase turns NOW, for gv::kArrivedMs: BMW's trigger ("final destination reached", 0x849e6fa) is not decoded,
// this one is inferred. since: when the destination's NOW began (0: not in it)
// out: the manoeuvre's outDir; a big symbol that would draw nothing (a turn BMW's file has no picture for) keeps the far
// view
gv::Items gvNearItems(const gv::Display& d, int type, unsigned outDir, unsigned d3);
int gvKind(int type, unsigned out, int phase, long long t, long long& since) {
    since = type == 3 && phase == 4 ? (since ? since : t) : 0;
    int k = since && t - since < gv::kArrivedMs ? gv::kDra : gv::viewOf(type, phase, g_6wa);
    // straight on near, in a plain 6WA's wide area: the near view's straight arrow, alone (owner 2026-12-19: BMW keeps
    // its far view there, the same as far away)
    if (k == gv::kFar && type == 11 && phase >= 3 && g_plain6wa) k = gv::kLg;
    for (int d = 0; d < 2; ++d) {
        if (g_gv[d].ok && !g_gvNear[d][k].ok) return gv::kFar;
        if (g_gv[d].ok && k == gv::kLg && gvNearItems(g_gvNear[d][k], type, out, 0).empty()) return gv::kFar;
    }
    return k;
}
// BMW's distance bar from its MAIN point on (behaviour doc 2: NavigationEngine 0x815e504 / 0x8162dbe take the range
// from the MAIN announcement point; the controller 0x8508af4 sends trunc(255 x distance / range)): the range is the
// MAIN point's distance gv::kMainM (the rule read, the cell inferred)
int gvBar(long long dist) { return (int)(255 * dist / gv::kMainM); }
// a near view of the manoeuvre (its big symbol or its picture) on a 6WB or its HUD, as BMW's controller splits it
// (gv::guidingArrow): the guiding icon into kDraw, the guiding arrow into kGvArrow (none: hidden and emptied, 0x850935e),
// each drawn while hidden (the HUD shows each polygon as it comes); the small symbol's strip emptied and hidden, as the
// near views have none
gv::Items gvNearItems(const gv::Display& d, int type, unsigned outDir, unsigned d3) {
    if (!d.ok) return gv::Items();
    if (g_6wa && !d.graphic && type == 13 && d.view % 1000 == 401)   // a plain turn: BMW's far view's turn arrow, made big
        return gv::bigTurn(g_gv[d.hud ? 1 : 0], d, outDir);
    return d.graphic ? gv::graphic(d) : gv::symbol(d, type, outDir, d3);
}
void gvNear(const gv::Display& d, int type, unsigned outDir, unsigned d3) {
    const gv::Items v = gvNearItems(d, type, outDir, d3);
    gv::Items icon, arrow;
    // a plain turn's big symbol is the far view's, made for one area: all of it the guiding icon's, in its order. Split
    // by colour, the HUD's sharp turn lost the two shapes in the background's colour that cut its disc to a hook (they
    // stayed in the icon's area, the disc went to the arrow's), and a HUD draws a circle of the arrow's area white
    const bool turn = !d.graphic && type == 13;
    for (size_t i = 0; i < v.size(); ++i) (!turn && gv::guidingArrow(v[i], d.view) ? arrow : icon).push_back(v[i]);
    visible(kDraw, false); gvDraw(kDraw, icon); visible(kDraw, true);
    visible(kGvArrow, false);
    if (arrow.empty()) clearInst(kGvArrow);
    else { gvDraw(kGvArrow, arrow); visible(kGvArrow, true); }
    visible(kSymbol, false); clearInst(kSymbol);
}
// a 6WA pair's frame as the arrow pair's below (BMW's TF1_3): the items into the hidden buffer, swapped to it, the
// other emptied; cur: the buffer shown
void gvPair(unsigned a, unsigned& cur, const gv::Items& v) {
    const unsigned next = cur == a ? a + 1 : a;
    gvDraw(next, v); swapInst(cur, next); clearInst(cur); cur = next;
}
// nav.state's roundabout types
bool isRoundabout(int type) {
    return type == 32 || type == 33 || type == 34 || type == 35 || type == 43 || type == 44 || type == 45 || type == 46;
}
struct Nav { int status, type, unit, type2, speedLimit, exitNo; long long angle, dist; bool hasAngle, screen, alert; long mtime; std::string distText, road, road2, lanes, exits; };
bool readNav(Nav& n) {
    struct stat st;
    if (stat(kNav, &st) != 0) return false;
    FILE* f = fopen(kNav, "r");
    if (!f) return false;
    n = Nav(); n.status = n.type = n.unit = n.speedLimit = n.exitNo = 0; n.type2 = -1; n.angle = 0; n.dist = -1; n.hasAngle = n.screen = n.alert = false; n.mtime = (long)st.st_mtime;
    char line[300];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if (!strncmp(line, "status=", 7)) n.status = atoi(line + 7);
        else if (!strncmp(line, "type=", 5)) n.type = atoi(line + 5);
        else if (!strncmp(line, "angle=", 6)) n.angle = atoll(line + 6);
        else if (!strncmp(line, "has_angle=", 10)) n.hasAngle = atoi(line + 10) != 0;
        else if (!strncmp(line, "dist_m=", 7)) n.dist = atoll(line + 7);
        else if (!strncmp(line, "dist_text=", 10)) n.distText = line + 10;
        else if (!strncmp(line, "unit=", 5)) n.unit = atoi(line + 5);
        else if (!strncmp(line, "road=", 5)) n.road = line + 5;
        else if (!strncmp(line, "type2=", 6)) n.type2 = atoi(line + 6);
        else if (!strncmp(line, "road2=", 6)) n.road2 = line + 6;
        else if (!strncmp(line, "lanes=", 6)) n.lanes = line + 6;
        else if (!strncmp(line, "exit_number=", 12)) n.exitNo = atoi(line + 12);   // PR 133's name for exitno=
        else if (!strncmp(line, "exits=", 6)) n.exits = line + 6;
        else if (!strncmp(line, "exitno=", 7)) n.exitNo = atoi(line + 7);
        else if (!strncmp(line, "src=screen", 10)) n.screen = true;
    }
    fclose(f);
    return true;
}
// the speed limit sign and alert badge nbt_decoder read off the phone's picture (nbt_sli.h, Rainer Tok's, discussion
// 56, 2026-12-14): "limit=N\nalert=0|1\n", taken while at most 12 s old, a limit only from 5 to 160
void readSpeed(Nav& n) {
    struct stat st;
    FILE* f = stat(kSpeedFile, &st) == 0 && time(0) - (long)st.st_mtime <= 12 ? fopen(kSpeedFile, "r") : 0;
    if (!f) return;
    char line[32];
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "limit=", 6)) n.speedLimit = atoi(line + 6);
        else if (!strncmp(line, "alert=", 6)) n.alert = atoi(line + 6) > 0;
    }
    fclose(f);
    if (n.speedLimit < 5 || n.speedLimit > 160) n.speedLimit = 0;
}
// where they show: decoder.speedlimit's word, cluster or hud; empty (the old checkbox) or anything else is both. Read
// again only when the file's time or size changes.
enum { kSpeedOff = 0, kSpeedCluster = 1, kSpeedHud = 2, kSpeedBoth = 3 };
int speedWhere() {
    static long long seen = -2; static int where = kSpeedOff;
    struct stat st;
    const long long key = stat(kSpeedFlag, &st) == 0 ? (long long)st.st_mtime * 4096 + (st.st_size & 4095) : -1;
    if (key == seen) return where;
    seen = key; where = kSpeedOff;
    if (FILE* f = key >= 0 ? fopen(kSpeedFlag, "r") : 0) {
        char w[16] = "";
        if (fscanf(f, "%15s", w) != 1) w[0] = 0;
        fclose(f);
        where = !strcmp(w, "cluster") ? kSpeedCluster : !strcmp(w, "hud") ? kSpeedHud : kSpeedBoth;
    }
    return where;
}
bool cpRunning() {
    FILE* f = fopen(kCpState, "r");
    if (!f) return false;
    char buf[160]; size_t n = fread(buf, 1, sizeof(buf) - 1, f); fclose(f); buf[n] = 0;
    return strstr(buf, "state=running") != 0;
}
std::string unitText(int u) {
    switch (u) { case 1: return "m"; case 2: case 3: return "km"; case 4: case 5: return "mi"; case 6: return "ft"; case 7: return "yd"; default: return ""; }
}

// ---- road shields as bitmaps ------------------------------------------------------------------------------------------
// ImageAddBitmap C05 into the RoadIcon areas 0x18/0x19 = the whole top line, 305 x 44 (ImageGetSize result [inst]
// [01][w u16][h u16]; car 2026-11-08: a 49 x 44 picture came out as a striped band; the size must match exactly). Format NBT_RLE32 ("Bosch", file type 1),
// from the guidance viewer's CGVRLE32Compressor (NavigationGuidanceViewer_NV 0x80f0972): packets
//   [0x80 | n][A R G B]          n (2..127) times this pixel
//   [n][n x (A R G B)]           n (1..127) single pixels
// row after row without breaks, the stream zero-padded to a multiple of 8 bytes (always at least 1 byte of padding).
const int kIconW = 305, kIconH = 44;
const uint32_t kClear = 0x00000000, kBlue = 0xFF00579C, kYellow = 0xFFFFC000, kWhite = 0xFFFFFFFF, kBlack = 0xFF000000;
// byte order on the wire A B G R (car 2026-11-08: A R G B turned the blue shield brown)
void putArgb(std::vector<uint8_t>& o, uint32_t c) { o.push_back(c >> 24); o.push_back(c); o.push_back(c >> 8); o.push_back(c >> 16); }
void flushLit(std::vector<uint8_t>& o, std::vector<uint32_t>& lit) {
    if (lit.empty()) return;
    o.push_back((uint8_t)lit.size());
    for (size_t i = 0; i < lit.size(); ++i) putArgb(o, lit[i]);
    lit.clear();
}
std::vector<uint8_t> rle32(const std::vector<uint32_t>& px) {
    std::vector<uint8_t> o;
    std::vector<uint32_t> lit;
    size_t i = 0;
    while (i < px.size()) {
        size_t n = 1;
        while (i + n < px.size() && px[i + n] == px[i] && n < 127) ++n;
        if (n >= 2) { flushLit(o, lit); o.push_back((uint8_t)(0x80 | n)); putArgb(o, px[i]); }
        else { lit.push_back(px[i]); if (lit.size() == 127) flushLit(o, lit); }
        i += n;
    }
    flushLit(o, lit);
    const size_t pad = 8 - o.size() % 8;
    o.insert(o.end(), pad, 0);
    return o;
}
// ---- smooth drawing for the top-line picture (user 2026-11-10: the 5x7 pixel digits looked coarse) -------------------
// Everything is anti-aliased by coverage = distance to the shape edge. Edge pixels are blended over black and kept
// opaque (the cluster background behind the top line is black; partial alpha is not proven on the cluster).
uint32_t mixArgb(uint32_t a, uint32_t b, double t) {             // t = 0 -> a, 1 -> b
    if (t <= 0) return a; if (t >= 1) return b;
    uint32_t r = 0xFF000000;
    for (int sh = 0; sh < 24; sh += 8) {
        const double ca = (a >> sh) & 0xff, cb = (b >> sh) & 0xff;
        r |= (uint32_t)(ca + (cb - ca) * t + 0.5) << sh;
    }
    return r;
}
void blendPx(std::vector<uint32_t>& px, int x, int y, uint32_t c, double cover) {
    if (x < 0 || x >= kIconW || y < 0 || y >= kIconH || cover <= 0) return;
    uint32_t& d = px[y * kIconW + x];
    const uint32_t under = (d >> 24) ? d : 0xFF000000;              // transparent counts as the black background
    d = mixArgb(under, c, cover > 1 ? 1 : cover);
}
double lineDist(double px, double py, double ax, double ay, double bx, double by) {
    const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    double t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0; if (t < 0) t = 0; if (t > 1) t = 1;
    const double qx = ax + t * dx - px, qy = ay + t * dy - py;
    return sqrt(qx * qx + qy * qy);
}
// stroke digits in a 4 x 8 box (polylines, -1 separates strokes), modelled on the DIN road-sign figures.
// Kept unchanged for 6WB bitmaps (drawNumber) and, three of them changed (hudStrokes), the 6WB HUD.
const double* strokes(char c, int& n) {
    static const double d0[] = { 1,0, 3,0, 4,1.2, 4,6.8, 3,8, 1,8, 0,6.8, 0,1.2, 1,0 };
    static const double d1[] = { 0.8,1.8, 2.6,0, 2.6,8 };
    static const double d2[] = { 0,1.6, 1,0, 3,0, 4,1.2, 4,2.9, 0,8, 4.2,8 };
    static const double d3[] = { 0,1.2, 1,0, 3,0, 4,1.1, 4,2.9, 3,3.9, 1.6,3.9, -1,-1, 3,3.9, 4,5, 4,6.9, 3,8, 1,8, 0,6.8 };
    static const double d4[] = { 3.2,8, 3.2,0, 0,5.6, 4.3,5.6 };
    static const double d5[] = { 4,0, 0.6,0, 0.2,3.7, 1.4,3.3, 3,3.3, 4,4.4, 4,6.9, 3,8, 1,8, 0,6.9 };
    static const double d6[] = { 3.6,0.2, 2.6,0, 1.4,0, 0,1.8, 0,6.8, 1,8, 3,8, 4,6.8, 4,5, 3,3.9, 1,3.9, 0,5 };
    static const double d7[] = { 0,0, 4.1,0, 1.4,8 };
    static const double d8[] = { 1,3.9, 0,2.9, 0,1.1, 1,0, 3,0, 4,1.1, 4,2.9, 3,3.9, 1,3.9, 0,5, 0,6.9, 1,8, 3,8, 4,6.9, 4,5, 3,3.9 };
    static const double d9[] = { 0.4,7.8, 1.4,8, 2.6,8, 4,6.2, 4,1.2, 3,0, 1,0, 0,1.2, 0,3, 1,4.1, 3,4.1, 4,3 };
    static const double* t[10] = { d0, d1, d2, d3, d4, d5, d6, d7, d8, d9 };
    static const int s[10] = { sizeof(d0), sizeof(d1), sizeof(d2), sizeof(d3), sizeof(d4), sizeof(d5), sizeof(d6), sizeof(d7),
                               sizeof(d8), sizeof(d9) };
    if (c < '0' || c > '9') { n = 0; return 0; }
    n = s[c - '0'] / (int)sizeof(double) / 2;
    return t[c - '0'];
}
// the vector sign's digits (6WA / 6WA HUD / colour HUD, and the numbers vectorNumber writes): round, the curves in 15
// degree steps of ellipse arcs, in the 4 x 8 box (owner 2026-12-19: the octagonal ones looked blocky, the 4's diagonal
// left a notch at the stem). Each stroke a ribbon of its own (-1 separates them): a loop (0, 8, the bowls of 6 and 9)
// as two halves that overlap by 30 degrees, so no slit where they meet and no polygon that crosses itself; generated by
// a script from arcs, never shared with drawNumber or the 6WB HUD
const double* vectorStrokes(char c, int& n) {
    static const double d0[] = { 2.52, 0.07, 2, 0, 1.48, 0.07, 1, 0.27, 0.59, 0.59, 0.27, 1, 0.07, 1.48, 0, 2, 0, 6, 0.07, 6.52, 0.27, 7, 0.59, 7.41, 1, 7.73, 1.48, 7.93, 2, 8, 2.52, 7.93, -1, -1, 1.48, 0.07, 2, 0, 2.52, 0.07, 3, 0.27, 3.41, 0.59, 3.73, 1, 3.93, 1.48, 4, 2, 4, 6, 3.93, 6.52, 3.73, 7, 3.41, 7.41, 3, 7.73, 2.52, 7.93, 2, 8, 1.48, 7.93 };
    static const double d1[] = { 0.7, 1.9, 2.6, 0, 2.6, 8 };
    static const double d2[] = { 0.07, 1.48, 0.26, 1.02, 0.56, 0.61, 0.96, 0.29, 1.42, 0.09, 1.91, 0, 2.42, 0.04, 2.89, 0.21, 3.31, 0.49, 3.65, 0.87, 3.88, 1.32, 3.99, 1.81, 3.98, 2.31, 3.83, 2.8, 3.58, 3.23, 0, 8, 4.2, 8 };
    static const double d3[] = { 0.28, 1.18, 0.55, 0.74, 0.93, 0.39, 1.38, 0.16, 1.88, 0.05, 2.38, 0.09, 2.86, 0.26, 3.28, 0.56, 3.6, 0.95, 3.82, 1.42, 3.9, 1.94, 3.85, 2.45, 3.67, 2.94, 3.37, 3.36, 2.97, 3.68, 2.5, 3.88, 2, 3.95, 1.3, 3.95, -1, -1, 1.6, 3.95, 2, 3.9, 2.53, 3.97, 3.02, 4.19, 3.44, 4.52, 3.75, 4.96, 3.95, 5.47, 4, 6.02, 3.91, 6.56, 3.69, 7.05, 3.34, 7.47, 2.9, 7.78, 2.4, 7.96, 1.87, 8, 1.35, 7.89, 0.87, 7.64, 0.47, 7.28, 0.19, 6.82 };
    static const double d4[] = { 3.1, 0, 3.1, 8, -1, -1, 3.1, 0.3, 0, 5.6, 4.3, 5.6 };
    static const double d5[] = { 3.9, 0, 0.45, 0, 0.25, 3.9, 1.25, 3.66, 1.74, 3.52, 2.26, 3.52, 2.75, 3.66, 3.19, 3.95, 3.56, 4.34, 3.83, 4.83, 3.97, 5.39, 3.99, 5.96, 3.88, 6.52, 3.64, 7.03, 3.3, 7.46, 2.88, 7.77, 2.39, 7.96, 1.88, 8, 1.38, 7.89, 0.92, 7.64, 0.53, 7.27, 0.23, 6.81 };
    static const double d6[] = { 3.47, 0.58, 3.02, 0.23, 2.51, 0.04, 1.98, 0.01, 1.45, 0.15, 0.98, 0.45, 0.57, 0.89, 0.26, 1.44, 0.07, 2.07, 0, 2.75, 0, 5.75, 0.07, 6.33, 0.27, 6.88, 0.59, 7.34, 1, 7.7, 1.48, 7.92, 2, 8, 2.52, 7.92, 3, 7.7, 3.41, 7.34, 3.73, 6.88, 3.93, 6.33, 4, 5.75, -1, -1, 3.98, 6.06, 3.99, 5.48, 3.86, 4.91, 3.6, 4.4, 3.24, 3.98, 2.79, 3.68, 2.29, 3.52, 1.77, 3.51, 1.27, 3.65, 0.82, 3.94, 0.44, 4.34, 0.17, 4.84, 0.02, 5.4, 0.01, 5.99 };
    static const double d7[] = { 0, 0, 4.1, 0, 1.4, 8 };
    static const double d8[] = { 2.45, 0.12, 2, 0.05, 1.55, 0.12, 1.13, 0.31, 0.76, 0.62, 0.48, 1.03, 0.31, 1.5, 0.25, 2, 0.31, 2.5, 0.48, 2.98, 0.76, 3.38, 1.12, 3.69, 1.55, 3.88, 2, 3.95, 2.45, 3.88, -1, -1, 1.55, 0.12, 2, 0.05, 2.45, 0.12, 2.88, 0.31, 3.24, 0.62, 3.52, 1.03, 3.69, 1.5, 3.75, 2, 3.69, 2.5, 3.52, 2.97, 3.24, 3.38, 2.88, 3.69, 2.45, 3.88, 2, 3.95, 1.55, 3.88, -1, -1, 2.52, 3.87, 2, 3.8, 1.48, 3.87, 1, 4.08, 0.59, 4.42, 0.27, 4.85, 0.07, 5.36, 0, 5.9, 0.07, 6.44, 0.27, 6.95, 0.59, 7.38, 1, 7.72, 1.48, 7.93, 2, 8, 2.52, 7.93, -1, -1, 1.48, 3.87, 2, 3.8, 2.52, 3.87, 3, 4.08, 3.41, 4.42, 3.73, 4.85, 3.93, 5.36, 4, 5.9, 3.93, 6.44, 3.73, 6.95, 3.41, 7.38, 3, 7.72, 2.52, 7.93, 2, 8, 1.48, 7.93 };
    static const double d9[] = { 0.53, 7.42, 0.98, 7.77, 1.49, 7.96, 2.02, 7.99, 2.55, 7.85, 3.02, 7.55, 3.43, 7.11, 3.74, 6.56, 3.93, 5.93, 4, 5.25, 4, 2.25, 3.93, 1.67, 3.73, 1.12, 3.41, 0.66, 3, 0.3, 2.52, 0.08, 2, 0, 1.48, 0.08, 1, 0.3, 0.59, 0.66, 0.27, 1.12, 0.07, 1.67, 0, 2.25, -1, -1, 0.02, 1.94, 0.01, 2.52, 0.14, 3.09, 0.4, 3.6, 0.76, 4.02, 1.21, 4.32, 1.71, 4.48, 2.23, 4.49, 2.73, 4.35, 3.18, 4.06, 3.56, 3.66, 3.83, 3.16, 3.98, 2.6, 3.99, 2.01 };
    static const double* t[10] = { d0, d1, d2, d3, d4, d5, d6, d7, d8, d9 };
    static const int s[10] = { sizeof(d0), sizeof(d1), sizeof(d2), sizeof(d3), sizeof(d4), sizeof(d5), sizeof(d6), sizeof(d7),
                               sizeof(d8), sizeof(d9) };
    if (c < '0' || c > '9') { n = 0; return 0; }
    n = s[c - '0'] / (int)sizeof(double) / 2;
    return t[c - '0'];
}
// the 6WB HUD's number, 3 px lines: strokes() with a single-stroke 1 and a 2 that stands up before its base (both leave
// more room), and an open 4 (a closed one keeps less than 3 px inside its triangle at this size)
const double* hudStrokes(char c, int& n) {
    static const double d1[] = { 0,0, 0,8 };
    static const double d2[] = { 0,1.6, 1,0, 3,0, 4,1.2, 4,2.9, 0,5.6, 0,8, 4,8 };
    static const double d4[] = { 0,0, 0,5.2, 4,5.2, -1,-1, 4,0, 4,8 };
    if (c == '1') { n = (int)(sizeof(d1) / sizeof(double) / 2); return d1; }
    if (c == '2') { n = (int)(sizeof(d2) / sizeof(double) / 2); return d2; }
    if (c == '4') { n = (int)(sizeof(d4) / sizeof(double) / 2); return d4; }
    return strokes(c, n);
}
// a number centred at (cx, cy), digit height h px, stroke width sw px
void drawNumber(std::vector<uint32_t>& px, const std::string& num, double cx, double cy, double h, double sw, uint32_t ink) {
    const double sc = h / 8.0, dw = 4 * sc, gap = sc * 1.6;
    const double total = num.size() * dw + (num.size() > 1 ? (num.size() - 1) * gap : 0);
    double x0 = cx - total / 2;
    for (size_t k = 0; k < num.size(); ++k, x0 += dw + gap) {
        int n = 0; const double* p = strokes(num[k], n);
        if (!p) continue;
        const int bx0 = (int)floor(x0 - sw), bx1 = (int)ceil(x0 + dw + sw), by0 = (int)floor(cy - h / 2 - sw), by1 = (int)ceil(cy + h / 2 + sw);
        for (int y = by0; y <= by1; ++y)
            for (int x = bx0; x <= bx1; ++x) {
                double best = 1e9;
                for (int i = 0; i + 1 < n; ++i) {
                    if (p[2 * i] < 0 || p[2 * i + 2] < 0) continue;
                    const double dd = lineDist(x + 0.5, y + 0.5, x0 + p[2 * i] * sc, cy - h / 2 + p[2 * i + 1] * sc,
                                               x0 + p[2 * i + 2] * sc, cy - h / 2 + p[2 * i + 3] * sc);
                    if (dd < best) best = dd;
                }
                blendPx(px, x, y, ink, sw / 2 + 0.5 - best);
            }
    }
}
// signed distance to a rounded rectangle (negative inside)
double roundRectDist(double x, double y, double x0, double y0, double x1, double y1, double r) {
    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2 - r, hy = (y1 - y0) / 2 - r;
    const double qx = fabs(x - cx) - hx, qy = fabs(y - cy) - hy;
    const double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    return sqrt(ox * ox + oy * oy) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - r;
}
// autobahn: white number on blue with a white rim; bundesstraße: black number on yellow with a black rim
std::vector<uint32_t> shield(bool autobahn, const std::string& number) {
    std::vector<uint32_t> px(kIconW * kIconH, kClear);
    const double x0 = 1.5, x1 = 53.5, y0 = 5.5, y1 = 38.5, r = 6;  // 52 x 33 sign at the left end of the line
    const uint32_t fill = autobahn ? kBlue : kYellow, ink = autobahn ? kWhite : kBlack;
    for (int y = 0; y < kIconH; ++y)
        for (int x = 0; x < 60; ++x) {
            const double d = roundRectDist(x + 0.5, y + 0.5, x0, y0, x1, y1, r);
            if (d > 0.5) continue;
            blendPx(px, x, y, ink, 0.5 - d);                         // outer edge of the rim
            const double di = roundRectDist(x + 0.5, y + 0.5, x0 + 2.2, y0 + 2.2, x1 - 2.2, y1 - 2.2, r - 2.2);
            if (di < 0.5) blendPx(px, x, y, fill, 0.5 - di);         // inside the rim
        }
    const double h = number.size() > 2 ? 17 : 19;
    drawNumber(px, number, (x0 + x1) / 2, (y0 + y1) / 2, h, number.size() > 2 ? 2.6 : 3.0, ink);
    return px;
}
// speed limit sign (red ring, white disc, black number) into an existing top-line picture, centre x = cx. The picture
// is 44 px tall, so the sign cannot grow; its number can. The owner's photo (2026-12-17, 3.jpg) shows the 15 px tall
// number's 2.8 px strokes eaten to 1.7 px by the bright disc: up to 99 now 18 px tall (as far as the disc allows)
// with 3.4 px strokes (the digits just apart), the ring 4.4 px instead of 5.3; 100 and more stay as they were, the
// disc has no room for more (docs/2026-12-17-simulator-fidelity-lanes-sign.md)
const uint32_t kRed = 0xFFE01010;
void speedSign(std::vector<uint32_t>& px, int cx, int limit) {
    const double cy = 22, ro = 21, ri = 16.6;
    for (int y = 0; y < kIconH; ++y)
        for (int x = cx - 22; x <= cx + 22; ++x) {
            const double d = sqrt((x + 0.5 - cx) * (x + 0.5 - cx) + (y + 0.5 - cy) * (y + 0.5 - cy));
            if (d > ro + 0.5) continue;
            blendPx(px, x, y, kRed, ro + 0.5 - d);
            if (d < ri + 0.5) blendPx(px, x, y, kWhite, ri + 0.5 - d);
        }
    char num[8]; snprintf(num, sizeof(num), "%d", limit);
    drawNumber(px, num, cx, cy, strlen(num) > 2 ? 13 : 18, strlen(num) > 2 ? 2.4 : 3.4, kBlack);
}
// the phone map's alert (decoder.speedlimit): a yellow warning triangle with a red rim and a black "!", centre x = cx
// (Rainer Tok's, discussion 56, 2026-12-14)
void alertBitmap(std::vector<uint32_t>& px, int cx) {
    const double cy = 23, r = 17;
    const double ax = cx, ay = cy - r, bx = cx + r * 0.98, by = cy + r * 0.78, dx = cx - r * 0.98, dy = cy + r * 0.78;
    for (int y = 2; y < kIconH - 2; ++y)
        for (int x = cx - 20; x <= cx + 20; ++x) {
            const double px0 = x + 0.5, py0 = y + 0.5;
            if ((bx - ax) * (py0 - ay) - (by - ay) * (px0 - ax) < 0 || (dx - bx) * (py0 - by) - (dy - by) * (px0 - bx) < 0 ||
                (ax - dx) * (py0 - dy) - (ay - dy) * (px0 - dx) < 0) continue;
            const double dm = fmin(lineDist(px0, py0, ax, ay, bx, by), fmin(lineDist(px0, py0, bx, by, dx, dy), lineDist(px0, py0, dx, dy, ax, ay)));
            blendPx(px, x, y, dm < 3.0 ? kRed : kYellow, 1.0);
        }
    for (int y = (int)(cy - 7); y <= (int)(cy + 4); ++y)
        for (int x = cx - 1; x <= cx + 1; ++x) blendPx(px, x, y, kBlack, 1.0);
    for (int y = (int)(cy + 8); y <= (int)(cy + 10); ++y)
        for (int x = cx - 1; x <= cx + 1; ++x) blendPx(px, x, y, kBlack, 1.0);
}
// the whole top-line picture: road shield at the left, speed limit sign next to it, the alert after them (any may be
// missing)
std::vector<uint32_t> topLine(const std::string& sh, int limit, bool alert = false) {
    std::vector<uint32_t> px = sh.empty() ? std::vector<uint32_t>(kIconW * kIconH, kClear) : shield(sh[0] == 'A', sh.substr(1));
    int x = sh.empty() ? 23 : 80;
    if (limit > 0) { speedSign(px, x, limit); x += 46; }
    if (alert) alertBitmap(px, x);
    return px;
}
// ---- the speed limit sign and alert as polygons, for a 6WA and the colour HUD (decoder.speedlimit) ----------------------
// Rainer Tok's (discussion 56, 2026-12-14): a filled ring (two C-shaped halves) round the number in filled stroke digits,
// and a warning triangle of filled bands. Colours only on the colour HUD, his F11's palette: the ring and the triangle
// amber 0x02, the digits white 0x04, and white again after the triangle (as he leaves it).
const uint8_t kHudAmber = 0x02, kHudWhite = 0x04;
// ring, ink: a palette number for the ring and the digits (-1: as colours says); disc: a white disc under them (-1: none)
// steps: points a half circle (12: 15 degrees); rimPart: the ring's width as a part of r
// a number in filled stroke digits (ribbons), centred at (cx, cy), h px tall, the digits gapPart / 8 of h apart
double vectorNumberWidth(size_t len, double h, double gapPart) { return len * h / 2 + (len - 1) * h / 8 * gapPart; }
void vectorNumber(const char* num, double cx, double cy, double h, double gapPart) {
    const size_t len = strlen(num);
    const double sc = h / 8, dw = 4 * sc, gap = sc * gapPart;
    const double half = h * 0.068 > 0.75 ? h * 0.068 : 0.75;
    double x0 = cx - vectorNumberWidth(len, h, gapPart) / 2;
    for (size_t k = 0; k < len; ++k, x0 += dw + gap) {
        int n = 0; const double* p = vectorStrokes(num[k], n);
        if (!p) continue;
        const double gx = x0 - (num[k] == '1' ? 0.4 * sc : 0), gy = cy - h / 2;
        std::vector<carrow::V> run;
        for (int i = 0; i <= n; ++i)
            if (i == n || p[2 * i] < 0) { if (run.size() >= 2) polyline(carrow::ribbon(run, half)); run.clear(); }
            else run.push_back(carrow::mk(gx + p[2 * i] * sc, gy + p[2 * i + 1] * sc));
    }
}
void vectorSign(double cx, double cy, double r, int limit, bool colours, int ring = -1, int ink = -1, int disc = -1,
                int steps = 12, double rimPart = 0.13) {
    if (disc >= 0) {   // two half discs, each a convex fill of the arc's points and the centre
        colour(g_inst, (uint8_t)disc);
        for (int k = 0; k < 2; ++k) {
            carrow::Shape s; s.type = 3;
            s.p.push_back(carrow::mk(cx, cy));
            for (int i = 0; i <= steps; ++i) s.p.push_back(carrow::at(carrow::mk(cx, cy), (k * steps + i) * 180.0 / steps, r - 1));
            polyline(s);
        }
    }
    if (ring >= 0) colour(g_inst, (uint8_t)ring);
    else if (colours) colour(g_inst, kHudAmber);
    const double rim = r * rimPart > 2.0 ? r * rimPart : 2.0;
    const int parts = 2;
    const double deg = 360.0 / parts / steps;
    for (int k = 0; k < parts; ++k) {
        carrow::Shape s; s.type = 3;
        for (int i = 0; i <= steps; ++i) s.p.push_back(carrow::at(carrow::mk(cx, cy), (k * steps + i) * deg, r));
        for (int i = steps; i >= 0; --i) s.p.push_back(carrow::at(carrow::mk(cx, cy), (k * steps + i) * deg, r - rim));
        polyline(s);
    }
    if (ink >= 0) colour(g_inst, (uint8_t)ink);
    else if (colours) colour(g_inst, kHudWhite);
    char num[8]; snprintf(num, sizeof(num), "%d", limit);
    const size_t len = strlen(num);
    vectorNumber(num, cx, cy, r * (len >= 3 ? 0.58 : 0.78), len >= 3 ? 1.9 : 2.1);
}
void vectorAlert(double cx, double cy, double r, bool colours, int rim = -1, int mark = -1, int fill = -1) {
    if (fill >= 0) {
        colour(g_inst, (uint8_t)fill);
        std::vector<Pt> t;
        t.push_back(P(cx, cy - r)); t.push_back(P(cx + r * 0.96, cy + r * 0.8)); t.push_back(P(cx - r * 0.96, cy + r * 0.8));
        polyline(t, 3);
    }
    if (rim >= 0) colour(g_inst, (uint8_t)rim);
    else if (colours) colour(g_inst, kHudAmber);
    const double hw = r * 0.10 > 0.95 ? r * 0.10 : 0.95;
    // the rim: the band between the triangle and the same one 2 hw inside it, as 3 sides that meet in mitred corners
    // (owner 2026-12-19: two strokes, the legs and the base, left the base doubled where their ends did not meet)
    const double ox[3] = { cx, cx + r * 0.96, cx - r * 0.96 }, oy[3] = { cy - r, cy + r * 0.8, cy + r * 0.8 };
    double side[3];
    for (int i = 0; i < 3; ++i) side[i] = hypot(ox[(i + 1) % 3] - ox[(i + 2) % 3], oy[(i + 1) % 3] - oy[(i + 2) % 3]);
    const double per = side[0] + side[1] + side[2];
    const double ix = (side[0] * ox[0] + side[1] * ox[1] + side[2] * ox[2]) / per,   // the incentre
                 iy = (side[0] * oy[0] + side[1] * oy[1] + side[2] * oy[2]) / per;
    const double area = fabs((ox[1] - ox[0]) * (oy[2] - oy[0]) - (ox[2] - ox[0]) * (oy[1] - oy[0])) / 2;
    const double inr = 2 * area / per, k = inr > 2 * hw ? (inr - 2 * hw) / inr : 0;
    double inx[3], iny[3];
    for (int i = 0; i < 3; ++i) { inx[i] = ix + (ox[i] - ix) * k; iny[i] = iy + (oy[i] - iy) * k; }
    for (int i = 0; i < 3; ++i) {
        const int j = (i + 1) % 3;
        carrow::Shape q; q.type = 3;
        q.p.push_back(carrow::mk(ox[i], oy[i])); q.p.push_back(carrow::mk(ox[j], oy[j]));
        q.p.push_back(carrow::mk(inx[j], iny[j])); q.p.push_back(carrow::mk(inx[i], iny[i]));
        polyline(q);
    }
    if (mark >= 0) colour(g_inst, (uint8_t)mark);
    // the mark: a bar narrowing downwards, its top corners cut (a half circle came out pointed at the cluster's pixels),
    // and a round dot (was a straight band and a square)
    const double top = cy - r * 0.30, bottom = cy + r * 0.20, wTop = hw * 1.15, wBottom = hw * 0.55, cut = wTop * 0.45;
    carrow::Shape bar; bar.type = 3;
    bar.p.push_back(carrow::mk(cx + wTop, top + cut)); bar.p.push_back(carrow::mk(cx + wTop - cut, top));
    bar.p.push_back(carrow::mk(cx - wTop + cut, top)); bar.p.push_back(carrow::mk(cx - wTop, top + cut));
    bar.p.push_back(carrow::mk(cx - wBottom, bottom)); bar.p.push_back(carrow::mk(cx + wBottom, bottom));
    polyline(bar);
    const double dr = hw * 1.15, dy = cy + r * 0.43;   // clear of the rim (owner: at 0.48 it touched it)
    carrow::Shape dot; dot.type = 3;
    for (int i = 0; i < 10; ++i) dot.p.push_back(carrow::mk(cx + dr * cos(2 * M_PI * i / 10), dy + dr * sin(2 * M_PI * i / 10)));
    polyline(dot);
    if (colours) colour(g_inst, kHudWhite);
}
// The 6WB HUD's sign and alert (bitmaps 0), in its plane's own px (hudPt: forHud() puts the point there exactly). The HUD
// lights a fill 3.0 px wider and 1.1 px taller than sent, a line as wide as sent (1.jpg, 2026-12-17), and drew 20-point
// fills as one disc (2026-12-15): the ring (16 parts) and the triangle are 4-point fills sent thinner by that, 4 px as
// shown; the number is 3 px lines, which leaves room for three digits. Every gap and hollow shows at least 3 px. The sign
// sits under the distance (its lowest pixel at plane y 38.5 on 1.jpg) and left of the arrows' box, the alert as far
// right of it, both at least 5 px clear of them and of the lane strip under the box
// (docs/2026-12-17-simulator-fidelity-lanes-sign.md)
Pt hudPt(const Xf& x, double hx, double hy) { return P((floor(hx + 0.5) - x.dx) / x.s, (floor(hy + 0.5) - x.dy) / x.s); }
void hudFill(const Xf& x, double ax, double ay, double bx, double by, double shown) {   // a stroke shown that wide
    const double l = hypot(bx - ax, by - ay), nx = (ay - by) / l, ny = (bx - ax) / l;
    const double h = fmax(0.5, shown / 2 - 1.5 * fabs(nx) - 0.55 * fabs(ny));
    std::vector<Pt> p;
    p.push_back(hudPt(x, ax + nx * h, ay + ny * h)); p.push_back(hudPt(x, bx + nx * h, by + ny * h));
    p.push_back(hudPt(x, bx - nx * h, by - ny * h)); p.push_back(hudPt(x, ax - nx * h, ay - ny * h));
    polyline(p, 3);
}
void hudSign(int limit, bool alert) {
    const Xf x = hudXf();
    const double left = kBoxX0 * x.s + x.dx, r = floor(left - 5.5) / 2, cx = r + 0.5, cy = 44 + r + 0.5;
    colour(kDraw, kHudSignRing);
    for (int k = 0; k < 16 && limit > 0; ++k) {
        std::vector<Pt> p(4);
        for (int e = 0; e < 2; ++e) {
            const double a = (k + e) * carrow::kPi / 8, nx = sin(a), ny = -cos(a), g = 1.5 * fabs(nx) + 0.55 * fabs(ny);
            p[e] = hudPt(x, cx + nx * (r - g), cy + ny * (r - g));
            p[3 - e] = hudPt(x, cx + nx * (r - 4 + g), cy + ny * (r - 4 + g));
        }
        polyline(p, 3);
    }
    if (alert) {
        const double ra = 0.9 * r, ax = (kBoxX0 + kBoxW) * x.s + x.dx + left - cx, ay = cy + 0.11 * ra;
        const double bx = 0.98 * ra, by = ay + 0.78 * ra;
        hudFill(x, ax, ay - ra, ax + bx, by, 4); hudFill(x, ax + bx, by, ax - bx, by, 3); hudFill(x, ax - bx, by, ax, ay - ra, 4);
        hudFill(x, ax, ay - 0.2 * ra, ax, ay + 0.18 * ra, 4); hudFill(x, ax, ay + 0.42 * ra, ax, ay + 0.5 * ra, 4);
    }
    if (limit <= 0) return;
    colour(kDraw, kHudSignDigits); lineWidth(kDraw, 3);
    char num[8]; snprintf(num, sizeof(num), "%d", limit);
    const size_t len = strlen(num);
    const double q = r - (len >= 3 ? 7.75 : 3.5), top = cy - q / 2;   // the lines' centres (shown 3 px taller): as tall as
                                                                     // the ring leaves 3 px round them
    double w = 6.0 * (len - 1);
    for (size_t k = 0; k < len; ++k) w += num[k] == '1' ? 0 : 6;
    double x0 = floor(cx - w / 2 + 0.5);
    for (size_t k = 0; k < len; ++k) {
        int n = 0; const double* p = hudStrokes(num[k], n);
        const double dw = num[k] == '1' ? 0 : 6;
        std::vector<Pt> run;
        for (int i = 0; i <= n; ++i)
            if (i == n || p[2 * i] < 0) { polyline(run, 2); run.clear(); }
            else run.push_back(hudPt(x, x0 + p[2 * i] * dw / 4, top + p[2 * i + 1] * q / 8));
        x0 += dw + 6;
    }
}
// the palette numbers 0x00..0x1F as 32 squares, 8 a row from the top left, 26 x 36 each with 2 px between (227 x 161:
// a 6WA's wide area): --palette, and the Cluster page's colour test (owner 2026-12-19: each colour by day and by night)
void paletteSquares(unsigned inst) {
    lineWidth(inst, 0);
    g_inst = inst; g_item = 0;
    for (int c = 0; c < 32; ++c) {
        const int x0 = (c % 8) * 28, y0 = (c / 8) * 40;
        colour(inst, (uint8_t)c);
        std::vector<Pt> r; r.push_back(P(x0, y0)); r.push_back(P(x0 + 25, y0)); r.push_back(P(x0 + 25, y0 + 35)); r.push_back(P(x0, y0 + 35));
        polyline(r, 3);
    }
}
const int kColourTest = -2;   // nav.type for the colour test: no manoeuvre, paletteSquares instead

// both beside a 6WA's arrow. kOnMirror: with hud-6wa-05, at the sides of the HUD's picture (the HUD's own coordinates,
// not mapped from the 6WA's). kOnColourHud: the colour layout's bottom left (F11 / F15, r = 14 with lanes to clear the
// lane row, r = 18 without), the alert above the sign there when the lane row takes the bottom.
// kOn6waWide: a plain 6WA drawing into 0x09 / 0x0A (g_wide6wa): right of BMW's pictures (they never pass x 142) and
// left of BMW's bar 0x16 (about x 200..215): x 150..200, in the 6WA's colours: a white disc, a red ring and black digits; the alert
// under it, white with a red rim and a black mark
enum BadgePlace { kOn6waWide, kOnMirror, kOnColourHud };
void badges(BadgePlace at, bool lanes, int limit, bool alert) {
    if (at == kOn6waWide) {
        // x 150..200 (owner 2026-12-18: at x 146 BMW's arrows reaching x 141 touched it; BMW's bar starts about x 200),
        // unless cluster-6wa-tune puts them elsewhere; never moved with the drawing
        // the alert first, the sign last, over everything, in a black outline (owner 2026-12-19): the alert may sit under the
        // sign's edge, as BMW's own glyphs do
        const bool xf = g_tuneXf;
        g_tuneXf = false;
        if (alert && g_tune.alertR > 0) vectorAlert(g_tune.alertX, g_tune.alertY, g_tune.alertR, false, k6waRed, k6waBlack, k6waWhite);
        if (limit > 0 && g_tune.signR > 0) {
            const double cx = g_tune.signX, cy = g_tune.signY, r = g_tune.signR + 3.5;   // the outline: 3.5 px of black (owner: 2.5 a little thin)
            colour(g_inst, k6waBlack);
            for (int k = 0; k < 2; ++k) {
                carrow::Shape h; h.type = 3;
                h.p.push_back(carrow::mk(cx, cy));
                for (int i = 0; i <= 32; ++i) h.p.push_back(carrow::at(carrow::mk(cx, cy), (k * 32 + i) * 180.0 / 32, r));
                polyline(h);
            }
            vectorSign(cx, cy, g_tune.signR, limit, false, k6waRed, k6waBlack, k6waWhite, 32, 0.19);   // 64 sides (owner)
        }
        g_tuneXf = xf;
    } else if (at == kOnMirror) {
        if (limit > 0) vectorSign(18, 49, 16, limit, false);
        if (alert) vectorAlert(102, 49, 12, false);
    } else if (lanes) {
        // colour HUD with lanes: stay left of kHudBadgeLaneRow's leftmost lane (x 58..70 at 5+ lanes)
        if (limit > 0) vectorSign(40.5, 103, 14, limit, true);
        if (alert) vectorAlert(40.5, limit > 0 ? 74 : 103, limit > 0 ? 12.2 : 13.5, true);
    } else {
        if (limit > 0) vectorSign(44, 100, 18, limit, true);
        if (alert) vectorAlert(limit > 0 ? 80 : 44, 100, 15, true);
    }
}
// ImageAddBitmap, layout found on the car 2026-11-08 (ResultAck [inst][bitmapId][p5]; a wrong 4th byte = ErrorAck 06 04):
//   [inst u16][x u16][y u16][file type 1][1][0][bitmap id][RLE32 data]   on transmission type 0 (tx 4 gets no answer)
uint8_t g_bmpId = 0;
void addBitmap(unsigned inst, const std::vector<uint8_t>& rle) {
    std::vector<uint8_t> b; put16(b, inst); put16(b, 0); put16(b, 0);
    g_bmpId = (uint8_t)(g_bmpId % 200 + 1);
    b.push_back(1); b.push_back(1); b.push_back(0); b.push_back(g_bmpId);
    b.insert(b.end(), rle.begin(), rle.end());
    send(0xC05, b, 1);                                // tx 1 = asynchronous channel: tx 0 fails above ~6 KB (ErrorAck 0C)
}
// the top-line picture (road shield, speed sign, alert) into 0x18 and 0x19 when it changed, w x h = their size: a picture
// must match it exactly (a 49 x 44 one came out as a striped band, car 2026-11-08). It is drawn 305 x 44, so another size
// gets its middle rows from the left: in the HUD's 286 x 42 the sign (rows 1-42) and the shield stay whole
void topPicture(const char* who, std::string& shown, const std::string& sh, int limit, bool alert, int w, int h) {
    char key[32]; snprintf(key, sizeof(key), "%s|%d%s", sh.c_str(), limit, alert ? "|alert" : "");
    if (key == shown) return;
    if (!sh.empty() || limit > 0 || alert) {
        const std::vector<uint32_t> px = topLine(sh, limit, alert);
        std::vector<uint32_t> fit(w * h, kClear);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w && x < kIconW; ++x)
                if (y + (kIconH - h) / 2 >= 0 && y + (kIconH - h) / 2 < kIconH) fit[y * w + x] = px[(y + (kIconH - h) / 2) * kIconW + x];
        std::vector<uint8_t> rle = rle32(fit);
        printf("[%s] top-line picture %s (%u bytes)\n", who, key, (unsigned)rle.size());
        addBitmap(kIconA, rle); addBitmap(kIconB, rle);
        visible(kIconA, true); visible(kIconB, true);
    } else { visible(kIconA, false); visible(kIconB, false); }
    shown = key;
}
// "A 66", "A66 Frankfurt", "Richtung B 40" -> "A66" / "B40"; "" if the road carries no motorway/federal road number
std::string roadShield(const std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != 'A' && s[i] != 'B') continue;
        if (i > 0 && (isalnum((unsigned char)s[i - 1]) || (unsigned char)s[i - 1] >= 0x80)) continue;
        size_t j = i + 1;
        if (j < s.size() && s[j] == ' ') ++j;
        size_t k = j;
        while (k < s.size() && k - j < 4 && isdigit((unsigned char)s[k])) ++k;
        if (k == j || k - j > 3) continue;
        if (k < s.size() && (isalnum((unsigned char)s[k]) || (unsigned char)s[k] >= 0x80)) continue;
        return std::string(1, s[i]) + s.substr(j, k - j);
    }
    return "";
}
// the road for a street line: its street name over a road number (an option, nav-street-name, until 2026-12-21),
// "Road 45 / Pärnu mnt" -> "Pärnu mnt" (ctext::preferStreet, Rainer Tok's, discussion 56). Streets Waze joins
// with " • " stay whole: the mark is left out and as many words as fit are shown (ctext::fitStreet, owner 2026-12-19;
// before, only the first street, or the one nav-street-segment named)
std::string streetOf(const std::string& road) {
    return ctext::preferStreet(road);
}
// "A 66 Frankfurt" -> "Frankfurt" when the shield shows the number
std::string withoutShield(const std::string& road, const std::string& sh) {
    std::string spaced = sh.substr(0, 1) + " " + sh.substr(1);
    std::string r = road; size_t p = r.find(spaced); size_t l = spaced.size();
    if (p == std::string::npos) { p = r.find(sh); l = sh.size(); }
    if (p == std::string::npos) return road;
    r.erase(p, l);
    while (!r.empty() && (r[0] == ' ' || r[0] == '-' || r[0] == ',' || r[0] == '/')) r.erase(0, 1);
    while (!r.empty() && (r[r.size() - 1] == ' ' || r[r.size() - 1] == '-')) r.erase(r.size() - 1);
    return r;
}
// probe variants for the C05 parameter layout (the controller's records: u16 u16 u16 u8 u8 u8 u8 Stream)
void bmpProbe(int variant, unsigned inst, bool autobahn, const std::string& number, uint8_t id) {
    std::vector<uint8_t> rle = rle32(shield(autobahn, number));
    printf("[bmp] variant %d inst %02X %s %s: %u bytes RLE\n", variant, inst, autobahn ? "A" : "B", number.c_str(), (unsigned)rle.size());
    if (variant == 0) {                                 // ImageGetSize: u16 inst, u8 file type
        std::vector<uint8_t> b; put16(b, inst); b.push_back(1); send(0xC04, b); return;
    }
    std::vector<uint8_t> b; put16(b, inst);
    switch (variant) {
        case 1: case 2: put16(b, 0); put16(b, 0); b.push_back(id); b.push_back(1); b.push_back(kIconW); b.push_back(kIconH); break;
        case 3: case 4: put16(b, kIconW); put16(b, kIconH); b.push_back(id); b.push_back(1); b.push_back(0); b.push_back(0); break;
        case 5: case 6: put16(b, 0); put16(b, 0); b.push_back(id); b.push_back(1); b.push_back(kIconW); b.push_back(kIconH);
                put16(b, (int)rle.size()); break;
        // car 2026-11-08: variant 2 -> ErrorAck 06 (parameter out of range) 04 (4th parameter); tx 4 gets no answer
        case 8: put16(b, 0); put16(b, 0); b.push_back(1); b.push_back(id); b.push_back(kIconW); b.push_back(kIconH); break;
        case 10: put16(b, 0); put16(b, 0); b.push_back(1); b.push_back(1); b.push_back(kIconW); b.push_back(kIconH); break;
        case 12: put16(b, 0); put16(b, 0); b.push_back(0); b.push_back(1); b.push_back(kIconW); b.push_back(kIconH); break;
        case 14: put16(b, kIconW); put16(b, kIconH); b.push_back(1); b.push_back(1); b.push_back(0); b.push_back(0); break;
    }
    b.insert(b.end(), rle.begin(), rle.end());
    visible(kArea, true); visible(inst, true);
    send(0xC05, b, variant % 2 ? 4 : 0);                // odd: control channel (tx 4), even: tx 0 like the NBT's results
}
// ---- bitmap throughput benchmark (2026-11-09: could a map picture reach the cluster fast enough?) --------------------
// map-like test picture on a transparent background: detail 0 = route line + position mark, 1 = + six roads,
// 2 = + two filled areas; shift moves everything (a new frame)
double segDist(double px, double py, double ax, double ay, double bx, double by) {
    const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    double t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0; if (t < 0) t = 0; if (t > 1) t = 1;
    const double qx = ax + t * dx - px, qy = ay + t * dy - py;
    return sqrt(qx * qx + qy * qy);
}
std::vector<uint32_t> mapPicture(int w, int h, int detail, int shift) {
    std::vector<uint32_t> px(w * h, kClear);
    const uint32_t road = 0xFFB0B0B0, route = 0xFF2A7FFF, park = 0xFF2E6B3A, water = 0xFF1E4F8F;
    const double s = shift;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint32_t c = kClear;
            if (detail >= 2) {
                if ((x - 40 - s) * (x - 40 - s) + (y - 35) * (y - 35) < 28 * 28) c = park;
                if (x > w - 60 + s && y > h - 45) c = water;
            }
            if (detail >= 1) {
                static const double r[6][4] = { { 0, 30, 1, 60 }, { 0, 110, 1, 95 }, { 0.2, 0, 0.3, 1 }, { 0.75, 0, 0.6, 1 }, { 0, 150, 0.9, 0 }, { 0.5, 0, 1, 120 } };
                for (int i = 0; i < 6; ++i) {
                    const double ax = r[i][0] <= 1 ? r[i][0] * w : r[i][0], ay = r[i][1] <= 1 ? r[i][1] * h : r[i][1];
                    const double bx = r[i][2] <= 1 ? r[i][2] * w : r[i][2], by = r[i][3] <= 1 ? r[i][3] * h : r[i][3];
                    if (segDist(x, y, ax + s, ay, bx + s, by) < 1.5) c = road;
                }
            }
            if (segDist(x, y, w * 0.5 + s, h - 1, w * 0.5 + s, h * 0.55) < 3 || segDist(x, y, w * 0.5 + s, h * 0.55, w * 0.8 + s, h * 0.15) < 3) c = route;
            if (segDist(x, y, w * 0.5 + s, h - 14, w * 0.5 + s, h - 14) < 6) c = kWhite;
            px[y * w + x] = c;
        }
    return px;
}
// coarse vertical bars over the whole picture: a picture with many runs (size test)
std::vector<uint32_t> barsPicture(int w, int h, int period) {
    std::vector<uint32_t> px(w * h, kClear);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if ((x / period) % 2) px[y * w + x] = (y / 8) % 2 ? kYellow : kBlue;
    return px;
}
// sends one bitmap and waits for the cluster's answer; returns the time in ms, -1 = no answer
long benchSend(const char* label, unsigned inst, const std::vector<uint32_t>& px, uint32_t tx, long timeoutMs) {
    std::vector<uint8_t> rle = rle32(px);
    std::vector<uint8_t> b; put16(b, inst); put16(b, 0); put16(b, 0);
    g_bmpId = (uint8_t)(g_bmpId % 200 + 1);
    b.push_back(1); b.push_back(1); b.push_back(0); b.push_back(g_bmpId);
    b.insert(b.end(), rle.begin(), rle.end());
    if (b.size() > 60000) { printf("[bench] %s: %u bytes, too big, skipped\n", label, (unsigned)b.size()); return -1; }
    g_benchOp = -1; g_benchInst = inst;
    const long long t0 = nowMs();
    send(0xC05, b, tx);
    while (g_benchOp < 0 && nowMs() - t0 < timeoutMs && !g_stop) usleep(5000);
    const long ms = g_benchOp < 0 ? -1 : (long)(g_benchT - t0);
    if (ms < 0) printf("[bench] %s: inst %02X tx %u, %u bytes -> NO ANSWER in %ld ms\n", label, inst, (unsigned)tx, (unsigned)b.size(), timeoutMs);
    else printf("[bench] %s: inst %02X tx %u, %u bytes -> op %X after %ld ms (%ld bytes/s)\n", label, inst, (unsigned)tx,
                (unsigned)b.size(), g_benchOp, ms, ms > 0 ? (long)(b.size() * 1000 / ms) : 0);
    g_benchInst = 0;
    return g_benchOp == 0xD ? ms : -1;
}
void bench() {
    g_probe = true;
    visible(kArea, true); visible(kIconA, true);
    // 1) the known-good area 0x18 (305 x 44): small, medium and larger pictures on the control channel
    benchSend("top line, shield", kIconA, topLine("A66", 0), 0, 8000);
    benchSend("top line, shield + sign", kIconA, topLine("A66", 50), 0, 8000);
    benchSend("top line, bars 32", kIconA, barsPicture(kIconW, kIconH, 32), 0, 12000);
    benchSend("top line, bars 12", kIconA, barsPicture(kIconW, kIconH, 12), 0, 20000);
    // 2) the same small picture on the asynchronous (packet) channel
    benchSend("top line, shield, async", kIconA, topLine("A66", 0), 1, 4000);
    usleep(500000);
    benchSend("top line, shield again", kIconA, topLine("A66", 0), 0, 8000);
    // 3) does a drawing area (221 x 158) take a bitmap at all?
    const unsigned areas[2] = { 0x21, 0x1F };
    for (int a = 0; a < 2 && !g_stop; ++a) {
        clearInst(areas[a]); visible(areas[a], true);
        if (benchSend("map area, route only", areas[a], mapPicture(221, 158, 0, 0), 0, 15000) < 0) { visible(areas[a], false); continue; }
        usleep(1500000);
        benchSend("map area, route + roads", areas[a], mapPicture(221, 158, 1, 0), 0, 25000);
        usleep(1500000);
        // 4) three frames in a row = the frame rate a moving map would get
        const long long t0 = nowMs(); int ok = 0;
        for (int i = 1; i <= 3 && !g_stop; ++i) if (benchSend("map frame", areas[a], mapPicture(221, 158, 1, i * 6), 0, 25000) >= 0) ++ok;
        const long long dt = nowMs() - t0;
        printf("[bench] area %02X: %d of 3 frames in %lld ms = %.2f frames/s\n", areas[a], ok, dt, dt > 0 ? ok * 1000.0 / dt : 0.0);
        usleep(3000000);
        clearInst(areas[a]); visible(areas[a], false);
    }
    visible(kIconA, false); visible(kIconB, false); visible(kArea, false);
    printf("[bench] done\n");
}
// second run (car 2026-11-10): on tx 0 bitmaps above ~6 KB end with ErrorAck 0C (segmentation error) - same on the
// asynchronous channel (tx 1)? Map-area pictures of growing size, then three frames, all on tx 1.
void bench2() {
    g_probe = false;
    const unsigned a = 0x21;
    visible(kArea, true); clearInst(a); visible(a, true);
    benchSend("async, route only", a, mapPicture(221, 158, 0, 0), 1, 8000);
    usleep(800000);
    benchSend("async, route + roads", a, mapPicture(221, 158, 1, 0), 1, 15000);
    usleep(800000);
    benchSend("async, route + roads + areas", a, mapPicture(221, 158, 2, 0), 1, 15000);
    usleep(800000);
    benchSend("async, bars 16", a, barsPicture(221, 158, 16), 1, 20000);
    usleep(800000);
    const long long t0 = nowMs(); int ok = 0;
    for (int i = 1; i <= 3 && !g_stop; ++i) if (benchSend("async map frame", a, mapPicture(221, 158, 1, i * 6), 1, 15000) >= 0) ++ok;
    const long long dt = nowMs() - t0;
    printf("[bench] async: %d of 3 frames in %lld ms = %.2f frames/s\n", ok, dt, dt > 0 ? ok * 1000.0 / dt : 0.0);
    usleep(2000000);
    clearInst(a); visible(a, false); visible(kArea, false);
    printf("[bench] done\n");
}
// --mapdemo N (user request 2026-11-10: see what a map in the cluster looks like): the simple test map in the middle
// area 0x21, moving, as fast as the cluster takes it (asynchronous channel), for N seconds
void mapDemo(long seconds, unsigned a) {
    // exact area sizes (ImageGetSize): a bitmap must match them
    const int w = a == 0x1D || a == 0x1E ? 145 : a == 0x23 || a == 0x24 ? 283 : 221;
    const int h = a == 0x1D || a == 0x1E ? 44 : a == 0x23 || a == 0x24 ? 40 : 158;
    if (a == 0x1F) visible(0x20, false);
    if (a == 0x21) visible(0x22, false);
    visible(kArea, true); clearInst(a); visible(a, true);
    printf("[mapdemo] area %02X %dx%d\n", a, w, h);
    const long long t0 = nowMs(); int frames = 0, shift = 0;
    while (!g_stop && nowMs() - t0 < seconds * 1000LL) {
        if (benchSend("map demo", a, mapPicture(w, h, 2, shift), 1, 5000) >= 0) ++frames;
        shift = (shift + 4) % 60;
    }
    const long long dt = nowMs() - t0;
    printf("[mapdemo] %d frames in %lld ms = %.2f frames/s\n", frames, dt, dt > 0 ? frames * 1000.0 / dt : 0.0);
    clearInst(a); visible(a, false); visible(kArea, false);
}
}

// --boxes (--6wb for the 6WB's views): how big BMW's shapes get, computed from the head unit's files alone (no MOST,
// nothing drawn). Every manoeuvre the phone can send (each nav.state type with each angle, roundabouts with every set of
// other exits), each lane row of 1 to 8 lanes with every choice: the box of each picture as nbt_cluster would draw it,
// in the drawing area's pixels, and the largest of each kind.
struct Box {
    int x0, y0, x1, y1;
    Box() : x0(99999), y0(99999), x1(-99999), y1(-99999) {}
    bool empty() const { return x1 < x0; }
    void add(const gv::Items& v) {
        for (size_t i = 0; i < v.size(); ++i)
            for (size_t j = 0; j < v[i].p.size(); ++j) {
                const int r = v[i].kind == gv::kCircle ? v[i].size / 2 : v[i].kind == gv::kStroke ? (v[i].size + 1) / 2 : 0;
                x0 = std::min(x0, v[i].p[j].x - r); x1 = std::max(x1, v[i].p[j].x + r);
                y0 = std::min(y0, v[i].p[j].y - r); y1 = std::max(y1, v[i].p[j].y + r);
            }
    }
    void add(const Box& b) { if (!b.empty()) { x0 = std::min(x0, b.x0); y0 = std::min(y0, b.y0); x1 = std::max(x1, b.x1); y1 = std::max(y1, b.y1); } }
    std::string text() const {
        if (empty()) return "nothing";
        char t[96]; snprintf(t, sizeof(t), "x %d..%d, y %d..%d (%d x %d)", x0, x1, y0, y1, x1 - x0 + 1, y1 - y0 + 1);
        return t;
    }
};
int boxes(bool sixWb) {
    const int base = sixWb ? kGvView : kGvView6wa;
    g_6wa = !sixWb;   // that cluster's views (viewOf, gvNearItems)
    DIR* dir = opendir(kGvRoot);
    if (!dir) { printf("[boxes] no %s\n", kGvRoot); return 1; }
    static const char* const kNames[4] = { "far view", "big symbol (LG)", "U-turn (UTA)", "destination (DRA)" };
    int found = 0;
    while (struct dirent* e = readdir(dir)) {
        if (e->d_name[0] == '.') continue;
        const std::string bin = std::string(kGvRoot) + "/" + e->d_name + "/bin";
        gv::Display d[4];
        const char* why = gv::load(bin, base, d[0]);
        if (why) { printf("[boxes] %s, view %d: %s\n", bin.c_str(), base, why); continue; }
        for (int k = 1; k < 4; ++k) {
            why = gv::load(bin, base / 1000 * 1000 + kGvNear[k], d[k]);
            printf("[boxes] %s, view %d: %s\n", bin.c_str(), base / 1000 * 1000 + kGvNear[k], why ? why : "loaded");
        }
        ++found;
        Box compass; compass.add(gv::compass(d[0]));
        printf("[boxes]   direction arrow (always shown in the far view): %s\n", compass.text().c_str());
        Box all[4], symbols;
        std::set<long long> seen;
        static const int kAngles[] = { -9999, -150, -135, -120, -90, -60, -45, -30, 0, 30, 45, 60, 90, 120, 135, 150, 180 };
        for (int man = 0; man <= 46; ++man)
            for (size_t ai = 0; ai < sizeof(kAngles) / sizeof(kAngles[0]); ++ai) {
                const bool has = kAngles[ai] != -9999;
                int type; unsigned out;
                gv::fromAa(man, has, has ? kAngles[ai] : 0, type, out);
                const bool ring = type == 21 || type == 22;
                const long long key = (long long)type << 32 | out;
                if (seen.count(key)) continue;
                seen.insert(key);
                Box far; far.add(gv::symbol(d[0], type, out));
                symbols.add(far);
                Box whole = far; whole.add(compass);
                all[0].add(whole);
                const int kind = gv::viewOf(type, 3, g_6wa);
                Box near;
                if (kind != gv::kFar && d[kind].ok)
                    for (unsigned d3 = 0; d3 < (ring ? 4096u : 1u); ++d3) near.add(gvNearItems(d[kind], type, out, d3));
                all[kind].add(near);
                printf("[boxes]   type %2d out %03X (nav.state %d%s): far symbol %s; %s %s\n", type, out, man,
                       has ? "" : ", no angle", far.text().c_str(), kind == gv::kFar ? "near: none (far view kept)" : kNames[kind],
                       near.text().c_str());
            }
        if (d[gv::kDra].ok) all[gv::kDra].add(gvNearItems(d[gv::kDra], 3, 1, 0));
        // the colours each view's items use: BMW's RGBA, as what kind, and the palette number nbt_cluster sends for it
        for (int k = 0; k < 4; ++k) {
            if (!d[k].ok) continue;
            std::set<std::string> said;
            gv::Items v = k == gv::kFar ? gv::compass(d[k]) : k == gv::kDra ? gvNearItems(d[k], 3, 1, 0) : gv::Items();
            for (int type = 0; type < 30; ++type)
                for (unsigned out = 1; out < 0x1000; out <<= 1) {
                    const gv::Items w = k == gv::kFar ? gv::symbol(d[k], type, out) : k == gv::kDra ? gv::Items()
                                                      : gvNearItems(d[k], type, out, 0x0FFF & ~out);
                    v.insert(v.end(), w.begin(), w.end());
                }
            std::string line;
            for (size_t i = 0; i < v.size(); ++i) {
                char t[64];
                const gv::Item& it = v[i];
                snprintf(t, sizeof(t), " %s %08X->%02X%s", it.kind == gv::kFill ? "fill" : it.kind == gv::kStroke ? "line" : "circle",
                         it.rgba, it.kind == gv::kCircle ? it.line : it.colour, it.kind == gv::kCircle ? "(as line)" : "");
                if (said.insert(t).second) line += t;
            }
            printf("[boxes]   %s colours:%s\n", kNames[k], line.c_str());
        }
        printf("[boxes]   far symbols, all: %s\n", symbols.text().c_str());
        for (int k = 0; k < 4; ++k) printf("[boxes]   %s, largest: %s\n", kNames[k], all[k].text().c_str());
        Box laneAll;
        for (int n = 1; n <= 8; ++n) {
            Box ln;
            for (unsigned m = 0; m < (1u << n); ++m) {
                std::vector<bool> take;
                for (int i = 0; i < n; ++i) take.push_back((m >> i) & 1);
                ln.add(gv::lanes(d[0], take));
            }
            laneAll.add(ln);
            printf("[boxes]   lane row of %d: %s\n", n, ln.text().c_str());
        }
        Box every; for (int k = 0; k < 4; ++k) every.add(all[k]);
        printf("[boxes]   every view: %s; with the lane row: ", every.text().c_str());
        every.add(laneAll);
        printf("%s\n", every.text().c_str());
    }
    closedir(dir);
    if (!found) printf("[boxes] no folder under %s has BMW's shapes\n", kGvRoot);
    return found ? 0 : 1;
}

int classicHudMain(int argc, char** argv);   // hud_classic.cpp

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)   // the classic head-up display instead of everything here
        if (!strcmp(argv[i], "--topframe-hud")) return classicHudMain(argc, argv);
    long seconds = 0;
    bool demo = false, frames = false, doBench = false, doBench2 = false, doMapDemo = false; unsigned mapInst = 0x21;
    int forceCluster = 0;   // 0 auto, 1 = 6WA, 2 = 6WB
    bool f15 = false;       // the colour HUD layout, if the cluster is a 6WA
    int bmpVariant = -1; unsigned bmpInst = 0x18; std::string bmpRoad = "A66";
    int fill[4] = { -1, 0, 0, 0 };   // --fill X,Y,W,H: a 6WA's drawing area tried out (below)
    unsigned fillInst = 0;           // --inst HEX: into that area instead of the arrow's pair
    int fillColour = -1;             // --colour HEX: the fill's palette number (else BMW's white)
    std::string textOut;             // --text STRING (with --inst): a text area tried out (below)
    bool sizes = false;              // --sizes: every area's size asked (below)
    bool palette = false;            // --palette: 32 colours in a grid (below)
    int gvView = 0, gvProg = -1; unsigned gvOut = 0x40;   // --gvprog VIEW,PROGRAM,OUTDIR: one of BMW's programs (below)
    std::vector<unsigned> hideList;  // --hide 02-08,0A-30: areas switched off first (with --fill / --palette / --text)
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atol(argv[++i]);
        else if (!strcmp(argv[i], "--6wa")) forceCluster = 1;
        else if (!strcmp(argv[i], "--6wb")) forceCluster = 2;
        else if (!strcmp(argv[i], "--f15-hud")) f15 = true;
        else if (!strcmp(argv[i], "--frames")) frames = true;   // test frames in the drawing areas 0x1D, 0x21, 0x23
        else if (!strcmp(argv[i], "--bench")) doBench = true;
        else if (!strcmp(argv[i], "--bench2")) doBench2 = true;
        else if (!strcmp(argv[i], "--mapdemo")) doMapDemo = true;   // with --seconds
        else if (!strcmp(argv[i], "--mapinst") && i + 1 < argc) mapInst = (unsigned)strtoul(argv[++i], 0, 16);   // bitmap throughput test (car parked, no route)
        else if (!strcmp(argv[i], "--demo")) demo = true;   // fixed test data instead of the phone (with --seconds)
        else if (!strcmp(argv[i], "--fill") && i + 1 < argc &&
                 sscanf(argv[++i], "%d,%d,%d,%d", &fill[0], &fill[1], &fill[2], &fill[3]) == 4) {}
        else if (!strcmp(argv[i], "--inst") && i + 1 < argc) fillInst = (unsigned)strtoul(argv[++i], 0, 16);
        else if (!strcmp(argv[i], "--colour") && i + 1 < argc) fillColour = (int)strtoul(argv[++i], 0, 16);
        else if (!strcmp(argv[i], "--text") && i + 1 < argc) textOut = argv[++i];
        else if (!strcmp(argv[i], "--sizes")) sizes = true;
        else if (!strcmp(argv[i], "--palette")) palette = true;
        else if (!strcmp(argv[i], "--gvprog") && i + 1 < argc) sscanf(argv[++i], "%d,%d,%x", &gvView, &gvProg, &gvOut);
        else if (!strcmp(argv[i], "--hide") && i + 1 < argc) {   // hex numbers and ranges, comma separated
            for (char* t = strtok(argv[++i], ","); t; t = strtok(0, ",")) {
                char* dash = strchr(t, '-');
                const unsigned a = (unsigned)strtoul(t, 0, 16), b = dash ? (unsigned)strtoul(dash + 1, 0, 16) : a;
                for (unsigned k = a; k <= b && k < 0x100; ++k) hideList.push_back(k);
            }
        }
        else if (!strcmp(argv[i], "--boxes")) { setvbuf(stdout, NULL, _IOLBF, 0); return boxes(forceCluster == 2); }
        else if (!strcmp(argv[i], "--bmp") && i + 3 < argc) {   // --bmp VARIANT INST(hex) ROAD   e.g. --bmp 1 18 A66
            bmpVariant = atoi(argv[++i]); bmpInst = (unsigned)strtoul(argv[++i], 0, 16); bmpRoad = argv[++i];
        }
        else { fprintf(stderr, "usage: %s [--6wa | --6wb] [--f15-hud] [--seconds N] | --bmp VARIANT INST ROAD | --fill X,Y,W,H [--inst HEX] [--colour HEX] | --text STRING --inst HEX | --sizes | --palette | --gvprog VIEW,PROG,OUT | [--6wb] --boxes; --hide 02-08,0A-30 before a test\n", argv[0]); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, onSignal); signal(SIGINT, onSignal); signal(SIGPIPE, SIG_IGN);
    if (!g_most.setTap(&onMsg, NULL) || !g_most.start("NBTPROJ_CLUSTER")) return 3;
    for (int w = 0; w < 50 && g_most.state() != nbt::most::kUp && !g_stop; ++w) usleep(100000);
    if (g_most.state() != nbt::most::kUp) { printf("[cluster] MOST link not up\n"); return 3; }
    printf("[cluster] v2 up, own device 0x%04X\n", g_most.deviceId());
    if (forceCluster == 1) { g_6wa = true; printf("[cluster] forced 6WA\n"); }
    else if (forceCluster == 2) { g_6wa = false; printf("[cluster] forced 6WB\n"); }
    else detectCluster();
    g_fastTx = true;
    // the colour layout by itself (owner 2026-12-21; cdetect::colourLayout): asked once on a 6WA, its answer waited for
    // as the detection's; cluster-f15-hud (--f15-hud) forces the layout without asking
    if (g_6wa && !f15) {
        std::vector<uint8_t> b; put16(b, 0x15); b.push_back(1);
        const long long tq = nowMs();
        g_probe15 = -2;
        send(0xC04, b);
        while (g_probe15 == -2 && nowMs() - tq < cdetect::kWaitMs && !g_stop) usleep(50000);
        printf("[cluster] area 0x15: %s after %lld ms\n", g_probe15 == 1 ? "286 x 150, the colour HUD layout" :
               g_probe15 == 0 ? "refused or another size, the plain layout" : "no answer, the plain layout", nowMs() - tq);
        f15 = g_probe15 == 1;
    }
    const bool colourHud = f15 && g_6wa;
    const ClusterLayout& layout = colourHud ? kF15Hud : k6wa;
    if (f15) printf("[cluster] colour HUD layout %s\n", colourHud ? "on" : "not used: no 6WA");
    hudConfig();
    g_hudProbe = !g_6wa && !g_hudDev;
    // the HUD mirror (superfun2k26, hud.on) copies the 6WB's instance numbers and geometry (HUD 82/02): not a 6WA's
    if (g_6wa && g_hudDev) { printf("[hud] mirror OFF: it is made for the 6WB, this cluster is a 6WA\n"); g_hudDev = 0; }
    gvLoad();
    if (doBench) { bench(); fflush(stdout); _exit(0); }
    if (doBench2) { bench2(); fflush(stdout); _exit(0); }
    if (doMapDemo) { mapDemo(seconds ? seconds : 40, mapInst); fflush(stdout); _exit(0); }
    if (frames) {
        // frame around each area (sizes from ImageGetSize) + a mark: 0x21 an X, 0x23 a middle line, 0x1D nothing inside
        g_probe = true;
        struct F { unsigned inst, w, h; int mark; } fs[3] = { { 0x21, 221, 158, 1 }, { 0x23, 283, 40, 2 }, { 0x1D, 145, 44, 0 } };
        visible(kArea, true);
        for (int i = 0; i < 3; ++i) {
            const F& f = fs[i];
            g_inst = f.inst; g_item = 0x80;
            clearInst(f.inst); colour(f.inst, kColour); lineWidth(f.inst, kLine);
            // frame 5 px inside (car 2026-11-08: lines on the very edge are cut off) + 1/2/3 filled squares in the middle
            const int m = 5;
            std::vector<Pt> r; r.push_back(P(m, m)); r.push_back(P(f.w - 1 - m, m)); r.push_back(P(f.w - 1 - m, f.h - 1 - m));
            r.push_back(P(m, f.h - 1 - m)); r.push_back(P(m, m));
            polyline(r, 2);
            const int count = f.mark == 1 ? 1 : f.mark == 2 ? 2 : 3, sz = 12;
            for (int q = 0; q < count; ++q) {
                const int cx = (int)f.w / 2 + (q - (count - 1) / 2.0) * (sz + 8), cy = (int)f.h / 2;
                std::vector<Pt> s; s.push_back(P(cx - sz / 2, cy - sz / 2)); s.push_back(P(cx + sz / 2, cy - sz / 2));
                s.push_back(P(cx + sz / 2, cy + sz / 2)); s.push_back(P(cx - sz / 2, cy + sz / 2));
                polyline(s, 3);
            }
            visible(f.inst, true);
        }
        printf("[frames] drawn, holding %ld s\n", seconds ? seconds : 60);
        for (long i = 0; i < (seconds ? seconds : 60) * 10 && !g_stop; ++i) usleep(100000);
        for (int i = 0; i < 3; ++i) { clearInst(fs[i].inst); visible(fs[i].inst, false); }
        visible(kArea, false);
        printf("[frames] done\n"); fflush(stdout); _exit(0);
    }
    // --fill X,Y,W,H [--seconds N]: on a 6WA, a white rectangle into its drawing area, shown as the guidance shows it
    // (area 0x01, buffer 0x05 swapped in), to see on the cluster how far the area reaches; every answer is logged (a
    // refused one too). With nbt_cluster stopped first: both would use the same link.
    // --hide LIST: those areas switched off before a test draws (to find which area leaves something on the screen)
    if (!hideList.empty()) {
        g_probe = true;
        std::string said;
        for (size_t k = 0; k < hideList.size(); ++k) {
            visible(hideList[k], false);
            char t[8]; snprintf(t, sizeof(t), " %02X", hideList[k]); said += t;
        }
        printf("[hide]%s\n", said.c_str());
    }
    // --gvprog VIEW,PROGRAM,OUTDIR [--seconds N] (with --6wa): program PROGRAM of BMW's view VIEW (1401: a 6WA's big
    // symbols), run for the turn OUTDIR (hex: 04 left, 40 right, 01 straight on), drawn into the big area 0x09 as the
    // guidance draws it, to find BMW's picture for a manoeuvre; how many programs the view has is logged
    if (gvView) {
        g_probe = true;
        gv::Display d;
        DIR* dir = opendir(kGvRoot);
        while (struct dirent* e = dir ? readdir(dir) : 0)
            if (e->d_name[0] != '.' && !d.ok) gv::load(std::string(kGvRoot) + "/" + e->d_name + "/bin", gvView, d);
        if (dir) closedir(dir);
        if (!d.ok) { printf("[gvprog] view %d not found under %s\n", gvView, kGvRoot); _exit(1); }
        const gv::Items v = gv::programItems(d, gvProg, gvOut);
        Box b; b.add(v);
        printf("[gvprog] view %d has %u programs; program %d, out %03X: %u items, %s\n", gvView, (unsigned)d.programs.size(),
               gvProg, gvOut, (unsigned)v.size(), b.text().c_str());
        visible(layout.area, true);
        clearInst(0x09);
        gvDraw(0x09, v);
        visible(0x09, true);
        for (long i = 0; i < (seconds ? seconds : 10) * 10 && !g_stop; ++i) usleep(100000);
        clearInst(0x09); visible(0x09, false);
        visible(layout.area, false);
        printf("[gvprog] done\n"); fflush(stdout); _exit(0);
    }
    // --palette [--inst HEX] [--seconds N]: the palette numbers 0x00..0x1F as 32 squares in a 6WA's big area 0x09 (or
    // --inst), 8 a row from the top left, 26 x 36 each with 2 px between: one photo shows every colour
    if (palette) {
        const unsigned inst = fillInst ? fillInst : 0x09;
        g_probe = true;
        visible(layout.area, true);
        clearInst(inst);
        lineWidth(inst, 0);
        paletteSquares(inst);
        visible(inst, true);
        printf("[palette] area 0x%02X: 0x00..0x1F, 8 a row from the top left, holding %ld s\n", inst, seconds ? seconds : 60);
        for (long i = 0; i < (seconds ? seconds : 60) * 10 && !g_stop; ++i) usleep(100000);
        clearInst(inst); visible(inst, false);
        visible(layout.area, false);
        printf("[palette] done\n"); fflush(stdout); _exit(0);
    }
    // --sizes: ImageGetSize (C04) asked of every area 0x01..0x30, 150 ms apart, then 6 s for late answers (a 6WA answered
    // after 3.3 s); every answer, refusals too, logged as "[bmp] answer fkt C04 ...". Nothing is drawn or shown.
    if (sizes) {
        g_probe = true;
        for (unsigned a = 0x01; a <= 0x30 && !g_stop; ++a) {
            std::vector<uint8_t> b; put16(b, a); b.push_back(1);
            send(0xC04, b);
            printf("[sizes] asked 0x%02X\n", a);
            usleep(150000);
        }
        for (int i = 0; i < 60 && !g_stop; ++i) usleep(100000);
        printf("[sizes] done\n"); fflush(stdout); _exit(0);
    }
    // --text STRING --inst HEX [--seconds N]: the string into that area as text (210, Latin-1, as the distance), area
    // 0x01 and the area shown; the answer logged (an area that takes no text refuses it)
    if (!textOut.empty() && fillInst) {
        g_probe = true;
        visible(layout.area, true);
        text(fillInst, textOut);
        visible(fillInst, true);
        printf("[text] area 0x%02X: \"%s\", holding %ld s\n", fillInst, textOut.c_str(), seconds ? seconds : 60);
        for (long i = 0; i < (seconds ? seconds : 60) * 10 && !g_stop; ++i) usleep(100000);
        text(fillInst, ""); visible(fillInst, false);
        visible(layout.area, false);
        printf("[text] done\n"); fflush(stdout); _exit(0);
    }
    // --fill ... --inst HEX: the rectangle into that area alone (area 0x01 shown, the area emptied and shown)
    if (fill[0] >= 0 && fillInst) {
        g_probe = true;
        visible(layout.area, true);
        clearInst(fillInst);
        colour(fillInst, fillColour >= 0 ? (uint8_t)fillColour : gv::fillIndex(0xFFFFFFFFu)); lineWidth(fillInst, 0);
        g_inst = fillInst; g_item = 0;
        const int x0 = fill[0], y0 = fill[1], x1 = fill[0] + fill[2] - 1, y1 = fill[1] + fill[3] - 1;
        std::vector<Pt> r; r.push_back(P(x0, y0)); r.push_back(P(x1, y0)); r.push_back(P(x1, y1)); r.push_back(P(x0, y1));
        polyline(r, 3);
        visible(fillInst, true);
        printf("[fill] area 0x%02X: x %d..%d, y %d..%d, colour %02X, holding %ld s\n", fillInst, x0, x1, y0, y1,
               fillColour >= 0 ? fillColour : gv::fillIndex(0xFFFFFFFFu), seconds ? seconds : 60);
        for (long i = 0; i < (seconds ? seconds : 60) * 10 && !g_stop; ++i) usleep(100000);
        clearInst(fillInst); visible(fillInst, false);
        visible(layout.area, false);
        printf("[fill] done\n"); fflush(stdout); _exit(0);
    }
    if (fill[0] >= 0) {
        g_probe = true;
        if (!g_6wa) printf("[fill] not a 6WA: the 6WB's areas are --frames\n");
        else {
            if (access(kGuidanceFlag, F_OK) == 0) guidanceActive(true);
            clear6wa(layout);
            visible(layout.area, true);
            g_inst = layout.drawA; g_item = 0;
            colour(layout.drawA, gv::fillIndex(0xFFFFFFFFu)); lineWidth(layout.drawA, 0);
            const int x0 = fill[0], y0 = fill[1], x1 = fill[0] + fill[2] - 1, y1 = fill[1] + fill[3] - 1;
            std::vector<Pt> r; r.push_back(P(x0, y0)); r.push_back(P(x1, y0)); r.push_back(P(x1, y1)); r.push_back(P(x0, y1));
            polyline(r, 3);
            swapInst(layout.drawB, layout.drawA);
            printf("[fill] x %d..%d, y %d..%d white, holding %ld s\n", x0, x1, y0, y1, seconds ? seconds : 60);
            for (long i = 0; i < (seconds ? seconds : 60) * 10 && !g_stop; ++i) usleep(100000);
            clear6wa(layout);
            visible(layout.area, false);
        }
        printf("[fill] done\n"); fflush(stdout); _exit(0);
    }
    if (bmpVariant >= 0) {
        g_probe = true;
        const bool autobahn = bmpRoad.size() > 1 && bmpRoad[0] == 'A';
        bmpProbe(bmpVariant, bmpInst, autobahn, bmpRoad.substr(1), (uint8_t)(0x40 + bmpVariant));
        for (int i = 0; i < 40 && !g_stop; ++i) usleep(100000);
        printf("[bmp] done\n"); fflush(stdout); _exit(0);
    }

    const long long t0 = nowMs();
    bool shown = false, barShown = false;
    unsigned cur6waBuf = layout.drawB;   // 6WA: next draw goes into the other buffer, then 20E swaps to it
    int drawn = -1000, drawnExit = 0, drawnLimit = 0, drawnWhere = 0, hudLimit = 0; long long drawnAngle = -999; std::string drawnExits, drawnLanes; int drawnExitNo = 0;
    bool drawnAlert = false, hudAlert = false;
    unsigned drawnTune = 0;
    std::string shownStreet = "\x01", shownHudStreet, shown6waStreet = "\x01", shownDist = "\x01", shownUnit = "\x01", shownShield, shownHudShield;
    int lastBar = -1; unsigned lastBmw = 0;
    // BMW's own shapes: the view kind drawn (gv::kFar ...), the HUD's guiding step sent, when the destination was reached,
    // the 6WA's arrow and lane pairs' shown buffers
    int drawnKind = gv::kFar, hudStep = 0; long long arrivedAt = 0; unsigned curDec = 0, curLane = 0;
    while (!g_stop && (!seconds || nowMs() - t0 < seconds * 1000LL)) {
        const long long t = nowMs();
        Nav n;
        bool haveNav;
        {   // the Cluster page's files: every 100 ms while its demo is on, else every 2 s
            static long long next = 0;
            if (t >= next) {
                readDemo();
                if (g_6wa) readTune();
                next = t + (g_demo.mode ? 100 : 2000);
            }
        }
        {   // day / night or the drive mode changed: the KOMBI keeps each part in the colour it had when its setter came
            // (16E6 0x8012AD78 re-colours nothing while the HUD has the navigation), so a part drawn before the change
            // stayed orange and one set after it came out white (owner 2026-12-21, Sport): everything drawn again,
            // with fresh setters, as BMW's own head unit recreates its views then
            static long long next = 0;
            static std::string last;
            if (t >= next) {
                next = t + 1000;
                std::string now;
                static const char* const kFiles[] = {"/fs/ram3/nbt-cp-headlights", "/fs/ram3/nbt-cp-drivemode"};
                for (int i = 0; i < 2; ++i) {
                    char b[160] = "";
                    if (FILE* fp = fopen(kFiles[i], "r")) { size_t k = fread(b, 1, sizeof(b) - 1, fp); b[k] = 0; fclose(fp); }
                    now += b; now += '|';
                }
                if (!last.empty() && now != last && shown && !g_6wa) {
                    printf("%9.3f [cluster] day / night or drive mode changed: everything drawn again\n", t / 1000.0);
                    shown = false;
                }
                last = now;
            }
        }
        const bool liveDemo = !demo && g_demo.mode != 0;
        if (liveDemo && g_demo.mode == 3) {   // the colour test: guiding, without a manoeuvre, distance or street
            n = Nav(); haveNav = true; n.mtime = (long)time(0);
            n.status = 1; n.type = kColourTest; n.type2 = -1; n.dist = -1; n.hasAngle = false; n.angle = 0;
        } else if (liveDemo && g_demo.mode == 2) {   // exactly what the page set
            n = Nav(); haveNav = true; n.mtime = (long)time(0);
            n.status = 1; n.type = g_demo.type; n.exitNo = g_demo.exitNo; n.hasAngle = g_demo.hasAngle; n.angle = g_demo.angle;
            n.type2 = -1;
            n.unit = g_demo.unit; n.dist = g_demo.dist; n.distText = g_demo.distText;
            n.road = g_demo.street; n.lanes = g_demo.lanes; n.speedLimit = g_demo.limit; n.alert = g_demo.alert;
        } else if (liveDemo) {   // our scenes, 6 s each, counting down
            static const struct { int type, exitNo; bool hasAngle; long long angle; int limit; bool alert; long long dist;
                                  const char* road; const char* lanes; } kScenes[] = {
                {8, 0, false, 0, 50, true, 300, "Str. Iuliu Hatieganu", "1o,1h,1h"},
                {7, 0, false, 0, 30, false, 80, "Pope\xc8\x99" "ti Leordeni \xe2\x80\xa2" " DJ401", ""},
                {34, 2, false, 0, 50, false, 400, "Bd. Theodor Pallady", ""},
                {34, 3, false, 0, 50, true, 40, "Calea V\xc4\x83" "c\xc4\x83" "re\xc8\x99" "ti", ""},
                {11, 0, false, 0, 70, false, 150, "Splaiul Unirii", "8h,1o,1o"},
                {0, 0, false, 0, 90, true, 900, "\xc8\x98" "os. Olteni\xc8\x9b" "ei \xc2\xbb" " Centru", ""},
            };
            static const int kCount = (int)(sizeof(kScenes) / sizeof(kScenes[0]));
            static long long since = t;
            const long long el = t - since;
            const int i = (int)(el / 6000 % kCount);
            n = Nav(); haveNav = true; n.mtime = (long)time(0);
            n.status = 1; n.type = kScenes[i].type; n.exitNo = kScenes[i].exitNo; n.hasAngle = kScenes[i].hasAngle;
            n.angle = kScenes[i].angle; n.unit = 1; n.type2 = -1;
            n.dist = kScenes[i].dist - (el % 6000) / 1000 * (kScenes[i].dist >= 100 ? 10 : 5);
            char d[16]; snprintf(d, sizeof(d), "%lld", n.dist); n.distText = d;
            n.road = kScenes[i].road; n.lanes = kScenes[i].lanes; n.speedLimit = kScenes[i].limit; n.alert = kScenes[i].alert;
        } else if (demo) {                                // keep right onto the motorway, 2 of 4 lanes, counting down
            n = Nav(); haveNav = true; n.mtime = (long)time(0);
            n.status = 1; n.type = 4; n.hasAngle = false; n.angle = 0; n.unit = 1; n.type2 = -1;
            n.dist = 800 - ((t - t0) / 1000 * 25) % 800;
            char d[16]; snprintf(d, sizeof(d), "%lld", n.dist); n.distText = d;
            n.road = ((t - t0) / 20000) % 2 ? "B 40 Fulda" : "A 66 Frankfurt";   // shield changes every 20 s
            n.lanes = "1o,1o,3h,3h"; n.speedLimit = 50;
        } else haveNav = readNav(n);
        const bool fresh = haveNav && time(0) - n.mtime < 15;   // the phone updates the position about every second while it guides
        const bool bmw = t < g_bmwUntil;
        if (g_bmwResults != lastBmw) { if (!bmw || shown) printf("[cluster] iDrive navigation draws: yielding\n"); lastBmw = g_bmwResults; }
        const bool want = !bmw && fresh && (n.status == 1 || n.status == 3) && (demo || liveDemo || cpRunning()) &&
                          access(kNavOff, F_OK) != 0;
        if (g_hudProbe) {   // asked at the start, 3 s and 10 s later; an answer: the mirror on, everything drawn again
            static int asked = 0; static long long next = 0;
            if (g_hudFound) {
                g_hudProbe = 0;
                g_hudDev = kKombi; g_hudInst = 2; g_hudBitmaps = false; g_hudMode = kModeBoth;
                printf("[hud] the HUD's terminal 82/02 answers: mirror ON (cluster and HUD)\n");
                gvLoad();
                shown = false;
            } else if (asked < 3 && t >= next) {
                next = t + (++asked == 1 ? 3000 : 7000);
                std::vector<uint8_t> q; put16(q, kArea); q.push_back(1);
                sendTo(kKombi, 2, 0xC04, q, 4, true);
            }
        }
        if (g_hudDev) {
            // where the guidance goes (hud.on mode); auto: the HUD once it answered, the cluster only when it is gone
            static bool clusterUsed = true; static long long lastReport = 0; static unsigned lastAcks = 0, lastErrs = 0;
            // the size of each area once at the start (every 0.3 s); auto: afterwards one ImageGetSize of the guidance
            // area when nothing went to the HUD for 5 s (answered with a result like every command, a few bytes)
            // local F10 build (#51): the periodic auto-mode queries only while a phone session runs, so an
            // idle or locked car gets no MOST traffic from here; the one-time size queries at the start stay
            const bool live = demo || cpRunning();
            if ((g_hudSizeIdx < kHudSizeCount && t - g_hudLastSend > kHudProbeMs) ||
                (g_hudMode == kModeAuto && live && t - g_hudLastSend > kHudIdleProbeMs)) {
                const unsigned area = g_hudSizeIdx < kHudSizeCount ? kHudSizeAreas[g_hudSizeIdx++] : kArea;
                std::vector<uint8_t> q; put16(q, area); q.push_back(1);
                sendTo(g_hudDev, g_hudInst, 0xC04, q, 4, g_hudDev == kKombi);
            }
            if (g_hudMode == kModeAuto) hudCheck(t);
            if (g_hudMode == kModeAuto && live) {   // the HUD's state word: asked 5 s after the start, then every 30 s
                static long long next = 0;
                if (!next) next = t + 5000;
                if (t >= next) { next = t + 30000; hudGet(0xC01); }
            }
            const bool alive = g_hudOk;
            const bool useCluster = g_hudMode == kModeBoth || (g_hudMode == kModeAuto && !alive);
            if (useCluster != clusterUsed) {
                printf("[hud] cluster %s (HUD %s, last answer %lld ms ago, waiting %lld ms, error streak %u)\n",
                       useCluster ? "used again" : "left free", alive ? "there" : "not there",
                       g_hudLastAck ? t - g_hudLastAck : -1, g_hudWaitSince ? t - g_hudWaitSince : 0,
                       (unsigned)g_hudErrStreak);
                if (shown && !useCluster) {           // clear the cluster, the HUD keeps its picture
                    g_outCluster = true; g_outHud = false;
                    visible(kArea, false); clearInst(kDraw); text(kStreet, ""); text(kDist, ""); text(kUnit, "");
                    visible(kIconA, false); visible(kIconB, false); clearInst(kLanes); visible(kLanes, false);
                    clearInst(kSymbol); visible(kSymbol, false);
                    if (drawnKind != gv::kFar) { clearInst(kGvArrow); visible(kGvArrow, false); }
                    visible(kBar, false);
                }
                if (shown && useCluster) shown = false;   // draw everything again, now into the cluster as well
                clusterUsed = useCluster;
            }
            g_outCluster = clusterUsed; g_outHud = true;
            if (t - lastReport > 60000) {
                if (lastReport) printf("[hud] last minute: %u answers, %u errors from the HUD terminal, cluster %s\n",
                                       g_hudAcks - lastAcks, g_hudErrs - lastErrs, clusterUsed ? "used" : "free");
                lastReport = t; lastAcks = g_hudAcks; lastErrs = g_hudErrs;
            }
        }
        const bool first = want && !shown;
        if (want && !shown) {
            printf("%9.3f [cluster] show (%s navigation active)\n", nowMs() / 1000.0, g_6wa ? "6WA" : "6WB");
            memset(g_gvSet, 0, sizeof(g_gvSet));   // BMW's shapes: their setters forgotten
            if (g_6wa) {
                if (access(kGuidanceFlag, F_OK) == 0) guidanceActive(true);
                clear6wa(layout);
                visible(layout.area, true); visible(layout.dist, true); visible(layout.unit, true);   // 0x01 gates the HUD too
                if (layout.street) { visible(layout.street, true); hudSubs(true); }
                if (FILE* f = fopen(k6waHud05Flag, "r")) {
                    double s = 0, cx = 0, cy = 0;
                    if (fscanf(f, "%lf,%lf,%lf", &s, &cx, &cy) == 3 && s > 0) { g_hudScale = s; g_hudCx = cx; g_hudCy = cy; }
                    fclose(f);
                    g_hud05 = true;
                } else g_hud05 = false;
                // a plain 6WA: BMW's pictures' whole field 0x09 / 0x0A (above), the small pair left empty
                g_plain6wa = !colourHud;
                g_wide6wa = g_plain6wa && !g_hud05;
                // the small pair hidden too: it lies over the big one, and once swapped in it stayed on, its right edge
                // (about x 190 of 0x09) shading our sign there (car 2026-12-18, also with the cluster's bar never used)
                if (g_wide6wa) { clearInst(k6waWideA); clearInst(k6waWideB); visible(layout.drawA, false); visible(layout.drawB, false); }
                // every other area of the cluster's switched off: two dark strips over the big area (one through our
                // sign, one near the bottom) were left on by something earlier and stayed across head unit restarts, over a
                // plain white fill too; with all others hidden they were gone (car 2026-12-18, --hide 02-08,0A-30). Kept:
                // the container, the street, the distance and unit, and the big pair.
                // BMW's own navigation shows what it needs when it guides (nbt_cluster yields then)
                if (g_wide6wa)
                    for (unsigned a = 0x05; a <= 0x30; ++a) {
                        if (a == k6waWideA || a == k6waWideB) continue;
                        visible(a, false);
                    }
                if (!layout.street) { text(k6waStreet, ""); visible(k6waStreet, true); }
                shown6waStreet = "\x01";
                cur6waBuf = g_wide6wa ? k6waWideB : layout.drawB; curDec = layout.dec + 1; curLane = layout.lane + 1;
            } else {
                visible(kOther, false); clearInst(kDraw);
                visible(kLanesAlt, false); clearInst(kLanes);
                visible(kDraw, true); visible(kLanes, true);
                visible(kStreet, true); visible(kDist, true); visible(kUnit, true);
                // the symbol strip's other buffer hidden; the cluster's direction arrow is drawn once
                { OneTerminal cluster(false); visible(kSymbolAlt, false); gvDraw(kDraw, gvCompass(g_gv[0])); }
                if (g_hudDev) { OneTerminal hud(true); visible(kSymbolAlt, false); }
                // nothing left of a near view the iDrive navigation drew over (the first frame is BMW's far view)
                visible(kGvArrow, false); visible(kGvArrow + 1, false); clearInst(kGvArrow); visible(kBar, false);
                // the HUD (PCichowczyc, discussion 47, F11 6WB + HUD): its road sign areas hidden (see send()); its
                // layout comes with BMW's guiding step, sent with the frames (below)
                if (g_hudDev) { OneTerminal hud(true); visible(kIconA, false); visible(kIconB, false); }
            }
            shown = true; drawn = -1000; lastBar = -1; barShown = false; drawnLanes = "\x01";
            drawnKind = gv::kFar; hudStep = 0; arrivedAt = 0;
            shownStreet = shownHudStreet = shownDist = shownUnit = "\x01"; shownShield.clear(); shownHudShield.clear();
        }
        if (want && shown) {
            const int big = n.type;                       // the current step, always (bar = its distance)
            // Every arrow is BMW's (gv_shapes.hpp), in BMW's view for the manoeuvre's phase. Ours, on a 6WA only (owner
            // 2026-12-19; a 6WB keeps BMW's, owner 2026-12-21): a destination's chequered flag, as Waze shows it (BMW's is
            // an arrow to a dot), a near roundabout's ring with the exit number in it (BMW's near ring is pixelated there),
            // a plain turn's far arrow made big (gv::bigTurn). No arrow: an icon the AltScreen's reader does not know
            // (-1), and every manoeuvre where the head unit has no shape files (the distance and the street stay)
            const bool flag = g_6wa && big >= 39 && big <= 42 && g_gv[0].ok, unknown = big == -1;
            const int exitNumber = isRoundabout(big) && n.exitNo >= 1 && n.exitNo <= 19 ? n.exitNo : 0;
            const long long ang = n.hasAngle ? n.angle : -999;
            const int where = speedWhere();
            if (where && n.status == 1 && n.screen && !demo && !liveDemo) readSpeed(n);   // only while the Waze reader guides
            // with BMW's shapes, BMW's view of the manoeuvre (gv_shapes.hpp): its phase by the distance, the view by it
            int btype; unsigned bout;
            gv::fromAa(big, n.hasAngle, n.angle, btype, bout);
            const int ph = gv::phase(n.dist, btype == 3);
            const int kind = !flag && !unknown && (g_gv[0].ok || g_gv[1].ok) ? gvKind(btype, bout, ph, t, arrivedAt) : gv::kFar;
            const unsigned d3 = gv::sideStreets(big, n.exits);
            if (kind != drawnKind) printf("%9.3f [cluster] BMW's view %d (phase %d, %lld m)\n", nowMs() / 1000.0, kind, ph, n.dist);
            // the distance as BMW's guidance writes it (ctext::bmwDistance) in the phone's measurement system: its units
            // 1-3 are metric, 6 feet (US), 7 yards (GB); miles alone tell neither, so the phone's own text until feet or
            // yards came. None (-1 before its first distance): hidden, as BMW hides it
            static int system = -1;
            system = n.unit >= 1 && n.unit <= 3 ? 0 : n.unit == 6 ? 1 : n.unit == 7 ? 2 : (n.unit == 4 || n.unit == 5) && system > 0 ? system : -1;
            ctext::Distance d;
            if (n.dist >= 0 && system >= 0) d = ctext::bmwDistance(n.dist, system);
            else if (n.dist >= 0) {   // the cluster's big distance font has no comma (car 2026-11-10: "5,4" showed as "5 4")
                d.number = n.distText; d.unit = unitText(n.unit);
                for (size_t i = 0; i < d.number.size(); ++i) if (d.number[i] == ',') d.number[i] = '.';
            }
            if (g_6wa) {
                const std::string& laneText = n.lanes;
                const int limit = where ? n.speedLimit : 0;   // the demo's 50 too, with the flag
                const bool alert = n.alert;
                // the badges where the word puts them: with hud-6wa-05 and on the colour HUD these buffers are a HUD's
                const bool here = (where & (g_hud05 || colourHud ? kSpeedHud : kSpeedCluster)) != 0;
                const bool changed = big != drawn || ang != drawnAngle || n.exits != drawnExits || exitNumber != drawnExit || laneText != drawnLanes ||
                                     n.exitNo != drawnExitNo ||
                                     limit != drawnLimit || alert != drawnAlert || where != drawnWhere || kind != drawnKind ||
                                     g_tune.version != drawnTune;
                if (changed) {
                    g_tuneXf = g_wide6wa;   // cluster-6wa-tune moves and scales what goes into the wide area (polyline)
                    g_tuneExtra = (big == 9 || big == 10 || big == 17 || big == 18) && kind != gv::kFar ? 0.95 : 1;   // a sharp turn's near view a little smaller
                    const unsigned nextBuf = g_wide6wa ? (cur6waBuf == k6waWideA ? k6waWideB : k6waWideA)
                                                       : (cur6waBuf == layout.drawA) ? layout.drawB : layout.drawA;
                    printf("%9.3f [cluster] 6WA arrow: type %d (%lld m, buf %02X)\n", nowMs() / 1000.0, big, n.dist, nextBuf);
                    if (limit != drawnLimit || alert != drawnAlert) printf("[cluster] speed sign %d, alert %d\n", limit, alert);
                    const std::vector<Lane> lanes = parseLanes(laneText);
                    if (!lanes.empty()) printf("[cluster] lanes %s\n", laneText.c_str());
                    if (big == kColourTest) {
                        g_tuneXf = false;
                        clearInst(nextBuf);
                        paletteSquares(nextBuf);
                        printf("[cluster] colour test: 0x00..0x1F, 8 a row from the top left\n");
                    } else {
                        gv::Items v, a, numberOn;   // numberOn: the far view's small symbol, or the near view's items
                        bool ringNumber = false;    // a near roundabout: our ring, the number in its middle (ownRing)
                        if (flag) {
                            // the flag's box: BMW's arrows' (x 48..124, y 37..107), in the plain layout 20 px nearer the
                            // picture's middle; above a lane row's tips; on the colour HUD clear of its sign and alert
                            double x0 = 48, x1 = 124, y1 = lanes.empty() ? 107 : colourHud ? 96 - 7.0 - 2 : 98 - 5.2 - 2;
                            if (!colourHud) { x0 = 52; x1 = 128; }
                            else if (here && (limit || alert)) { if (!lanes.empty()) x0 = 58; else y1 = 79; }
                            v = flagItems(x0, 37, x1, y1, big == 42);
                        } else if (unknown) {
                        } else if (kind == gv::kFar) {
                            v = gvCompass(g_gv[0]);
                            const gv::Items s = gvSymbolOf(g_gv[0], big, n.hasAngle, n.angle);
                            v.insert(v.end(), s.begin(), s.end());
                            numberOn = s;
                        } else {   // a near view: its guiding arrow in its own pair where that is known; a roundabout's
                            // without it, its ring with the exit number in the middle (owner 2026-12-19)
                            const gv::Display& d = g_gvNear[0][kind];
                            const gv::Items w = gvNearItems(d, btype, bout, d3);
                            const bool ringOnly = isRoundabout(big) && g_plain6wa;
                            for (size_t i = 0; i < w.size(); ++i) {
                                const bool arrowPart = gv::guidingArrow(w[i], d.view);
                                if (ringOnly && arrowPart) continue;
                                (layout.dec && arrowPart ? a : v).push_back(w[i]);
                            }
                            numberOn = w;
                            if (ringOnly) {   // our own roundabout instead (ownRing)
                                v = ownRing(big == 32 || big == 33 || big == 43 || big == 44);
                                ringNumber = true;
                            }
                        }
                        // a roundabout's exit number (Waze's ring, the iPhone's): beside the far view's small
                        // roundabout, in the middle of the near view's ring (user 2026-12-18; the near view without its
                        // arrow since 2026-12-19)
                        gv::NumberAt at = { 0, 0, 0, false };
                        if (ringNumber) { at.x = kOwnRingX; at.y = kOwnRingY; at.h = 26; at.centred = true; }
                        const bool numberHere = n.exitNo > 0 && n.exitNo < 100 && isRoundabout(big) &&
                                                (ringNumber || ((kind == gv::kFar || kind == gv::kLg) &&
                                                                gv::exitNumberAt(numberOn, kind == gv::kFar, at)));
                        const size_t laneFrom = v.size();   // the lane row is not moved by cluster-6wa-tune
                        if (g_plain6wa && !lanes.empty()) {   // BMW's lane row in its strip, with the picture (one gvDraw:
                            const gv::Items l = gvLaneItems(g_gv[0], lanes);   // a 6WA's items count from 0 in it)
                            v.insert(v.end(), l.begin(), l.end());
                        }
                        g_xf = g_hud05;   // hud-6wa-05: the same picture at the HUD's size
                        gvDraw(nextBuf, v, laneFrom);
                        // the colour layout: the near view's guiding arrow and the lane row in their own pairs
                        if (layout.dec && (kind != gv::kFar || drawnKind != gv::kFar)) gvPair(layout.dec, curDec, a);
                        if (layout.lane) gvPair(layout.lane, curLane, gvLaneItems(g_gv[0], lanes));
                        // where the frame lies, to see whether it meets our sign or the lane row: logged when it changes
                        int bx0 = 9999, by0 = 9999, bx1 = -9999, by1 = -9999;
                        for (size_t i = 0; i < v.size(); ++i)
                            for (size_t j = 0; j < v[i].p.size(); ++j) {
                                const int r = v[i].kind == gv::kCircle ? v[i].size / 2 : 0;
                                bx0 = std::min(bx0, v[i].p[j].x - r); bx1 = std::max(bx1, v[i].p[j].x + r);
                                by0 = std::min(by0, v[i].p[j].y - r); by1 = std::max(by1, v[i].p[j].y + r);
                            }
                        static int boxSaid[4] = { 0, 0, 0, 0 };
                        if (!flag && (bx0 != boxSaid[0] || by0 != boxSaid[1] || bx1 != boxSaid[2] || by1 != boxSaid[3])) {
                            boxSaid[0] = bx0; boxSaid[1] = by0; boxSaid[2] = bx1; boxSaid[3] = by1;
                            printf("[cluster] BMW's 6WA frame (view %d): x %d..%d, y %d..%d, %u items\n", kind, bx0, bx1, by0,
                                   by1, (unsigned)v.size());
                        }
                        // the exit number, the sign and the alert into the same buffer after the frame: BMW's white and line
                        // width 0 first (the frame leaves its last colour set); colour() and lineWidth() make the next
                        // gvDraw send BMW's setters again
                        if ((here && (limit || alert)) || numberHere) {
                            colour(nextBuf, gv::fillIndex(0xFFFFFFFFu));
                            lineWidth(nextBuf, 0);
                            g_inst = nextBuf;
                            if (numberHere) {   // white, as BMW's symbols' white
                                char num[4]; snprintf(num, sizeof(num), "%d", n.exitNo);
                                const double wd = vectorNumberWidth(strlen(num), at.h, 2.1);
                                vectorNumber(num, at.centred ? at.x : at.x + wd / 2, at.y, at.h, 2.1);
                                printf("[cluster] exit number %d at %.0f,%.0f (%s)\n", n.exitNo, at.x, at.y,
                                       at.centred ? "in the ring" : "beside the symbol");
                            }
                            g_xf = false;   // the badges' places are the HUD's own with hud-6wa-05 (kOnMirror)
                            badges(g_hud05 ? kOnMirror : colourHud ? kOnColourHud : kOn6waWide, !lanes.empty(), here ? limit : 0,
                                   here && alert);
                            g_inst = kDraw;
                        }
                        g_xf = false;
                    }
                    swapInst(cur6waBuf, nextBuf);
                    if (g_wide6wa) { visible(nextBuf, true); visible(cur6waBuf, false); }   // the swap alone not tried on this pair
                    clearInst(cur6waBuf);
                    cur6waBuf = nextBuf;
                    g_inst = kDraw;
                    g_tuneXf = false;
                    drawnTune = g_tune.version;
                    drawn = big; drawnAngle = ang; drawnExits = n.exits; drawnExit = exitNumber; drawnLanes = laneText; drawnLimit = limit; drawnAlert = alert;
                    drawnExitNo = n.exitNo;
                    drawnWhere = where; drawnKind = kind;
                }
                std::string dist = d.number;
                if (dist.size() > 4) dist = dist.substr(0, 4);
                if (dist != shownDist) {
                    distText(layout.dist, dist, shownDist, layout.street != 0);
                    shownDist = dist;
                }
                if (d.unit != shownUnit) {
                    distText(layout.unit, d.unit, shownUnit, layout.street != 0);
                    shownUnit = d.unit;
                }
                const std::string topText = streetOf(n.road);
                if (layout.street) {   // colour HUD: the top line, about 22 columns
                    if (topText != shownStreet) { hudText(layout.street, ctext::fitStreet(ctext::codePoints(topText), 22)); shownStreet = topText; }
                }
                if (g_wide6wa) {   // BMW's bar 0x16 as on the 6WB: from its MAIN point (gvBar), hidden before it and at a destination
                    if (ph >= 3 && btype != 3) {
                        const int v = gvBar(n.dist);
                        if (v != lastBar) { bar(v, k6waWideBar); lastBar = v; }
                        if (!barShown) { visible(k6waWideBar, true); barShown = true; }
                    } else if (barShown) { visible(k6waWideBar, false); barShown = false; lastBar = -1; }
                }
                if (!layout.street) {   // a plain 6WA's street line 0x02, 18 columns (none: empty)
                    const std::string street = ctext::street(topText, k6waStreetCols);
                    if (street != shown6waStreet) { streetText(k6waStreet, street); shown6waStreet = street; }
                }
                if (layout.bar) {   // the colour layout: BMW's bar (gvBar), full before MAIN, as the bar's
                    const int v = ph >= 3 && btype != 3 ? gvBar(n.dist) : 255;   // 0x13 stays visible for the texts (kHudSubs)
                    if (v != lastBar) { bar(v, layout.bar); lastBar = v; }
                }
            } else {
                // the arrow is redrawn only when it changes: a new lane row alone used to clear and redraw it too. The
                // HUD's plane also when its speed sign or alert changes (decoder.speedlimit's word both / hud): drawn
                // after the arrow, as the plane is only cleared as a whole
                const bool arrow = big != drawn || ang != drawnAngle || n.exits != drawnExits || exitNumber != drawnExit || kind != drawnKind;
                const int hl = where & kSpeedHud ? n.speedLimit : 0; const bool ha = (where & kSpeedHud) && n.alert;
                if (arrow || (g_hudDev && !g_hudBitmaps && (hl != hudLimit || ha != hudAlert))) {
                    if (arrow) {
                        printf("%9.3f [cluster] big arrow: type %d (%lld m), next: type %d '%s'\n", nowMs() / 1000.0, big, n.dist,
                               n.type2, n.road2.c_str());
                        OneTerminal cluster(false);
                        if (kind != gv::kFar) gvNear(g_gvNear[0][kind], btype, bout, d3);
                        else if (!unknown) {   // under BMW's arrow (show), drawn again after a near view or an unknown icon
                            if (drawn == -1 || drawnKind != gv::kFar) { visible(kGvArrow, false); clearInst(kGvArrow); gvDraw(kDraw, gvCompass(g_gv[0])); }
                            gvSymbol(g_gv[0], big, n.hasAngle, n.angle);
                        } else {   // no arrow: the symbol and BMW's arrow off, the plane emptied
                            visible(kSymbol, false); visible(kGvArrow, false);
                            clearInst(kDraw);
                            colour(kDraw, kArrow); lineWidth(kDraw, kLine);
                        }
                    }
                    // the HUD: BMW's HUD views, drawn while its plane is hidden, as the HUD shows each polygon as it comes
                    // and so the arrow appears whole (PCichowczyc, discussion 47, F11 6WB + HUD)
                    if (g_hudDev) {
                        OneTerminal hud(true);
                        if (kind != gv::kFar) gvNear(g_gvNear[1][kind], btype, bout, d3);
                        else {
                            if (drawnKind != gv::kFar) { visible(kGvArrow, false); clearInst(kGvArrow); }
                            visible(kDraw, false);
                            if (!unknown) gvDraw(kDraw, gvCompass(g_gv[1]));   // BMW's arrow at the HUD's size
                            else { visible(kSymbol, false); clearInst(kDraw); colour(kDraw, kArrow); }
                            visible(kDraw, true);
                            if (arrow && !unknown) gvSymbol(g_gv[1], big, n.hasAngle, n.angle);
                        }
                        // the sign and the alert beside the arrow's box (hudSign), after the arrow is shown. With bitmaps
                        // (hud.on) the sign is in the HUD's own top-line picture instead (topPicture)
                        if ((hl || ha) && !g_hudBitmaps) hudSign(hl, ha);
                        hudLimit = hl; hudAlert = ha;
                    }
                    drawn = big; drawnAngle = ang; drawnExits = n.exits; drawnExit = exitNumber; drawnKind = kind;
                }
                // with BMW's shapes, the HUD's guiding step as BMW's controller sends it (behaviour doc 4: 0x850822a,
                // 0x85020dc): 1 before PREPARE, 2 in PREPARE, 3 from MAIN, at each new manoeuvre or change of step
                const int step = ph < 2 ? 1 : ph < 3 ? 2 : 3;
                // the HUD has a distance and a unit field for step 1 and one for 2 / 3, each keeps its own text (its
                // firmware, 0x80175668): both are sent again at a change of step
                const bool stepped = g_hudDev && step != hudStep;
                if (g_hudDev && (arrow || step != hudStep)) {
                    OneTerminal hud(true);
                    std::vector<uint8_t> b; put16(b, kArea); put16(b, kArea); b.push_back((uint8_t)step); send(0xC07, b);
                    hudStep = step;
                }
                if (n.lanes != drawnLanes) {
                    const std::vector<Lane> lanes = parseLanes(n.lanes);
                    if (!lanes.empty()) {
                        printf("[cluster] lanes %s\n", n.lanes.c_str());
                        { OneTerminal cluster(false); gvLanes(g_gv[0], lanes); }
                        if (g_hudDev) { OneTerminal hud(true); gvLanes(g_gv[1], lanes); }
                    }
                    else clearInst(kLanes);
                    drawnLanes = n.lanes;
                }
                // top line: street and distance of the current step (user 2026-11-08: the following step later)
                const std::string road = streetOf(n.road);
                std::string street = ctext::street(road);   // coding, text and end (cluster_text.hpp)
                std::string dist = d.number;
                if (dist.size() > 5) dist = dist.substr(0, 5);
                // road shield (A = blue, B = yellow) in both RoadIcon areas when the step's road carries a number
                std::string sh = roadShield(n.road);
                if (sh.empty()) sh = roadShield(n.road2);
                // speed limit and alert, drawn into the same picture: the demo's limit, or with decoder.speedlimit the
                // phone map's (readSpeed) when its word puts them in the cluster
                const bool cl = !where || (where & kSpeedCluster);   // without the flag only the demo has a limit
                const int limit = cl ? n.speedLimit : 0; const bool alert = cl && n.alert;
                {   // with bitmaps (hud.on) the HUD gets its own picture, at its own size (below)
                    const bool hud = g_outHud; g_outHud = hud && !g_hudBitmaps;
                    topPicture("cluster", shownShield, sh, limit, alert, kIconW, kIconH);
                    g_outHud = hud;
                }
                if (g_hudBitmaps) { OneTerminal hud(true); topPicture("hud", shownHudShield, sh, hl, ha, g_hudIconW, g_hudIconH); }
                if (!sh.empty()) street = ctext::street(withoutShield(road, sh));
                if (street != shownStreet) { OneTerminal cluster(false); streetText(kStreet, street); shownStreet = street; }
                if (g_hudDev) {   // the HUD's street in its layout 3: 24 characters, as PCichowczyc drove it; the road's
                    // number stays in it while the HUD gets no road sign picture
                    const std::string hs = ctext::coded(ctext::fitStreet(
                        ctext::codePoints(sh.empty() || !g_hudBitmaps ? road : withoutShield(road, sh)), 24));
                    // BMW's HUD keeps its street in guiding step 1 (0x850a63d)
                    if (hs != shownHudStreet && hudStep != 1) { OneTerminal hud(true); streetText(kStreet, hs); shownHudStreet = hs; }
                }
                if (dist != shownDist || stepped) { distText(kDist, dist, shownDist, false); shownDist = dist; }
                if (d.unit != shownUnit || stepped) { distText(kUnit, d.unit, shownUnit, false); shownUnit = d.unit; }
                // distance bar: BMW's (gvBar) from MAIN, sent at each change of its value, hidden before MAIN (BMW's
                // controller hides it at a new manoeuvre; nav.state names none, and the same turn twice in a row is one);
                // not for a destination (its view, RDA, has no bar)
                if (ph >= 3 && btype != 3) {
                    if (gvBar(n.dist) != lastBar) { lastBar = gvBar(n.dist); bar(lastBar); }
                    if (!barShown) { visible(kBar, true); barShown = true; }
                } else if (barShown) { visible(kBar, false); barShown = false; lastBar = -1; }
                if (first) visible(kArea, true);   // as BMW's controller (0x850803a): the TopFrame shown once its first frame is in
            }
        }
        if (!want && shown) {
            if (!bmw) {
                if (!haveNav) printf("%9.3f [cluster] hide: no nav.state\n", nowMs() / 1000.0);
                else printf("%9.3f [cluster] hide: nav.state %ld s old, status %d, from the %s%s\n", nowMs() / 1000.0,
                            (long)time(0) - n.mtime, n.status, n.screen ? "screen" : "phone", demo || cpRunning() ? "" : ", no session");
                if (g_6wa) {
                    hide6wa(layout);
                    visible(layout.area, false);
                    if (g_guidanceSent) guidanceActive(false);
                } else {   // as BMW's controller (0x8509544): the TopFrame off first, then the fields emptied
                    visible(kArea, false); clearInst(kDraw); text(kStreet, ""); text(kDist, ""); text(kUnit, "");
                    visible(kIconA, false); visible(kIconB, false); clearInst(kLanes); visible(kLanes, false);
                    clearInst(kSymbol); visible(kSymbol, false);
                    if (drawnKind != gv::kFar) { clearInst(kGvArrow); visible(kGvArrow, false); }
                    visible(kBar, false);
                }
            } else { printf("[cluster] handing the cluster to the iDrive navigation\n"); g_guidanceSent = false; }
            shown = false;
        }
        sceneFlush(nowMs());
        usleep(100000);   // 100 ms poll: ~75 ms less average lag between nav.state / speedlimit and cluster update
    }
    if (shown && !(nowMs() < g_bmwUntil)) {
        if (g_6wa) {
            hide6wa(layout);
            visible(layout.area, false);
            if (g_guidanceSent) guidanceActive(false);
        } else {
            visible(kArea, false); clearInst(kDraw); text(kStreet, ""); text(kDist, ""); text(kUnit, "");
            visible(kIconA, false); visible(kIconB, false); clearInst(kLanes); visible(kLanes, false);
            clearInst(kSymbol); visible(kSymbol, false);
            if (drawnKind != gv::kFar) { clearInst(kGvArrow); visible(kGvArrow, false); }
            visible(kBar, false);
        }
        usleep(300000);
    }
    printf("[cluster] end\n");
    fflush(stdout);
    _exit(0);
}

// Host test of cluster_arrows.hpp: the maneuver arrows of the cluster and the HUD stay inside their display's box.
//   - what went wrong before, each seen in the car (owner's photos 2026-12-13/14): a roundabout exit straight ahead ran
//     its head past the top of the 6WB's plane (a "fork" was left), sharp turns ran out at the bottom, a right turn ended
//     on the distance bar, and an exit back towards the car lay on the way in;
//   - every maneuver number, every roundabout angle and exit list, on the 6WB and on the 6WA: all points in the box;
//   - left and right are mirror images, and an arrow is not shrunk to nothing.
//   g++ -std=gnu++0x -Wall -Wextra -Isrc/headunit/knob src/headunit/knob/test_cluster_arrows_host.cpp -o /tmp/tca && /tmp/tca
#include "cluster_arrows.hpp"
#include <stdio.h>

static int g_fail = 0, g_n = 0;
static void check(const char* what, bool ok) { ++g_n; if (!ok) { ++g_fail; if (g_fail < 40) printf("FAIL %s\n", what); } }

struct Box { int x0, y0, x1, y1; };
static Box boxOf(const std::vector<carrow::Poly>& v) {
    Box b = { 1 << 30, 1 << 30, -(1 << 30), -(1 << 30) };
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t k = 0; k < v[i].p.size(); ++k) {
            if (v[i].p[k].x < b.x0) b.x0 = v[i].p[k].x;
            if (v[i].p[k].x > b.x1) b.x1 = v[i].p[k].x;
            if (v[i].p[k].y < b.y0) b.y0 = v[i].p[k].y;
            if (v[i].p[k].y > b.y1) b.y1 = v[i].p[k].y;
        }
    return b;
}
static bool inside(const std::vector<carrow::Poly>& v, const carrow::Style& s) {
    if (v.empty()) return false;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i].p.size() < 2 || v[i].p.size() > 40) return false;      // 21D carries the count in one byte; keep it small
        if (v[i].type != 2 && v[i].type != 3) return false;
        for (size_t k = 0; k < v[i].p.size(); ++k)
            if (v[i].p[k].x < s.x0 || v[i].p[k].x > s.x1 || v[i].p[k].y < s.y0 || v[i].p[k].y > s.y1) return false;
    }
    return true;
}

int main() {
    const carrow::Style styles[2] = { carrow::style6wb(), carrow::style6wa() };
    const char* const names[2] = { "6WB", "6WA" };
    const char* const exits[] = { "", "90,180,270", "45,135,225,315", "60,120,240,300", "0", "360,720,-90", "x,,9999999,180" };
    char what[160];

    // the 6WB's box itself: inside the plane 221 x 158 by the line's half width (3), and left of the distance bar (x 193)
    check("6WB box inside the plane", styles[0].x0 >= 3 && styles[0].y0 >= 3 && styles[0].x1 <= 217 && styles[0].y1 <= 154);
    check("6WB box clear of the distance bar", styles[0].x1 + 3 < 190);
    check("6WB box centred on the plane's x 116", styles[0].x0 + styles[0].x1 == 232);
    check("6WA box is BMW's arrow box", styles[1].x0 == 48 && styles[1].y0 == 37 && styles[1].x1 == 124 && styles[1].y1 == 107);

    for (int si = 0; si < 2; ++si) {
        const carrow::Style& s = styles[si];
        // every maneuver number (and some that do not exist), with and without an angle
        for (int type = -3; type <= 70; ++type)
            for (int a = -720; a <= 720; a += 5)
                for (int ha = 0; ha < 2; ++ha) {
                    if (!(type >= 29 && type <= 46) && a != 0) continue;        // only roundabouts read the angle
                    for (size_t e = 0; e < sizeof(exits) / sizeof(exits[0]); ++e) {
                        if (e && !(type >= 29 && type <= 46)) continue;
                        snprintf(what, sizeof(what), "%s type %d angle %d (%d) exits '%s': in the box", names[si], type, a, ha, exits[e]);
                        check(what, inside(carrow::maneuver(type, ha != 0, a, exits[e], s), s));
                    }
                }
        // the cases from the car
        Box b = boxOf(carrow::maneuver(29, true, 180, "", s));              // roundabout, exit straight ahead: the "fork"
        snprintf(what, sizeof(what), "%s roundabout straight ahead: the head is inside the top edge", names[si]);
        check(what, b.y0 >= s.y0 && b.y1 <= s.y1);
        b = boxOf(carrow::maneuver(10, false, 0, "", s));                   // sharp right: ran out at the bottom
        snprintf(what, sizeof(what), "%s sharp right: inside the lower edge", names[si]);
        check(what, b.y1 <= s.y1 && b.y0 >= s.y0);
        b = boxOf(carrow::maneuver(8, false, 0, "", s));                    // right turn: ended on the distance bar
        snprintf(what, sizeof(what), "%s right turn: inside the right edge", names[si]);
        check(what, b.x1 <= s.x1);
        // left and right are mirror images about the box's centre line
        const int pairs[][2] = { {3, 4}, {7, 8}, {9, 10}, {11, 12}, {13, 14} };
        for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
            const Box l = boxOf(carrow::maneuver(pairs[i][0], false, 0, "", s)), r = boxOf(carrow::maneuver(pairs[i][1], false, 0, "", s));
            snprintf(what, sizeof(what), "%s types %d and %d mirror each other", names[si], pairs[i][0], pairs[i][1]);
            check(what, abs((l.x0 + r.x1) - (int)(s.x0 + s.x1)) <= 1 && abs((l.x1 + r.x0) - (int)(s.x0 + s.x1)) <= 1 &&
                        abs(l.y0 - r.y0) <= 1 && abs(l.y1 - r.y1) <= 1);
        }
        // no arrow is shrunk to nothing: each fills at least half the box's height, the straight one nearly all of it
        for (int type = 0; type <= 46; ++type) {
            const Box t = boxOf(carrow::maneuver(type, true, 90, "", s));
            snprintf(what, sizeof(what), "%s type %d: at least half the box high", names[si], type);
            check(what, (t.y1 - t.y0) * 2 >= (int)(s.y1 - s.y0));
            snprintf(what, sizeof(what), "%s type %d: stands on the box's lower edge", names[si], type);
            check(what, t.y1 >= (int)s.y1 - 1);
        }
        // a sharp turn's arm comes back down beside the way in: its head must not lie on it (it did: the two merged
        // into one blob). Below the knee, no point but the way in's own edges is nearer to the car's line than its width.
        for (int type = 9; type <= 10; ++type) {
            const carrow::Shapes sh = carrow::shapes(type, false, 0, "", s);
            bool clear = sh.size() == 1;
            for (size_t k = 0; clear && k < sh[0].p.size(); ++k) {
                const carrow::V p = sh[0].p[k];
                if (p.y > -40 && p.y < -1 && fabs(fabs(p.x) - s.shaft) > 0.01 && fabs(p.x) < s.shaft + 3) clear = false;
            }
            snprintf(what, sizeof(what), "%s type %d: the head is clear of the way in", names[si], type);
            check(what, clear);
        }
        const Box st = boxOf(carrow::maneuver(0, false, 0, "", s));
        snprintf(what, sizeof(what), "%s straight: at least 85 %% of the box high, and on its centre line", names[si]);
        check(what, (st.y1 - st.y0) * 100 >= (int)(s.y1 - s.y0) * 85 && abs(st.x0 + st.x1 - (int)(s.x0 + s.x1)) <= 1);
        // a roundabout's exit never lies on the way in: below the ring's centre, no point of the exit arrow (the last
        // shape) comes nearer to the car's line than the way in is wide, plus a line's width
        for (int a = 0; a < 360; a += 5)
            for (int cw = 0; cw < 2; ++cw) {
                const carrow::Shapes sh = carrow::shapes(cw ? 32 : 29, true, a, "", s);
                const carrow::Shape& ex = sh.back();
                bool clear = true;
                for (size_t k = 0; k < ex.p.size(); ++k)
                    if (ex.p[k].y > -(20 + 22) + 6 && fabs(ex.p[k].x) < s.shaft * 0.75 + 5) clear = false;
                snprintf(what, sizeof(what), "%s roundabout angle %d%s: the exit is clear of the way in", names[si], a, cw ? " clockwise" : "");
                check(what, clear);
            }
        // straight back: on the left when the traffic runs counter-clockwise, on the right when clockwise
        const carrow::Shapes ccw = carrow::shapes(29, true, 0, "", s), cwS = carrow::shapes(32, true, 0, "", s);
        snprintf(what, sizeof(what), "%s roundabout, back: left of the way in (counter-clockwise), right (clockwise)", names[si]);
        check(what, ccw.back().p[ccw.back().p.size() / 2].x < 0 && cwS.back().p[cwS.back().p.size() / 2].x > 0);
    }
    // the distance bar: a countdown over the last 300 m, full at 300 and empty at the maneuver, no bar further out
    check("bar: none beyond 300 m", carrow::barValue(301) < 0 && carrow::barValue(1000) < 0 && carrow::barValue(999999999999LL) < 0);
    check("bar: none without a distance", carrow::barValue(-1) < 0);
    check("bar: full at 300 m", carrow::barValue(300) == 255);
    check("bar: half at 150 m", carrow::barValue(150) == 127);
    check("bar: empty at the maneuver", carrow::barValue(0) == 0);
    for (int d = 1; d <= 300; ++d) {
        snprintf(what, sizeof(what), "bar at %d m: 0..255 and never less than one metre closer", d);
        check(what, carrow::barValue(d) >= carrow::barValue(d - 1) && carrow::barValue(d) <= 255 && carrow::barValue(d) >= 0);
    }
    printf("%d/%d checks passed\n", g_n - g_fail, g_n);
    return g_fail ? 1 : 0;
}

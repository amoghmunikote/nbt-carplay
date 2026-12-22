// cluster_arrows.hpp - the maneuver arrows nbt_cluster draws into the instrument cluster and the HUD, as polygons.
//
// One design for every display: the shapes are laid out in design units (about 100 high, the car comes in from the
// bottom), then scaled and moved into the display's box, and shrunk when a shape would not fit. Nothing leaves the box:
// before this, a roundabout exit straight ahead ran its arrow head past the top edge of the 6WB's plane (it showed as a
// fork), sharp turns ran out at the bottom, and a turn to the right ended on the distance bar (owner's photos
// 2026-12-13/14; test_cluster_arrows_host.cpp).
//
// No MOST, no files: only geometry, so a PC can test it.
#pragma once
#include <math.h>
#include <stdlib.h>
#include <string>
#include <vector>

namespace carrow {

struct Pt { int x, y; };
struct Poly { int type; std::vector<Pt> p; };        // ImagePolygon 21D: type 2 = line, 3 = filled

// A display's drawing box and look.
struct Style {
    double x0, y0, x1, y1;   // the box every point stays in
    double u;                // area units per design unit
    double sy;               // vertical stretch (the 6WB's plane shows heights about 0.9 as long as widths)
    double shaft;            // half the shaft width, design units
    double head;             // arrow head size, 1 = 24 long and 20 to each side
    bool filled;             // filled arrows (6WA) or outlines (6WB)
};
// 6WB, plane 0x1F (221 x 158, all of it visible). Left and right edges keep the arrow, with its line width of 6, clear
// of the distance bar, which covers the plane from x 193 on down to y 90; the box is centred on the plane's x 116,
// which is the middle of the navigation area.
inline Style style6wb() { Style s = { 50, 8, 182, 148, 1.25, 1.12, 8, 1.0, false }; return s; }
// 6WA, buffers 0x05/0x06: the box BMW's own arrows use there (x 48..124, y 37..107).
inline Style style6wa() { Style s = { 48, 37, 124, 107, 0.70, 1.0, 10, 1.3, true }; return s; }

struct V { double x, y; };
struct Shape { int type; std::vector<V> p; };
typedef std::vector<Shape> Shapes;

const double kPi = 3.14159265358979;
inline V mk(double x, double y) { V v = { x, y }; return v; }
inline V norm(V a) { const double l = sqrt(a.x * a.x + a.y * a.y); return mk(l > 0 ? a.x / l : 0, l > 0 ? a.y / l : 0); }
// from o, len in the direction angDeg: 0 = up (ahead), 90 = right
inline V at(V o, double angDeg, double len) { const double a = angDeg * kPi / 180; return mk(o.x + sin(a) * len, o.y - cos(a) * len); }

// The outline of a thick path that ends in an arrow head. path: the centre line, from the car to the base of the head.
// At a joint the inner side meets in the miter point; the outer side is bevelled when the turn is sharp (car
// 2026-11-08: a 135 degree miter shot far out and drew a big triangle).
inline Shape arrow(const std::vector<V>& path, double half, double headLen, double headHalf, int type) {
    Shape out; out.type = type;
    const size_t n = path.size();
    if (n < 2) return out;
    std::vector<V> sideA, sideB;                         // A = +normal side, B = -normal side
    for (size_t i = 0; i < n; ++i) {
        const V d1 = i > 0 ? norm(mk(path[i].x - path[i - 1].x, path[i].y - path[i - 1].y))
                           : norm(mk(path[1].x - path[0].x, path[1].y - path[0].y));
        const V d2 = i + 1 < n ? norm(mk(path[i + 1].x - path[i].x, path[i + 1].y - path[i].y)) : d1;
        const V n1 = mk(-d1.y, d1.x), n2 = mk(-d2.y, d2.x);
        const double dot = d1.x * d2.x + d1.y * d2.y, cross = d1.x * d2.y - d1.y * d2.x;
        const V m = norm(mk(n1.x + n2.x, n1.y + n2.y));
        double c = m.x * n1.x + m.y * n1.y; if (c < 0.2) c = 0.2;
        const double k = half / c;
        const V mA = mk(path[i].x + m.x * k, path[i].y + m.y * k), mB = mk(path[i].x - m.x * k, path[i].y - m.y * k);
        if (i == 0 || i + 1 == n || dot > 0.5) { sideA.push_back(mA); sideB.push_back(mB); continue; }
        const V a1 = mk(path[i].x + n1.x * half, path[i].y + n1.y * half), a2 = mk(path[i].x + n2.x * half, path[i].y + n2.y * half);
        const V b1 = mk(path[i].x - n1.x * half, path[i].y - n1.y * half), b2 = mk(path[i].x - n2.x * half, path[i].y - n2.y * half);
        if (cross > 0) { sideA.push_back(mA); sideB.push_back(b1); sideB.push_back(b2); }     // B is the outer side
        else { sideA.push_back(a1); sideA.push_back(a2); sideB.push_back(mB); }                // A is the outer side
    }
    const V d = norm(mk(path[n - 1].x - path[n - 2].x, path[n - 1].y - path[n - 2].y)), nn = mk(-d.y, d.x);
    for (size_t i = 0; i < sideA.size(); ++i) out.p.push_back(sideA[i]);
    out.p.push_back(mk(path[n - 1].x + nn.x * headHalf, path[n - 1].y + nn.y * headHalf));
    out.p.push_back(mk(path[n - 1].x + d.x * headLen, path[n - 1].y + d.y * headLen));
    out.p.push_back(mk(path[n - 1].x - nn.x * headHalf, path[n - 1].y - nn.y * headHalf));
    for (size_t i = sideB.size(); i-- > 0;) out.p.push_back(sideB[i]);
    if (type == 2) out.p.push_back(out.p[0]);            // a line is closed by hand; a filled polygon closes itself
    return out;
}
inline Shape line(V a, V b) { Shape s; s.type = 2; s.p.push_back(a); s.p.push_back(b); return s; }

// ---- the shapes, in design units: x 0 = the car's line, y 0 = where the car comes in, y grows downwards ---------------
inline void turn(Shapes& o, const Style& s, double angDeg) {
    const int type = s.filled ? 3 : 2;
    std::vector<V> p; p.push_back(mk(0, 0));
    if (angDeg == 0) { p.push_back(mk(0, -66)); o.push_back(arrow(p, s.shaft, 24 * s.head, 20 * s.head, type)); return; }
    // the sharper the turn, the longer the way to it and the shorter the arm, so every direction fills about the same box
    const double sharp = 1 - cos(angDeg * kPi / 180);            // 0 straight .. 1 at 90 .. 1.7 at 135 degrees
    const V knee = mk(0, -(38 + 14 * sharp));
    p.push_back(knee);
    // past 90 degrees the arm comes back down beside the way in: long enough that its head stays clear of it (at 135
    // degrees the head's inner corner is 5 units away from the way in's edge)
    const double back = 20 * s.head + (s.shaft + 5) * 1.4143;
    p.push_back(at(knee, angDeg, sharp <= 1 ? 30 - 6 * sharp : 24 + (back - 24) * (sharp - 1) / 0.7071));
    o.push_back(arrow(p, s.shaft, 24 * s.head, 20 * s.head, type));
}
inline void uTurn(Shapes& o, const Style& s, bool left) {
    const double d = left ? -1 : 1;                              // the side the car comes back on
    std::vector<V> p;
    p.push_back(mk(-d * 18, 0)); p.push_back(mk(-d * 18, -66)); p.push_back(mk(d * 18, -66)); p.push_back(mk(d * 18, -40));
    o.push_back(arrow(p, s.shaft, 22 * s.head, 19 * s.head, s.filled ? 3 : 2));
}
// exitDeg: where the car leaves, 0 = straight ahead, 90 = to the right, +-180 = back. others: the roundabout's other
// exits as nav.state has them ("90,180,270": 180 - value = their direction), drawn as short stubs so that the exit can be
// counted. clockwise: left-hand traffic.
inline void roundabout(Shapes& o, const Style& s, double exitDeg, const std::string& others, bool clockwise) {
    const double R = 22;
    const V c = mk(0, -(20 + R));
    while (exitDeg > 180) exitDeg -= 360;
    while (exitDeg <= -180) exitDeg += 360;
    // An exit back towards the car would lie on the way in (owner's photo 2026-12-13): it is drawn at 120 degrees at
    // the most. Straight back is on the side the traffic leaves on: the left when it runs counter-clockwise.
    if (fabs(exitDeg) > 179) exitDeg = clockwise ? 120 : -120;
    if (exitDeg > 120) exitDeg = 120;
    if (exitDeg < -120) exitDeg = -120;
    const double in = s.shaft * 0.75;                            // the way in: narrower than an arrow's shaft
    if (s.filled) {
        // the ring as four filled quarter bands: a filled look needs a ring with some width, and a line's width is
        // not known to be settable on the 6WA
        const double t = s.shaft * 0.4;
        for (int q = 0; q < 4; ++q) {
            Shape band; band.type = 3;
            for (int i = 0; i <= 4; ++i) band.p.push_back(at(c, q * 90 + i * 22.5, R + t));
            for (int i = 4; i >= 0; --i) band.p.push_back(at(c, q * 90 + i * 22.5, R - t));
            o.push_back(band);
        }
        Shape stem; stem.type = 3;
        stem.p.push_back(mk(-in, 0)); stem.p.push_back(mk(in, 0)); stem.p.push_back(mk(in, -20)); stem.p.push_back(mk(-in, -20));
        o.push_back(stem);
    } else {
        Shape ring; ring.type = 2;
        for (int i = 0; i <= 16; ++i) ring.p.push_back(at(c, i * 22.5, R));
        o.push_back(ring);
        const double top = c.y + sqrt(R * R - in * in);          // where a line at x = in meets the ring
        o.push_back(line(mk(-in, 0), mk(-in, top)));
        o.push_back(line(mk(in, 0), mk(in, top)));
    }
    for (size_t i = 0; i < others.size();) {
        double d = 180.0 - atof(others.c_str() + i);
        while (d > 180) d -= 360;
        while (d <= -180) d += 360;
        if (fabs(d - exitDeg) > 25 && fabs(d) < 150) o.push_back(line(at(c, d, R), at(c, d, R + 9)));   // not under the arrow, not on the way in
        const size_t e = others.find(',', i);
        if (e == std::string::npos) break;
        i = e + 1;
    }
    std::vector<V> ex; ex.push_back(at(c, exitDeg, R)); ex.push_back(at(c, exitDeg, R + 10));
    o.push_back(arrow(ex, s.shaft * 0.8, 20 * s.head, 16 * s.head, s.filled ? 3 : 2));
}
inline void destination(Shapes& o, const Style& s) {
    if (s.filled) {
        Shape pole; pole.type = 3;
        pole.p.push_back(mk(-14, 0)); pole.p.push_back(mk(-9, 0)); pole.p.push_back(mk(-9, -88)); pole.p.push_back(mk(-14, -88));
        o.push_back(pole);
    } else o.push_back(line(mk(-12, 0), mk(-12, -88)));
    Shape flag; flag.type = 3;
    const double x = s.filled ? -9 : -12;
    flag.p.push_back(mk(x, -88)); flag.p.push_back(mk(x + 44, -71)); flag.p.push_back(mk(x, -54));
    o.push_back(flag);
}

// Android's maneuver numbers (what nav.state carries; CarPlay's are mapped onto them) -> the shapes
inline Shapes shapes(int type, bool hasAngle, long long angle, const std::string& exits, const Style& s) {
    Shapes o;
    switch (type) {
        case 3: case 5: turn(o, s, -45); break;               // keep / slight left
        case 4: case 6: turn(o, s, 45); break;                // keep / slight right
        case 7: turn(o, s, -90); break;                       // turn left
        case 8: turn(o, s, 90); break;                        // turn right
        case 9: turn(o, s, -135); break;                      // sharp left
        case 10: turn(o, s, 135); break;                      // sharp right
        case 11: uTurn(o, s, true); break;
        case 12: uTurn(o, s, false); break;
        case 13: case 15: case 17: case 19: case 21: case 23: case 25: case 27: turn(o, s, -35); break;   // ramps, fork, merge left
        case 14: case 16: case 18: case 20: case 22: case 24: case 26: case 28: turn(o, s, 35); break;    // ... right
        case 29: case 30: case 31: case 32: case 33: case 34: case 35: case 43: case 44: case 45: case 46: {
            // counter-clockwise (right-hand traffic): the exit angle is counted counter-clockwise from the way in
            const bool cw = type == 32 || type == 33 || type == 43 || type == 44;
            const double exitDeg = !hasAngle ? 0.0 : cw ? (double)angle - 180.0 : 180.0 - (double)angle;
            roundabout(o, s, exitDeg, exits, cw);
            break;
        }
        case 39: case 40: case 41: case 42: destination(o, s); break;
        default: turn(o, s, 0); break;                        // straight, depart, name change, unknown
    }
    return o;
}

// Design units -> the display's box: scaled by the style, the foot on the box's lower edge, the whole drawing centred
// between left and right, made smaller when it is still wider or higher than the box.
inline std::vector<Poly> place(const Shapes& in, const Style& s) {
    std::vector<Poly> out;
    double ax = 1e9, ay = 1e9, bx = -1e9, by = -1e9;
    for (size_t i = 0; i < in.size(); ++i)
        for (size_t k = 0; k < in[i].p.size(); ++k) {
            const double x = in[i].p[k].x * s.u, y = in[i].p[k].y * s.u * s.sy;
            if (x < ax) ax = x;
            if (x > bx) bx = x;
            if (y < ay) ay = y;
            if (y > by) by = y;
        }
    if (bx < ax) return out;
    double f = 1;
    if (bx - ax > s.x1 - s.x0) f = (s.x1 - s.x0) / (bx - ax);
    if ((by - ay) * f > s.y1 - s.y0) f = (s.y1 - s.y0) / (by - ay);
    const double dx = (s.x0 + s.x1) / 2 - (ax + bx) / 2 * f, dy = s.y1 - by * f;
    for (size_t i = 0; i < in.size(); ++i) {
        Poly q; q.type = in[i].type;
        for (size_t k = 0; k < in[i].p.size(); ++k) {
            Pt p;
            p.x = (int)floor(in[i].p[k].x * s.u * f + dx + 0.5);
            p.y = (int)floor(in[i].p[k].y * s.u * s.sy * f + dy + 0.5);
            if (p.x < (int)s.x0) p.x = (int)s.x0;             // rounding only: the fit above already holds
            if (p.x > (int)s.x1) p.x = (int)s.x1;
            if (p.y < (int)s.y0) p.y = (int)s.y0;
            if (p.y > (int)s.y1) p.y = (int)s.y1;
            q.p.push_back(p);
        }
        out.push_back(q);
    }
    return out;
}
inline std::vector<Poly> maneuver(int type, bool hasAngle, long long angle, const std::string& exits, const Style& s) {
    return place(shapes(type, hasAngle, angle, exits, s), s);
}

// The distance bar next to the arrow (PotentiometerSetValue, 0..255): a countdown to the maneuver. It appears full
// kBarFrom metres before it and is empty there; further out there is no bar (-1), the number alone says how far.
// Until 2026-12-14 it ran over the last kilometre: a fifth full at 200 m and all but empty for the whole approach,
// which told the driver nothing (owner).
const int kBarFrom = 300;
inline int barValue(long long distM) {
    if (distM < 0 || distM > kBarFrom) return -1;
    return (int)(distM * 255 / kBarFrom);
}

}  // namespace carrow

// cluster_arrows.hpp - geometry nbt_cluster draws itself, as polygons: thick paths and bands (the speed sign's digits,
// the alert, a 6WA's lines) and the one manoeuvre picture that is ours, a destination's chequered flag on a 6WA. Every
// other arrow is the navigation's own shape (gv_shapes.hpp). Until 2026-12-21 this held a whole set of our own arrows,
// drawn where the head unit had no shape files.
//
// No MOST, no files: only geometry, so a PC can test it.
#pragma once
#include <math.h>
#include <stdlib.h>
#include <string>
#include <vector>

namespace carrow {

struct Pt { int x, y; };
struct V { double x, y; };
struct Shape { int type; std::vector<V> p; };
typedef std::vector<Shape> Shapes;

const double kPi = 3.14159265358979;
inline V mk(double x, double y) { V v = { x, y }; return v; }
inline V norm(V a) { const double l = sqrt(a.x * a.x + a.y * a.y); return mk(l > 0 ? a.x / l : 0, l > 0 ? a.y / l : 0); }
// from o, len in the direction angDeg: 0 = up (ahead), 90 = right
inline V at(V o, double angDeg, double len) { const double a = angDeg * kPi / 180; return mk(o.x + sin(a) * len, o.y - cos(a) * len); }

// The two sides of a thick path (at least 2 points), A = +normal side, B = -normal side. At a joint the inner side meets
// in the miter point; the outer side is bevelled when the turn is sharp (car 2026-11-08: a 135 degree miter shot far
// out and drew a big triangle).
inline void sides(const std::vector<V>& path, double half, std::vector<V>& sideA, std::vector<V>& sideB) {
    const size_t n = path.size();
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
}
// A thick path as one filled polygon, its ends cut square (the speed sign's digits and the alert's triangle, nbt_cluster)
inline Shape ribbon(const std::vector<V>& path, double half) {
    Shape out; out.type = 3;
    if (path.size() < 2) return out;
    std::vector<V> sideB;
    sides(path, half, out.p, sideB);
    for (size_t i = sideB.size(); i-- > 0;) out.p.push_back(sideB[i]);
    return out;
}
inline Shape band(V a, V b, double half) {           // a line as a thin filled polygon
    const V d = norm(mk(b.x - a.x, b.y - a.y)), n = mk(-d.y * half, d.x * half);
    Shape s; s.type = 3;
    s.p.push_back(mk(a.x + n.x, a.y + n.y)); s.p.push_back(mk(b.x + n.x, b.y + n.y));
    s.p.push_back(mk(b.x - n.x, b.y - n.y)); s.p.push_back(mk(a.x - n.x, a.y - n.y));
    return s;
}

// The destination on a 6WA: a chequered flag on its pole, as Waze shows it (owner 2026-12-19; BMW's is an arrow to a dot):
// the flag's 4 x 3 squares, the white ones filled (the black ones are the display's own black), inside a thin frame so
// the flag reads whole. Filled polygons, fitted into the box x0..x1, y0..y1: 0.7 px a design unit, the pole's foot on the
// box's lower edge, centred between left and right, smaller when it is still wider or higher than the box. poleRight:
// mirrored, for a destination on the right.
inline std::vector<std::vector<Pt> > flag(double x0, double y0, double x1, double y1, bool poleRight) {
    const double px0 = -24, px1 = -18, top = -90, fx1 = px1 + 56, fy1 = top + 40, cw = (fx1 - px1) / 4, ch = (fy1 - top) / 3;
    const double f0 = 1.5, u = 0.70;   // the frame's width
    Shapes in;
    Shape pole; pole.type = 3;
    pole.p.push_back(mk(px0, 0)); pole.p.push_back(mk(px1, 0)); pole.p.push_back(mk(px1, top)); pole.p.push_back(mk(px0, top));
    in.push_back(pole);
    in.push_back(band(mk(px1, top + f0 / 2), mk(fx1, top + f0 / 2), f0 / 2));
    in.push_back(band(mk(px1, fy1 - f0 / 2), mk(fx1, fy1 - f0 / 2), f0 / 2));
    in.push_back(band(mk(fx1 - f0 / 2, top), mk(fx1 - f0 / 2, fy1), f0 / 2));
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) {
            if ((r + c) % 2) continue;   // the white squares: top left, then every other
            Shape q; q.type = 3;
            const double x = px1 + c * cw, y = top + r * ch;
            q.p.push_back(mk(x, y)); q.p.push_back(mk(x + cw, y)); q.p.push_back(mk(x + cw, y + ch)); q.p.push_back(mk(x, y + ch));
            in.push_back(q);
        }
    if (poleRight)
        for (size_t i = 0; i < in.size(); ++i)
            for (size_t k = 0; k < in[i].p.size(); ++k) in[i].p[k].x = -in[i].p[k].x;
    std::vector<std::vector<Pt> > out;
    double ax = 1e9, ay = 1e9, bx = -1e9, by = -1e9;
    for (size_t i = 0; i < in.size(); ++i)
        for (size_t k = 0; k < in[i].p.size(); ++k) {
            const double x = in[i].p[k].x * u, y = in[i].p[k].y * u;
            if (x < ax) ax = x;
            if (x > bx) bx = x;
            if (y < ay) ay = y;
            if (y > by) by = y;
        }
    double f = 1;
    if (bx - ax > x1 - x0) f = (x1 - x0) / (bx - ax);
    if ((by - ay) * f > y1 - y0) f = (y1 - y0) / (by - ay);
    const double dx = (x0 + x1) / 2 - (ax + bx) / 2 * f, dy = y1 - by * f;
    for (size_t i = 0; i < in.size(); ++i) {
        std::vector<Pt> q;
        for (size_t k = 0; k < in[i].p.size(); ++k) {
            Pt p;
            p.x = (int)floor(in[i].p[k].x * u * f + dx + 0.5);
            p.y = (int)floor(in[i].p[k].y * u * f + dy + 0.5);
            if (p.x < (int)x0) p.x = (int)x0;             // rounding only: the fit above already holds
            if (p.x > (int)x1) p.x = (int)x1;
            if (p.y < (int)y0) p.y = (int)y0;
            if (p.y > (int)y1) p.y = (int)y1;
            q.push_back(p);
        }
        out.push_back(q);
    }
    return out;
}

}  // namespace carrow

// gv_shapes.hpp - BMW's own guidance graphics for the 6WB cluster and its HUD, read at run time from the head unit's
// navigation style database (gvStyleDB: .xvp vector models, .xar property archives). No shape, position or table of
// BMW's is in this repository: the reader, BMW's flattening and placement rules and the lane row's arithmetic are, and
// a file that fails one of the checks is refused, so that nbt_cluster draws its own shapes instead.
//
// The FUN_ names are the functions of BMW's guidance viewer (NavigationGuidanceViewer_NV) each rule was read from, the
// 0x85.. / 0x88.. addresses those of its controller (NavNBTHighController, the same software as the car's), which turns
// the viewer's shapes into the cluster's commands; what was only inferred says so where it is used.
// No MOST, no globals: parsing and geometry only, so a PC can test it (test_gv_shapes_host.cpp).
#pragma once
#include "cluster_arrows.hpp"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace gv {

typedef std::vector<uint8_t> Bytes;
typedef carrow::V P;
inline uint32_t le32(const Bytes& d, size_t o) { return d[o] | d[o + 1] << 8 | d[o + 2] << 16 | (uint32_t)d[o + 3] << 24; }
inline unsigned le16(const Bytes& d, size_t o) { return d[o] | d[o + 1] << 8; }
#ifdef GV_BUILTIN   // the build's copy of local/arrows (scripts/build_qnx.py gv_builtin): "builtin/<its path>"
#include "gv_builtin.h"
#endif
inline bool readFile(const std::string& path, Bytes& out) {   // up to 1 MB (the largest file read is 105 KB)
#ifdef GV_BUILTIN
    if (!path.compare(0, 8, "builtin/")) {
        for (const GvBuiltin* b = kGvBuiltin; b->path; ++b)
            if (!path.compare(8, std::string::npos, b->path)) { out.assign(b->data, b->data + b->n); return true; }
        return false;
    }
#endif
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.resize(1 << 20);
    out.resize(fread(&out[0], 1, out.size(), f));
    const bool whole = fgetc(f) == EOF;
    fclose(f);
    return whole;
}

// ---- .xvp: a vector model ------------------------------------------------------------------------------------------
// MSB-first bit reader inside [from, to) bytes; reading past the end sets bad
struct Bits {
    const Bytes& d; size_t p, end; bool bad;
    Bits(const Bytes& b, size_t from, size_t to) : d(b), p(from * 8), end(to * 8), bad(false) {}
    unsigned u(int n) {
        unsigned v = 0;
        for (; n > 0; --n, ++p) {
            if (p >= end) { bad = true; return 0; }
            v = v << 1 | (d[p >> 3] >> (7 - (p & 7)) & 1);
        }
        return v;
    }
    long s(int n) { const unsigned v = u(n); return v >> (n - 1) & 1 ? (long)v - (1L << n) : (long)v; }
};
// a path, flattened, in model pixels: polygons (one per move), or a circle (centre parts[0][0], radius r)
struct Path { int style; bool circle; double r; std::vector<std::vector<P> > parts; };
struct Model {
    std::vector<long long> fill, line;   // per style: its fill's and its stroke's colour 0xRRGGBBAA, -1 = none
    std::vector<int> width;              // per style: its stroke's width in 1/16 px
    std::vector<Path> paths;
    std::vector<int> first, count;       // per group (the index BMW's records use): its paths
};
inline P mid(P a, P b) { return carrow::mk((a.x + b.x) / 2, (a.y + b.y) / 2); }
// BMW's curve flattening (FUN_081d9840): the cubic p0..p3 split at its de Casteljau midpoint m while m lies more than
// 3 px (|dx| + |dy|) from p0, the depth is below 8 and |3 p1 - 2 p0 - p3|^2 > 1; else m alone. The end point is added
// by the caller.
inline void cubic(P p0, P p1, P p2, P p3, std::vector<P>& out, int depth = 0) {
    const P a = mid(p0, p1), b = mid(p1, p2), c = mid(p2, p3), ab = mid(a, b), bc = mid(b, c), m = mid(ab, bc);
    const double fx = 3 * p1.x - 2 * p0.x - p3.x, fy = 3 * p1.y - 2 * p0.y - p3.y;
    if (fabs(m.x - p0.x) + fabs(m.y - p0.y) > 3 && depth < 8 && fx * fx + fy * fy > 1) {
        cubic(p0, a, ab, m, out, depth + 1);
        cubic(m, bc, c, p3, out, depth + 1);
    } else out.push_back(m);
}
// one path entry (FUN_08289552 / FUN_08288e72): u16 style, u16, i16 count field (bit 15: a circle), then the bitstream:
// u4 nb-1, u4 nb0-1, start x, y s(nb0), commands u3: 0 end, 1 move, 2 line, 4 cubic, 6 smooth cubic (its first control
// point mirrors the previous cubic's second), each a delta of s(nb) in 1/16 px. 3, 5 and 7 occur in no model of BMW's
// and are refused, as is a path that does not end inside its section.
inline bool readPath(const Bytes& d, size_t at, size_t end, size_t styles, Path& o) {
    if (at + 6 > end) return false;
    o.style = le16(d, at); o.circle = (le16(d, at + 4) & 0x8000) != 0; o.r = 0;
    if ((size_t)o.style >= styles) return false;
    Bits b(d, at + 6, end);
    const int nb = b.u(4) + 1, nb0 = b.u(4) + 1;
    long x = b.s(nb0), y = b.s(nb0), cx = x, cy = y;   // the pen and the previous cubic's second control point
    int cubics = 0; P c6 = carrow::mk(0, 0);           // the end of the second cubic (a circle's opposite point)
    for (;;) {
        const unsigned c = b.u(3);
        if (b.bad) return false;
        if (c == 0) break;
        if (c == 1) { x += b.s(nb); y += b.s(nb); o.parts.push_back(std::vector<P>(1, carrow::mk(x / 16.0, y / 16.0))); continue; }
        if (o.parts.empty() || (c != 2 && c != 4 && c != 6)) return false;
        std::vector<P>& v = o.parts.back();
        if (c == 2) {
            const long dx = b.s(nb), dy = b.s(nb);
            if (dx || dy) { x += dx; y += dy; v.push_back(carrow::mk(x / 16.0, y / 16.0)); }   // BMW's one 0-length line: dropped
            continue;
        }
        long c1x = 2 * x - cx, c1y = 2 * y - cy;
        if (c == 4) { c1x = x + b.s(nb); c1y = y + b.s(nb); }
        cx = (c == 4 ? c1x : x) + b.s(nb); cy = (c == 4 ? c1y : y) + b.s(nb);
        const long ex = cx + b.s(nb), ey = cy + b.s(nb);
        cubic(carrow::mk(x / 16.0, y / 16.0), carrow::mk(c1x / 16.0, c1y / 16.0), carrow::mk(cx / 16.0, cy / 16.0),
              carrow::mk(ex / 16.0, ey / 16.0), v);
        x = ex; y = ey;
        v.push_back(carrow::mk(x / 16.0, y / 16.0));
        if (++cubics == 2) c6 = v.back();
    }
    if (o.circle) {   // FUN_0827515e: move + 4 cubics; centre between the move point and the second cubic's end
        if (o.parts.size() != 1 || cubics < 2) return false;
        const P p0 = o.parts[0][0], m = mid(p0, c6);
        o.r = hypot(p0.x - m.x, p0.y - m.y);
        o.parts[0].assign(1, m);
    }
    return true;
}
// one style entry (FUN_082886d2): u1 fill, u1 stroke, u1 has id, u5, [u16 id], fill: paint + u1, stroke: paint + u16
// width + u2 cap + u2 join + u16; paint (FUN_08288546): u4 type, u8 alpha, type 1 = solid u8 r g b. Gradients (3, 4)
// occur in no model of BMW's: refused.
inline bool readStyle(const Bytes& d, size_t at, size_t end, long long& fill, long long& line, int& width) {
    Bits b(d, at, end);
    const bool hasFill = b.u(1) != 0, hasStroke = b.u(1) != 0;
    if (b.u(1)) b.u(16 + 5); else b.u(5);
    fill = line = -1; width = 0;
    for (int k = 0; k < 2; ++k) {
        if (!(k ? hasStroke : hasFill)) continue;
        const unsigned type = b.u(4), alpha = b.u(8);
        if (type != 1) return false;
        const long long rgba = (long long)b.u(24) << 8 | alpha;
        if (!k) { fill = rgba; b.u(1); continue; }
        line = rgba; width = b.u(16);
        if (b.u(2) || b.u(2)) return false;   // cap, join: anything but 0 (none in BMW's models) adds cap items (0x8506296)
        b.u(16);
    }
    return !b.bad;
}
// The checks of the specification (section 1): "4PVX", version 7, the length in words at 8, the sections STYL, PATH,
// GROU in that order filling the file, every entry inside its section and parsed to its end, every group's paths there,
// and the counts the caller expects (another count is another build: BMW's records index this exact table).
// Returns 0, or what is wrong.
inline const char* readXvp(const Bytes& d, size_t styles, size_t paths, size_t groups, Model& m) {
    m = Model();
    if (d.size() < 0x1C || memcmp(&d[0], "4PVX", 4)) return "not a vector model";
    if (le32(d, 4) != 7) return "version";
    if (d.size() % 4 || le32(d, 8) != d.size() / 4) return "length";
    static const char* const kTag[3] = { "LYTS", "HTAP", "UORG" };
    size_t sec[4] = { 0x1C, 0, 0, 0 }, n[3];
    for (int i = 0; i < 3; ++i) {
        if (sec[i] + 12 > d.size() || memcmp(&d[sec[i]], kTag[i], 4)) return "sections";
        const size_t len = (size_t)le32(d, sec[i] + 4) * 4;
        n[i] = le32(d, sec[i] + 8);
        if (len < 12 || len > d.size() - sec[i] || n[i] > (len - 12) / (i == 2 ? 12 : 4)) return "section length";
        sec[i + 1] = sec[i] + len;
    }
    if (sec[3] != d.size()) return "sections do not fill the file";
    if (n[0] != styles || n[1] != paths || n[2] != groups) return "counts (another build)";
    m.fill.resize(n[0]); m.line.resize(n[0]); m.width.resize(n[0]); m.paths.resize(n[1]);
    for (int k = 0; k < 2; ++k)
        for (size_t i = 0; i < n[k]; ++i) {
            const size_t at = sec[k] + (size_t)le32(d, sec[k] + 12 + 4 * i) * 4;
            if (at < sec[k] + 12 + 4 * n[k] || at >= sec[k + 1]) return "entry outside its section";
            if (k ? !readPath(d, at, sec[k + 1], n[0], m.paths[i]) : !readStyle(d, at, sec[k + 1], m.fill[i], m.line[i], m.width[i]))
                return k ? "path" : "style";
        }
    for (size_t i = 0; i < n[2]; ++i) {
        const uint32_t first = le32(d, sec[2] + 16 + 12 * i), count = le32(d, sec[2] + 20 + 12 * i);
        if (first > n[1] || count > n[1] - first) return "group";
        m.first.push_back((int)first); m.count.push_back((int)count);
    }
    return 0;
}

// ---- .xar: a property archive (FUN_0811e796, FUN_0811e81e, FUN_0811edf8) -----------------------------------------
// node at o: u32 hash, u16 type (0 directory, 2 string, 3 i32 array), u16 length, u32 next, u32 child (from 0x28); value
// at o + 16. A key is a dotted path, each part matched by its hash h = 37 h + c over signed chars.
struct Xar {
    Bytes d;
    bool ok() const {
        return d.size() >= 0x38 && !memcmp(&d[0], "rax", 4) && le32(d, 4) == 0x10000 && le32(d, 0x10) == d.size() &&
               !memcmp(&d[0x24], "dpx", 4);
    }
    size_t node(const std::string& key) const {
        size_t o = 0x28;
        for (size_t i = 0; i <= key.size(); ) {
            size_t e = key.find('.', i); if (e == std::string::npos) e = key.size();
            uint32_t h = 0;
            for (size_t k = i; k < e; ++k) h = h * 37 + (uint32_t)(int)(signed char)key[k];
            size_t c = le32(d, o + 12), steps = 0;
            for (o = 0; c && !o && ++steps < d.size() / 16; c = le32(d, 0x28 + c + 8)) {
                if (c > d.size() - 0x38) return 0;
                if (le32(d, 0x28 + c) == h) o = 0x28 + c;
            }
            if (!o) return 0;
            i = e + 1;
        }
        return o;
    }
    std::vector<int> ints(const std::string& key) const {
        const size_t o = node(key);
        std::vector<int> v;
        if (!o || le16(d, o + 4) != 3 || o + 20 > d.size() || le32(d, o + 16) > (d.size() - o - 20) / 4) return v;
        for (uint32_t i = 0; i < le32(d, o + 16); ++i) v.push_back((int)le32(d, o + 20 + 4 * i));
        return v;
    }
    std::string str(const std::string& key) const {
        const size_t o = node(key);
        if (!o || le16(d, o + 4) != 2 || o + 16 + le16(d, o + 6) > d.size()) return "";
        const std::string s((const char*)&d[o + 16], le16(d, o + 6));
        return s.substr(0, s.find('\0'));
    }
};

// ---- one display's guidance, as BMW's view lays it out -------------------------------------------------------------
// The view's direction arrow (its compass record's image for 0 degrees: the phone gives no heading), its manoeuvre
// symbol (symbol type -> program, read from the record), its lane row and its fixed picture (Graphic2D), each with its
// origin in its element's area; a view has those of them its record lists.
struct Display {
    bool ok, hud;                                  // hud: a 3xxx view (its circles 1 px wider, controller 0x850aacb)
    int view;
    Model m;
    int arrow; P arrowAt;                          // the compass image's group (-1: none), its origin (the record's hotspot)
    P symbolAt;                                    // the symbol's origin: the middle of the record's rectangle
    std::vector<int> program, steps;               // per symbol type: its program, its N (outDir steps per turn)
    std::vector<std::vector<int> > programs;       // by number
    std::vector<int> lane; int laneX0, laneX1, laneY0;   // the lane record (289 i32) and its element's x0, x1, y0
    int graphic; P graphicAt;                      // the Graphic2D's image (0: none), its origin: the element's p1 (inferred)
    Display() : ok(false), hud(false), view(0), arrow(-1), arrowAt(), symbolAt(), laneX0(0), laneX1(0), laneY0(0), graphic(0), graphicAt() {}
};
// the models a view's images may come from, with their counts in BMW's build of the 2026-12-12 capture
struct Expect { int model; size_t styles, paths, groups; };
const Expect kModels[] = { { 220002, 21, 334, 207 }, { 220001, 17, 353, 205 } };
inline P pt(int v) { return carrow::mk((int16_t)(v & 0xFFFF), (int16_t)((unsigned)v >> 16)); }
inline bool isImage(int ref, int model, const Model& m) { return (ref & 0xFFFFFF) == model && (unsigned)ref >> 24 < m.first.size(); }
// a symbol program (FUN_081c604c): [opcode][condition mask][one operand per mask bit][operands]. 2202, 1202, 2111 and
// 1111 use opcodes 0 (draw an image) and 5 (mirror) and the conditions 0x1, 0x4, 0x8 only, and test d3 before any
// mirror (symbol() does not mirror d3): anything else is refused. A program whose images are all in another model is
// emptied, so it draws nothing: 2111 / 1111's 17 and 18 (types 28, 29, from a roundabout: BMW's FROMROUNDABOUT models),
// which no phone's manoeuvre maps to (fromAa).
inline bool program(std::vector<int>& p, int model, const Model& m) {
    size_t i = 0, own = 0, other = 0;
    bool mirror = false;
    while (i + 2 <= p.size()) {
        const int op = p[i]; const unsigned mask = (unsigned)p[i + 1];
        if ((op != 0 && op != 5) || (mask & ~13u) || (mirror && mask & 8)) return false;
        mirror |= op == 5;
        i += 2 + (mask & 1) + (mask >> 2 & 1) + (mask >> 3 & 1);
        if (op != 0) continue;
        if (i >= p.size()) return false;
        if ((p[i] & 0xFFFFFF) != model) ++other;
        else if (isImage(p[i], model, m)) ++own;
        else return false;
        ++i;
    }
    if (p.empty() || i != p.size() || (own && other)) return false;
    if (other) p.clear();
    return true;
}
// The view V of GVDefault_GuidingDay.xar in the navigation folder bin (".../bin", BMW's viewer's directory), with the
// model its images are in (GVDefault_ImageProperty.xar: model.filename.<number>, relative to bin). It must have a
// compass, a symbol or a picture, and all their images and its lane row's one model. Returns 0, or what is wrong.
inline const char* load(const std::string& bin, int view, Display& o) {
    o = Display();
    o.hud = view / 1000 == 3; o.view = view;
    const std::string db = bin + "/gvStyleDB/";
    Xar man, day, ip;
    if (!readFile(db + "manifest.xar", man.d) || !man.ok()) return "manifest.xar";
    const std::vector<int> ver = man.ints("styledb.version.structure");
    if (ver.size() != 2 || ver[0] != 7 || ver[1] != 1) return "style database version";
    if (!readFile(db + "GVDefault_GuidingDay.xar", day.d) || !day.ok()) return "GVDefault_GuidingDay.xar";
    if (!readFile(db + "GVDefault_ImageProperty.xar", ip.d) || !ip.ok()) return "GVDefault_ImageProperty.xar";
    char key[64];
    snprintf(key, sizeof(key), "guiding.*.viewStyle%d", view);
    const std::vector<int> v = day.ints(key);              // 4 ints, then per element [p1, p2, type, 0, style]
    int cs = 0, ss = 0, ls = 0; P cp = carrow::mk(0, 0), sp = cp;
    for (size_t i = 4; i + 4 < v.size(); i += 5) {
        if (v[i + 2] == 18) { cs = v[i + 4]; cp = pt(v[i]); }
        if (v[i + 2] == 20) { ss = v[i + 4]; sp = pt(v[i]); }
        if (v[i + 2] == 28) { ls = v[i + 4]; o.laneX0 = (int)pt(v[i]).x; o.laneY0 = (int)pt(v[i]).y; o.laneX1 = (int)pt(v[i + 1]).x; }
        if (v[i + 2] == 4) { o.graphic = v[i + 4]; o.graphicAt = pt(v[i]); }   // Graphic2D: the style is the image
    }
    if (!cs && !ss && !o.graphic) return "view";
    // the image the model is known by: the compass's for 0 degrees, else the picture's, else the lane row's first
    int ref = 0;
    std::vector<int> c;
    if (cs) {   // compass (FUN_08207772): int 3 the hotspot; 24 entries of 6 ints from int 4: +3 image, +4 angle range (min
                // in the high, max in the low signed 16 bits)
        snprintf(key, sizeof(key), "guiding.styleRef%d.compass", cs);
        c = day.ints(key);
        for (size_t k = 0; k < 24 && c.size() >= 4 + 6 * 24 && !ref; ++k)
            if ((int16_t)((unsigned)c[8 + 6 * k] >> 16) <= 0 && (int16_t)(c[8 + 6 * k] & 0xFFFF) >= 0) ref = c[7 + 6 * k];
        if (!ref) return "compass";
        o.arrow = (unsigned)ref >> 24;
        o.arrowAt = carrow::mk(cp.x + pt(c[3]).x, cp.y + pt(c[3]).y);
    }
    if (!ref) ref = o.graphic;
    if (ls) {
        snprintf(key, sizeof(key), "guiding.styleRef%d.laneRecommendation", ls);
        o.lane = day.ints(key);   // aligned left (0) or right (2) is BMW's rule too, used by none of its records: refused
        if (o.lane.size() != 289 || (o.lane[8] & 0xF) == 0 || (o.lane[8] & 0xF) == 2) return "lane record";
        for (int n = 2; n < 72 && !ref; ++n) if ((o.lane[1 + 4 * n] & 0xFFFF) == 2) ref = o.lane[2 + 4 * n];
    }
    const int model = ref & 0xFFFFFF;
    size_t e = 0;
    while (e < sizeof(kModels) / sizeof(kModels[0]) && kModels[e].model != model) ++e;
    if (e == sizeof(kModels) / sizeof(kModels[0])) return "model not known";
    snprintf(key, sizeof(key), "model.filename.%d", model);
    Bytes x;
    const std::string rel = ip.str(key);
    if (rel.empty() || !readFile(bin + "/" + rel, x)) return "model file";
    if (const char* why = readXvp(x, kModels[e].styles, kModels[e].paths, kModels[e].groups, o.m)) return why;
    if (!isImage(ref, model, o.m)) return "image";
    if (o.graphic && !isImage(o.graphic, model, o.m)) return "picture";
    // symbols: ints 3, 4 the rectangle; 6.. typeToProgram (52, low 16 bits); 58.. stepsByType (low byte)
    snprintf(key, sizeof(key), "guiding.styleRef%d.symbols", ss);
    const std::vector<int> s = day.ints(key);
    if (ss && s.size() < 110) return "symbols";
    if (ss) {
        const P r0 = pt(s[3]), r1 = pt(s[4]);
        o.symbolAt = carrow::mk(r0.x + sp.x + ((int)(r1.x - r0.x) >> 1), r0.y + sp.y + ((int)(r1.y - r0.y) >> 1));
    }
    for (int t = 0; t < 52 && ss; ++t) {
        const int p = s[6 + t] & 0xFFFF, n = s[58 + t] & 0xFF;
        if (n < 1 || n > 32) return "symbol steps";
        o.program.push_back(p); o.steps.push_back(n);
        if ((size_t)p >= o.programs.size()) o.programs.resize(p + 1);
        if (!o.programs[p].empty()) continue;
        snprintf(key, sizeof(key), "guiding.styleRef%d.symbol%d", ss, p);
        o.programs[p] = day.ints(key);
        if (!program(o.programs[p], model, o.m)) return "symbol program";
    }
    for (int n = 2; n < 72 && ls; ++n)                     // the lane row's images (kind 2), entries 2 .. 71
        if ((o.lane[1 + 4 * n] & 0xFFFF) == 2 && !isImage(o.lane[2 + 4 * n], model, o.m)) return "lane image";
    o.ok = true;
    return 0;
}

// ---- what is sent, as BMW's controller sends it ----------------------------------------------------------------------
// an item of an area, in drawing order: a fill (21D type 3, after 219 0 and its 21B), a stroke (21D type 2 after its 218
// and its 219 width), a circle (C09 after 218 and 21B; polygon 0x85091d0, polyline 0x8509266, circle 0x850910e)
enum { kCircle = 0, kStroke = 2, kFill = 3 };
struct Item {
    int kind;
    uint8_t colour;                  // a fill's or circle's 21B, a stroke's 218
    uint8_t line;                    // a circle's 218 on a 6WA: its fill by the line table (0x85147dc)
    int size;                        // a stroke's 219 width, a circle's diameter
    std::vector<carrow::Pt> p;       // the points, a circle's centre
    uint32_t rgba;                   // its colour in the model (a stroke's line, else its fill): the controller's category
};
typedef std::vector<Item> Items;
// the controller's colour tables, by the style's 0xRRGGBBAA alone: fills to 21B (0x84ff83e), strokes to 218 (0x84ff62a)
inline uint8_t fillIndex(uint32_t c) {
    switch (c) {
        case 0x101010FF: case 0x121212FF: case 0x202020FF: case 0x404040FF: case 0x0A0A0AFF: case 0x808080FF: return 0x0A;
        case 0xB5B5B5FF: case 0xBCBCBCFF: case 0xBABABAFF: case 0x343434FF: return 0x05;
        case 0xB7B7B7FF: case 0xBBBBBBFF: case 0xC6C6C6FF: return 0x07;
        case 0xE12237FF: case 0x4C5A51FF: return 0x02;
        case 0x5C1417FF: case 0x323232FF: case 0x98D9AEFF: return 0x03;
        case 0x787878FF: return 0x06;
        case 0x800000FF: case 0x0C0C0C00: case 0x444444FF: case 0xF1F1F1FF: return 0x08;
        case 0xFBFBFBFF: return 0x0B;
        default: return 0x04;        // 0xC0C0C0FF, 0xC2C2C2FF, 0xFFFFFFFF and any other
    }
}
inline uint8_t lineIndex(uint32_t c) {
    switch (c) {
        case 0xC0C0C0FF: case 0xFFFFFFFF: return 0x04;
        case 0x101010FF: case 0x202020FF: case 0x0A0A0AFF: case 0x404040FF: return 0x0A;
        case 0xB5B5B5FF: case 0x343434FF: return 0x05;
        case 0x787878FF: return 0x06;
        case 0xE12237FF: case 0x4C5A51FF: return 0x02;
        case 0x5C1417FF: case 0x323232FF: return 0x03;
        case 0xFBFBFBFF: return 0x0B;
        default: return 0x02;
    }
}
// a placed coordinate: the viewer keeps trunc(16 v) (0x8274cf0), the controller takes its floor and goes up from a
// fraction of 5/16 (0x881afc1)
inline int px(double v) { const int t = (int)(16 * v); return (t >> 4) + ((t & 15) > 4); }
// the points sent: each rounded, one equal to the point before it dropped, the first compared with (0, 0) (0x881b03a)
inline std::vector<carrow::Pt> pixels(const std::vector<P>& v) {
    std::vector<carrow::Pt> o;
    carrow::Pt last = { 0, 0 };
    for (size_t i = 0; i < v.size(); ++i) {
        const carrow::Pt q = { px(v[i].x), px(v[i].y) };
        if (q.x != last.x || q.y != last.y) o.push_back(q);
        last = q;
    }
    return o;
}
// CGVPolylineFilter (viewer 0x8453834, tolerance 0.5) on a fill's placed points, Douglas-Peucker: appends the points of
// v(a, b] it keeps. The point farthest from the chord a-b (the first of equals) stays if it lies 0.5 px or more from
// it, and both halves are filtered again; a chord of length 0 (a closed ring) is split at its middle point.
inline void filter(const std::vector<P>& v, size_t a, size_t b, std::vector<P>& out) {
    const double dx = v[b].x - v[a].x, dy = v[b].y - v[a].y, l = hypot(dx, dy);
    size_t k = (a + b) / 2;
    double most = l > 0 ? -1 : 1;
    for (size_t i = a + 1; l > 0 && i < b; ++i) {
        const double e = fabs(dx * (v[i].y - v[a].y) - dy * (v[i].x - v[a].x)) / l;
        if (e > most) { most = e; k = i; }
    }
    if (b < a + 2 || most < 0.5) { out.push_back(v[b]); return; }
    filter(v, a, k, out); filter(v, k, b, out);
}
// one image (a group of the model) with its origin at o, x mirrored about it when mirror: its paths in BMW's order, each
// a fill and / or a stroke by its style; a circle as its centre (floored, 0x881ac5b) and 2 r rounded half up, + 1 px on
// the HUD (0x881ac71, 0x85091a1)
inline void image(const Model& m, int g, P o, bool mirror, bool hud, Items& out) {
    for (int i = m.first[g]; i < m.first[g] + m.count[g]; ++i) {
        const Path& p = m.paths[i];
        for (size_t k = 0; k < p.parts.size(); ++k) {
            std::vector<P> v;
            for (size_t j = 0; j < p.parts[k].size(); ++j)
                v.push_back(carrow::mk(o.x + (mirror ? -p.parts[k][j].x : p.parts[k][j].x), o.y + p.parts[k][j].y));
            Item it;
            if (p.circle) {
                if (m.fill[p.style] < 0) continue;
                const carrow::Pt c = { (int)(16 * v[0].x) >> 4, (int)(16 * v[0].y) >> 4 };
                it.kind = kCircle; it.colour = fillIndex(m.fill[p.style]); it.line = lineIndex(m.fill[p.style]); it.rgba = m.fill[p.style];
                it.size = (((int)(16 * p.r) + 4) >> 3) + hud;
                it.p.push_back(c); out.push_back(it);
                continue;
            }
            if (m.fill[p.style] >= 0) {
                std::vector<P> f(1, v[0]);
                if (v.size() > 1) filter(v, 0, v.size() - 1, f);
                it.kind = kFill; it.colour = fillIndex(m.fill[p.style]); it.size = 0; it.p = pixels(f); it.rgba = m.fill[p.style];
                out.push_back(it);
            }
            if (m.line[p.style] >= 0) {   // round half up (viewer 0x827752d)
                it.kind = kStroke; it.colour = lineIndex(m.line[p.style]); it.size = (m.width[p.style] + 8) >> 4;
                it.p = pixels(v); it.rgba = m.line[p.style]; out.push_back(it);
            }
        }
    }
}
inline Items compass(const Display& s) { Items f; if (s.arrow >= 0) image(s.m, s.arrow, s.arrowAt, false, s.hud, f); return f; }
inline Items graphic(const Display& s) { Items f; if (s.graphic) image(s.m, (unsigned)s.graphic >> 24, s.graphicAt, false, s.hud, f); return f; }
// BMW's controller's area for an item that is not the small symbol's (0x881ac24, 0x881ae5e, 0x881b17a; open points B):
// the guiding arrow (true; 6WB / HUD 0x21 / 0x22, 6WA TF1_3 its "DecreasingArrow" pair) for white and 0x202020 fills,
// 0x323232, white and 0x202020 circles, white and 0xC0C0C0 strokes, and 0xC0C0C0 fills and circles in the views x401 /
// x402; else the guiding icon (0x1F / 0x20). Its lane colours (0xBCBCBC ...: the lane pair) are in no symbol or picture.
inline bool guidingArrow(const Item& it, int view) {
    const uint32_t c = it.rgba;
    if (c == 0xC0C0C0FF) return it.kind == kStroke || view % 1000 == 401 || view % 1000 == 402;
    if (it.kind == kStroke) return c == 0xFFFFFFFF;
    return c == 0xFFFFFFFF || c == 0x202020FF || (it.kind == kCircle && c == 0x323232FF);
}

// ---- the manoeuvre symbol -------------------------------------------------------------------------------------------
// The phone's manoeuvre (nav.state's type; CarPlay's are mapped onto it) -> BMW's symbol type and outDir: bit k = k
// steps of 360 / N degrees counter-clockwise from straight on (N 8, 12 for roundabouts). The specification's proposal
// (section 4.4): the phone sends no route elements of BMW's, so this mapping is ours.
inline void fromAa(int man, bool hasAngle, long long angle, int& type, unsigned& outDir) {
    type = 13;
    switch (man) {
        case 3: case 25: type = 19; outDir = 0x02; break;             // keep / fork left: FORK_2
        case 4: case 26: type = 19; outDir = 0x80; break;
        case 5: case 13: case 27: outDir = 0x02; break;               // slight, on-ramp slight, merge: TURN
        case 6: case 14: case 28: outDir = 0x80; break;
        case 7: case 15: outDir = 0x04; break;                        // turn, on-ramp
        case 8: case 16: outDir = 0x40; break;
        case 9: case 17: outDir = 0x08; break;                        // sharp, on-ramp sharp
        case 10: case 18: outDir = 0x20; break;
        case 11: case 19: type = 25; outDir = 0x04; break;            // U-turn: UTURN
        case 12: case 20: type = 25; outDir = 0x40; break;
        case 21: case 23: type = 16; outDir = 0x02; break;            // off-ramp: EXIT_LEFT / EXIT_RIGHT
        case 22: case 24: type = 15; outDir = 0x80; break;
        case 32: case 33: case 43: case 44: case 34: case 35: case 45: case 46: {
            // roundabouts: clockwise (left-hand traffic) THROUGH_ROUNDABOUT_L, else _R; the exit as nav.state's angle
            // has it (cluster_arrows.hpp: 180 - angle counter-clockwise, angle - 180 clockwise; none = straight on)
            const bool cw = man == 32 || man == 33 || man == 43 || man == 44;
            const double a = hasAngle ? (double)angle : 180, ccw = fmod(fmod(cw ? 180 - a : a + 180, 360) + 360, 360);
            type = cw ? 22 : 21; outDir = 1u << ((int)floor(ccw / 30 + 0.5) % 12);
            break;
        }
        case 39: case 40: case 41: case 42: type = 3; outDir = 0x01; break;   // destination: ARRIVED
        default: type = 11; outDir = 0x01;                            // straight, depart, name change, ferry: FOLLOW
    }
}
// a roundabout's other exits (nav.state's exits, as CarPlay sends them: "90,180,270", each an angle like a
// counter-clockwise ring's, on a clockwise ring too: cp_iap2.c) as BMW's side streets d3: the bits outDir's rule gives
// each (spec 4.2: d3 uses outDir's bit positions); 0 for any other manoeuvre, whose side streets no phone sends
inline unsigned sideStreets(int man, const std::string& exits) {
    unsigned d3 = 0, bit;
    int type;
    for (size_t i = 0; i < exits.size(); ) {
        fromAa(man == 32 || man == 33 || man == 43 || man == 44 ? 34 : man, true, atoll(exits.c_str() + i), type, bit);
        if (type == 21 || type == 22) d3 |= bit;
        const size_t e = exits.find(',', i);
        if (e == std::string::npos) break;
        i = e + 1;
    }
    return d3;
}
// a mirror turns outDir's bit k into bit N - k (FUN_08265994): 1 (straight on) stays, 0 becomes bit N - 1
inline unsigned mirrored(unsigned v, int n) {
    if (v == 1) return 1;
    unsigned r = 1u << (n - 1);
    for (unsigned s = v >> 2; s; s >>= 1) r >>= 1;
    return r;
}
// the symbol's program run for the descriptor (FUN_081c604c, conditions FUN_081c98c4: all of one mask must hold, its
// operands low bit first: 0x1 outDir, 0x4 d5, 0x8 d3). Passed side streets (d5) are unknown to a phone: 0, so their
// conditions never hold; side streets d3 come from a roundabout's exit list (sideStreets), else 0.
// run: program p with steps N a turn (for a mirror)
inline Items symbolRun(const Display& s, const std::vector<int>& p, int steps, unsigned outDir, unsigned d3) {
    Items out;
    bool mirror = false;
    for (size_t i = 0; i < p.size(); ) {
        const int op = p[i]; const unsigned mask = (unsigned)p[i + 1];
        bool hold = true;
        i += 2;
        for (unsigned b = 1; b <= 8; b <<= 1)
            if (mask & b && !((b == 1 ? outDir : b == 8 ? d3 : 0) & (unsigned)p[i++])) hold = false;
        if (hold && op == 5) { mirror = !mirror; outDir = mirrored(outDir, steps); }
        if (hold && op == 0) image(s.m, (unsigned)p[i] >> 24, s.symbolAt, mirror, s.hud, out);
        if (op == 0) ++i;
    }
    return out;
}
inline Items symbol(const Display& s, int type, unsigned outDir, unsigned d3 = 0) {
    if (type < 0 || type >= (int)s.program.size()) return Items();
    return symbolRun(s, s.programs[s.program[type]], s.steps[type], outDir, d3);
}
// a program by its number (steps: a type's N, 8 for a plain turn); nothing for one the view does not have
inline Items programItems(const Display& s, int prog, unsigned outDir, int steps = 8) {
    if (prog < 0 || prog >= (int)s.programs.size()) return Items();
    return symbolRun(s, s.programs[prog], steps, outDir, 0);
}
// items scaled by f about (cx, cy), then moved so that point lands on (tx, ty); widths and diameters scaled too
inline Items scaled(const Items& v, double f, double cx, double cy, double tx, double ty) {
    Items o = v;
    for (size_t i = 0; i < o.size(); ++i) {
        o[i].size = (int)(o[i].size * f + 0.5);
        for (size_t j = 0; j < o[i].p.size(); ++j) {
            o[i].p[j].x = (int)floor(tx + (o[i].p[j].x - cx) * f + 0.5);
            o[i].p[j].y = (int)floor(ty + (o[i].p[j].y - cy) * f + 0.5);
        }
    }
    return o;
}
inline void bounds(const Items& v, int& x0, int& y0, int& x1, int& y1) {
    x0 = y0 = 1 << 30; x1 = y1 = -(1 << 30);
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = 0; j < v[i].p.size(); ++j) {
            const int r = v[i].kind == kFill ? 0 : (v[i].size + 1) / 2;
            if (v[i].p[j].x - r < x0) x0 = v[i].p[j].x - r;
            if (v[i].p[j].x + r > x1) x1 = v[i].p[j].x + r;
            if (v[i].p[j].y - r < y0) y0 = v[i].p[j].y - r;
            if (v[i].p[j].y + r > y1) y1 = v[i].p[j].y + r;
        }
}
// A plain turn's big symbol. BMW's big symbol view (x401) has none: its 19 programs (car's eceusa files, 2026-12-18)
// are a straight arrow, flags, the lane split (the one type 13 maps to: 5), roundabouts, a U-turn and forks; BMW shows
// a map cut-out of the junction there. So the far view's turn symbol (far: its display, BMW's own turn arrows), made as
// big as the big view's straight arrow (type 11, FOLLOW) and put where that one is (owner: big turns from 320 m)
inline Items bigTurn(const Display& far, const Display& big, unsigned outDir) {
    const Items t = symbol(far, 13, outDir), ref = symbol(big, 11, 1);
    if (t.empty() || ref.empty()) return Items();
    int ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
    bounds(t, ax0, ay0, ax1, ay1);
    bounds(ref, bx0, by0, bx1, by1);
    const double fw = (double)(bx1 - bx0) / (ax1 - ax0 > 0 ? ax1 - ax0 : 1), fh = (double)(by1 - by0) / (ay1 - ay0 > 0 ? ay1 - ay0 : 1);
    // the straight arrow is narrow: the turn as high as it, at most twice as wide
    const double f = fh < fw * 2 ? fh : fw * 2;
    return scaled(t, f, (ax0 + ax1) / 2.0, (ay0 + ay1) / 2.0, (bx0 + bx1) / 2.0, (by0 + by1) / 2.0);
}

// ---- when BMW shows which view ---------------------------------------------------------------------------------------
// BMW's phase of a manoeuvre dist m ahead (NavigationEngine's MANPHASE_, names at file 0x57f117: 0 unknown, 1 follow,
// 2 prepare, 3 main, 4 now). Its driving recommendation points (builder 0x8575628) start PREPARE at refPos - d1, MAIN
// at refPos - d3 and NOW at refPos - d7, each d a cell of BMW's distance table picked by the road's country, speed,
// class and a map attribute (0x856bafc, 0x856f718), none of which a phone gives; nor does this process know the car's
// speed. So the cells are table 0x872ca20's (not US / CA, road speed up to 75 km/h), rows 1 to 3 x columns 1 to 3,
// most of a city's roads (the choice is inferred: docs, near views section 4). All of BMW's distances the plug-in uses:
const int kPrepareM = 700;     // d1: 7000 dm in all nine cells
const int kMainM = 320;        // d3: 3200 dm in all nine: the near view, the bar's range, the HUD's step 3
const int kNowM = 60;          // d7: 600 dm in five of the nine (500 in three, 400 in one)
const int kArrivedM = 25;      // a destination's d7: 250 dm (0x85766e2, the value at 0x872cf54)
const int kArrivedMs = 7000;   // how long BMW's controller shows the destination reached (DRA): its timer (0x849e824)
inline int phase(long long dist, bool destination) {
    if (dist < 0) return 0;
    return dist <= (destination ? kArrivedM : kNowM) ? 4 : dist <= kMainM ? 3 : dist <= kPrepareM ? 2 : 1;
}
// BMW's view for a manoeuvre of symbol type (fromAa) in a phase (controller 0x849ccdc): the far view (RDA 2201, 3201,
// 1201) before MAIN; from MAIN the big symbol (LG 2401, 3401, 1401) for roundabouts, forks and motorway exits (engine
// actions 5, 6, 0xA, 0x10), the U-turn view (UTA 2204, 3204, 1204) for U-turns (3, 4). A destination keeps the far view
// (0x12: RDA only) until reached (DRA, nbt_cluster). A plain turn keeps the far view too: BMW draws its map's
// intersection there (HG 2402), which no phone sends. On a 6WA (bigTurn) LG's turn picture there instead (2026-12-18), so
// a plain turn (TURN, 13) gets the big symbol from MAIN too (nbt_cluster keeps the far view where LG draws nothing for
// it); a 6WB and its HUD keep BMW's far view (owner 2026-12-21).
enum { kFar, kLg, kUta, kDra };
inline int viewOf(int type, int phase, bool bigTurn = false) {
    if (phase < 3) return kFar;
    if (type == 21 || type == 22 || type == 19 || type == 15 || type == 16 || (type == 13 && bigTurn)) return kLg;
    return type == 25 ? kUta : kFar;
}

// ---- the lane row (createLanes FUN_081c1912, window FUN_081be742, pitch FUN_081bdf72) ---------------------------------
// take: per lane, left to right, whether it is recommended (the phone's highlighted direction); the others are BMW's
// "not recommended" (its record draws nothing for them). The phone sends no alternative or additional lanes and no
// divider types: every inner divider is BMW's type 4 (dashed), the outer ones its border.
const int kLaneRecommended = 2, kLaneNot = 0x20, kLaneDivider = 0x2F, kLaneUsage = 0x3E;   // the record's layers
const int kDashed = 2, kBorder = 14, kDots = 6;   // divider type 4 -> entry 2, the border, the usage "cut by the window"
inline int xw(const Display& s, int e) { return (unsigned)s.lane[1 + 4 * e] >> 24; }   // an entry's x offset
inline void entry(const Display& s, int e, double x, double y, Items& out) {   // kind 2: an image, origin at (x, y)
    if ((s.lane[1 + 4 * e] & 0xFFFF) == 2) image(s.m, (unsigned)s.lane[2 + 4 * e] >> 24, carrow::mk(x, y), false, s.hud, out);
}
// rowEnd: the row's right end instead of the view's (laneX1), -1 the view's own
inline Items lanes(const Display& s, const std::vector<bool>& take, int rowEnd = -1) {
    Items out;
    const int laneX1 = rowEnd >= 0 ? rowEnd : s.laneX1;
    const std::vector<int>& L = s.lane;
    const size_t n0 = take.size();
    if (!n0 || L.empty()) return out;
    const unsigned h3 = L[3], h4 = L[4], h8 = L[8];
    const int left = h4 & 0xFFFF, right = h4 >> 16, flags22 = h8 >> 16 & 0xFF;
    // items: divider, lane, divider, ..., divider; per lane: recommended, its flags (0x40 cut right, 0x80 cut left)
    std::vector<bool> rec(take), none(n0 + 1, false); std::vector<int> flags(n0, 0);
    size_t at = 0, n = n0;
    if (n0 >= 9 && flags22 & 2) {   // a window of 17 items (8 lanes) round the recommended ones
        const int C = 2 * (int)n0 + 1;
        int first = C, last = 0;
        for (int i = 1; i < C; i += 2) if (take[i / 2]) { if (i < first) first = i; last = i; }
        int f = last < 16 ? 0 : first < C - 16 ? first + 1 - ((7 - ((last - first) >> 1)) & ~1) : C - 17;
        if (f < 0) f = 0;
        if (f > C - 17) f = C - 17;   // ours: BMW's rule as written would read past the row (recommended lanes 9 apart)
        at = f / 2; n = 8;
        if (f + 16 != C - 1) { none[at + 8] = true; rec[at + 7] = false; flags[at + 7] |= 0x40; }
        if (f != 0) { none[at] = true; rec[at] = false; flags[at] |= 0x80; }
    }
    int pitch = (laneX1 - s.laneX0 - left - right) / (int)n;
    if (pitch < (int)(h3 & 0xFFFF)) pitch = h3 & 0xFFFF;
    if (pitch > (int)(h3 >> 16)) pitch = h3 >> 16;
    const int x = s.laneX0 + left + ((laneX1 - s.laneX0 - left - right - pitch * (int)n) >> 1);   // centred (load)
    const double y = s.laneY0 + (int16_t)((unsigned)L[6] >> 16);
    if (L[7]) {   // the background first (FUN_081c1280): the lanes' width, from y - top to y + bottom (record int 5)
        const int w = (pitch * (int)n >> 1) * 2, top = (int16_t)(L[5] & 0xFFFF), bottom = (int16_t)((unsigned)L[5] >> 16);
        std::vector<P> r;
        r.push_back(carrow::mk(x, y - top)); r.push_back(carrow::mk(x + w, y - top));
        r.push_back(carrow::mk(x + w, y + bottom)); r.push_back(carrow::mk(x, y + bottom));
        Item it; it.kind = kFill; it.colour = fillIndex(L[7]); it.size = 0; it.p = pixels(r); it.rgba = L[7];
        out.push_back(it);
    }
    for (size_t i = 0; i < n; ++i) {   // the lanes: the dots of a cut one, the triangle of a recommended one
        const double cx = x + (int)i * pitch + (pitch >> 1);
        if (flags[at + i]) entry(s, kLaneUsage + kDots, cx + (flags[at + i] & 0x40 ? -1 : 1) * xw(s, kLaneUsage + kDots), y, out);
        entry(s, rec[at + i] ? kLaneRecommended : kLaneNot, cx, y, out);   // band 0: all 15 angle bands are the same image
    }
    for (size_t k = 0; k <= n; ++k) {   // the dividers, the outer ones the border, xw outwards
        if (none[at + k]) continue;
        const int e = kLaneDivider + (flags22 & 1 && (k == 0 || k == n) ? kBorder : kDashed);
        entry(s, e, x + (int)k * pitch + (k == 0 ? -xw(s, e) : k == n ? xw(s, e) : 0), y, out);
    }
    // a 6WB's HUD shows the dividers' 05 orange by day too (16E6 HUD table 0x803E08A8, row 5) beside a white arrow and
    // lane (owner 2026-12-21): there they take the arrow's 04, white by day and orange at night like the cluster's 05
    if (s.hud) for (size_t i = 0; i < out.size(); ++i) if (out[i].colour == 0x05) out[i].colour = 0x04;
    return out;
}

// Where a roundabout's exit number goes (user 2026-12-18), from BMW's items as drawn: far, the view's small symbol
// (the roundabout over the far view's arrow): the number left-aligned 4 px right of it, as tall as 0.7 of it (at most
// 20), centred on it; near, the big symbol's ring: centred on the ring's middle, 0.3 of its outer diameter tall (on its
// dark centre). x: the number's left edge (far) or centre (near). False: no symbol or ring there.
struct NumberAt { double x, y, h; bool centred; };
inline bool exitNumberAt(const Items& v, bool farView, NumberAt& at) {
    if (v.empty()) return false;
    if (farView) {
        int x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
        for (size_t i = 0; i < v.size(); ++i)
            for (size_t j = 0; j < v[i].p.size(); ++j) {
                const int r = v[i].kind == kCircle ? v[i].size / 2 : 0;
                if (v[i].p[j].x - r < x0) x0 = v[i].p[j].x - r;
                if (v[i].p[j].x + r > x1) x1 = v[i].p[j].x + r;
                if (v[i].p[j].y - r < y0) y0 = v[i].p[j].y - r;
                if (v[i].p[j].y + r > y1) y1 = v[i].p[j].y + r;
            }
        at.h = (y1 - y0) * 0.7 < 20 ? (y1 - y0) * 0.7 : 20;
        at.x = x1 + 4;
        at.y = (y0 + y1) / 2.0;
        at.centred = false;
        return at.h >= 8;
    }
    int best = -1;
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].kind == kCircle && !v[i].p.empty() && (best < 0 || v[i].size > v[best].size)) best = (int)i;
    if (best < 0 || v[best].size < 30) return false;
    at.x = v[best].p[0].x;
    at.y = v[best].p[0].y;
    at.h = v[best].size * 0.3;
    at.centred = true;
    return true;
}

}  // namespace gv
